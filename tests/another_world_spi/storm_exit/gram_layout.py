"""Replay DOS frames 2443..2453 into both possible placements of a 200-row LCD page."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
from tempfile import TemporaryDirectory
import zlib

ROOT = Path(__file__).resolve().parents[3]
GAME = ROOT / "examples/portable-apps/ANOTHER"
ZX0 = ROOT / "tools/apps/packer/third_party/zx0"
ROWS, TOP, HEIGHT, ROW_BYTES = 480, 60, 200, 320 * 2
MARGIN = bytes(TOP * ROW_BYTES)
EXPECTED_CRC = [0x2e68f7f1, 0xd5374f3f] * 4 + [0x27be2317, 0x5a0862f8, 0xbb4c10c5]


def dos_frames(data):
    """Reuse the cache builder's VM, resource loaders, mixer and page renderer."""
    source = (ROOT / "tools/apps/another/prepare_storm.c").read_text()
    begin = source.index("static bool present(")
    end = source.index("static bool frame_wait(", begin)
    # Capture the little-endian palette and packed indices, independent of host byte order.
    source = source[:begin] + r'''
static bool present(void *ctx, const uint8_t *pixels, const uint16_t *palette) {
    builder *b = ctx;
    static FILE *frames;
    if (b->vm.part != AW_STORM_PART || b->done) return true;
    const unsigned n = b->index++;
    if (!aw_display_pages_present(&b->display, pixels, palette, aw_video_band_identities(&b->video),
                                  select_page, show_page, draw_rect, NULL, b)) return false;
    if (n >= 2443 && n <= 2453) {
        uint8_t colors[AW_STORM_PALETTE_BYTES];
        encode_palette(colors, palette);
        if (!frames) frames = fopen("frames.bin", "wb");
        if (!frames || fwrite(colors, 1, sizeof(colors), frames) != sizeof(colors) ||
            fwrite(pixels, 1, AW_VIDEO_PAGE_BYTES, frames) != AW_VIDEO_PAGE_BYTES) return false;
        if (n == 2453 && fclose(frames)) return false;
    }
    b->done = b->clip_done = n == 2453;
    return true;
}
''' + source[end:]
    marker = "    (void)clear;"
    if source.count(marker) != 1:
        raise ValueError("the VM page draw callback has changed")
    source = source.replace(marker, marker + r'''
    if (b->index == 2453 || b->index == 2454)
        fprintf(stderr, "RECT %u %u %u %u %u\n", b->index - 1, x, y, w, h);
''')
    with TemporaryDirectory() as work:
        out = Path(work)
        helper = out / "export"
        (out / "export.c").write_text(source)
        cmd = shlex.split(os.environ.get("CC", "cc")) + ["-std=c11", "-O2", "-I", GAME, "-I", ZX0, out / "export.c"]
        cmd += [GAME / (name + ".c") for name in ("assets", "video", "vm", "audio", "text", "display_compact", "display_pages")]
        cmd += [ZX0 / (name + ".c") for name in ("compress", "optimize", "memory")]
        subprocess.run(cmd + ["-o", helper], check=True)
        run = subprocess.run([helper, data, out / "unused.bin"], cwd=out, capture_output=True)
        if run.returncode:
            raise RuntimeError(run.stderr.decode())
        packed = (out / "frames.bin").read_bytes()
    if len(packed) != 11 * 32032:
        raise ValueError("incomplete DOS frame capture")
    frames, updates = {}, {2452: [], 2453: []}
    for line in run.stderr.decode().splitlines():
        if line.startswith("RECT "):
            n, x, y, w, h = map(int, line.split()[1:])
            updates[n].append((x, y, w, h))
    for k in range(11):
        start = k * 32032
        colors = packed[start:start + 32]
        lut = [colors[(p >> 4) * 2:(p >> 4) * 2 + 2] + colors[(p & 15) * 2:(p & 15) * 2 + 2] for p in range(256)]
        rgb = b"".join(lut[p] for p in packed[start + 32:start + 32032])
        if zlib.crc32(MARGIN + rgb + MARGIN) != EXPECTED_CRC[k]:
            raise ValueError(f"unexpected DOS frame {2443+k}")
        frames[2443+k] = rgb
    return frames, updates


def verify(white, frames, updates):
    black = 200 - white
    shifted, early_y, late_y = (400, 0, 80) if white == 0 else (280, 120, 0)
    # Poison every uninitialized physical row. Physical addresses include the
    # 60-row display offset and wrap in the controller's 480-row GRAM.
    gram = [bytearray(b'\x5a' * ROW_BYTES) for _ in range(ROWS)]

    def physical(origin, y):
        return (TOP + origin + y) % ROWS

    def write(origin, frame, x, y, w, h):
        if not (0 <= x < x+w <= 320 and 0 <= y < y+h <= HEIGHT):
            raise ValueError("invalid LCD rectangle")
        for row in range(y, y+h):
            offset = row * ROW_BYTES + 2*x
            gram[physical(origin, row)][2*x:2*(x+w)] = frame[offset:offset+2*w]

    def check(origin, n):
        # PTLAR gates the physical scanlines outside y=60..259. Only the
        # active span takes its pixels from the current vertical origin.
        actual = MARGIN + b"".join(gram[physical(origin, y)] for y in range(HEIGHT)) + MARGIN
        if actual != MARGIN + frames[n] + MARGIN:
            raise ValueError(f"wrong image, origin {origin}, frame {n}")

    write(white, frames[2443], 0, 0, 320, HEIGHT)
    write(black, frames[2444], 0, 0, 320, HEIGHT)
    active = {physical(origin, y) for origin in (white, black) for y in range(HEIGHT)}
    early = {physical(shifted, y) for y in range(early_y, early_y + 80)}
    late = {physical(shifted, y) for y in range(late_y, late_y + 120)}
    if early != set(range(ROWS)) - active or late - {physical(white, y) for y in range(HEIGHT)}:
        raise ValueError("new layout overlaps a page needed for flashing")
    for n in range(2443, 2451):
        origin = white if n % 2 else black
        check(origin, n)
        # Write 20 spare rows after each of the first four latches. The
        # 80 rows are complete before the last white and black flashes.
        if n <= 2446:
            write(shifted, frames[2451], 0, early_y + 20*(n-2443), 320, 20)
        check(white, 2443)
        check(black, 2444)
    for y in range(late_y, late_y + 120):
        write(shifted, frames[2451], 0, y, 320, 1)
        check(black, 2450)
    check(shifted, 2451)
    for n in (2452, 2453):
        for x, y, w, h in updates[n]:
            write(shifted, frames[n], x, y, w, h)
        check(shifted, n)
    print(f"white origin {white}, black {black}, 2451 origin {shifted}: "
          f"early image rows {early_y}..{early_y+79}, late {late_y}..{late_y+119} "
          f"(physical {min(late)}..{max(late)}), all 11 images exact")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path, help="directory with DOS MEMLIST.BIN and BANK files")
    frames, updates = dos_frames(parser.parse_args().data.resolve())
    for white in (0, 200):
        verify(white, frames, updates)
    print("Physical spare rows 460..479 and 0..59. RGB565 payload 51200 B early + 76800 B late.")
    print("At SPI 24 MHz the payload alone takes 17.067 ms early + 25.600 ms late.")
    print("Full 320x320 visible CRC32 (RGB565 LE):", " ".join(f"{n}:{c:08X}" for n, c in enumerate(EXPECTED_CRC, 2443)))

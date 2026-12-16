"""Verify that packing a trained W3/A3 MKA changes only the FFN representation."""
import argparse
import hashlib
from pathlib import Path
import struct
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "ports/tangnano20k"))
import export


def verify(source):
    dsp, _ = export.pack(source)
    packed, _ = export.pack(source, packed_trit_ffn=True)
    old_header = struct.unpack_from("<8I", dsp)
    new_header = struct.unpack_from("<8I", packed)
    assert old_header[0] == export.W3A3_IMAGE_MAGIC
    assert new_header[0] == export.PACKED_W3A3_IMAGE_MAGIC
    assert old_header[1:4] == new_header[1:4] and old_header[5:] == new_header[5:]
    old_schedule, new_schedule = 4 * old_header[4], 4 * new_header[4]
    old_ops = list(struct.iter_unpack("<4I", dsp[old_schedule:]))
    new_ops = list(struct.iter_unpack("<4I", packed[new_schedule:]))
    assert len(old_ops) == len(new_ops) == old_header[5]

    matrices = []
    for (op, _, addr, shape), new in zip(old_ops, new_ops):
        if op == export.W3A3_MATRIX:
            groups = (shape >> 16) * (shape & 0xffff) // 32
            matrices.append((4 * addr, 4 * new[2], groups))
    assert len(matrices) == 3 * export.read_model(source)[0][4]
    old_end = new_end = 32
    for old_at, new_at, groups in sorted(matrices):
        assert old_at >= old_end and new_at >= new_end
        assert dsp[old_end:old_at] == packed[new_end:new_at]
        for g in range(groups):
            old = old_at + 20 * g
            new = new_at + 12 * g
            group = int.from_bytes(packed[new:new+8], "little")
            for i in range(32):
                nibble = (dsp[old+i//2] >> (4*(i%2))) & 15
                code = (group >> (2*i)) & 3
                assert code != 2 and (code if code < 2 else -1) == nibble - 8
            assert dsp[old+16:old+20] == packed[new+8:new+12]
        old_end = old_at + 20 * groups
        new_end = new_at + 12 * groups
    assert dsp[old_end:old_schedule] == packed[new_end:new_schedule]

    for (op, operands, address, shape), new in zip(old_ops, new_ops):
        delta = 0
        if address < old_header[4]:
            delta = sum(2 * count for start, _, count in matrices if start < 4 * address)
        assert new == (op, operands, address - delta, shape)
    groups = sum(m[2] for m in matrices)
    assert len(dsp) - len(packed) == 8 * groups
    return len(matrices), groups


def verify_compact(source, compact):
    """Rebuild the shipped TNG5 image from the compact schedule and payload."""
    packed, _ = export.pack(source, packed_trit_ffn=True)
    ph = struct.unpack_from("<8I", packed)
    ch = struct.unpack_from("<8I", compact)
    assert ch[0] == export.COMPACT_W3A3_IMAGE_MAGIC
    assert ch[1:4] == ph[1:4] and ch[5:] == ph[5:]
    scheduled = list(zip(struct.iter_unpack("<4I", compact[4*ch[4]:]),
                         struct.iter_unpack("<4I", packed[4*ph[4]:]), strict=True))
    tensors = []
    for (op, io, addr, shape), (oldop, oldio, oldaddr, oldshape) in scheduled:
        assert (op & 0x1fff, io, shape) == (oldop, oldio, oldshape)
        if oldop == export.W3A3_MATRIX:
            tensors.append((4*addr, 4*oldaddr, op >> 13, (shape >> 16)*(shape & 65535)//64))
        else:
            assert op == oldop

    rebuilt = bytearray(struct.pack("<8I", ph[0], *ch[1:4], ph[4], *ch[5:]))
    cursor = 32
    relocation = []
    decoded_ffn, compact_ffn = hashlib.sha256(), hashlib.sha256()
    for start, oldstart, base, pairs in sorted(tensors):
        gap = oldstart - len(rebuilt)
        assert gap >= 0 and start % 16 == 0
        rebuilt.extend(compact[cursor:cursor+gap])
        assert cursor+gap <= start < cursor+gap+16 and not any(compact[cursor+gap:start])
        relocation.append((start//4, oldstart//4))
        for offset in range(start, start+16*pairs, 16):
            block = compact[offset:offset+16]
            compact_ffn.update(block)
            digits = []
            for byte in block[:13]:
                for _ in range(5):
                    byte, digit = divmod(byte, 3)
                    digits.append((0, 1, 3)[digit])
                assert byte == 0
            assert digits.pop() == 0
            scales = int.from_bytes(block[13:], "little")
            for half in range(2):
                group = digits[half*32:half*32+32]
                bits = sum(code << (2*i) for i,code in enumerate(group))
                scale = (base + (scales >> (12*half) & 4095)) << 13
                recovered = struct.pack("<QI", bits, scale)
                decoded_ffn.update(recovered)
                rebuilt.extend(recovered)
        cursor = start+16*pairs
        relocation.append((cursor//4, len(rebuilt)//4))
    rebuilt.extend(compact[cursor:4*ch[4]])
    assert len(rebuilt) == 4*ph[4]
    for (op, io, addr, shape), _ in scheduled:
        if addr < ch[4]:
            before, after = max((pair for pair in relocation if pair[0] <= addr), default=(0, 0))
            addr += after-before
        rebuilt.extend(struct.pack("<4I", op & 0x1fff, io, addr, shape))
    assert rebuilt == packed
    return sum(t[-1] for t in tensors), compact_ffn.hexdigest(), decoded_ffn.hexdigest()


def verify_compact_inputs(source):
    # One row in both of the v2 MKA's supported physical layouts, with
    # distinct end scales. The last radix byte must not gain a 65th trit.
    codes = [7 + i%3 for i in range(64)]
    nibbles = bytes(a | b << 4 for a,b in zip(codes[::2], codes[1::2]))
    planes = bytes(sum(((codes[at+i] >> bit) & 1) << i for i in range(8))
                   for start in (0,32) for bit in range(4) for at in range(start,start+32,8))
    scales = struct.pack("<2H",0x2400,0x33ff)
    base = export.compact_scale_code(scales,0)
    for data, layout in ((nibbles,0),(planes,256)):
        tensor = (1,64,4,layout,0,32,32,4)
        block = export.compact_matrix(data+scales,tensor,base)
        digits = [(ch//(3**j))%3 for ch in block[:13] for j in range(5)]
        assert digits == [(2,0,1)[x-7] for x in codes] + [0]
        assert int.from_bytes(block[13:], "little") == 4095 << 12

    # Unsupported windows and weights must never silently become approximations.
    _, tensors, _ = export.read_model(source)
    ffn = next(t for i,t in enumerate(tensors) if export.ffn_tensor(i))
    for offset, delta, expected in (
            (8, struct.pack("<I",1), "v2 MKA"),
            (ffn[5], struct.pack("<2H",0x2000,0x3000), "12-bit window"),
            (ffn[5], struct.pack("<H",0x7e00), "weight scale"),
            (ffn[5], struct.pack("<e",-1), "weight scale"),
            (ffn[4], bytes(16), "Non-ternary weight")):
        changed = bytearray(source)
        changed[offset:offset+len(delta)] = delta
        struct.pack_into("<I",changed,116,zlib.crc32(changed[128:]))
        struct.pack_into("<I",changed,124,zlib.crc32(changed[:124]))
        try:
            export.pack(changed,compact_trit_ffn=True)
        except ValueError as exc:
            assert expected in str(exc), exc
        else:
            raise AssertionError(f"Accepted invalid compact input at {offset}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mka", type=Path)
    parser.add_argument("--compact-image", type=Path, help="Also reconstruct the compact export byte for byte")
    args = parser.parse_args()
    source = args.mka.read_bytes()
    matrices, groups = verify(source)
    print(f"PASS {matrices} FFN matrices, {groups} packed groups, all scales and schedule addresses")
    if args.compact_image:
        verify_compact_inputs(source)
        pairs, compact_sha, decoded_sha = verify_compact(source, args.compact_image.read_bytes())
        assert pairs*2 == groups
        print(f"PASS {pairs} compact blocks, full original image recovered; FFN SHA256 {compact_sha} -> {decoded_sha}")

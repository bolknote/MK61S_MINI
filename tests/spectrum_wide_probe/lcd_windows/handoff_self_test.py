"""Exercise the production Wide FIFO/DMA handoff or a diagnostic build on a host."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def extract(source, first, after):
    if source.count(first) != 1 or source.count(after) != 1:
        raise ValueError(f"driver changed near {first}")
    return source[source.index(first):source.index(after)]


def run(work, patched, third_group, irq_refill=False, stock=False):
    if stock:
        patched = ROOT / "ports/picocalc"
    if patched is None:
        patched = work / "ports/picocalc"
        patched.mkdir(parents=True)
        for name in ("hardware.cpp", "hardware.hpp", "main.cpp"):
            shutil.copyfile(ROOT / "ports/picocalc" / name, patched / name)
        patches = ["diagnostic.patch", "handoff.patch"]
        if third_group or irq_refill:
            patches.append("third_group.patch")
        if irq_refill:
            for name in ("lcd_index4_pairs.hpp", "dma_support.cpp", "io_worker.cpp", "m3_audio.cpp"):
                shutil.copyfile(ROOT / "ports/picocalc" / name, patched / name)
            shutil.copyfile(HERE / "wide_dma_trace.hpp", patched / "wide_dma_trace.hpp")
            patches.append("irq_refill.patch")
        for name in patches:
            subprocess.run(["patch", "-p1", "-F", "0", "-i", HERE / name], cwd=work, check=True)
    source = (patched / "hardware.cpp").read_text()
    gaps = "" if stock else extract(source, "enum Split :", "constexpr unsigned DC")
    (work / "gap.inc").write_text(gaps.replace(' __attribute__((section(".lcd_dma.gaps")))', ""))
    first = "void Panel::abort_dma()" if stock else "const mk61_service_color_frame* Panel::following_color_strip"
    chain = extract(source, first, "bool Panel::finish_scanline")
    target_assert = "static_assert(sizeof(lcd::Segment)==2*sizeof(u32));"
    if chain.count(target_assert) != 1:
        raise ValueError("missing target DMA descriptor ABI assertion")
    # The ARM build checks the eight-byte hardware ABI. Native pointers widen
    # both the host descriptor and its simulated control-channel cursor.
    chain = chain.replace(target_assert, "static_assert(sizeof(lcd::Segment)==2*sizeof(uintptr_t));")
    chain += extract(source, "bool Panel::transfer_color_rect", "void Panel::transfer_color_scroll() {")
    (work / "chain.inc").write_text(chain)
    binary = work / "handoff-test"
    subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-O1", "-g", "-fno-omit-frame-pointer",
                    "-fsanitize=address,undefined", "-DMK61_PICOCALC_LCD_COLOR_CHAIN=1",
                    *(["-DTEST_IRQ_REFILL"] if irq_refill else []),
                    *(["-DTEST_STOCK"] if stock else []),
                    "-I" + str(work), "-I" + str(patched), "-I" + str(ROOT / "ports/picocalc"),
                    "-I" + str(ROOT / "code"), HERE / "handoff_test.cpp", "-o", binary], check=True)
    subprocess.run([binary, *(["--third-group"] if third_group or irq_refill else [])], check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--patched", type=Path, help="already patched ports/picocalc directory from the ARM build")
    parser.add_argument("--third-group", action="store_true", help="exercise immediate third-block publication")
    parser.add_argument("--irq-refill", action="store_true", help="exercise DMA interrupt refill and stop tracing")
    parser.add_argument("--stock", action="store_true", help="run the shipping driver without diagnostic patches")
    args = parser.parse_args()
    if args.stock and (args.patched or args.third_group or args.irq_refill):
        parser.error("--stock uses the unpatched driver")
    with tempfile.TemporaryDirectory() as work:
        run(Path(work), args.patched.resolve() if args.patched else None, args.third_group, args.irq_refill, args.stock)

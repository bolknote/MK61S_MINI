#!/usr/bin/env python3
"""Synthesize the Tang Nano 20K accelerator with OSS CAD Suite."""

import argparse
from decimal import Decimal, localcontext
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent


def build(tools, output, clock, phase, hardfloat=None, half_sdram_clock=False, prefill_lanes=4, seed=None,
          sdram_divider=None, dsp_clock=None, sdram_from_dsp=False, dsp_sdram_divider=3, ternary_ffn=False,
          trit_dot=False, trit_activations=False, packed_trit_ffn=False, compact_trit_ffn=False):
    if compact_trit_ffn:
        if not (hardfloat and dsp_clock and sdram_from_dsp) or ternary_ffn:
            raise ValueError("Compact W3/A3 requires the model, fast DSP and burst SDRAM build")
        packed_trit_ffn = True
        trit_activations = True
    output.mkdir(parents=True, exist_ok=True)

    def run(tool, args, log):
        with (output / log).open("w") as stream:
            completed = subprocess.run([str(tools / tool), *args], cwd=output,
                                       stdout=stream, stderr=subprocess.STDOUT)
        if completed.returncode:
            print("\n".join((output / log).read_text().splitlines()[-35:]))
            completed.check_returncode()

    rtl = [HERE / file for file in ("uart.v", "link.v", "schedule.v", "sdram.v", "q4_dot.v", "tang_top.v")]
    if dsp_clock:
        rtl += [HERE / "dot_cdc.v"]
    if trit_dot:
        rtl += [HERE / "trit_dot32.v"]
    if packed_trit_ffn:
        rtl += [HERE / "one_trit_dot32.v"]
    if compact_trit_ffn:
        rtl += [HERE / "trit_block_reader.v"]
    if sdram_from_dsp:
        rtl += [HERE / "sdram_cdc.v"]
    flags = ""
    if hardfloat:
        source = hardfloat / "source"
        include = output / "hardfloat-source"
        if not include.is_symlink():
            include.symlink_to(source, target_is_directory=True)
        if include.resolve() != source.resolve():
            raise ValueError("Use a fresh output folder for a different HardFloat checkout")
        flags = '-DTANG_MODEL -Ihardfloat-source -Ihardfloat-source/RISCV'
        rtl += [source / file for file in (
            "HardFloat_primitives.v", "HardFloat_rawFN.v", "RISCV/HardFloat_specialize.v",
            "isSigNaNRecFN.v", "mulRecFN.v")]
        rtl += [HERE / file for file in ("fp_add.v", "fp_divsqrt.v", "fp32.v", "exp32.v", "softmax.v",
                                         "attention.v", "matrix_scale.v", "silu.v", "model.v")]
        with localcontext() as context:
            context.prec = 90
            table = [round(Decimal(2) ** (Decimal(i) / 64) * (1 << 55)) for i in range(64)]
        (output / "exp2.hex").write_text("".join(f"{word:015x}\n" for word in table))
    shutil.copyfile(HERE / "schedule.hex", output / "schedule.hex")
    # Yosys uses source names for anonymous cells. Stable relative names
    # keep the synthesized netlist and placement seed portable.
    local_rtl = output / "rtl"
    local_rtl.mkdir(exist_ok=True)
    inputs = []
    for part in rtl:
        if part.parent == HERE:
            shutil.copyfile(part, local_rtl / part.name)
            inputs.append(Path("rtl") / part.name)
        else:
            inputs.append(Path("hardfloat-source") / part.relative_to(source))
    sources = " ".join(f'"{part}"' for part in inputs)
    divider = sdram_divider or (2 if half_sdram_clock else 1)
    packed_datapath = prefill_lanes == 6 or ternary_ffn or trit_activations
    batched_54 = (sdram_from_dsp and hardfloat is not None and packed_datapath
                  and (clock in (102, 108) or (ternary_ffn and clock == 72))
                  and dsp_clock == 54 * dsp_sdram_divider)
    timing_108 = batched_54 and clock == 108 and dsp_clock == 216
    lut_mapping = "-nowidelut " if batched_54 else ""
    synthesis = f'synth_gowin {lut_mapping}-family gw2a -top tang_top'
    scalar_fp_hierarchy = "tang_fp32 " if timing_108 else ""
    if hardfloat is not None and packed_datapath:
        # Short carry chains consume too many packing sites with two FP32
        # lanes. Keep the hard carries in the fast Q4 DSP clock domain.
        alu_width = 16 if timing_108 else 10
        synthesis = (f'{synthesis} -run begin:map_gates; '
                     f'select -set small_alu t:$alu r:Y_WIDTH<={alu_width} %i a:src=*dot_cdc.v* %d; '
                     'techmap -map +/techmap.v @small_alu; '
                     f'{synthesis} -run map_gates:')
    run("yosys", ["-Q", "-T", "-p", f'read_verilog -sv {flags} {sources}; chparam -set CLOCK_HZ {clock*1000000} '
        f'-set SDR_PHASE "{phase:04b}" -set SDRAM_DIVIDER {divider} '
        f'-set PREFILL_LANES {prefill_lanes} -set DSP_CLOCK_HZ {(dsp_clock or 0)*1000000} '
        f'-set SDRAM_FROM_DSP {int(sdram_from_dsp)} -set DSP_SDRAM_DIVIDER {dsp_sdram_divider} '
        f'-set TERNARY_FFN {int(ternary_ffn)} -set TRIT_DOT {2 if packed_trit_ffn else int(trit_dot)} '
        f'-set TRIT_ACTIVATIONS {int(trit_activations)} -set COMPACT_TRIT_FFN {int(compact_trit_ffn)} tang_top; '
        f'setattr -mod -set keep_hierarchy 1 {scalar_fp_hierarchy}tang_exp32 tang_fp_add tang_fp_divsqrt '
        'tang_attention tang_link_control tang_model tang_sdram_cdc; '
        f'{synthesis}; '
        'setattr -mod -unset keep_hierarchy; setattr -unset keep_hierarchy; '
        'flatten; clean; write_json tang.json'], "synth.log")
    shutil.copyfile(HERE / "tang.cst", output / "tang.cst")
    routing = ["--json", "tang.json", "--write", "tang-routed.json", "--device",
        "GW2AR-LV18QN88C8/I7", "--vopt", "family=GW2A-18C", "--vopt", "cst=tang.cst",
        "--freq", str(clock), "--report", "timing.json", "--detailed-timing-report"]
    four_packed = timing_108 and packed_trit_ffn and prefill_lanes == 4
    if four_packed:
        # This netlist fits when the placer groups compatible FF control sets.
        routing += ["--threads", "2", "--placer-heap-cell-placement-timeout", "40000",
                    "--placer-heap-beta", "0.90", "--placer-heap-timingweight", "32" if compact_trit_ffn else "28"]
    elif timing_108:
        routing += ["--threads", "2", "--placer-heap-cell-placement-timeout", "1600",
                    "--placer-heap-beta", "0.86", "--placer-heap-timingweight", "28",
                    "--placer-heap-no-ctrl-set"]
    elif batched_54:
        routing += ["--threads", "2", "--placer-heap-no-ctrl-set",
                    "--placer-heap-cell-placement-timeout", "500"]
    if seed is None and packed_datapath:
        if four_packed:
            seed = 9 if compact_trit_ffn else 1
        elif timing_108:
            seed = 23
        elif batched_54:
            seed = 7 if dsp_sdram_divider == 4 else 3
        else:
            seed = 3 if (clock == 90 or (clock == 102 and divider == 3) or
                         (clock, divider, dsp_clock) == (102, 2, 162)) else 2
    if seed is not None:
        routing += ["--seed", str(seed)]
    if dsp_clock:
        sdram_pll_port = "CLKOUTD" if dsp_sdram_divider == 4 else "CLKOUTD3"
        sdram_constraint = (
            f'ctx.addClock(ctx.cells["separate_dsp.fast_pll"].ports["{sdram_pll_port}"].net.name, '
            f'{dsp_clock / dsp_sdram_divider})\n'
            if sdram_from_dsp else ''
        )
        (output / "clocks.py").write_text(
            f'ctx.addClock(ctx.cells["pll"].ports["CLKOUT"].net.name, {clock})\n'
            f'ctx.addClock(ctx.cells["separate_dsp.fast_pll"].ports["CLKOUT"].net.name, {dsp_clock})\n'
            + sdram_constraint
        )
        routing += ["--pre-pack", "clocks.py"]
    if timing_108:
        (output / "pll_sites.py").write_text(
            'ctx.cells["pll"].setAttr("BEL", "X55Y45/PLL")\n'
            'ctx.cells["separate_dsp.fast_pll"].setAttr("BEL", "X0Y45/PLL")\n'
        )
        routing += ["--pre-place", "pll_sites.py"]
    run("nextpnr-himbaechel", routing, "route.log")
    run("tabbypy3", [str(HERE / "pack_outregs.py"), "-d", "GW2A-18C", "-o", "tang.fs", "tang-routed.json"], "pack.log")
    for line in (output / "route.log").read_text().splitlines():
        if re.search(r"Max frequency|MULT9X9:|MULT18X18:|MULT36X36:|BSRAM:|LUT4:", line):
            print(line)
    print(output / "tang.fs")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tools", type=Path, required=True, help="OSS CAD Suite bin directory")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--clock", type=int, choices=(27, 36, 45, 54, 63, 72, 81, 90, 96, 99, 102, 108), default=36)
    parser.add_argument("--phase", type=int, choices=range(16), default=8)
    memory_clock = parser.add_mutually_exclusive_group()
    memory_clock.add_argument("--half-sdram-clock", action="store_true", help="Run SDRAM at half the fabric clock")
    memory_clock.add_argument("--sdram-divider", type=int, choices=(1, 2, 3))
    memory_clock.add_argument("--sdram-from-dsp", action="store_true",
                              help="Run the batched SDRAM controller from the DSP PLL")
    parser.add_argument("--dsp-sdram-divider", type=int, choices=(3, 4), default=3,
                        help="SDRAM clock divisor when using --sdram-from-dsp (default: 3)")
    parser.add_argument("--prefill-lanes", type=int, choices=(1, 2, 4, 6), default=4)
    parser.add_argument("--seed", type=int, help="Override the placement seed")
    parser.add_argument("--dsp-clock", type=int, choices=(162, 189, 198, 216, 243, 252, 270))
    parser.add_argument("--hardfloat", type=Path, help="Berkeley HardFloat Release 1 root to include the transformer sequencer")
    parser.add_argument("--ternary-ffn", action="store_true", help="Support two-bit gate, up and down matrices alongside Q4")
    parser.add_argument("--trit-dot", action="store_true", help="Use balanced-ternary accumulation for 32-weight FFN groups")
    parser.add_argument("--trit-activations", action="store_true", help="Support v2 MKA with ternary FFN inputs and weights in the Q4 carrier")
    parser.add_argument("--packed-trit-ffn", action="store_true",
                        help="Support both v2 DSP images and packed W3/A3 groups with the 32-trit dot unit")
    parser.add_argument("--compact-trit-ffn", action="store_true",
                        help="Also stream 64 W3/A3 weights and two scales per 16-byte SDRAM block")
    args = parser.parse_args()
    if args.compact_trit_ffn:
        if not args.sdram_from_dsp:
            parser.error("--compact-trit-ffn requires --sdram-from-dsp for burst reads")
        args.packed_trit_ffn = True
    if args.sdram_from_dsp and not args.dsp_clock:
        parser.error("--sdram-from-dsp requires --dsp-clock")
    if args.dsp_sdram_divider != 3 and not args.sdram_from_dsp:
        parser.error("--dsp-sdram-divider requires --sdram-from-dsp")
    if args.ternary_ffn and not (args.hardfloat and args.dsp_clock):
        parser.error("--ternary-ffn requires --hardfloat and --dsp-clock")
    if args.trit_dot and not args.ternary_ffn:
        parser.error("--trit-dot requires --ternary-ffn")
    if args.trit_activations and not args.hardfloat:
        parser.error("--trit-activations requires --hardfloat")
    if args.packed_trit_ffn and (not args.hardfloat or not args.dsp_clock or args.ternary_ffn):
        parser.error("--packed-trit-ffn requires --hardfloat and --dsp-clock and is incompatible with --ternary-ffn")
    build(args.tools.resolve(), args.output.resolve(), args.clock, args.phase,
          args.hardfloat.resolve() if args.hardfloat else None, args.half_sdram_clock, args.prefill_lanes, args.seed,
          args.sdram_divider, args.dsp_clock, args.sdram_from_dsp, args.dsp_sdram_divider, args.ternary_ffn,
          args.trit_dot, args.trit_activations or args.packed_trit_ffn, args.packed_trit_ffn, args.compact_trit_ffn)


if __name__ == "__main__":
    main()

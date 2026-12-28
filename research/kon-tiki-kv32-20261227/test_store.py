"""Exercise the pin-level memory model at every relative phase of the two clocks."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from write32 import HERE, ROOT, generate_into, one


def test_store():
    with TemporaryDirectory(dir=ROOT) as temp:
        w = Path(temp)
        rtl = w/'rtl'
        generate_into(rtl)
        bus = HERE.parent/'kon-tiki-attention-20261216/dram_bus.svh'
        (w/'bus63.svh').write_text(one(bus.read_text(), 'CLOCK_HZ(54000000)', 'CLOCK_HZ(63000000)'))
        subprocess.run([ROOT/'deps/oss-cad-suite/bin/verilator', '--binary', '--timing',
                        '-j', '4', '-DTANG_SIM', '-Wno-fatal', '-Wno-WIDTH', '-Wno-USEBEFOREDECL',
                        '--top-module', 'store_tb', HERE/'store_tb.sv',
                        rtl/'sdram_cdc.v', rtl/'sdram.v', rtl/'dot_cdc.v'], check=True, cwd=w)
        for phase in range(1, 25):
            subprocess.run([w/'obj_dir/Vstore_tb', f'+phase={phase}'], cwd=w, check=True)


if __name__ == '__main__':
    test_store()

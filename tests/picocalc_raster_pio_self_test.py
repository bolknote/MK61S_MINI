#!/usr/bin/env python3
"""Assemble the production Raster program and run its driver with a host FIFO."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = root / 'ports/picocalc'
args = argparse.ArgumentParser(description=__doc__)
args.add_argument('--pioasm', default=os.environ.get('PIOASM', 'pioasm'))
assembler = args.parse_args().pioasm
with tempfile.TemporaryDirectory(prefix='raster-pio-') as name:
    work = Path(name)
    for path in ('hardware/clocks.h', 'hardware/pio.h', 'pico/stdlib.h'):
        stub = work / path
        stub.parent.mkdir(exist_ok=True)
        stub.touch()
    subprocess.run([assembler, '-o', 'c-sdk', src/'lcd_raster.pio', work/'lcd_raster.pio.h'], check=True)
    flags = ['-O2', '-Wall', '-Wextra', '-Werror', '-I'+name, '-I'+str(src),
             '-I'+str(root/'sdk/portable/include'), '-I'+str(root/'code')]
    if os.environ.get('MK61_TEST_SANITIZERS') == '1':
        flags.extend(['-fsanitize=address,undefined', '-fno-omit-frame-pointer'])
    for compiler, standard, file in [
        (os.environ.get('CXX', 'clang++'), 'c++17', 'picocalc_raster_pio_self_test.cpp'),
        (os.environ.get('CC', 'clang'), 'c11', 'picocalc_raster_pio_probe_self_test.c')
    ]:
        subprocess.run([compiler, '-std='+standard, *flags, root/'tests'/file, '-o', work/'test'], check=True)
        subprocess.run([work/'test'], check=True)

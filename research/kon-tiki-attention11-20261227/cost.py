"""Isolate the incremental attention costs in RTL under identical, immediate KV grants."""
import subprocess
from tempfile import TemporaryDirectory
from pathlib import Path
import re

from boundary import compile_pair
from engine import (ROOT, old, exp11, quotient, key_tail, score_tail, value_prefetch,
                    generate_into)


def measure():
    with TemporaryDirectory(dir=ROOT) as folder:
        work = Path(folder)
        source = work/'candidate'
        old.generate_into(source, 'direct13')
        baseline = previous = None
        for change in (exp11, quotient, key_tail, score_tail, value_prefetch):
            change(source)
            dst = work/change.__name__
            exe = compile_pair(source, dst)
            run = subprocess.run([exe, '+sweep'], cwd=source, check=True,
                                 stdout=subprocess.PIPE, text=True)
            match = re.search(r'^SWEEP (\d+) (\d+) 32768$', run.stdout, re.M)
            if not match:
                raise RuntimeError(run.stdout)
            control, clocks = map(int, match.groups())
            if baseline is None:
                baseline = previous = control
                print('direct13', control, flush=True)
            if control != baseline:
                raise RuntimeError('Reference cost changed between runs')
            print(change.__name__, clocks, 'delta', clocks-previous, flush=True)
            previous = clocks
        final = work/'final'
        generate_into(final)
        for file in final.glob('*.v'):
            if file.read_bytes() != (source/file.name).read_bytes():
                raise RuntimeError(file.name)


if __name__ == '__main__':
    measure()

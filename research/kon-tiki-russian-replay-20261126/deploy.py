"""Transfer only this experiment over the existing authenticated B200 route."""
from balance_settings import HERE, Path
import remote_io as io
import sys

io.REMOTE = Path('/home/sad') / HERE.name
io.SSH = [s.replace('ControlMaster=auto','ControlMaster=no').replace('ControlPersist=180','ControlPersist=no')
          if not s.startswith('ControlPath=') else 'ControlPath=none' for s in io.SSH]
io.intro = ("from pathlib import Path\nimport json,sys,subprocess,tarfile,hashlib,io,os\ne=Path("
            + repr(str(io.REMOTE)) + ")\ne.mkdir(exist_ok=True)\n")

if __name__ == '__main__':
    op, *names = sys.argv[1:]
    if op == 'push':
        io.upload({n:(HERE/n).read_bytes() for n in names})
    elif op == 'pull':
        io.fetch(names, HERE)
    elif op == 'start':
        print(io.detached(names[0], names[1:]), flush=True)

"""Upload this experiment and start idempotent server jobs over the existing route."""
import sys
from settings24 import *
import remote_io as io
io.REMOTE=Path('/home/sad')/HERE.name
io.intro="from pathlib import Path\nimport json,sys,subprocess,tarfile,hashlib,io,os\ne=Path("+repr(str(io.REMOTE))+")\ne.mkdir(exist_ok=True)\n"
def push(names):
    io.upload({n:(HERE/n).read_bytes() for n in names})
def start(name,args):
    return io.detached(name,args)
if __name__=='__main__':
    if sys.argv[1]=='push':
        push(sys.argv[2:]);print('uploaded',len(sys.argv[2:]))
    elif sys.argv[1]=='start':
        print(start(sys.argv[2],sys.argv[3:]))
    elif sys.argv[1]=='pull':
        io.fetch(sys.argv[2:],HERE)


"""Copy small reproducibility artifacts and start idempotent remote work."""
from common import *
import remote_io as io
io.intro=io.intro.replace(str(io.REMOTE),str(REMOTE_WORK))
io.REMOTE=REMOTE_WORK
def push(names):
    io.upload({n:(WORK/n).read_bytes() for n in names})
def remote(code,timeout=180):
    return io.call(io.intro+code,timeout=timeout).decode()
def build_codec():
    return remote("""
prior=e.with_name('kon-tiki-q4-retest-20261123')
subprocess.run(['g++','-O2','-fPIC','-shared','-Wl,-z,defs','-std=c++17','-DMK61_CORE_STANDALONE=1','-DMK61_CORE_HOT_TABLES_IN_SRAM=0','-I'+str(prior),'-I'+str(prior/'firmware'),'-I'+str(prior/'firmware/code'),'codec.cpp',str(prior/'native.so'),'-o','codec.tmp.so'],cwd=e,check=True)
(e/'codec.tmp.so').replace(e/'codec.so')
""")
def build_cycle():
    return remote("""
prior=e.with_name('kon-tiki-q4-retest-20261123')
subprocess.run(['g++','-O2','-fPIC','-shared','-Wl,-z,defs','-std=c++17','-DMK61_CORE_STANDALONE=1','-DMK61_CORE_HOT_TABLES_IN_SRAM=0','-I'+str(prior),'-I'+str(prior/'firmware'),'-I'+str(prior/'firmware/code'),'cycle.cpp',str(prior/'native.so'),'-o','cycle.tmp.so'],cwd=e,check=True)
(e/'cycle.tmp.so').replace(e/'cycle.so')
""")
if __name__=='__main__':
    import sys
    if sys.argv[1]=='push':push(sys.argv[2:])
    elif sys.argv[1]=='build':print(build_codec())

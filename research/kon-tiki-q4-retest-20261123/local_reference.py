"""Compile only the small host ROM checker for admitting new cases on the Mac."""
import io,subprocess,tarfile,tempfile
from paths import *
def build():
    repo=ROOT.parents[1]
    with tempfile.TemporaryDirectory(prefix='kt23-firmware-') as wd:
        p=Path(wd)
        data=subprocess.check_output(['git','archive',COMMIT,'code','tests/mk61_ai_eval.cpp'],cwd=repo)
        with tarfile.open(fileobj=io.BytesIO(data)) as t:t.extractall(p,filter='data')
        common=['-O3','-ffp-contract=off','-fPIC']
        subprocess.run(['clang','-std=c11',*common,'-c','code/mk61_ai_kernels.c','-o','kernels.o'],cwd=p,check=True)
        sources=['mk61_ai_model','mk61_ai_linear','mk61_ai_tokenizer','mk61_ai_harness','mk61_ai_tools','mk61_ai_agent','mk61_ai_grammar','mk61_ai_spec','mk61_ai_direct','mk61emu_core']
        target=ROOT/'native.so'
        subprocess.run(['clang++','-std=c++17','-dynamiclib',*common,'-DMK61_CORE_STANDALONE=1','-DMK61_CORE_HOT_TABLES_IN_SRAM=0','-I.','-Icode',*[f'code/{s}.cpp' for s in sources],str(ROOT/'native_bridge.cpp'),'kernels.o','-o',str(target)],cwd=p,check=True)
if __name__=='__main__':build()

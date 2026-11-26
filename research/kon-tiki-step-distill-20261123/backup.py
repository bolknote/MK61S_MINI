"""Keep recoverable parent masters and prove that the candidate exporter reproduces both parents."""
import ast,os,tempfile
from step_common import *
import pack
def main():
    out={}
    for rep in (1,2):
        tag=f's{rep}-pairs-192000';source=TRAIN/'runs'/f's{rep}-pairs'/'192000';dest=WORK/'parents'/tag;m=receipt(rep)
        for name,k in [('trainable.safetensors','master'),('model.mkqb','packet')]:
            assert sha(source/name)==m[k]
            if not (dest/name).is_file():atomic(dest/name,(source/name).read_bytes())
            assert sha(dest/name)==m[k]
        freeze(dest/'receipt.json',m)
        with tempfile.TemporaryDirectory(dir=WORK) as td:
            pack.WORK=Path(td);d=pack.WORK/'runs'/f's{rep}-direct'/'pass-1';d.mkdir(parents=True)
            for n in ('trainable.safetensors','model.mkqb'):(d/n).symlink_to(dest/n)
            save(d/'manifest.json',dict(master=m['master'],packet=m['packet']))
            exported=pack.model_for(f's{rep}-direct-1')
            assert sha(exported)==sha(PRIOR/'models'/(tag+'.mka'))
            out[tag]=dict(native=sha(exported),master=m['master'],packet=m['packet'])
        pack.WORK=WORK
    freeze(WORK/'backup-and-export-parity.json',out)
    smoke={}
    for log in sorted((WORK/'jobs').glob('smoke-s*-g*.log')):
        v=next((ast.literal_eval(s) for s in reversed(log.read_text().splitlines()) if s.startswith("{'rep':")),None)
        if v:smoke[log.stem]=v
    assert len(smoke)==2;freeze(WORK/'gpu-smoke.json',smoke)
if __name__=='__main__':main()

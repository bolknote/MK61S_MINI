"""Check both exporters with the actual initial packets in isolation from the scorer."""
import tempfile
from settings24 import *
import measure24

def main():
    facts={}
    for rep in (1,2):
        parent=STEP/'parents'/f's{rep}-pairs-192000';original=PRIOR/'models'/f's{rep}-pairs-192000.mka'
        with tempfile.TemporaryDirectory(dir=HERE) as temp:
            work=Path(temp);folder=work/'runs'/f's{rep}-A/h01';folder.mkdir(parents=True)
            packet=HERE/'runs'/f's{rep}-A/initial.mkqb'
            (folder/'model.mkqb').symlink_to(packet);(folder/'trainable.safetensors').symlink_to(parent/'trainable.safetensors')
            save(folder/'manifest.json',dict(packet=sha(packet),master=sha(folder/'trainable.safetensors')))
            try:
                measure24.HERE=work;actual=measure24.model_for(measure24.tag(rep,'A',1))
                assert sha(actual)==sha(original)
                facts[str(rep)]=dict(packet=sha(packet),firmware=sha(actual),identical_to_native_parent=True)
            finally:measure24.HERE=HERE
    freeze(HERE/'export-parity.json',facts);print('Both native models reproduced byte-for-byte')
if __name__=='__main__':main()


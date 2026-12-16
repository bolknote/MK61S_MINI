"""Profile a resident packed Setun bitstream against the sealed CPU fixtures."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/"ports/tangnano20k"))
from host import CRC, FEATURES, FORWARD, ID, RESET, SDRAM_BYTES, connect

def descendants(node):
    yield node
    for child in node.get("IORegistryEntryChildren",[]):
        yield from descendants(child)

def port_for(serial):
    tree = plistlib.loads(subprocess.check_output(["ioreg","-a","-r","-c","IOUSBHostDevice","-l","-w","0"]))
    expected = "/dev/cu.usbserial-"+serial+"1"
    for root in tree:
        for node in descendants(root):
            if node.get("USB Serial Number")==serial and node.get("idVendor")==0x0403 and node.get("idProduct")==0x6010:
                if any(c.get("IOCalloutDevice")==expected for c in descendants(node)): return expected
    raise RuntimeError("Tang UART identity does not match the USB tree")

def run(link, fixture, name, reference, output, lanes):
    assert link.call(RESET)[0]==0
    phases = {}
    hashes, decoded = [], []
    def profile(cycles, counters):
        stage=link.profile()
        assert stage["total"]==cycles
        counters.update(stage)
    def kv(count):
        return [f"{link.call(CRC,0x220000+i*0x80000,struct.pack('<I',count*512))[0]:08x}" for i in range(10)]
    counts=Counter()
    for pos in range(0,512,lanes):
        ids=reference["prompt_ids"][pos:pos+lanes]
        end,values,cycles=link.prefill(ids)
        assert end>>16==pos+len(ids)
        got=[f"{v:08x}" for v in values]
        assert got==reference["prefill_hashes"][pos:pos+len(ids)], ("prefill",name,pos)
        hashes.extend(got)
        profile(cycles,counts)
    phases["prefill"]=dict(counts)
    before=kv(512)
    assert before==reference["kv_prefill"]
    counts=Counter()
    for line,expected in zip((fixture/"packed"/name/"decode.tsv").read_text().splitlines(),reference["decode"],strict=True):
        position,token,_,_,n,*mask=line.split()
        payload=struct.pack(f"<{n}H",*map(int,mask))
        link.write(0x7fffc0,payload+bytes(-len(payload)%4))
        end,check,cycles=link.call(FORWARD,int(token)|(1<<16)|(int(n)<<17))
        result=[end>>16,int(token),end&65535,f"{check:08x}"]
        assert result==expected,(name,position,result,expected)
        decoded.append(result)
        profile(cycles,counts)
    phases["decode"]=dict(counts)
    after=kv(524)
    assert after==reference["kv_decode"]
    actual=output/(name+"-emulator.tsv")
    program=subprocess.check_output([fixture/"verify-answer",fixture/"packed/MODEL.MKA",fixture/(name+".tsv"),actual],
                    input=" ".join(str(x[2]) for x in decoded),text=True).strip()
    assert program==reference["hex"] and actual.read_bytes()==(fixture/"packed"/name/"emulator.tsv").read_bytes()
    print(name,phases,program,flush=True)
    return dict(counters=phases,prefill_hashes=hashes,decode=decoded,kv_prefill=before,kv_decode=after,
                hex=program,emulator_passed=reference["emulator_passed"],emulator_total=reference["emulator_total"])

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--dataset",type=Path,required=True)
    p.add_argument("--output",type=Path,required=True)
    p.add_argument("--serial",required=True)
    p.add_argument("--lanes",type=int,choices=(2,4),required=True)
    p.add_argument("--compact-image",type=Path,help="Use a TNG6 image reproduced from the sealed MKA")
    a=p.parse_args()
    data=a.dataset.resolve()
    seal=json.loads((data/"package.json").read_bytes())["files"]
    for key in ("packed/image.bin","oracles.json","packed/MODEL.MKA","verify-answer"):
        assert hashlib.sha256((data/key).read_bytes()).hexdigest()==seal[key]
    o=json.loads((data/"oracles.json").read_bytes())["packed"]
    image=(data/"packed/image.bin").read_bytes()
    assert zlib.crc32(image)==int(o["image_crc32"],16)==0x685e6981
    feature, magic = 4, 0x344b544d
    if a.compact_image:
        import export
        trusted, _ = export.pack((data/"packed/MODEL.MKA").read_bytes(),compact_trit_ffn=True)
        image=a.compact_image.read_bytes()
        assert image==trusted
        feature, magic = 5, export.COMPACT_W3A3_PACKAGE_MAGIC
    a.output.mkdir(parents=True,exist_ok=True)
    result=dict(model=o["model_sha256"],image_crc=f"{zlib.crc32(image):08x}",fabric_hz=108000000,lanes=a.lanes,cases={})
    with connect(port_for(a.serial)) as link:
        assert link.call(ID)==(0x54323031,108000000,SDRAM_BYTES)
        assert link.call(FEATURES,feature)==(magic,a.lanes,24)
        checksum=link.call(CRC,0,struct.pack("<I",len(image)))[0]
        if checksum!=zlib.crc32(image): link.write(0,image)
        link.verify(0,image)
        for name,reference in o["cases"].items():
            result["cases"][name]=run(link,data,name,reference,a.output,a.lanes)
            (a.output/"profile.json").write_text(json.dumps(result,indent=2)+"\n")
        link.verify(0,image)
        assert link.call(RESET)[0]==0

if __name__=="__main__":
    main()

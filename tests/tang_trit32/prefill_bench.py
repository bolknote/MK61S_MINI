"""Compare packed FFN lanes with the same host oracle and stalled SDRAM model."""
import argparse
import concurrent.futures
import hashlib
import json
import shutil
import struct
import subprocess
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

def write_hex(path, values, digits):
    with path.open("w") as out:
        for value in values:
            out.write(f"{value:0{digits}x}\n")

def run_case(oracle, case, dataset, build, exp2, words):
    folder = build / case
    folder.mkdir(exist_ok=True)
    source = dataset / "packed"
    image = folder / "model.words"
    if image.is_symlink() and image.resolve() != words.resolve():
        image.unlink()
    if not image.exists():
        image.symlink_to(words)
    if not image.samefile(words):
        raise ValueError(f"{image} already contains a different image")
    shutil.copyfile(exp2, folder/"exp2.hex")
    decode = [line.split() for line in (source/case/"decode.tsv").read_text().splitlines()]
    assert len(decode) == 12 and len(oracle["prompt_ids"]) == len(oracle["prefill_hashes"]) == 512
    ps = list(zip(oracle["prompt_ids"],oracle["prefill_hashes"]))
    ps.extend((int(row[1]),row[3]) for row in decode)
    write_hex(folder/"fixture.hex", (i<<32|int(h,16) for i,h in ps), 12)
    write_hex(folder/"out.hex", (int(row[2]) for row in decode), 4)
    write_hex(folder/"sizes.hex", (int(row[4]) for row in decode), 2)
    masks = []
    for row in decode:
        ids = list(map(int,row[5:]))
        assert len(ids)==int(row[4]) and len(ids)<=24
        ids.extend([0]*(24-len(ids)))
        masks.extend(a|(b<<16) for a,b in zip(ids[::2],ids[1::2]))
    write_hex(folder/"masks.hex", masks, 8)
    pre = (source/case/"cache.bin").read_bytes()
    final = (source/case/"cache-final.bin").read_bytes()
    lines = []
    for layer in range(10):
        offset=layer*1024*512
        assert pre[offset:offset+512*512] == final[offset:offset+512*512]
        lines.extend(v for v, in struct.iter_unpack("<I",final[offset:offset+524*512]))
    write_hex(folder/"kv.hex",lines,8)
    with (folder/"sim.log").open("w") as log:
        subprocess.run([build/"obj/Vmodel_check"],cwd=folder,stdout=log,stderr=subprocess.STDOUT,check=True)
    assert "PASS prefix, decode and KV" in (folder/"sim.log").read_text()
    print(case, oracle["hex"], "PASS", flush=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("dataset","build","tools","hardfloat","exp2"):
        parser.add_argument("--"+name,type=Path,required=True)
    parser.add_argument("--lanes",type=int,choices=(2,4),required=True)
    parser.add_argument("--rtl",type=Path,default=ROOT/"ports/tangnano20k",
                        help="RTL source directory, including a synthesis snapshot")
    parser.add_argument("--compact-image",type=Path,help="Verify this TNG6 image against the original CPU fixtures")
    a = parser.parse_args()
    build=a.build.resolve()
    build.mkdir(parents=True,exist_ok=True)
    source=a.dataset.resolve()
    oracle=json.loads((source/"oracles.json").read_bytes())["packed"]
    words=source/"packed/model.words"
    if a.compact_image:
        image=a.compact_image.read_bytes()
        model=(source/"packed/MODEL.MKA").read_bytes()
        assert hashlib.sha256(model).hexdigest()==oracle["model_sha256"]
        assert image[:4]==b"TNG6" and struct.unpack_from("<I",image,28)[0]==zlib.crc32(model)
        words=build/"compact.words"
        write_hex(words,(v for v, in struct.iter_unpack("<I",image)),8)
    rtl=a.rtl.resolve()
    tools=a.tools.resolve()
    with (build/"cdc.log").open("w") as log:
        subprocess.run([tools/"iverilog","-g2012","-DTANG_SIM","-s","one_trit_cdc_tb",
                        f"-Pone_trit_cdc_tb.LANES={a.lanes}","-o","cdc.vvp",
                        HERE/"one_trit_cdc_tb.v",rtl/"dot_cdc.v",rtl/"one_trit_dot32.v"],
                       cwd=build,stdout=log,stderr=subprocess.STDOUT,check=True)
        subprocess.run([tools/"vvp","cdc.vvp"],cwd=build,stdout=log,stderr=subprocess.STDOUT,check=True)
    files="model attention softmax silu matrix_scale fp32 fp_add fp_divsqrt exp32 dot_cdc one_trit_dot32 sdram_cdc trit_block_reader".split()
    with (build/"build.log").open("w") as log:
        subprocess.run([tools/"verilator","--binary","--timing","-Wno-fatal","-DTANG_SIM",
                        "-j","4","-MAKEFLAGS","OPT_FAST=-O3","--Mdir","obj","--top-module","model_check",
                        f"-GLANES={a.lanes}",f"-GCOMPACT={int(a.compact_image is not None)}",
                        HERE/"prefill_bench.sv",*[rtl/(s+".v") for s in files],
                        a.hardfloat.resolve()/"source/HardFloat_primitives.v"],cwd=build,
                       stdout=log,stderr=subprocess.STDOUT,check=True)
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        jobs=[pool.submit(run_case,row,k,source,build,a.exp2.resolve(),words) for k,row in oracle["cases"].items()]
        for job in jobs: job.result()

if __name__=="__main__":
    main()

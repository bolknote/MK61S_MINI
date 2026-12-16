"""Build the offline softmax, SiLU, arithmetic and actual score replay tests."""
from argparse import ArgumentParser
import concurrent.futures
from decimal import Decimal, localcontext
from pathlib import Path
import re
import shutil
import subprocess as sp
from prepare_rtl import prepare, HERE, PORT
from build_host import one

def simulate(folder,tools,hf,variant,tests):
    rtl=folder/variant
    pipe=variant not in ('base','radix')
    radix=variant in ('radix','both','both27','early')
    interval=27 if variant in ('both27','early') else 25
    prepare(rtl,pipe,radix,interval,variant=='early')
    with localcontext() as ctx:
        ctx.prec=90
        values=[round(Decimal(2)**(Decimal(i)/64)*(1<<55)) for i in range(64)]
    (rtl/'exp2.hex').write_text(''.join(f'{v:015x}\n' for v in values))
    (rtl/'old.v').write_text((PORT/'softmax.v').read_text().replace('tang_', 'oracle_'))
    silu=(PORT.parents[1]/'tests/tang_silu_self_test.v').read_text()
    (rtl/'silu_tb.sv').write_text(one(silu,'tang_fp32 reference','oracle_fp32 reference'))
    for test in tests:
        top,sources={
            'arithmetic':('arithmetic',[HERE/'arithmetic.sv']),
            'operands':('operands',[HERE/'operands.sv']),
            'silu':('tang_silu_self_test',['silu_tb.sv','silu.v']),
            'softmax':('tang_softmax_self_test',['bench.sv']),
            'replay':('replay',[HERE/'replay.sv','old.v'])
        }[test]
        if test=='arithmetic' and not pipe:
            continue
        if test=='operands' and variant!='early':
            raise ValueError('operand selector test needs early')
        binary=rtl/('obj-'+test)/('V'+top)
        args=[tools/'verilator','--binary','--timing','-Wno-fatal','-Wno-USEBEFOREDECL',
              '-j','3','-DTANG_SIM',f'-DTEST_INTERVAL={interval}','-MAKEFLAGS','OPT_FAST=-O3',
              '--Mdir',binary.parent,'--top-module',top,*sources,'golden.sv','softmax.v','fp32.v',
              'fp_add.v','fp_divsqrt.v','exp32.v',hf/'source/HardFloat_primitives.v']
        with (rtl/(test+'-build.log')).open('w') as stream:
            sp.run(args,cwd=rtl,stdout=stream,stderr=sp.STDOUT,check=True)
        def run(d):
            if test=='replay':
                shutil.copyfile(rtl/'exp2.hex',d/'exp2.hex')
            path=d/(variant+'-'+test+'.log')
            with path.open('w') as stream:
                sp.run([binary],cwd=d,stdout=stream,stderr=sp.STDOUT,check=True)
            out=path.read_text()
            if test=='replay':
                assert re.findall('PASS phase=([01]) words=(\\d+)',out)==[('1','5253120'),('0','248880')]
            print(d.name,test,out.splitlines()[:8],flush=True)
        if test=='replay':
            with concurrent.futures.ThreadPoolExecutor(2) as pool:
                list(pool.map(run,[folder/'case0',folder/'case1']))
        else:
            run(rtl)

if __name__=="__main__":
    ap=ArgumentParser()
    ap.add_argument("build",type=Path)
    ap.add_argument("variant",choices=['base','pipe','radix','both','both27','early'])
    ap.add_argument("tests",nargs='+',choices=['softmax','arithmetic','silu','replay','operands'])
    args=ap.parse_args()
    root=args.build.resolve()
    simulate(root,root/'deps/oss-cad-suite/bin',root/'deps/HardFloat-1',args.variant,args.tests)

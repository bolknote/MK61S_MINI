"""Verify the cold first tile, last tile and all 12 decode steps in the full RTL."""
import argparse
import concurrent.futures
from pathlib import Path
import shutil
import subprocess as sp
from build_host import one, HERE
from clock_bench import HALF_PERIODS, bench_clocks, family_name, memory_clock, refresh_limit

def simulate(root, rtl, full, dram=False, phase=0, mixed=False, dsp_mhz=216):
    if dsp_mhz not in HALF_PERIODS or (dsp_mhz!=216 and not dram):
        raise ValueError('the higher clocks require the pin-level SDRAM bench')
    family='mixed' if mixed else 'complete' if full else 'integration'
    if dram:
        family += '-dram' + (f'-{phase}' if phase else '')
    family = family_name(family, dsp_mhz)
    build=root/family/rtl.name
    build.mkdir(parents=True,exist_ok=True)
    tb=(HERE.parents[1]/'tests/tang_trit32/prefill_bench.sv').read_text()
    if not full and not mixed:
        # State injection is testbench-only, between clock edges at idle.
        # The complete test can omit this acceleration with --full.
        tb=one(tb,'for(int p=0; p<512; p+=LANES) begin', '''batch(0,LANES,-1);
        check_kv(LANES);
        report(LANES);
        for (int layer=0; layer<10; layer++)
            for (int j=LANES*128; j<508*128; j++)
                mem['h88000+131072*layer+j]=expected[layer*524*128+j];
        force model.next_position = 11'd508;
        #1; release model.next_position;
        total=0; matrix=0; attention=0; softmax=0; stalls=0;
        for(int p=508; p<512; p+=LANES) begin''')
        tb=one(tb,'PASS prefix, decode and KV','PASS first/last tile, decode and KV')
    tb=one(tb,'$fatal(1,"hash at %0d",at+j);',
           '$fatal(1,"hash at %0d: %08x vs %08x",at+j,checksums[32*j+:32],fixture[at+j][31:0]);')
    tb=one(tb,'for (int j=0; j<12; j++) batch(512+j,1,j);',
           '''for (int j=0; j<12; j++) begin
            batch(512+j,1,j);
            $display("decode %0d token=%0d hash=%08x",j,outcome[15:0],checksums[31:0]);
            $fflush();
        end''')
    if mixed:
        tb=one(tb,'    reg clk=0,','    reg rewind=0;\n    reg clk=0,')
        tb=one(tb,".rewind(1'b0)",".rewind(rewind)")
        tb=one(tb,".seek_position(11'b0)",".seek_position(11'd1)")
        tb=tb[:tb.index('        for(int p=0; p<512;')]+'''        batch(0,1,-1); check_kv(1);
        batch(1,2,-1); check_kv(3);
        batch(3,3,-1); check_kv(6);
        batch(6,4,-1); check_kv(10);
        rewind=1; @(negedge clk); rewind=0; @(negedge clk);
        // Poison the discarded portion so untouched stale rows fail the check.
        for (int layer=0; layer<10; layer++)
            for (int j=128; j<10*128; j++)
                mem['h88000+131072*layer+j]=~expected[layer*524*128+j];
        batch(1,4,-1); check_kv(5);
        batch(5,3,-1); check_kv(8);
        batch(8,2,-1); check_kv(10);
        if (trit_groups != 7*46080) $fatal(1,"group count");
        report(19);
        $display("PASS widths 1/2/3/4, rewind and poisoned KV");
        $finish;
    end
endmodule
'''
    if dram:
        stub=tb[tb.index('    wire dram_complete ='):tb.index('    tang_sdram_cdc memory')]
        tb=one(tb,stub,(HERE/'dram_bus.svh').read_text()+'\n')
        tb=one(tb,'.sdram_next_read()', '.sdram_next_read(dram_next)')
        tb=one(tb,'.sdram_data_out(mem[word_address])','.sdram_data_out(dram_output)')
        if phase:
            tb=one(tb,'always #20 dram_clk=~dram_clk;',
                   f'initial begin #{phase}; forever #20 dram_clk=~dram_clk; end')
        tb=one(tb,'resetn=1;', '''resetn=1;
        wait(configured);
        repeat(10) @(posedge dram_clk);
        @(negedge clk);''')
        tb=one(tb, 'positions,total,matrix,attention,softmax,stalls,trit_groups);',
               '''positions,total,matrix,attention,softmax,stalls,trit_groups);
        $display("bus reads=%0d chained=%0d writes=%0d act=%0d pre=%0d refresh=%0d max_gap=%0d",
                 reads,chained,writes,activates,precharges,refreshes,max_gap);''')
        finish = 'report(19);' if mixed else 'report(12); check_kv(524);'
        tb=one(tb,finish,finish+f'''
        if (writes != {19 if mixed else 524 if full else 20}*128*10 || chained == 0 || refreshes <= 2)
            $fatal(1,"SDRAM counters");''')
    if rtl.name.startswith('kv-'):
        from kv import instrument
        tb=instrument(tb,dram)
    if rtl.name.startswith('kv-flow-block'):
        from row_buffer import counters
        tb=counters(tb)
    if dsp_mhz!=216:
        tb=memory_clock(bench_clocks(tb,dsp_mhz=dsp_mhz),dsp_mhz)
        if rtl.name.startswith('kv-'):
            # Keep the original bound of 44 clocks beyond the refresh request.
            tb=one(tb,'idle_gap > 692', f'idle_gap > {refresh_limit(dsp_mhz)}')
    (build/'check.sv').write_text(tb)
    modules='model attention softmax silu matrix_scale fp32 fp_add fp_divsqrt exp32 dot_cdc one_trit_dot32 sdram_cdc trit_block_reader'.split()
    if dram:
        modules.append('sdram')
    args=[root/'deps/oss-cad-suite/bin/verilator','--binary','--timing','-Wno-fatal','-Wno-USEBEFOREDECL',
          '-DTANG_SIM','-j','3','-MAKEFLAGS','OPT_FAST=-O3','--Mdir','obj','--top-module','model_check',
          '-GLANES=4','-GCOMPACT=1','check.sv',*[rtl/(s+'.v') for s in modules],
          root/'deps/HardFloat-1/source/HardFloat_primitives.v']
    with (build/'build.log').open('w') as stream:
        sp.run(args,cwd=build,stdout=stream,stderr=sp.STDOUT,check=True)
    def task(i):
        d=build/f'case{i}'
        d.mkdir(exist_ok=True)
        for name in ['fixture.hex','kv.hex','sizes.hex','out.hex','masks.hex','model.words']:
            shutil.copyfile(root/'oracle'/f'case{i}'/name,d/name)
        for name in ('exp2.hex','schedule.hex'):
            shutil.copyfile(rtl/name,d/name)
        with (d/'check.log').open('w') as stream:
            sp.run([build/'obj/Vmodel_check'],cwd=d,stdout=stream,stderr=sp.STDOUT,check=True)
        lines=(d/'check.log').read_text()
        assert 'PASS ' in lines and lines.count(' token=')==(0 if mixed else 12)
        print(d.name,lines.split('PASS')[0],flush=True)
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        list(pool.map(task,[0,1]))

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("build",type=Path)
    ap.add_argument("variant")
    ap.add_argument("--full",action="store_true",help="run even the 504 middle positions from scratch")
    ap.add_argument("--mixed",action="store_true",help="alternate lane counts and discard an existing KV suffix")
    ap.add_argument("--dram",action="store_true",help="simulate tang_sdram through its command and data pins")
    ap.add_argument("--phase",type=int,default=0,choices=range(40),help="SDRAM clock offset in testbench units")
    ap.add_argument("--dsp-mhz",type=int,choices=tuple(HALF_PERIODS),default=216,help="108 MHz fabric, memory at DSP / 4")
    args=ap.parse_args()
    if args.phase and not args.dram:
        ap.error("--phase is meaningful only with --dram")
    if args.mixed and args.full:
        ap.error("--mixed and --full have distinct input schedules")
    root=args.build.resolve()
    simulate(root,root/args.variant,args.full,args.dram,args.phase,args.mixed,args.dsp_mhz)

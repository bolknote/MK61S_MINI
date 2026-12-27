"""Check both byte streams, bad packets and SDRAM range checks against zlib."""
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path('.build/kon-tiki-attention-20261216').resolve()
TOOLS = ROOT/'deps/prev/oss-cad-suite/bin'
TB = r"""
module link_test;
reg clk=0, resetn=0, pico=0, valid=0;
reg [7:0] data;
reg [31:0] tick=0;
always #1 clk=!clk;
always @(posedge clk) tick <= tick+1;
wire hpop,ppop,hpush,ppush,request,wr;
wire [7:0] reply;
wire [20:0] address;
wire [31:0] md;
wire ack=request && tick[1:0]==2;
reg [31:0] ram[0:255];
always @(posedge clk) if (ack && wr) ram[address] <= md;
wire busy = tick[2:1]==1;
tang_link_control #(.CLOCK_HZ(1000000)) dut(
    .clk(clk),.resetn(resetn),.host_input(data),.pico_input(data),
    .host_available(valid && !pico),.pico_available(valid && pico),
    .host_tx_busy(busy),.pico_tx_busy(busy),.host_pop(hpop),.pico_pop(ppop),
    .host_push(hpush),.pico_push(ppush),.serial_output(reply),
    .memory_request(request),.memory_write(wr),.memory_address(address),
    .memory_data(md),.memory_complete(ack),.memory_result(ram[address]));
reg [7:0] stream[0:SIZE-1];
integer i=0, k, n;
initial begin
    $readmemh("io.hex",stream);
    repeat (3) @(negedge clk);
    resetn=1;
    while(i<SIZE) begin
        pico=stream[i]; i=i+1;
        n=stream[i]+256*stream[i+1];i=i+2;
        for(k=0;k<n;k=k+1) begin
            data=stream[i]; i=i+1;
            valid=1;
            @(posedge clk);
            while(!(hpop||ppop)) @(posedge clk);
            if(ppop!==pico) $fatal(1,"wrong input");
            @(negedge clk); valid=0;
            if((i%5)==0) repeat (2) @(negedge clk);
        end
        for(k=0;k<27;k=k+1) begin
            @(posedge clk);
            while(!(hpush||ppush)) @(posedge clk);
            if(ppush!==pico || busy || reply!==stream[i])
                $fatal(1,"bad reply %d at %d: %h expected %h", k,i,reply,stream[i]);
            i=i+1;
        end
        @(negedge clk);
    end
    $display("CRC OK %d",i);
    $finish;
end
initial #1000000 $fatal(1,"timeout");
endmodule
"""

def packet(payload):
    return payload+struct.pack('<I', zlib.crc32(payload))


def run(variant):
    rtl = ROOT/variant
    rng = random.Random(223)
    mem = rng.randbytes(1024)
    io = bytearray()

    def send(command, address, payload=b'', status=0, result=0):
        seq = rng.randrange(256)
        header = struct.pack('<BBHI', command, seq, len(payload), address)
        req = bytearray(b'\xa5\x5a'+packet(header+payload))
        if status == 1:
            req[-1] ^= 0x80
        reply = b'\x5a\xa5'+packet(struct.pack('<BBHIBIII', command|128,seq,13,0,status,result,0,0))
        io.extend(struct.pack('<BH',seq&1,len(req))+req+reply)

    send(1,0,mem,result=1024)
    for start, n in [(0,1),(255,1),(37,3),(15,211),(0,256)]:
        send(3,4*start,struct.pack('<I',n*4), result=zlib.crc32(mem[4*start:4*(start+n)]))
        send(2,4*start,result=int.from_bytes(mem[4*start:4*start+4],'little'))
        send(3,4*start,b'\0'*4,status=2)
        send(1,0,rng.randbytes(20),status=1)
    send(3,0,struct.pack('<I',1024),result=zlib.crc32(mem))
    with tempfile.TemporaryDirectory(dir=ROOT) as td:
        dst=Path(td)
        (dst/'io.hex').write_text('\n'.join(f'{b:02x}' for b in io)+'\n')
        (dst/'test.v').write_text(TB.replace('SIZE',str(len(io))))
        subprocess.run([TOOLS/'iverilog','-g2012','-s','link_test','-o',dst/'a.out',
                        dst/'test.v',rtl/'link.v',rtl/'schedule.v'],check=True,cwd=rtl)
        (dst/'schedule.hex').write_bytes((rtl/'schedule.hex').read_bytes())
        subprocess.run([TOOLS/'vvp',dst/'a.out'],cwd=dst,check=True)


if __name__ == '__main__':
    run(sys.argv[1])

    // Use real model instructions in isolation. Compare all four banks of
    // scratch RAM and all checksums, before any subsequent quantization.
    integer file_id, calls=0, pos=0;
    function automatic [31:0] mix(input integer j);
        reg [31:0] x;
        x = (j+1) * 32'h9e3779b9;
        mix = x ^ (x>>11) ^ (x<<3);
    endfunction
    function automatic [31:0] sample(input integer j, input bit edges);
        reg [31:0] x;
        x=mix(j);
        sample={x[17],5'b01111,x[29:27],x[22:0]};
        if (edges) case (j%32)
            0: sample=0;
            1: sample=32'h80000000;
            2: sample=1;
            3: sample=32'h80000001;
            4: sample=32'h007fffff;
            5: sample=32'h00800000;
            6: sample=32'h80800000;
            7: sample=32'h3f800000;
            8: sample=32'hbf800000;
            9: sample=32'h42b00000;
            10: sample=32'hc2b00000;
            11: sample=32'h42b40000;
            12: sample=32'hc2b40000;
            13: sample=32'hc3200000;
            14: sample=32'h7f7fffff;
            15: sample=32'hff7fffff;
            16: sample=32'h00000003;
            17: sample=32'h80000003;
            default: sample=x[30:23]==255 ? 32'h3f000000 : x;
        endcase
    endfunction

    task automatic run_one(input integer code,src,dst,width,rows,n,base, input bit edges);
        int age;
        count=3'(n);
        tokens=0;
        mem[16]=code; mem[17]=(dst<<16)|src; mem[18]=base; mem[19]=(rows<<16)|width;
        mem[20]=10; mem[21]=0; mem[22]=0; mem[23]=0;
        for (int j=0; j<4096; j++) model.scratch[j]=sample(j+calls*4099,edges);
        if (code==4)
            for (int j=pos*32;j<(pos+n)*32;j++) mem[base+j]=sample(j+31*calls,0);
        if (code==3) begin
            for (int j=0;j<rows*5*(width/32);j++)
                mem[base+j]=(j%5==4) ? 32'h3b800000 | (mix(j)&32'h007fffff) : mix(j+17*calls);
        end
        start=1;
        @(negedge clk); start=0;
        age=0;
        while(!done) begin
            @(negedge clk);
            if (++age>500000) $fatal(1,"timeout case=%0d",calls);
        end
        pos+=n;
        if (status!=0 || outcome[31:16]!=16'(pos)) $fatal(1,"case=%0d status=%0d",calls,status);
        $display("case=%0d op=%0d lanes=%0d width=%0d rows=%0d cycles=%0d",calls,code,n,width,rows,cycles);
        $fdisplay(file_id,"case %0d %032x",calls,checksums);
        for (int j=0;j<4096;j++) $fdisplay(file_id,"%08x",model.scratch[j]);
        calls++;
        @(negedge clk);
    endtask
`ifdef FLOW_CHECK_ROPE
    // The streamed implementation supports only aligned 32-wide groups.
    // Reject bad descriptors without committing a new position or a write.
    task automatic reject_rotary(input integer src,dst,width,rows,base);
        int age;
        count=1;
        tokens=0;
        mem[16]=4; mem[17]=(dst<<16)|src; mem[18]=base; mem[19]=(rows<<16)|width;
        for (int j=0;j<4096;j++) model.scratch[j]=mix(j);
        start=1;
        @(negedge clk); start=0;
        age=0;
        while (!done) begin
            @(negedge clk);
            if (++age>5000) $fatal(1,"invalid rotation did not stop");
        end
        if (status!=4 || model.next_position!=11'(pos)) $fatal(1,"invalid rotation accepted");
        for (int j=0;j<4096;j++)
            if (model.scratch[j]!==mix(j)) $fatal(1,"invalid rotation wrote scratch");
        @(negedge clk);
    endtask
`endif
    initial begin
        file_id=$fopen("scratch.txt","w");
        if (!file_id) $fatal(1,"file open");
        mem[0]=32'h36474e54; mem[1]=8224; mem[2]=1024;
        mem[3]=32'h3727c5ac; mem[4]=16; mem[5]=2;
        repeat(10) @(negedge clk);
        resetn=1;
        wait(configured);
        @(negedge clk);
        for (int n=1;n<=4;n++) begin
            run_one(8,1152,768,384,0,n,0,0);
            run_one(8,1152,768,384,0,n,0,1);
            run_one(8,128,129,33,0,n,0,1);
            run_one(8,128,128,1,0,n,0,1);
            for (int h=1;h<=4;h++) begin
                run_one(4,256,256,32,h,n,4096,0);
                run_one(4,384,384,32,h,n,4096,1);
            end
            // Start the first row at each BL8 offset across a page boundary.
            for (int off=0;off<8;off++) run_one(3,128,256,128,7,n,8184+off,0);
            run_one(3,128,256,64,5,n,8192,0);
        end
        $fclose(file_id);
`ifdef FLOW_CHECK_ROPE
        reject_rotary(257,256,32,1,4096);
        reject_rotary(256,257,32,1,4096);
        reject_rotary(256,256,32,1,4097);
        reject_rotary(256,256,128,1,4096);
        reject_rotary(256,256,32,0,4096);
        reject_rotary(256,256,32,5,4096);
        $display("PASS rejected=6");
`endif
        $display("PASS calls=%0d",calls);
        $finish;
    end
endmodule

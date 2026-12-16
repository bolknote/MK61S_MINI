// Compare the unmodified schedule and the overlap with independently stalled
// logical reads. Physical addressing is checked separately by kv_readback.
module lane #(parameter bit CANDIDATE = 0) (
    input wire clk, resetn, start, pair, query_write, result_read, extreme,
    input wire [9:0] first_position,
    input wire [6:0] query_index, result_index,
    input wire [31:0] query_data,
    input wire [11:0] probe,
    output wire [31:0] result, probability,
    output wire done
);
    wire [20:0] key_base = 0;
    wire profile_softmax, profile_wait_memory, memory_request, memory_burst;
    wire [20:0] memory_address;
    wire [2:0] extra_rows;
    wire scalar_start, scalar_complete, exp_start, exp_complete;
    wire [2:0] scalar_operation;
    wire [31:0] scalar_a, scalar_b, scalar_value, exp_input, exp_value;
    wire mul_start, mul_complete, add_start, add_complete, add_subtract;
    wire [31:0] mul_a, mul_b, mul_value, add_a, add_b, add_value;
    wire [32:0] mul_registered_b;
    reg [15:0] phase = CANDIDATE ? 16'h7387 : 16'h4781;
    always @(posedge clk) phase <= {phase[14:0],phase[15]^phase[13]^phase[12]^phase[10]};
    wire memory_complete = memory_request && phase[0] && (extreme || phase[1]);
    wire [31:0] mix = {11'b0,memory_address} * 32'h91e10da5;
    reg [31:0] memory_data;
    always @* begin
        memory_data = {mix[30],5'b01111,mix[5:3],mix[26:4]};
        if (extreme && !memory_address[6]) begin
            // Q = (1,0,...), scaled logits include -89, -99 and -136.
            memory_data = 0;
            if (memory_address[4:0]==0) case (memory_address[8:7])
                1: memory_data = 32'hc3fc0000; // -504
                2: memory_data = 32'hc40c0000; // -560
                3: memory_data = 32'hc4400000; // -768
                default: memory_data = 0;
            endcase
        end
        if (memory_address[6] && memory_address[4:0]==15)
            memory_data = {mix[30],8'h00,mix[25:3]};
    end
    tang_fp32 #(.SCALAR_EXP(0)) math(
        .start(scalar_start),.operation(scalar_operation),.a(scalar_a),.b(scalar_b),
        .complete(scalar_complete),.result(scalar_value),.*);
    generate if (CANDIDATE) begin : updated
        tang_attention att(.*);
        assign probability = att.scores[probe];
    end else begin : baseline
        original_attention att(.*);
        assign probability = att.scores[probe];
    end endgenerate
endmodule

module lane_check;
    reg clk=0, resetn=0, start=0, pair=0, query_write=0, result_read=0, extreme=0;
    reg [9:0] first_position=0;
    reg [6:0] query_index=0, result_index=0;
    reg [31:0] query_data=0;
    reg [11:0] probe=0;
    wire [31:0] old_y, new_y, old_p, new_p;
    wire old_done, new_done;
    integer runs=0, probs=0, outputs=0, tiny=0, zeros=0;
    always #5 clk = !clk;
    lane #(.CANDIDATE(0)) a(.result(old_y),.probability(old_p),.done(old_done),.*);
    lane #(.CANDIDATE(1)) b(.result(new_y),.probability(new_p),.done(new_done),.*);

    task automatic compare(input integer first, input bit dual, edge_case);
        reg saw_old, saw_new;
        integer timeout;
        reg [31:0] seed;
        saw_old=0; saw_new=0; timeout=0;
        first_position=first[9:0]; pair=dual; extreme=edge_case;
        query_write=1;
        for(int i=0;i<128;i++) begin
            seed = (first+1+i)*32'h9e3779b9;
            query_index=i[6:0];
            query_data=edge_case ? ((i%32==0) ? 32'h3f800000 : 0) :
                       {seed[22],5'b01111,seed[24:22],seed[22:0]};
            @(negedge clk);
        end
        query_write=0; start=1;
        @(negedge clk); start=0;
        while (!saw_old || !saw_new) begin
            @(negedge clk);
            if (old_done) saw_old=1;
            if (new_done) saw_new=1;
            timeout++;
            if (timeout>2000000) $fatal(1,"stalled");
        end
        for(int h=0; h<(dual?4:2); h++) begin
            for(int p=0; p<=first+h/2; p++) begin
                probe={h[1:0],p[9:0]};
                #1;
                if (old_p !== new_p || new_p[30:23]==255)
                    $fatal(1,"probability first=%0d pair=%b head=%0d p=%0d %x %x", first,dual,h,p,old_p,new_p);
                probs++;
                if (new_p[30:23]==0 && new_p[22:0]!=0) tiny++;
                if (new_p[30:0]==0) zeros++;
            end
        end
        @(negedge clk);
        result_read=1;
        for(int i=0;i<(dual?128:64);i++) begin
            result_index=i[6:0];
            @(negedge clk);
            if (old_y !== new_y || new_y[30:23]==255)
                $fatal(1,"output first=%0d pair=%b i=%0d %x %x",first,dual,i,old_y,new_y);
            outputs++;
        end
        result_read=0;
        runs++;
    endtask
    initial begin
        repeat (8) @(negedge clk);
        resetn=1;
        for(int first=0;first<17;first++)
            for(int mode=0;mode<4;mode++) compare(first,mode[0],mode[1]);
        compare(31,1,1);
        compare(510,1,0);
        compare(511,1,1);
        compare(512,0,0);
        compare(1022,1,0);
        compare(1023,0,1);
        if (tiny==0 || zeros==0) $fatal(1,"missing corner cases");
        $display("PASS runs=%0d probabilities=%0d outputs=%0d subnormal=%0d zeros=%0d",
                 runs,probs,outputs,tiny,zeros);
        $finish;
    end
endmodule

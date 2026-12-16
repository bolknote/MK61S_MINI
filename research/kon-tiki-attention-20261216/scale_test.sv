`timescale 1ns/1ps
module scale_test;
    reg clk=0, resetn=0, start=0;
    always #1 clk=~clk;
    reg [1:0] first_lane, last_lane;
    reg [4:0] group_index, groups;
    reg [67:0] sums;
    reg [31:0] weight;
    reg [31:0] acts[0:3], prior[0:3];
    reg [31:0] scale_in, sum_in;
    wire [1:0] read_act, read_sum, write_sum;
    wire [31:0] a,b,c,d,product,sum;
    wire release_group, active, done, mul_start, mul_done, add_start, add_done, write_enable;
    reg [1:0] result_lane;
    wire [31:0] result;
    wire nonfinite;
    tang_matrix_scale #(.LANES(4),.SYNC_INPUTS(1)) dut(
        .clk(clk), .resetn(resetn), .start(start),
        .first_group(group_index==0), .final_group(group_index==groups-1),
        .release_group(release_group), .active(active),
        .first_lane(first_lane), .last_lane(last_lane), .integer_sums(sums), .weight_scale(weight),
        .activation_lane(read_act), .previous_lane(read_sum),
        .activation_scale(scale_in), .previous_sum(sum_in),
        .result_lane(result_lane), .result(result), .nonfinite(nonfinite), .done(done),
        .mul_start(mul_start), .mul_a(a), .mul_b(b), .mul_complete(mul_done), .mul_value(product),
        .add_start(add_start), .add_a(c), .add_b(d), .add_complete(add_done), .add_value(sum),
        .accumulated(write_enable), .accumulated_lane(write_sum));
    tang_fp32 #(.SCALAR_EXP(0)) fp(
        .clk(clk), .resetn(resetn), .start(1'b0), .operation(3'b0), .a(32'b0), .b(32'b0),
        .complete(), .result(), .add_start(add_start), .add_subtract(1'b0),
        .add_a(c), .add_b(d), .add_complete(add_done), .add_value(sum), .mul_start(mul_start),
        .mul_a(a), .mul_b(b), .mul_complete(mul_done), .mul_value(product), .mul_registered_b(),
        .exp_start(1'b0), .exp_input(32'b0), .exp_complete(), .exp_value());

    reg [31:0] golden[0:15][0:3];
    integer retire_group=0, retire_lane=0, rows=0, samples=0, overlap_count=0;
    always @(posedge clk) begin
        scale_in <= acts[read_act];
        sum_in <= prior[read_sum];
        if (resetn && start && group_index == 0) begin
            retire_group <= 0;
            retire_lane <= int'(first_lane);
        end else if (resetn && write_enable) begin
            if (retire_lane != int'(write_sum) || retire_group >= int'(groups) ||
                sum !== golden[retire_group][retire_lane])
                $fatal(1,"row=%0d group=%0d lane=%0d got=%h expected=%h",rows,retire_group,
                    retire_lane,sum,golden[retire_group][retire_lane]);
            prior[write_sum] <= sum;
            samples <= samples+1;
            if (write_sum == last_lane) begin
                retire_lane <= int'(first_lane);
                retire_group <= retire_group+1;
            end else retire_lane <= retire_lane+1;
        end
        if (resetn && start && active) overlap_count <= overlap_count+1;
        if (done && (retire_group != int'(groups) || active)) $fatal(1,"early completion");
    end
    integer f, rc, row_count, gap;
    initial begin
        f=$fopen("vectors.txt","r");
        if (!f || $fscanf(f,"%d",row_count)!=1) $fatal(1,"missing vectors");
        repeat(5) @(negedge clk);
        resetn=1;
        for(rows=0;rows<row_count;rows++) begin
            rc=$fscanf(f,"%d %d %d",first_lane,last_lane,groups);
            if(rc!=3) $fatal(1,"missing row");
            for(int g=0;g<int'(groups);g++) begin
                if(g>0) begin
                    while(!release_group) @(negedge clk);
                    @(negedge clk);
                end
                rc=$fscanf(f,"%d %h %h %h %h %h %h %h %h %h %h",gap,sums,weight,
                        acts[0],acts[1],acts[2],acts[3],
                        golden[g][0],golden[g][1],golden[g][2],golden[g][3]);
                if(rc!=11) $fatal(1,"missing group");
                group_index=5'(g);
                repeat(gap) @(negedge clk);
                start=1;
                @(negedge clk);
                start=0;
            end
            while(!done) @(negedge clk);
            for(int l=int'(first_lane);l<=int'(last_lane);l++) begin
                result_lane=2'(l);
                @(negedge clk);
                if(nonfinite || result !== golden[groups-1][l]) $fatal(1,"wrong result");
            end
        end
        if(overlap_count==0 || samples==0) $fatal(1,"empty run");
        $display("PASS rows=%0d accumulations=%0d overlaps=%0d",rows,samples,overlap_count);
        $finish;
    end
    initial begin repeat (2000000) @(posedge clk); $fatal(1,"scaler timeout"); end
endmodule

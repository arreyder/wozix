/*
 * tb_a2fpga_flight_recorder.v — self-checking RTL testbench for the
 * GitHub #51 flight recorder (A2-3799).
 *
 * Exercises A2F_TRIG_PRE rolling history, trigger + 2 post events freeze,
 * filtered frozen samples, per-slot/range/bank/RES profile counters,
 * ring retention across CPU RES, and clearing on reset_n. The expected
 * values mirror test/test_a2fpga_flight_recorder.c on the same conceptual
 * stream (RTL starts with bank identity unknown, so the pre-trigger RAM
 * accesses count as unknown_bank_accesses).
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_flight_recorder;

    reg clk = 0;
    reg reset_n = 0;

    reg [15:0] a2_addr = 0;
    reg [7:0]  a2_data = 0;
    reg        a2_rw = 1;
    reg        a2_ioselect = 0;
    reg        a2_devsel = 0;
    reg        a2_irq = 0;
    reg        a2_res = 0;
    reg        a2_sample = 0;

    reg        cfg_addr_en = 0;
    reg [15:0] cfg_addr_lo = 0;
    reg [15:0] cfg_addr_hi = 0;
    reg [1:0]  cfg_rw_mode = 0;
    reg [1:0]  cfg_slot_mode = 0;
    reg [2:0]  cfg_slot = 0;
    reg        cfg_slot_any = 0;
    reg [7:0]  cfg_req_mask = 0;
    reg [7:0]  cfg_req_value = 0;
    reg [1:0]  cfg_trig_mode = 2'b11; /* A2F_TRIG_PRE */
    reg [7:0]  cfg_trig_mask = 8'h04;
    reg [7:0]  cfg_trig_value = 8'h04;
    reg [15:0] cfg_window = 16'd2;

    reg [3:0]  rd_addr = 0;
    wire [63:0] rd_data;
    reg [5:0]  prof_idx = 0;
    wire [31:0] prof_data;

    wire [31:0] cycle_count;
    wire [31:0] overflow_count;
    wire        overflow_sticky;
    wire [4:0]  ring_count;
    wire [3:0]  ring_head;
    wire        have_evicted;
    wire [15:0] stat_captured;
    wire [15:0] stat_filtered;
    wire [15:0] stat_triggers;
    wire [15:0] stat_seen;
    wire        triggered;
    wire        frozen;

    integer failures = 0;
    integer i;
    reg [31:0] pv;
    reg [63:0] rec;

    a2fpga_flight_recorder #(.RING_AW(4)) dut (
        .clk(clk), .reset_n(reset_n),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_ioselect), .a2_devsel(a2_devsel),
        .a2_irq(a2_irq), .a2_res(a2_res), .a2_sample(a2_sample),
        .cycle_en(1'b1), .sticky_clear(1'b0),
        .cfg_addr_en(cfg_addr_en), .cfg_addr_lo(cfg_addr_lo),
        .cfg_addr_hi(cfg_addr_hi), .cfg_rw_mode(cfg_rw_mode),
        .cfg_slot_mode(cfg_slot_mode), .cfg_slot(cfg_slot),
        .cfg_slot_any(cfg_slot_any),
        .cfg_req_mask(cfg_req_mask), .cfg_req_value(cfg_req_value),
        .cfg_trig_mode(cfg_trig_mode), .cfg_trig_mask(cfg_trig_mask),
        .cfg_trig_value(cfg_trig_value), .cfg_window(cfg_window),
        .rd_addr(rd_addr), .rd_data(rd_data),
        .prof_idx(prof_idx), .prof_data(prof_data),
        .cycle_count(cycle_count), .overflow_count(overflow_count),
        .overflow_sticky(overflow_sticky), .ring_count(ring_count),
        .ring_head(ring_head), .have_evicted(have_evicted),
        .stat_captured(stat_captured), .stat_filtered(stat_filtered),
        .stat_triggers(stat_triggers), .stat_seen(stat_seen),
        .triggered(triggered), .frozen(frozen)
    );

    always #5 clk = ~clk;

    task check(input cond, input [8*64-1:0] msg);
        begin
            if (!cond) begin
                failures = failures + 1;
                $display("FAIL: %0s", msg);
            end
        end
    endtask

    task do_sample(input [15:0] a, input [7:0] d, input write,
                   input irq, input res);
        begin
            @(negedge clk);
            a2_addr = a;
            a2_data = d;
            a2_rw = ~write;
            a2_ioselect = (a >= 16'hC000 && a <= 16'hCFFF) ? 1'b1 : 1'b0;
            a2_devsel = 1'b0;
            a2_irq = irq;
            a2_res = res;
            a2_sample = 1'b1;
            @(negedge clk);
            a2_sample = 1'b0;
        end
    endtask

    task read_prof(input [5:0] idx, output [31:0] val);
        begin
            @(negedge clk);
            prof_idx = idx;
            #1;
            val = prof_data;
        end
    endtask

    task read_rec(input [3:0] idx, output [63:0] val);
        begin
            @(negedge clk);
            rd_addr = ring_head + idx;
            @(posedge clk);
            #1;
            val = rd_data;
        end
    endtask

    initial begin
        repeat (4) @(negedge clk);
        reset_n = 1;
        repeat (2) @(negedge clk);

        /* 20 pre-trigger samples; capacity is 16 -> 4 overwrites. */
        for (i = 0; i < 20; i = i + 1) begin
            do_sample(16'h1000 + i[15:0], i[7:0], 1'b0, 1'b0,
                      (i == 0) ? 1'b1 : 1'b0);
        end
        #2;
        check(ring_count == 5'd16, "pre-history fills ring");
        check(overflow_count == 32'd4, "pre-history overflow 4");
        check(triggered == 1'b0 && frozen == 1'b0, "rolling before trigger");

        /* Trigger: $C073 write 3 + IRQ. */
        do_sample(16'hC073, 8'h03, 1'b1, 1'b1, 1'b0);
        #2;
        check(triggered == 1'b1 && frozen == 1'b0, "trigger opens window");
        check(stat_captured == 16'd21, "trigger captured");

        /* Two post-trigger events close the window. */
        do_sample(16'h2000, 8'hA1, 1'b0, 1'b0, 1'b0);
        do_sample(16'h2001, 8'hA2, 1'b0, 1'b0, 1'b0);
        #2;
        check(frozen == 1'b1, "two post events freeze");
        check(stat_captured == 16'd23, "captured 20+trigger+2 post");
        check(overflow_count == 32'd7, "seven overwrites");

        /* Frozen rejects: mixed slot/range/bank/RES stimulus; none may
         * overwrite the ring, but the profile still counts them. */
        do_sample(16'h2002, 8'hA3, 1'b0, 1'b1, 1'b1);
        do_sample(16'hC0C1, 8'h11, 1'b0, 1'b0, 1'b0); /* slot 4 I/O R */
        do_sample(16'hC0C2, 8'h22, 1'b1, 1'b0, 1'b0); /* slot 4 I/O W */
        do_sample(16'hC400, 8'h2C, 1'b0, 1'b0, 1'b0); /* slot 4 ROM R */
        do_sample(16'hC500, 8'h33, 1'b1, 1'b0, 1'b0); /* slot 5 ROM W */
        do_sample(16'hC083, 8'h00, 1'b0, 1'b0, 1'b0); /* slot 0 R */
        do_sample(16'hC083, 8'h44, 1'b1, 1'b0, 1'b0); /* slot 0 W */
        do_sample(16'hC7FF, 8'h55, 1'b0, 1'b0, 1'b0); /* slot 7 ROM R */
        do_sample(16'hF123, 8'h66, 1'b0, 1'b0, 1'b1); /* range F + RES */
        do_sample(16'hFFFC, 8'h00, 1'b0, 1'b0, 1'b0); /* range F */
        #2;
        check(ring_count == 5'd16 && stat_captured == 16'd23,
              "frozen samples did not overwrite ring");
        check(stat_filtered == 16'd10, "ten frozen samples filtered");
        check(stat_triggers == 16'd2, "trigger hits counted after freeze");
        check(frozen == 1'b1 && triggered == 1'b1,
              "RES sample did not clear trigger/freeze state");

        /* Ring survivor window: 13 pre + trigger + 2 post. */
        read_rec(4'd0, rec);
        check(rec[31:16] == 16'h1007, "oldest survivor 1007");
        read_rec(4'd13, rec);
        check(rec[31:16] == 16'hC073, "trigger record address");
        check(rec[7:0] == 8'h15, "trigger flags write|irq|iosel");
        read_rec(4'd14, rec);
        check(rec[31:16] == 16'h2000, "post 1 record");
        read_rec(4'd15, rec);
        check(rec[31:16] == 16'h2001, "post 2 record");

        /* Profile counters via the indexed read port. */
        read_prof(6'd1, pv);
        check(pv == 32'd20, "range 1 hits");
        read_prof(6'd2, pv);
        check(pv == 32'd3, "range 2 hits");
        read_prof(6'd12, pv);
        check(pv == 32'd8, "range C hits");
        read_prof(6'd15, pv);
        check(pv == 32'd2, "range F hits");
        read_prof(6'd16, pv);
        check(pv == 32'd1, "slot 0 reads");
        read_prof(6'd20, pv);
        check(pv == 32'd2, "slot 4 reads");
        read_prof(6'd24, pv);
        check(pv == 32'd1, "slot 0 writes");
        read_prof(6'd28, pv);
        check(pv == 32'd1, "slot 4 writes");
        read_prof(6'd29, pv);
        check(pv == 32'd1, "slot 5 writes");
        read_prof(6'd32, pv);
        check(pv == 32'd1, "bank changes");
        read_prof(6'd33, pv);
        check(pv == 32'd0, "unknown bank writes");
        read_prof(6'd34, pv);
        check(pv == 32'd20, "unknown bank pre-trigger accesses");
        read_prof(6'd35, pv);
        check(pv == 32'd3, "reset events");
        read_prof(6'd36, pv);
        check(pv == 32'd33, "bus events");
        read_prof(6'd37, pv);
        check(pv[0] == 1'b1 && pv[7:1] == 7'd3, "bank state known=3");
        read_prof(6'd50, pv);
        check(pv == 32'd0, "unused profile index reads zero");

        /* Window 0 freezes on the trigger itself. */
        @(negedge clk);
        reset_n = 0;
        repeat (2) @(negedge clk);
        reset_n = 1;
        cfg_window = 16'd0;
        repeat (2) @(negedge clk);
        for (i = 0; i < 3; i = i + 1) begin
            do_sample(16'h0100 + i[15:0], i[7:0], 1'b0, 1'b0, 1'b0);
        end
        do_sample(16'h0200, 8'h55, 1'b0, 1'b1, 1'b0);
        #2;
        check(triggered == 1'b1 && frozen == 1'b1, "window 0 freezes");
        check(ring_count == 5'd4 && stat_captured == 16'd4,
              "window 0 kept trigger");
        do_sample(16'h0300, 8'h66, 1'b0, 1'b0, 1'b0);
        #2;
        check(stat_filtered == 16'd1 && ring_count == 5'd4,
              "window 0 rejects later sample");

        /* reset_n clears ring, profile counters and PRE state. */
        @(negedge clk);
        reset_n = 0;
        repeat (2) @(negedge clk);
        reset_n = 1;
        repeat (2) @(negedge clk);
        #2;
        check(ring_count == 5'd0 && overflow_count == 32'd0,
              "reset_n clears ring");
        check(triggered == 1'b0 && frozen == 1'b0,
              "reset_n clears PRE state");
        read_prof(6'd1, pv);
        check(pv == 32'd0, "reset_n clears profile range");
        read_prof(6'd36, pv);
        check(pv == 32'd0, "reset_n clears bus events");
        read_prof(6'd37, pv);
        check(pv == 32'd0, "reset_n clears bank state");

        if (failures == 0) begin
            $display("tb_a2fpga_flight_recorder: PASS");
        end else begin
            $display("tb_a2fpga_flight_recorder: FAIL (%0d)", failures);
            $fatal;
        end
        $finish;
    end

endmodule

`default_nettype wire

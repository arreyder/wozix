/*
 * tb_a2fpga_passive_tap.v — self-checking testbench for the passive tap.
 *
 * Run with `make -C firmware/wpu-fpga rtl-check` when iverilog (or
 * verilator) is installed. The deterministic golden vectors emitted by
 * test/test_a2fpga_passive_tap.c --emit-vectors cover the same filter
 * datapath; this testbench checks the RTL ring/overflow mechanics.
 *
 * Structural passivity is checked by construction: the DUT exposes
 * every bus signal as an input and this bench never drives an output
 * onto a bus line.
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_passive_tap;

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
    reg [1:0]  cfg_trig_mode = 0;
    reg [7:0]  cfg_trig_mask = 0;
    reg [7:0]  cfg_trig_value = 0;
    reg [15:0] cfg_window = 0;

    reg [2:0]  rd_addr = 0;
    wire [63:0] rd_data;
    wire [31:0] cycle_count;
    wire [31:0] overflow_count;
    wire        overflow_sticky;
    wire [3:0]  ring_count;
    wire [2:0]  ring_head;
    wire [31:0] evicted_cycle;
    wire        have_evicted;

    integer failures = 0;

    a2fpga_passive_tap #(.RING_AW(3)) dut (
        .clk(clk), .reset_n(reset_n),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_ioselect), .a2_devsel(a2_devsel),
        .a2_irq(a2_irq), .a2_res(a2_res), .a2_sample(a2_sample),
        .cycle_en(1'b1),
        .cfg_addr_en(cfg_addr_en), .cfg_addr_lo(cfg_addr_lo),
        .cfg_addr_hi(cfg_addr_hi), .cfg_rw_mode(cfg_rw_mode),
        .cfg_slot_mode(cfg_slot_mode), .cfg_slot(cfg_slot),
        .cfg_slot_any(cfg_slot_any),
        .cfg_req_mask(cfg_req_mask), .cfg_req_value(cfg_req_value),
        .cfg_trig_mode(cfg_trig_mode), .cfg_trig_mask(cfg_trig_mask),
        .cfg_trig_value(cfg_trig_value), .cfg_window(cfg_window),
        .rd_addr(rd_addr), .rd_data(rd_data),
        .cycle_count(cycle_count), .overflow_count(overflow_count),
        .overflow_sticky(overflow_sticky), .ring_count(ring_count),
        .ring_head(ring_head), .evicted_cycle(evicted_cycle),
        .have_evicted(have_evicted)
    );

    always #5 clk = ~clk;

    task check(input cond, input [8*48-1:0] msg);
        begin
            if (!cond) begin
                failures = failures + 1;
                $display("FAIL: %0s", msg);
            end
        end
    endtask

    task do_sample(input [15:0] addr, input [7:0] data, input rw);
        begin
            @(negedge clk);
            a2_addr = addr;
            a2_data = data;
            a2_rw = rw;
            a2_sample = 1;
            @(negedge clk);
            a2_sample = 0;
        end
    endtask

    task read_rec(input [2:0] idx, output [63:0] val);
        begin
            @(negedge clk);
            rd_addr = ring_head + idx;
            @(posedge clk);
            #1 val = rd_data;
        end
    endtask

    reg [63:0] rec;
    integer i;

    initial begin
        repeat (4) @(negedge clk);
        reset_n = 1;
        repeat (2) @(negedge clk);

        /* All-pass filter: 12 samples, 8-record ring -> 4 overwrites. */
        cfg_addr_en = 0;
        cfg_rw_mode = 0;
        cfg_slot_mode = 0;
        cfg_req_mask = 0;
        cfg_trig_mode = 0;
        for (i = 0; i < 12; i = i + 1) begin
            do_sample(16'h1000 + i, i[7:0], 1'b0);
        end
        #2;
        check(ring_count == 4'd8, "ring_count == capacity");
        check(overflow_count == 32'd4, "overflow count == 4");
        check(overflow_sticky == 1'b1, "overflow sticky");
        check(have_evicted == 1'b1, "eviction shadow valid");
        check(evicted_cycle != 32'd0, "evicted cycle captured");

        /* Oldest survivor is record 4 ($1004); the shadow keeps its
         * delta exact and its timestamp is after the evicted one. */
        read_rec(3'd0, rec);
        check(rec[63:32] > evicted_cycle, "oldest cycle after evicted");
        check(rec[31:16] == 16'h1004, "oldest survivor addr");
        check(rec[7:0] == 8'h01, "oldest survivor flags (write)");

        /* Write-only filter: 4 writes pass, 4 reads do not. */
        @(negedge clk);
        reset_n = 0;
        repeat (2) @(negedge clk);
        reset_n = 1;
        cfg_rw_mode = 2'b10; /* write-only */
        repeat (2) @(negedge clk);
        for (i = 0; i < 4; i = i + 1) begin
            do_sample(16'h2000 + i, i[7:0], 1'b0); /* write */
            do_sample(16'h3000 + i, i[7:0], 1'b1); /* read */
        end
        #2;
        check(ring_count == 4'd4, "write-only captured 4");
        check(overflow_count == 32'd0, "write-only no overflow");

        /* Slot 4 I/O filter: only $C0C0-$C0CF passes. */
        @(negedge clk);
        reset_n = 0;
        repeat (2) @(negedge clk);
        reset_n = 1;
        cfg_rw_mode = 0;
        cfg_slot_mode = 2'b01;
        cfg_slot = 3'd4;
        repeat (2) @(negedge clk);
        do_sample(16'hC0C0, 8'h01, 1'b0);
        do_sample(16'hC0C1, 8'h02, 1'b0);
        do_sample(16'hC0D0, 8'h03, 1'b0); /* slot 5: filtered */
        do_sample(16'hC400, 8'h04, 1'b0); /* slot 4 ROM: filtered */
        #2;
        check(ring_count == 4'd2, "slot 4 I/O captured 2");

        if (failures == 0) begin
            $display("tb_a2fpga_passive_tap: PASS");
        end else begin
            $display("tb_a2fpga_passive_tap: FAIL (%0d)", failures);
            $fatal;
        end
        $finish;
    end

endmodule

`default_nettype wire

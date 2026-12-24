/*
 * tb_a2fpga_proactive_multired.v -- A2-3586 RTL multi-reducer suite.
 * Positive: sum/xor/nl/zero/hi agree with a host oracle for a complete
 * sequential publication. Negative (red-first): a hole (conflicting
 * write) and a post-commit overwrite must clear VALID/READY/LATCH;
 * no reducer result may be trusted after either.
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_proactive_multired;
    reg clk = 1'b0;
    reg reset_n = 1'b0;
    reg        sel = 1'b0;
    reg [3:0]  off = 4'h0;
    reg        we = 1'b0;
    reg [7:0]  wdata = 8'h00;
    wire [7:0] rdata;
    reg        bus_we = 1'b0;
    reg [15:0] bus_addr = 16'h0000;
    reg [7:0]  bus_wdata = 8'h00;
    reg        snoop_adv = 1'b0;
    wire [31:0] crc;
    wire [7:0]  status, errcode;
    wire [31:0] moved, hits, range, drops;
    wire [4:0]  fifo_len;
    wire [7:0]  gen_lat, id_lat;
    wire [15:0] base_live, len_live;
    wire [31:0] sum, nl_count, zero_count, hi_count;
    wire [7:0]  xor8;

    localparam [7:0] ST_VALID = 8'h02;
    localparam [7:0] ST_READY = 8'h04;
    localparam [3:0] EXT_IDX  = 4'hC;
    localparam [3:0] EXT_DATA = 4'hD;
    localparam [6:0] R_CTRL   = 7'h03;
    localparam [6:0] R_BASE_LO = 7'h06;
    localparam [6:0] R_BASE_HI = 7'h07;
    localparam [6:0] R_LEN_LO  = 7'h08;
    localparam [6:0] R_LEN_HI  = 7'h09;
    localparam [6:0] R_SUM0    = 7'h4C;
    localparam [6:0] R_XOR     = 7'h50;
    localparam [6:0] R_NL0     = 7'h51;
    localparam [6:0] R_ZERO0   = 7'h55;
    localparam [6:0] R_HI0     = 7'h59;
    localparam [6:0] R_LATCH   = 7'h4A;

    integer fails = 0;
    reg [7:0] b;

    a2fpga_proactive dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .bus_we(bus_we), .bus_addr(bus_addr),
        .bus_wdata(bus_wdata), .snoop_adv(snoop_adv), .crc(crc),
        .status(status), .errcode(errcode), .moved(moved), .hits(hits),
        .range(range), .drops(drops), .fifo_len(fifo_len), .gen_lat(gen_lat),
        .id_lat(id_lat), .base_live(base_live), .len_live(len_live),
        .sum(sum), .xor8(xor8), .nl_count(nl_count),
        .zero_count(zero_count), .hi_count(hi_count)
    );

    always #5 clk = ~clk;

    task portw;
        input [7:0] idx;
        input [7:0] v;
        begin
            @(negedge clk);
            sel = 1'b1; we = 1'b1; off = EXT_IDX; wdata = idx;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b1; we = 1'b1; off = EXT_DATA; wdata = v;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b0; we = 1'b0;
        end
    endtask

    task portr;
        input [7:0] idx;
        output [7:0] v;
        begin
            @(negedge clk);
            sel = 1'b1; we = 1'b1; off = EXT_IDX; wdata = idx;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b1; we = 1'b0; off = EXT_DATA;
            #1 v = rdata;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b0; we = 1'b0;
        end
    endtask

    task arm;
        input [15:0] base;
        input [15:0] len;
        begin
            portw(R_BASE_LO, base[7:0]);
            portw(R_BASE_HI, base[15:8]);
            portw(R_LEN_LO, len[7:0]);
            portw(R_LEN_HI, len[15:8]);
            portw(R_CTRL, 8'h01);
        end
    endtask

    task busw_adv;
        input [15:0] a;
        input [7:0]  d;
        begin
            @(negedge clk);
            bus_we = 1'b1; bus_addr = a; bus_wdata = d;
            @(posedge clk);
            @(negedge clk);
            bus_we = 1'b0; snoop_adv = 1'b1;
            @(posedge clk);
            @(negedge clk);
            snoop_adv = 1'b0;
        end
    endtask

    task expect_not_ready;
        input [8*24-1:0] what;
        begin
            #1;
            if ((status & ST_READY) !== 8'h00 ||
                (status & ST_VALID) !== 8'h00) begin
                fails = fails + 1;
                $display("multired-rtl: FAIL %0s status=%02x err=%02x",
                         what, status, errcode);
            end
            portr(R_LATCH, b);
            if (b !== 8'h00) begin
                fails = fails + 1;
                $display("multired-rtl: FAIL %0s latch=%02x", what, b);
            end
        end
    endtask

    initial begin
        repeat (4) @(posedge clk);
        @(negedge clk); reset_n = 1'b1;

        /* positive: bytes 00 0A 41 8D FF 20 -> sum=503 xor=19 nl=1 zero=1 hi=2 */
        arm(16'h4000, 16'd6);
        busw_adv(16'h4000, 8'h00);
        busw_adv(16'h4001, 8'h0A);
        busw_adv(16'h4002, 8'h41);
        busw_adv(16'h4003, 8'h8D);
        busw_adv(16'h4004, 8'hFF);
        busw_adv(16'h4005, 8'h20);
        #1;
        if ((status & ST_READY) === 8'h00) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL positive not READY status=%02x err=%02x",
                     status, errcode);
        end
        if (sum !== 32'd503 || xor8 !== 8'h19 || nl_count !== 32'd1 ||
            zero_count !== 32'd1 || hi_count !== 32'd2) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL positive sum=%0d xor=%02x nl=%0d zero=%0d hi=%0d",
                     sum, xor8, nl_count, zero_count, hi_count);
        end
        portr(R_SUM0, b);
        if (b !== 8'hF7) begin /* 503 = 0x1F7 */
            fails = fails + 1;
            $display("multired-rtl: FAIL SUM0=%02x want f7", b);
        end
        portr(R_XOR, b);
        if (b !== 8'h19) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL XOR=%02x want 19", b);
        end
        portr(R_NL0, b);
        if (b !== 8'h01) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL NL0=%02x want 01", b);
        end
        portr(R_ZERO0, b);
        if (b !== 8'h01) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL ZERO0=%02x want 01", b);
        end
        portr(R_HI0, b);
        if (b !== 8'h02) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL HI0=%02x want 02", b);
        end

        /* negative: hole (conflicting write) invalidates */
        arm(16'h4000, 16'd4);
        busw_adv(16'h4000, 8'h41);
        busw_adv(16'h4002, 8'h43); /* expected 4001 */
        expect_not_ready("hole");
        if (errcode !== 8'h04) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL hole err=%02x want 04 (ERR_SEQ)", errcode);
        end

        /* negative: post-commit overwrite invalidates */
        arm(16'h4000, 16'd2);
        busw_adv(16'h4000, 8'h0A);
        busw_adv(16'h4001, 8'h0A);
        #1;
        if ((status & ST_READY) === 8'h00) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL pre-overwrite not READY");
        end
        busw_adv(16'h4000, 8'hFF);
        expect_not_ready("post-commit-overwrite");
        if (errcode !== 8'h05) begin
            fails = fails + 1;
            $display("multired-rtl: FAIL overwrite err=%02x want 05 (ERR_OVER)", errcode);
        end

        if (fails == 0) begin
            $display("proactive-multired-rtl: PASS");
        end else begin
            $display("proactive-multired-rtl: FAIL (%0d)", fails);
            $fatal(1);
        end
        $finish;
    end
endmodule
`default_nettype wire

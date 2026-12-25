/*
 * tb_a2fpga_proactive_chain.v -- A2-3689 RTL simulation suite for
 * chained multi-window passive continuation (ARM_CONTINUE).
 *
 * Positive: 2 x 512 B into the same buffer (Wozix filesystem read
 * pattern) and a different-buffer 512 B + 200 B tail chain must carry
 * CRC32, multi-reducer accumulators and the 32-bit TOTAL byte count
 * while re-arming offset 0 and incrementing EPOCH.
 * Negative: idle/uncommitted, incomplete, ERR_SEQ, ERR_OVER, ERR_BANK,
 * ERR_OVERFLOW, IDTAG mismatch, DISARM and invalid next windows must
 * fail closed (ERR + VALID/LATCH clear).
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_proactive_chain;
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
    wire [31:0] sum, nl_count, zero_count, hi_count, total;
    wire [7:0]  xor8;

    localparam [7:0] ST_ARMED = 8'h01;
    localparam [7:0] ST_VALID = 8'h02;
    localparam [7:0] ST_READY = 8'h04;
    localparam [7:0] ST_ERR   = 8'h80;
    localparam [7:0] ERR_NONE = 8'h00;
    localparam [7:0] ERR_LEN  = 8'h01;
    localparam [7:0] ERR_RANGE = 8'h02;
    localparam [7:0] ERR_BANK = 8'h06;
    localparam [7:0] ERR_FIFO = 8'h07;
    localparam [7:0] ERR_CONT = 8'h08;
    localparam [3:0] EXT_IDX  = 4'hC;
    localparam [3:0] EXT_DATA = 4'hD;
    localparam [6:0] R_CTRL   = 7'h03;
    localparam [6:0] R_STATUS = 7'h04;
    localparam [6:0] R_ERRCODE = 7'h05;
    localparam [6:0] R_BASE_LO = 7'h06;
    localparam [6:0] R_BASE_HI = 7'h07;
    localparam [6:0] R_LEN_LO  = 7'h08;
    localparam [6:0] R_LEN_HI  = 7'h09;
    localparam [6:0] R_GEN     = 7'h0A;
    localparam [6:0] R_IDTAG   = 7'h0B;
    localparam [6:0] R_BANK    = 7'h47;
    localparam [6:0] R_LATCH   = 7'h4A;
    localparam [6:0] R_EPOCH   = 7'h4B;
    localparam [6:0] R_TOTAL0  = 7'h5D;
    localparam [6:0] R_CAPS2   = 7'h61;

    integer fails = 0;
    reg [7:0] b;
    reg [31:0] t32;
    reg [31:0] exp_state;
    reg [31:0] exp_sum;
    reg [7:0]  exp_xor;
    reg [31:0] exp_nl, exp_zero, exp_hi;
    integer i;

    a2fpga_proactive dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .bus_we(bus_we), .bus_addr(bus_addr),
        .bus_wdata(bus_wdata), .snoop_adv(snoop_adv), .crc(crc),
        .status(status), .errcode(errcode), .moved(moved), .hits(hits),
        .range(range), .drops(drops), .fifo_len(fifo_len), .gen_lat(gen_lat),
        .id_lat(id_lat), .base_live(base_live), .len_live(len_live),
        .sum(sum), .xor8(xor8), .nl_count(nl_count), .zero_count(zero_count),
        .hi_count(hi_count), .total(total)
    );

    always #5 clk = ~clk;

    function [31:0] crc_step;
        input [31:0] st;
        input [7:0] v;
        reg [31:0] s;
        integer k;
        begin
            s = st ^ {24'h0, v};
            for (k = 0; k < 8; k = k + 1) begin
                s = s[0] ? ((s >> 1) ^ 32'hEDB88320) : (s >> 1);
            end
            crc_step = s;
        end
    endfunction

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

    task portr32;
        input [7:0] idx;
        output [31:0] v;
        reg [7:0] t0, t1, t2, t3;
        begin
            portr(idx, t0);
            portr(idx + 8'd1, t1);
            portr(idx + 8'd2, t2);
            portr(idx + 8'd3, t3);
            v = {t3, t2, t1, t0};
        end
    endtask

    task stage_window;
        input [15:0] base;
        input [15:0] len;
        begin
            portw(R_BASE_LO, base[7:0]);
            portw(R_BASE_HI, base[15:8]);
            portw(R_LEN_LO, len[7:0]);
            portw(R_LEN_HI, len[15:8]);
        end
    endtask

    task arm;
        input [15:0] base;
        input [15:0] len;
        input [7:0]  gen;
        input [7:0]  id;
        begin
            stage_window(base, len);
            portw(R_GEN, gen);
            portw(R_IDTAG, id);
            portw(R_CTRL, 8'h01);
        end
    endtask

    task send_cont;
        begin
            portw(R_CTRL, 8'h04);
        end
    endtask

    task cont;
        input [15:0] base;
        input [15:0] len;
        begin
            stage_window(base, len);
            send_cont;
        end
    endtask

    task busw;
        input [15:0] a;
        input [7:0]  d;
        begin
            @(negedge clk);
            bus_we = 1'b1; bus_addr = a; bus_wdata = d;
            @(posedge clk);
            @(negedge clk);
            bus_we = 1'b0;
        end
    endtask

    task busw_adv;
        input [15:0] a;
        input [7:0]  d;
        begin
            busw(a, d);
            @(negedge clk);
            snoop_adv = 1'b1;
            @(posedge clk);
            @(negedge clk);
            snoop_adv = 1'b0;
        end
    endtask

    task acc_oracle;
        input [7:0] v;
        begin
            exp_state = crc_step(exp_state, v);
            exp_sum = exp_sum + {24'd0, v};
            exp_xor = exp_xor ^ v;
            if (v == 8'h0A) exp_nl = exp_nl + 32'd1;
            if (v == 8'h00) exp_zero = exp_zero + 32'd1;
            if (v[7]) exp_hi = exp_hi + 32'd1;
        end
    endtask

    task expect_refused;
        input [7:0] want_err;
        input [8*24-1:0] what;
        begin
            send_cont;
            #1;
            if ((status & ST_VALID) !== 8'h00 ||
                (status & ST_READY) !== 8'h00 ||
                (status & ST_ERR) !== ST_ERR ||
                errcode !== want_err) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s status=%02x err=%02x want=%02x",
                         what, status, errcode, want_err);
            end
            portr(R_LATCH, b);
            if (b !== 8'h00) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s latch=%02x", what, b);
            end
        end
    endtask

    task check_chain;
        input [8*24-1:0] what;
        input [31:0] want_total;
        begin
            #1;
            if ((status & (ST_ARMED | ST_VALID | ST_READY)) !==
                (ST_ARMED | ST_VALID | ST_READY)) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s status=%02x err=%02x",
                         what, status, errcode);
            end
            if (crc !== (exp_state ^ 32'hFFFFFFFF)) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s crc=%08x want=%08x", what,
                         crc, exp_state ^ 32'hFFFFFFFF);
            end
            if (sum !== exp_sum || xor8 !== exp_xor || nl_count !== exp_nl ||
                zero_count !== exp_zero || hi_count !== exp_hi) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s reducers sum=%0d/%0d xor=%02x/%02x nl=%0d/%0d zero=%0d/%0d hi=%0d/%0d",
                         what, sum, exp_sum, xor8, exp_xor, nl_count, exp_nl,
                         zero_count, exp_zero, hi_count, exp_hi);
            end
            if (total !== want_total) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s total=%0d want=%0d", what,
                         total, want_total);
            end
            portr32(R_TOTAL0, t32);
            if (t32 !== want_total) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s TOTAL regs=%0d want=%0d", what,
                         t32, want_total);
            end
            portr(R_LATCH, b);
            if (b !== 8'h01) begin
                fails = fails + 1;
                $display("chain-rtl: FAIL %0s latch=%02x", what, b);
            end
        end
    endtask

    reg [7:0] v;
    initial begin
        repeat (4) @(posedge clk);
        @(negedge clk); reset_n = 1'b1;

        /* capabilities */
        portr(R_CAPS2, b);
        if (b !== 8'h01) begin
            fails = fails + 1;
            $display("chain-rtl: FAIL CAPS2=%02x want 01", b);
        end

        /* negative: idle / never armed */
        expect_refused(ERR_CONT, "idle");

        /* positive: 2 x 512 B in the SAME buffer */
        exp_state = 32'hFFFFFFFF; exp_sum = 0; exp_xor = 0;
        exp_nl = 0; exp_zero = 0; exp_hi = 0;
        arm(16'h4000, 16'd512, 8'h02, 8'h5A);
        for (i = 0; i < 512; i = i + 1) begin
            v = ((i * 7) + 3) & 8'hFF;
            busw_adv(16'h4000 + i[15:0], v);
            acc_oracle(v);
        end
        check_chain("block1", 32'd512);
        send_cont; /* same base/len, no register rewrite */
        #1;
        if ((status & (ST_ARMED | ST_VALID)) !== (ST_ARMED | ST_VALID) ||
            (status & ST_READY) !== 8'h00) begin
            fails = fails + 1;
            $display("chain-rtl: FAIL rearm state status=%02x", status);
        end
        for (i = 0; i < 512; i = i + 1) begin
            v = ((i * 13) + 5) & 8'hFF;
            busw_adv(16'h4000 + i[15:0], v);
            acc_oracle(v);
        end
        check_chain("block2", 32'd1024);
        portr(R_EPOCH, b);
        if (b !== 8'h02) begin
            fails = fails + 1;
            $display("chain-rtl: FAIL epoch=%02x want 02", b);
        end

        /* positive: different buffer + 200 B tail */
        exp_state = 32'hFFFFFFFF; exp_sum = 0; exp_xor = 0;
        exp_nl = 0; exp_zero = 0; exp_hi = 0;
        arm(16'h4000, 16'd512, 8'h03, 8'h11);
        for (i = 0; i < 512; i = i + 1) begin
            v = ((i * 11) + 1) & 8'hFF;
            busw_adv(16'h4000 + i[15:0], v);
            acc_oracle(v);
        end
        cont(16'h4400, 16'd200);
        for (i = 0; i < 200; i = i + 1) begin
            v = ((i * 17) + 9) & 8'hFF;
            busw_adv(16'h4400 + i[15:0], v);
            acc_oracle(v);
        end
        check_chain("tail", 32'd712);

        /* negative: incomplete window */
        arm(16'h4000, 16'd16, 8'h00, 8'h00);
        busw_adv(16'h4000, 8'h41);
        busw_adv(16'h4001, 8'h42);
        expect_refused(ERR_CONT, "incomplete");

        /* negative: ERR_SEQ */
        arm(16'h4000, 16'd8, 8'h00, 8'h00);
        busw_adv(16'h4000, 8'h41);
        busw_adv(16'h4002, 8'h43); /* hole */
        expect_refused(ERR_CONT, "seq");

        /* negative: ERR_OVER */
        arm(16'h4000, 16'd2, 8'h00, 8'h00);
        busw_adv(16'h4000, 8'h41);
        busw_adv(16'h4001, 8'h42);
        busw_adv(16'h4000, 8'h99); /* post-commit overwrite */
        expect_refused(ERR_CONT, "over");

        /* negative: ERR_BANK */
        arm(16'h4000, 16'd8, 8'h00, 8'h00);
        busw_adv(16'h4000, 8'h41);
        portw(R_BANK, 8'h01);
        expect_refused(ERR_BANK, "bank");
        portw(R_BANK, 8'h00);

        /* negative: ERR_OVERFLOW (FIFO full, no drain) */
        arm(16'h4000, 16'd32, 8'h00, 8'h00);
        for (i = 0; i < 17; i = i + 1) begin
            busw(16'h4000 + i[15:0], i[7:0]);
        end
        expect_refused(ERR_CONT, "overflow");

        /* negative: IDTAG mismatch */
        arm(16'h4000, 16'd4, 8'h00, 8'h05);
        for (i = 0; i < 4; i = i + 1) begin
            busw_adv(16'h4000 + i[15:0], i[7:0] + 8'h10);
        end
        portw(R_IDTAG, 8'h06);
        expect_refused(ERR_CONT, "idtag");

        /* negative: DISARM after clean commit */
        arm(16'h4000, 16'd4, 8'h00, 8'h05);
        for (i = 0; i < 4; i = i + 1) begin
            busw_adv(16'h4000 + i[15:0], i[7:0] + 8'h20);
        end
        portw(R_CTRL, 8'h02);
        expect_refused(ERR_CONT, "disarmed");

        /* negative: invalid next window length / range */
        arm(16'h4000, 16'd4, 8'h00, 8'h00);
        for (i = 0; i < 4; i = i + 1) begin
            busw_adv(16'h4000 + i[15:0], i[7:0] + 8'h30);
        end
        stage_window(16'h4000, 16'd0);
        expect_refused(ERR_LEN, "cont-len");
        arm(16'h4000, 16'd4, 8'h00, 8'h00);
        for (i = 0; i < 4; i = i + 1) begin
            busw_adv(16'h4000 + i[15:0], i[7:0] + 8'h40);
        end
        stage_window(16'h0100, 16'd4);
        expect_refused(ERR_RANGE, "cont-range");

        /* recovery: fresh ARM clears totals and works */
        arm(16'h4000, 16'd4, 8'h01, 8'h00);
        exp_state = 32'hFFFFFFFF; exp_sum = 0; exp_xor = 0;
        exp_nl = 0; exp_zero = 0; exp_hi = 0;
        for (i = 0; i < 4; i = i + 1) begin
            v = i[7:0] + 8'h50;
            busw_adv(16'h4000 + i[15:0], v);
            acc_oracle(v);
        end
        check_chain("recover", 32'd4);
        portr(R_ERRCODE, b);
        if (b !== ERR_NONE) begin
            fails = fails + 1;
            $display("chain-rtl: FAIL recovery errcode=%02x", b);
        end

        if (fails == 0) begin
            $display("proactive-chain-rtl: PASS");
        end else begin
            $display("proactive-chain-rtl: FAIL (%0d)", fails);
            $fatal(1);
        end
        $finish;
    end
endmodule
`default_nettype wire

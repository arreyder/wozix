/*
 * tb_a2fpga_proactive_seq.v -- A2-1911 RTL-sim negative/positive suite for
 * the sequential publication contract on rtl/a2fpga_proactive.v.
 *
 * Red-first: against the pre-A2-1911 RTL this bench FAILS the negative
 * cases (the write-event stream CRC is reported as a buffer snapshot);
 * against the fixed RTL it passes.  It is intentionally independent of
 * the golden-vector tape, which is generated from the C contract.
 *
 * Run by `make rtl-check`:
 *   iverilog -g2005 -DA2FPGA_SIM -o build/proactive-seq.vvp \
 *       rtl/a2fpga_proactive.v rtl/tb_a2fpga_proactive_seq.v
 *   vvp build/proactive-seq.vvp
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_proactive_seq;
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

    localparam [7:0] ST_ARMED = 8'h01;
    localparam [7:0] ST_VALID = 8'h02;
    localparam [7:0] ST_READY = 8'h04;
    localparam [7:0] ST_BUSY  = 8'h08;
    localparam [7:0] R_CTRL     = 7'h03;
    localparam [7:0] R_STATUS   = 7'h04;
    localparam [7:0] R_ERRCODE  = 7'h05;
    localparam [7:0] R_BASE_LO  = 7'h06;
    localparam [7:0] R_BASE_HI  = 7'h07;
    localparam [7:0] R_LEN_LO   = 7'h08;
    localparam [7:0] R_LEN_HI   = 7'h09;
    localparam [7:0] R_GEN      = 7'h0A;
    localparam [7:0] R_IDTAG    = 7'h0B;
    localparam [7:0] R_CRC0     = 7'h0C;
    localparam [7:0] R_BANK     = 7'h47;
    localparam [7:0] R_LATCH    = 7'h4A;
    localparam [7:0] R_EPOCH    = 7'h4B;
    localparam [7:0] EXT_IDX    = 4'hC;
    localparam [7:0] EXT_DATA   = 4'hD;
    localparam [7:0] ERR_NONE   = 8'h00;
    localparam [7:0] ERR_SEQ    = 8'h04;
    localparam [7:0] ERR_OVER   = 8'h05;
    localparam [7:0] ERR_BANK   = 8'h06;
    localparam [7:0] BANK_MAIN  = 8'h00;
    localparam [7:0] BANK_UNKNOWN = 8'hFF;

    integer fails = 0;
    integer scenario = 0;

    a2fpga_proactive dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .bus_we(bus_we), .bus_addr(bus_addr),
        .bus_wdata(bus_wdata), .snoop_adv(snoop_adv), .crc(crc),
        .status(status), .errcode(errcode), .moved(moved), .hits(hits),
        .range(range), .drops(drops), .fifo_len(fifo_len), .gen_lat(gen_lat),
        .id_lat(id_lat), .base_live(base_live), .len_live(len_live)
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
        input [7:0]  gen;
        input [7:0]  id;
        begin
            portw(R_BASE_LO, base[7:0]);
            portw(R_BASE_HI, base[15:8]);
            portw(R_LEN_LO, len[7:0]);
            portw(R_LEN_HI, len[15:8]);
            portw(R_GEN, gen);
            portw(R_IDTAG, id);
            portw(R_CTRL, 8'h01);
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

    task adv;
        begin
            @(negedge clk);
            snoop_adv = 1'b1;
            @(posedge clk);
            @(negedge clk);
            snoop_adv = 1'b0;
        end
    endtask

    task check_not_ready;
        input [159:0] what;
        begin
            scenario = scenario + 1;
            #1;
            /* no trusted result: READY clear and the committed latch gone
             * (STATUS.VALID may stay set while a publication is merely
             * incomplete -- READY/LATCH are the publication signals). */
            if ((status & ST_READY) != 8'h00) begin
                fails = fails + 1;
                $display("proactive-seq: FAIL %0s: status=%02x (hardware report)",
                         what, status);
            end
            portr(R_LATCH, b);
            if (b !== 8'h00) begin
                fails = fails + 1;
                $display("proactive-seq: FAIL %0s: latch=%02x (hardware report)",
                         what, b);
            end
        end
    endtask

    task check_ready;
        input [159:0] what;
        begin
            scenario = scenario + 1;
            #1;
            if ((status & ST_READY) == 8'h00 || (status & ST_VALID) == 8'h00) begin
                fails = fails + 1;
                $display("proactive-seq: FAIL %0s: status=%02x (no snapshot)",
                         what, status);
            end
        end
    endtask

    task check_errcode;
        input [7:0] want;
        begin
            if (errcode !== want) begin
                fails = fails + 1;
                $display("proactive-seq: FAIL errcode=%02x want=%02x",
                         errcode, want);
            end
        end
    endtask

    reg [7:0] b;
    initial begin
        reset_n = 1'b0;
        @(posedge clk);
        @(posedge clk);
        reset_n = 1'b1;
        @(posedge clk);
        @(negedge clk);

        /* 1. zero writes */
        arm(16'h4000, 16'h0004, 8'h00, 8'h00);
        check_not_ready("zero-writes");

        /* 2. partial stream */
        arm(16'h4000, 16'h0004, 8'h00, 8'h00);
        busw(16'h4000, 8'h11); adv;
        busw(16'h4001, 8'h22); adv;
        busw(16'h4002, 8'h33); adv;
        check_not_ready("partial");

        /* 3. duplicate + hole, identical total count */
        arm(16'h4000, 16'h0004, 8'h00, 8'h00);
        busw(16'h4000, 8'h11); adv;
        busw(16'h4001, 8'h22); adv;
        busw(16'h4001, 8'h33); adv;
        busw(16'h4003, 8'h44); adv;
        check_not_ready("duplicate-hole");
        check_errcode(ERR_SEQ);

        /* 4. out-of-order */
        arm(16'h4000, 16'h0004, 8'h00, 8'h00);
        busw(16'h4000, 8'h11); adv;
        busw(16'h4002, 8'h33); adv;
        check_not_ready("reorder");
        check_errcode(ERR_SEQ);

        /* 5. overwrite after publication (positive first) */
        arm(16'h4000, 16'h0002, 8'h00, 8'h00);
        busw(16'h4000, 8'h11); adv;
        busw(16'h4001, 8'h22); adv;
        check_ready("positive-2");
        busw(16'h4000, 8'h99); adv;
        check_not_ready("post-commit-overwrite");
        check_errcode(ERR_OVER);

        /* 6. same address in another bank / unknown bank */
        portw(R_BANK, BANK_MAIN);
        arm(16'h4000, 16'h0004, 8'h00, 8'h00);
        busw(16'h4000, 8'h11); adv;
        portw(R_BANK, 8'h01);
        check_not_ready("bank-switch");
        check_errcode(ERR_BANK);
        portw(R_BANK, BANK_UNKNOWN);
        arm(16'h4000, 16'h0004, 8'h00, 8'h00);
        check_not_ready("bank-unknown-arm");
        check_errcode(ERR_BANK);
        portw(R_BANK, BANK_MAIN);

        /* 7. stale / reused generation tag */
        arm(16'h4000, 16'h0002, 8'h07, 8'h00);
        busw(16'h4000, 8'h11); adv;
        portw(R_GEN, 8'h06);
        check_not_ready("stale-reused-gen");

        /* 8. mutation interleaving a multi-byte readback */
        arm(16'h4000, 16'h0002, 8'h00, 8'h00);
        busw(16'h4000, 8'h11); adv;
        busw(16'h4001, 8'h22); adv;
        check_ready("positive-2b");
        portw(R_CRC0 | 8'h80, 8'h00); /* index only: start the burst */
        portr(R_CRC0, b);             /* byte 0 of the latched digest */
        busw(16'h4000, 8'h99); adv;   /* mutation between bytes */
        check_not_ready("readback-interrupt");
        portr(R_LATCH, b);
        if (b !== 8'h00) begin
            fails = fails + 1;
            $display("proactive-seq: FAIL latch=%02x after mutation", b);
        end

        /* A2-1917 P5b: an UNSIGNALLED bank switch is invisible to the
         * engine -- the 16-bit stream is accepted READY.  Unsupported
         * discipline (requires a real bank tap); pinned here. */
        portw(R_BANK, BANK_MAIN);
        arm(16'h4000, 16'h0004, 8'h02, 8'h00);
        busw(16'h4000, 8'h10); adv;
        busw(16'h4001, 8'h11); adv;
        busw(16'h4002, 8'h12); adv;
        busw(16'h4003, 8'h13); adv;
        check_ready("p5b-unsignalled-bank");
        check_errcode(ERR_NONE);

        /* A2-1917 P7: EPOCH changes on every ARM, so a raw reader can
         * detect a re-arm that reuses GEN inside a multi-byte readback. */
        portr(R_EPOCH, b);
        begin : p7
            reg [7:0] ep0, ep1;
            portr(R_EPOCH, ep0);
            portw(R_CTRL, 8'h01); /* raw re-arm, same GEN */
            busw(16'h4000, 8'hA0); adv;
            busw(16'h4001, 8'hA1); adv;
            busw(16'h4002, 8'hA2); adv;
            busw(16'h4003, 8'hA3); adv;
            portr(R_EPOCH, ep1);
            if (ep0 === ep1) begin
                fails = fails + 1;
                $display("proactive-seq: FAIL p7 raw re-arm epoch unchanged (%02x)", ep0);
            end
        end

        /* positive: a complete publication is READY and latched */
        portw(R_BANK, BANK_MAIN);
        arm(16'h4000, 16'h0004, 8'h01, 8'h05);
        busw(16'h4000, 8'h11); adv;
        busw(16'h4001, 8'h22); adv;
        busw(16'h4002, 8'h33); adv;
        busw(16'h4003, 8'h44); adv;
        check_ready("positive-complete");
        portr(R_LATCH, b);
        if (b !== 8'h01) begin
            fails = fails + 1;
            $display("proactive-seq: FAIL latch=%02x (want 01)", b);
        end
        portr(R_ERRCODE, b);
        if (b !== ERR_NONE) begin
            fails = fails + 1;
            $display("proactive-seq: FAIL errcode=%02x (want 00)", b);
        end

        $display("proactive-seq: %0d scenarios, %0d failures", scenario,
                 fails);
        if (fails == 0) begin
            $display("proactive-seq-rtl: PASS");
        end else begin
            $display("proactive-seq-rtl: FAIL");
        end
        $finish;
    end
endmodule

`default_nettype wire

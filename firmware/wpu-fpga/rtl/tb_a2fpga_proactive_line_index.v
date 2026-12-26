/*
 * tb_a2fpga_proactive_line_index.v -- gh#52 RTL suite for the bounded
 * speculative newline-offset index in rtl/a2fpga_proactive.v.
 *
 * Positive: 512 B window with 9 LF offsets spanning the 256 boundary,
 * partial final block, chained continuation reset, zero-newline window.
 * Fallback: dense >16 LF window (OVERFLOW, count reducer exact) and
 * >512 B window (UNSUPPORTED).
 * Negative/fail-closed: partial never completes, stale GEN, post-commit
 * overwrite, sequence hole, unknown/switched bank, FIFO overflow, reset,
 * and DISARM all clear/mask the offsets and recover on a fresh ARM.
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_proactive_line_index;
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
    localparam [7:0] ST_OVERFLOW = 8'h10;
    localparam [7:0] ST_ERR = 8'h80;
    localparam [7:0] ERR_NONE = 8'h00;
    localparam [7:0] ERR_SEQ  = 8'h04;
    localparam [7:0] ERR_OVER = 8'h05;
    localparam [7:0] ERR_BANK = 8'h06;
    localparam [7:0] ERR_FIFO = 8'h07;
    localparam [3:0] EXT_IDX  = 4'hC;
    localparam [3:0] EXT_DATA = 4'hD;
    localparam [6:0] R_CAPS    = 7'h02;
    localparam [6:0] R_CTRL    = 7'h03;
    localparam [6:0] R_STATUS  = 7'h04;
    localparam [6:0] R_ERRCODE = 7'h05;
    localparam [6:0] R_BASE_LO = 7'h06;
    localparam [6:0] R_BASE_HI = 7'h07;
    localparam [6:0] R_LEN_LO  = 7'h08;
    localparam [6:0] R_LEN_HI  = 7'h09;
    localparam [6:0] R_GEN     = 7'h0A;
    localparam [6:0] R_IDTAG   = 7'h0B;
    localparam [6:0] R_BANK    = 7'h47;
    localparam [6:0] R_LATCH   = 7'h4A;
    localparam [6:0] R_LINE_CAPS = 7'h62;
    localparam [6:0] R_LINE_FLAGS = 7'h63;
    localparam [6:0] R_LINE_COUNT = 7'h64;
    localparam [6:0] R_LINE_LO0 = 7'h65;
    localparam [6:0] R_LINE_HI0 = 7'h75;
    localparam [6:0] R_LINE_HI1 = 7'h76;

    integer fails = 0;
    integer checks = 0;
    reg [7:0] b;
    reg [7:0] burst [0:19];
    integer i;
    integer p;
    reg [15:0] a;

    a2fpga_proactive dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .bus_we(bus_we), .bus_addr(bus_addr),
        .bus_wdata(bus_wdata), .snoop_adv(snoop_adv), .crc(crc),
        .status(status), .errcode(errcode), .moved(moved), .hits(hits),
        .range(range), .drops(drops), .fifo_len(fifo_len), .gen_lat(gen_lat),
        .id_lat(id_lat), .base_live(base_live), .len_live(len_live),
        .sum(sum), .xor8(xor8), .nl_count(nl_count),
        .zero_count(zero_count), .hi_count(hi_count), .total(total)
    );

    always #5 clk = ~clk;

    task fail;
        input [8*64-1:0] msg;
        begin
            fails = fails + 1;
            $display("proactive-line-index-rtl: FAIL %0s (status=%02x err=%02x)",
                     msg, status, errcode);
        end
    endtask

    task check_eq;
        input [7:0] got;
        input [7:0] want;
        input [8*48-1:0] msg;
        begin
            checks = checks + 1;
            if (got !== want) begin
                fails = fails + 1;
                $display("proactive-line-index-rtl: FAIL %0s got=%02x want=%02x",
                         msg, got, want);
            end
        end
    endtask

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

    task busw_adv;
        input [15:0] addr;
        input [7:0] d;
        begin
            @(negedge clk);
            bus_we = 1'b1; bus_addr = addr; bus_wdata = d;
            @(posedge clk);
            @(negedge clk);
            bus_we = 1'b0; snoop_adv = 1'b1;
            @(posedge clk);
            @(negedge clk);
            snoop_adv = 1'b0;
        end
    endtask

    task check_zero_index;
        input [8*40-1:0] what;
        integer j;
        begin
            portr(R_LINE_COUNT, b);
            if (b !== 8'h00) fail(what);
            portr(R_LINE_HI0, b);
            if (b !== 8'h00) fail(what);
            portr(R_LINE_HI1, b);
            if (b !== 8'h00) fail(what);
            for (j = 0; j < 16; j = j + 1) begin
                portr(R_LINE_LO0 + j, b);
                if (b !== 8'h00) fail(what);
            end
        end
    endtask

    task check_flags;
        input [7:0] want;
        input [8*40-1:0] what;
        begin
            portr(R_LINE_FLAGS, b);
            if (b !== want) fail(what);
        end
    endtask

    task check_complete_count;
        input [4:0] want;
        input [8*40-1:0] what;
        begin
            portr(R_LINE_FLAGS, b);
            if (b !== 8'h04) fail(what);
            portr(R_LINE_COUNT, b);
            if (b !== {3'b000, want}) fail(what);
        end
    endtask

    initial begin
        repeat (4) @(posedge clk);
        @(negedge clk); reset_n = 1'b1;

        /* reset defaults / discovery */
        portr(R_CAPS, b);
        if ((b & 8'h80) === 8'h00) fail("CAPS missing LINE_INDEX");
        portr(R_LINE_CAPS, b);
        if (b !== 8'h41) fail("LINE_CAPS");
        check_flags(8'h00, "reset flags");
        check_zero_index("reset offsets");

        /* positive: 512 B, 9 offsets spanning 256 boundary */
        arm(16'h4000, 16'd512, 8'h11, 8'h22);
        for (i = 0; i < 512; i = i + 1) begin
            b = 8'h20;
            if (i == 0 || i == 1 || i == 63 || i == 64 || i == 255 ||
                i == 256 || i == 257 || i == 300 || i == 511) b = 8'h0A;
            busw_adv(16'h4000 + i[15:0], b);
        end
        if ((status & (ST_ARMED | ST_VALID | ST_READY)) !==
            (ST_ARMED | ST_VALID | ST_READY)) fail("positive not READY");
        if (nl_count !== 32'd9) fail("positive nl_count");
        check_complete_count(5'd9, "positive count");
        /* auto-increment burst reads LINE_FLAGS..LINE_HI1 = 20 bytes */
        @(negedge clk);
        sel = 1'b1; we = 1'b1; off = EXT_IDX;
        wdata = {1'b1, R_LINE_FLAGS[6:0]};
        @(posedge clk);
        @(negedge clk);
        for (p = 0; p < 20; p = p + 1) begin
            sel = 1'b1; we = 1'b0; off = EXT_DATA;
            #1 burst[p] = rdata;
            @(posedge clk);
            @(negedge clk);
        end
        sel = 1'b0; we = 1'b0;
        if (burst[0] !== 8'h04) fail("burst flags");
        if (burst[1] !== 8'h09) fail("burst count");
        if (burst[2] !== 8'h00 || burst[3] !== 8'h01 ||
            burst[4] !== 8'h3F || burst[5] !== 8'h40 ||
            burst[6] !== 8'hFF || burst[7] !== 8'h00 ||
            burst[8] !== 8'h01 || burst[9] !== 8'h2C ||
            burst[10] !== 8'hFF) fail("burst offsets");
        if (burst[11] !== 8'h00 || burst[12] !== 8'h00 ||
            burst[13] !== 8'h00 || burst[14] !== 8'h00 ||
            burst[15] !== 8'h00 || burst[16] !== 8'h00 ||
            burst[17] !== 8'h00) fail("burst trailing low offsets");
        if (burst[18] !== 8'hE0 || burst[19] !== 8'h01) fail("burst hi bits");

        /* partial 200 B window: offsets 50 and 199 */
        arm(16'h4100, 16'd200, 8'h12, 8'h23);
        for (i = 0; i < 200; i = i + 1) begin
            busw_adv(16'h4100 + i[15:0], (i == 50 || i == 199) ? 8'h0A : 8'h61);
            if (i == 198) begin
                check_flags(8'h00, "partial early flags");
                check_zero_index("partial-masked");
            end
        end
        check_complete_count(5'd2, "partial count");
        portr(R_LINE_LO0, b); check_eq(b, 8'h32, "partial offset 50");
        portr(R_LINE_LO0 + 7'd1, b); check_eq(b, 8'hC7, "partial offset 199");
        portr(R_LINE_HI0, b); check_eq(b, 8'h00, "partial hi0");
        portr(R_LINE_HI1, b); check_eq(b, 8'h00, "partial hi1");

        /* zero-newline window is a valid empty index */
        arm(16'h4200, 16'd16, 8'h13, 8'h24);
        for (i = 0; i < 16; i = i + 1) busw_adv(16'h4200 + i[15:0], 8'h41);
        check_complete_count(5'd0, "empty count");
        check_zero_index("empty offsets");

        /* dense overflow: 32 LFs, offsets refused, NL reducer exact */
        arm(16'h4300, 16'd32, 8'h14, 8'h25);
        for (i = 0; i < 32; i = i + 1) busw_adv(16'h4300 + i[15:0], 8'h0A);
        check_eq(nl_count[7:0], 8'd32, "overflow nl");
        portr(R_LINE_FLAGS, b); check_eq(b, 8'h01, "overflow flags");
        check_zero_index("overflow-masked");
        if ((status & (ST_ARMED | ST_VALID | ST_READY)) !==
            (ST_ARMED | ST_VALID | ST_READY)) fail("overflow broke status");

        /* >512 B: UNSUPPORTED, reducer exact */
        arm(16'h4400, 16'd513, 8'h15, 8'h26);
        for (i = 0; i < 513; i = i + 1) begin
            busw_adv(16'h4400 + i[15:0],
                     (i == 0 || i == 512) ? 8'h0A : 8'h20);
        end
        check_eq(nl_count[7:0], 8'd2, "unsupported nl");
        portr(R_LINE_FLAGS, b); check_eq(b, 8'h02, "unsupported flags");
        check_zero_index("unsupported-masked");

        /* chain continuation resets per-window index and re-supports 512 */
        arm(16'h4000, 16'd4, 8'h20, 8'h30);
        busw_adv(16'h4000, 8'h0A);
        busw_adv(16'h4001, 8'h41);
        busw_adv(16'h4002, 8'h0A);
        busw_adv(16'h4003, 8'h42);
        check_complete_count(5'd2, "chain block1");
        portw(R_CTRL, 8'h04); /* ARM_CONTINUE same window */
        check_flags(8'h00, "chain continue flags");
        check_zero_index("chain continue cleared");
        busw_adv(16'h4000, 8'h41);
        busw_adv(16'h4001, 8'h0A);
        busw_adv(16'h4002, 8'h41);
        busw_adv(16'h4003, 8'h0A);
        check_complete_count(5'd2, "chain block2");
        portr(R_LINE_LO0, b); check_eq(b, 8'h01, "chain offset0");
        portr(R_LINE_LO0 + 7'd1, b); check_eq(b, 8'h03, "chain offset1");
        check_eq(nl_count[7:0], 8'd4, "chain cumulative nl");

        /* stale GEN clears and masks */
        arm(16'h4000, 16'd4, 8'h21, 8'h31);
        busw_adv(16'h4000, 8'h0A);
        busw_adv(16'h4001, 8'h41);
        busw_adv(16'h4002, 8'h0A);
        busw_adv(16'h4003, 8'h41);
        check_complete_count(5'd2, "stale positive");
        portw(R_GEN, 8'h22);
        check_flags(8'h00, "stale flags");
        check_zero_index("stale-masked");
        if ((status & ST_VALID) != 8'h00) fail("stale valid");

        /* post-commit overwrite clears */
        arm(16'h4000, 16'd2, 8'h22, 8'h32);
        busw_adv(16'h4000, 8'h0A);
        busw_adv(16'h4001, 8'h0A);
        check_complete_count(5'd2, "overwrite positive");
        busw_adv(16'h4000, 8'h41);
        check_eq(errcode, ERR_OVER, "overwrite errcode");
        check_flags(8'h00, "overwrite flags");
        check_zero_index("overwrite-masked");

        /* hole/sequence fault clears */
        arm(16'h4000, 16'd4, 8'h23, 8'h33);
        busw_adv(16'h4000, 8'h0A);
        busw_adv(16'h4002, 8'h0A);
        check_eq(errcode, ERR_SEQ, "seq errcode");
        check_flags(8'h00, "seq flags");
        check_zero_index("seq-masked");

        /* unknown bank at ARM */
        portw(R_BANK, 8'hFF);
        arm(16'h4000, 16'd4, 8'h24, 8'h34);
        check_eq(errcode, ERR_BANK, "unknown bank errcode");
        check_flags(8'h00, "unknown-bank flags");
        check_zero_index("unknown-bank-masked");
        portw(R_BANK, 8'h00);

        /* bank switch mid-stream */
        arm(16'h4000, 16'd4, 8'h25, 8'h35);
        busw_adv(16'h4000, 8'h0A);
        portw(R_BANK, 8'h01);
        check_eq(errcode, ERR_BANK, "bank switch errcode");
        check_flags(8'h00, "bank-switch flags");
        check_zero_index("bank-switch-masked");
        portw(R_BANK, 8'h00);

        /* FIFO overflow clears */
        arm(16'h4000, 16'd32, 8'h26, 8'h36);
        for (i = 0; i < 17; i = i + 1) begin
            @(negedge clk);
            bus_we = 1'b1; bus_addr = 16'h4000 + i[15:0];
            bus_wdata = (i == 0) ? 8'h0A : 8'h41;
            @(posedge clk);
        end
        @(negedge clk); bus_we = 1'b0;
        check_eq(errcode, ERR_FIFO, "fifo errcode");
        check_flags(8'h00, "fifo flags");
        check_zero_index("fifo-masked");

        /* DISARM clears and masks */
        arm(16'h4000, 16'd2, 8'h27, 8'h37);
        busw_adv(16'h4000, 8'h0A);
        busw_adv(16'h4001, 8'h0A);
        check_complete_count(5'd2, "disarm positive");
        portw(R_CTRL, 8'h02);
        check_flags(8'h00, "disarm flags");
        check_zero_index("disarm-masked");
        if ((status & ST_ARMED) != 8'h00) fail("disarm armed");

        /* reset mid-stream clears everything; rearm recovers */
        arm(16'h4000, 16'd4, 8'h28, 8'h38);
        busw_adv(16'h4000, 8'h0A);
        @(negedge clk); reset_n = 1'b0;
        @(posedge clk); @(posedge clk);
        @(negedge clk); reset_n = 1'b1;
        @(posedge clk); @(negedge clk);
        portr(R_LINE_CAPS, b); check_eq(b, 8'h41, "reset caps");
        check_flags(8'h00, "reset-midstream flags");
        check_zero_index("reset-midstream");
        arm(16'h4000, 16'd4, 8'h29, 8'h39);
        busw_adv(16'h4000, 8'h41);
        busw_adv(16'h4001, 8'h0A);
        busw_adv(16'h4002, 8'h0A);
        busw_adv(16'h4003, 8'h41);
        check_complete_count(5'd2, "rearm after reset");
        portr(R_LINE_LO0, b); check_eq(b, 8'h01, "rearm offset0");
        portr(R_LINE_LO0 + 7'd1, b); check_eq(b, 8'h02, "rearm offset1");

        /* commit-edge capture/prefetch forwarding: final LF at offset 43
         * drains while EXT_IDX is written to R_LINE_LO0 in the same cycle;
         * the prefetched low byte must be 0x2B, not stale mem[0]. */
        arm(16'h4500, 16'd44, 8'h2A, 8'h3A);
        for (i = 0; i < 43; i = i + 1) busw_adv(16'h4500 + i[15:0], 8'h41);
        @(negedge clk);
        bus_we = 1'b1; bus_addr = 16'h452B; bus_wdata = 8'h0A;
        @(posedge clk);
        @(negedge clk);
        bus_we = 1'b0; snoop_adv = 1'b1;
        sel = 1'b1; we = 1'b1; off = EXT_IDX;
        wdata = {1'b0, R_LINE_LO0};
        @(posedge clk);
        @(negedge clk);
        snoop_adv = 1'b0;
        sel = 1'b1; we = 1'b0; off = EXT_DATA;
        #1 b = rdata;
        check_eq(b, 8'h2B, "commit-edge line_lo0 forwarding");
        @(posedge clk);
        @(negedge clk);
        sel = 1'b0; we = 1'b0;
        check_complete_count(5'd1, "forward count");
        portr(R_LINE_HI0, b); check_eq(b, 8'h00, "forward hi0");

        if (fails == 0) begin
            $display("proactive-line-index-rtl: PASS (%0d checks)", checks);
        end else begin
            $display("proactive-line-index-rtl: FAIL (%0d failures, %0d checks)",
                     fails, checks);
            $fatal(1);
        end
        $finish;
    end
endmodule
`default_nettype wire

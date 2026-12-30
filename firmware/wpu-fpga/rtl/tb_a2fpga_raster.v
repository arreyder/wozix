/*
 * tb_a2fpga_raster.v — A2-4116 / A2-4210 testbench for a2fpga_raster.v.
 * NON-DEPLOYABLE simulation only.
 *
 *   +prog=<file>  command program from test/raster_ref.c (gen; 8-byte ops)
 *   +dump=<file>  front-buffer dumps (one 280-char row per line)
 *
 * Config 2 default DUT: 280x192 1-bpp double-buffered, 36-byte stride,
 * 4 x 2,048 B banks/buffer (8 SDPB BSRAMs), Discovery v2 CAP_ABI=0x02.
 * Directed checks: reset state / ID / CAPS, Discovery v2 indexed table
 * (0x9 CAP_SEL, 0xA CAP_DATA RO, 0xB-0xE fixed fields), mapped data_oe
 * and fail-closed 0xF, CLEAR cycle count 6,912, 9-bit X lines through
 * CTRL[5:4] (x=0..279, y=0..191), rejected x>=280 / y>=192, OVERLAY_ENABLE=0
 * bypass, busy/swap-pending rejection, tear-free swap, soft reset/mid-draw
 * abort, RTL-03 stolen-cycle scanout coherence and RTL-04 COLOR latching.
 * A second legacy-parameter DUT (128x120, stride 16, 1 bank/buffer, 2
 * BSRAMs, RING_AW=9) checks that FB_* overrides preserve the old geometry
 * and bounds.  Then the 3-frame program is executed over the bus and every
 * DUMP reads the front buffer through the scanout port.
 * Exit: "TB_RASTER PASS" / "TB_RASTER FAIL n".
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_raster;
    reg clk = 1'b0;
    always #9.259 clk = ~clk;     /* ~54 MHz */

    reg        reset_n = 1'b0;
    reg        sel = 1'b0, we = 1'b0;
    reg  [3:0] off = 4'd0;
    reg  [7:0] wdata = 8'd0;
    wire [7:0] rdata;
    wire       data_oe;
    reg  [8:0] scan_x = 9'd0;
    reg  [7:0] scan_y = 8'd0;
    reg        scan_vblank = 1'b0;
    wire       overlay_active, overlay_pixel, busy, front_buf;
    wire [3:0] overlay_color;

    a2fpga_raster dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .data_oe(data_oe),
        .scan_x(scan_x), .scan_y(scan_y), .scan_vblank(scan_vblank),
        .overlay_active(overlay_active), .overlay_pixel(overlay_pixel),
        .overlay_color(overlay_color), .busy(busy), .front_buf(front_buf));

    /* Legacy-parameter DUT (proves FB_* overrides preserve 128x120). */
    reg        l_sel = 1'b0, l_we = 1'b0;
    reg  [3:0] l_off = 4'd0;
    reg  [7:0] l_wdata = 8'd0;
    wire [7:0] l_rdata;
    wire       l_oe, l_act, l_pix, l_busy, l_front;
    wire [3:0] l_color;
    reg  [8:0] l_scan_x = 9'd0;
    reg  [7:0] l_scan_y = 8'd0;
    reg        l_vblank = 1'b0;
    a2fpga_raster #(
        .FB_W(128), .FB_H(120), .FB_STRIDE(16), .FB_BANKS(1),
        .RING_AW(9), .TARGET_CLASS(1)
    ) dut_legacy (
        .clk(clk), .reset_n(reset_n), .sel(l_sel), .off(l_off),
        .we(l_we), .wdata(l_wdata), .rdata(l_rdata), .data_oe(l_oe),
        .scan_x(l_scan_x), .scan_y(l_scan_y), .scan_vblank(l_vblank),
        .overlay_active(l_act), .overlay_pixel(l_pix),
        .overlay_color(l_color), .busy(l_busy), .front_buf(l_front));

    integer fails = 0;
    integer cyc = 0;
    integer busy_cyc = 0;
    integer l_busy_cyc = 0;
    always @(posedge clk) begin
        cyc = cyc + 1;
        if (busy) busy_cyc = busy_cyc + 1;
        if (l_busy) l_busy_cyc = l_busy_cyc + 1;
    end

    task check(input cond, input [8*120-1:0] msg);
        begin
            if (!cond) begin
                fails = fails + 1;
                $display("FAIL: %0s", msg);
            end
        end
    endtask

    task wr(input [3:0] o, input [7:0] d);
        begin
            @(negedge clk); sel = 1'b1; we = 1'b1; off = o; wdata = d;
            @(negedge clk); sel = 1'b0; we = 1'b0;
        end
    endtask

    task rd(input [3:0] o, output [7:0] d, output oe);
        begin
            @(negedge clk); sel = 1'b1; we = 1'b0; off = o;
            #1; d = rdata; oe = data_oe;
            @(negedge clk); sel = 1'b0;
        end
    endtask

    task l_wr(input [3:0] o, input [7:0] d);
        begin
            @(negedge clk); l_sel = 1'b1; l_we = 1'b1; l_off = o; l_wdata = d;
            @(negedge clk); l_sel = 1'b0; l_we = 1'b0;
        end
    endtask

    task l_rd(input [3:0] o, output [7:0] d, output oe);
        begin
            @(negedge clk); l_sel = 1'b1; l_we = 1'b0; l_off = o;
            #1; d = l_rdata; oe = l_oe;
            @(negedge clk); l_sel = 1'b0;
        end
    endtask

    task wait_idle;
        integer g;
        begin
            g = 0;
            while (busy && g < 100000) begin @(posedge clk); g = g + 1; end
            @(posedge clk); @(posedge clk);  /* final RMW write lands */
            check(g < 100000, "engine hang (BUSY stuck)");
        end
    endtask

    task l_wait_idle;
        integer g;
        begin
            g = 0;
            while (l_busy && g < 100000) begin @(posedge clk); g = g + 1; end
            @(posedge clk); @(posedge clk);
            check(g < 100000, "legacy engine hang");
        end
    endtask

    task vblank_pulse;
        begin
            @(negedge clk); scan_vblank = 1'b1;
            repeat (3) @(negedge clk);
            scan_vblank = 1'b0;
            @(negedge clk);
        end
    endtask

    task l_vblank_pulse;
        begin
            @(negedge clk); l_vblank = 1'b1;
            repeat (3) @(negedge clk);
            l_vblank = 1'b0;
            @(negedge clk);
        end
    endtask

    /* Scan one pixel of the front buffer through the scanout port. */
    task scan(input [8:0] x, input [7:0] y, output act, output pix);
        begin
            @(negedge clk); scan_x = x; scan_y = y;
            @(negedge clk); @(negedge clk);
            act = overlay_active; pix = overlay_pixel;
        end
    endtask

    task l_scan(input [8:0] x, input [7:0] y, output act, output pix);
        begin
            @(negedge clk); l_scan_x = x; l_scan_y = y;
            @(negedge clk); @(negedge clk);
            act = l_act; pix = l_pix;
        end
    endtask

    task start_line(input [8:0] x0, input [7:0] y0,
                    input [8:0] x1, input [7:0] y1,
                    input [7:0] color);
        reg [7:0] ctrl;
        begin
            wr(4'h4, x0[7:0]); wr(4'h5, y0);
            wr(4'h6, x1[7:0]); wr(4'h7, y1);
            wr(4'h8, color);
            ctrl = 8'h0A;
            if (x0[8]) ctrl = ctrl | 8'h10;
            if (x1[8]) ctrl = ctrl | 8'h20;
            wr(4'h0, ctrl);
        end
    endtask

    task line(input [8:0] x0, input [7:0] y0,
              input [8:0] x1, input [7:0] y1,
              input [7:0] color);
        begin
            start_line(x0, y0, x1, y1, color);
            wait_idle;
        end
    endtask

    reg [7:0] cd;
    reg       coe;
    task check_cap(input [7:0] idx, input [7:0] exp);
        begin
            wr(4'h9, idx);
            rd(4'h9, cd, coe); check(coe && cd == idx, "CAP_SEL readback");
            rd(4'hA, cd, coe); check(coe && cd == exp, "CAP_DATA indexed value");
        end
    endtask

    reg [7:0] d; reg oe, act, pix;
    reg [63:0] prog [0:2047];
    integer pc, i, x, y, fd, mark_start [0:3], lit, n_act;
    integer clear_delta, lclear_delta;
    reg [8*256-1:0] progf, dumpf;
    reg ovl;
    integer bx, by, bp, pat_i, ci;
    reg stolen_q, cur_out, cur_act, last_out, last_act, out_m1, out_m2,
        act_m1, act_m2;

    /* Front pattern used by the busy-scanout check (RTL-03). */
    function pat;
        input [8:0] px;
        begin
            pat = (px[0] == 1'b0);   /* vertical stripes: lit iff x even */
        end
    endfunction

    initial begin
        if (!$value$plusargs("prog=%s", progf)) begin
            $display("TB_RASTER FAIL missing +prog"); $finish;
        end
        if (!$value$plusargs("dump=%s", dumpf)) begin
            $display("TB_RASTER FAIL missing +dump"); $finish;
        end
        for (i = 0; i < 2048; i = i + 1) prog[i] = 64'h0;
        $readmemh(progf, prog);
        repeat (4) @(posedge clk);
        reset_n = 1'b1;
        repeat (2) @(posedge clk);

        /* ---- reset state, ID/CAPS, mapped vs fail-closed offsets ---- */
        rd(4'h2, d, oe); check(d == 8'h52 && oe, "ID");
        rd(4'h3, d, oe); check(d == 8'h07 && oe, "CAPS");
        rd(4'h1, d, oe); check(d == 8'h00, "reset STATUS (idle, front=0, overlay off)");
        rd(4'h0, d, oe); check(d == 8'h00, "reset CTRL (OVERLAY_ENABLE=0)");
        rd(4'hF, d, oe); check(d == 8'h00 && !oe, "0xF unmapped fail-closed");
        wr(4'hF, 8'hAA);
        rd(4'h4, d, oe); check(d == 8'h00, "0xF write does not alias X0");

        /* ---- Discovery v2 table (CAP_ABI=0x02, Config 2) ---- */
        rd(4'hB, d, oe); check(d == 8'h02 && oe, "CAP_ABI direct = 0x02");
        rd(4'hC, d, oe); check(d == 8'h01 && oe, "TARGET_CLASS = 0x01 A2N20V2");
        rd(4'hD, d, oe); check(d == 8'd10 && oe, "RING_AW = 10");
        rd(4'hE, d, oe); check(d == 8'h01 && oe, "FB_FORMAT = 1bpp");
        check_cap(8'h00, 8'h02);         /* ABI */
        check_cap(8'h01, 8'h01);         /* TARGET_CLASS */
        check_cap(8'h02, 8'h18);         /* FB_WIDTH_LO 280 = 0x118 */
        check_cap(8'h03, 8'h01);         /* FB_WIDTH_HI */
        check_cap(8'h04, 8'hC0);         /* FB_HEIGHT_LO 192 = 0x0C0 */
        check_cap(8'h05, 8'h00);         /* FB_HEIGHT_HI */
        check_cap(8'h06, 8'h01);         /* FB_BPP */
        check_cap(8'h07, 8'h01);         /* FB_FLAGS b0 DOUBLE_BUF */
        check_cap(8'h08, 8'd10);         /* RING_AW */
        check_cap(8'h09, 8'h01);         /* FEATURE_LO LINE_RASTER */
        check_cap(8'h0A, 8'h00);         /* FEATURE_HI */
        check_cap(8'h0B, 8'h57);         /* 'W' */
        check_cap(8'h0C, 8'h50);         /* 'P' */
        check_cap(8'h0D, 8'h0F);         /* FB_FLAGS */
        check_cap(8'h0E, 8'h24);         /* FB_STRIDE_LO 36 */
        check_cap(8'h0F, 8'h00);         /* FB_STRIDE_HI */
        check_cap(8'h10, 8'h01);         /* MODE_CAPS_LO bit0 280x192x1 */
        check_cap(8'h11, 8'h00);         /* MODE_CAPS_HI */
        /* CAP_DATA is read-only, fixed fields ignore writes, CAP_SEL fails closed */
        wr(4'h9, 8'h02); rd(4'hA, d, oe); check(d == 8'h18 && oe, "FB_WIDTH readback");
        wr(4'hA, 8'hAA); rd(4'hA, d, oe); check(d == 8'h18 && oe, "CAP_DATA write ignored");
        wr(4'hB, 8'h55); rd(4'hB, d, oe); check(d == 8'h02, "CAP_ABI RO");
        wr(4'hC, 8'h55); rd(4'hC, d, oe); check(d == 8'h01, "TARGET_CLASS RO");
        wr(4'hD, 8'h55); rd(4'hD, d, oe); check(d == 8'd10, "RING_AW RO");
        wr(4'hE, 8'h55); rd(4'hE, d, oe); check(d == 8'h01, "FB_FORMAT RO");
        wr(4'h9, 8'h11); wr(4'h9, 8'h12);
        rd(4'h9, d, oe); check(oe && d == 8'h11, "CAP_SEL out-of-range write ignored");
        wr(4'h9, 8'hFF);
        rd(4'h9, d, oe); check(oe && d == 8'h11, "CAP_SEL 0xFF ignored");

        /* ---- CLEAR: 36*192 = 6,912 bytes = 6,912 clk BUSY ---- */
        clear_delta = busy_cyc;
        wr(4'h0, 8'h09); wait_idle;            /* CLEAR back (buf 1), overlay on */
        clear_delta = busy_cyc - clear_delta;
        check(clear_delta == 6912, "Config2 CLEAR is exactly 6,912 BUSY cycles");
        $display("config2_clear_cycles=%0d", clear_delta);

        /* ---- full-width / 9-bit X lines and bounds ---- */
        line(9'd128, 8'd10, 9'd279, 8'd10, 8'h01);  /* x>=128, CTRL[5]=1 */
        line(9'd0, 8'd0, 9'd279, 8'd191, 8'h01);    /* full diagonal both bits */
        line(9'd279, 8'd0, 9'd0, 8'd191, 8'h01);    /* anti-diagonal */
        line(9'd279, 8'd191, 9'd279, 8'd191, 8'h01);
        wr(4'h0, 8'h0C); vblank_pulse;         /* SWAP: lit frame now front */
        check(front_buf == 1'b1, "swap on vblank flips front buffer");
        scan(9'd127, 8'd10, act, pix); check(act && !pix, "x=127 dark beside high-X line");
        scan(9'd128, 8'd10, act, pix); check(act && pix, "9-bit X line x=128 lit");
        scan(9'd200, 8'd10, act, pix); check(act && pix, "9-bit X line x=200 lit");
        scan(9'd279, 8'd10, act, pix); check(act && pix, "9-bit X line x=279 lit");
        scan(9'd0, 8'd0, act, pix); check(act && pix, "diagonal (0,0)");
        scan(9'd279, 8'd191, act, pix); check(act && pix, "diagonal (279,191)");
        scan(9'd279, 8'd0, act, pix); check(act && pix, "anti-diagonal (279,0)");
        scan(9'd0, 8'd191, act, pix); check(act && pix, "anti-diagonal (0,191)");
        scan(9'd279, 8'd191, act, pix); check(act && pix, "single pixel (279,191)");

        /* ---- OVERLAY_ENABLE=0 bypass with lit pixels ---- */
        wr(4'h0, 8'h00);                       /* overlay off */
        n_act = 0;
        for (y = 0; y < 200; y = y + 1)
            for (x = 0; x < 280; x = x + 11) begin
                scan(x[8:0], y[7:0], act, pix);
                if (act || pix) n_act = n_act + 1;
            end
        check(n_act == 0, "OVERLAY_ENABLE=0 must keep overlay_active/pixel 0");
        wr(4'h0, 8'h08);                       /* enable overlay */
        scan(9'd200, 8'd10, act, pix);
        check(act && pix, "overlay on: lit pixel visible");
        scan(9'd201, 8'd11, act, pix);
        check(act && !pix, "overlay on: dark pixel");
        scan(9'd0, 8'd192, act, pix); check(!act, "y >= 192 never active");
        scan(9'd280, 8'd0, act, pix); check(!act, "x >= 280 never active");

        /* ---- busy / swap-pending rejection ---- */
        wr(4'h0, 8'h09);                       /* CLEAR (6,912 clk) */
        wr(4'h0, 8'h0A);                       /* DRAW while busy -> ERR */
        rd(4'h1, d, oe); check(d[5] && d[0], "command while BUSY rejected (ERR)");
        wait_idle;
        wr(4'h0, 8'h0C);                       /* SWAP pending */
        wr(4'h0, 8'h09);                       /* CLEAR while pending -> ERR */
        rd(4'h1, d, oe); check(d[5] && d[3] && !d[0], "command while SWAP_PENDING rejected");
        vblank_pulse;
        rd(4'h1, d, oe); check(!d[3], "swap completed on vblank");

        /* ---- tear-free swap ---- */
        wr(4'h0, 8'h09); wait_idle;            /* clear back */
        line(9'd20, 8'd20, 9'd20, 8'd20, 8'h01);
        scan(9'd20, 8'd20, act, pix);
        check(act && !pix, "back-buffer draw invisible before swap");
        wr(4'h0, 8'h0C);                       /* SWAP_ON_VBLANK, vblank low */
        repeat (50) @(negedge clk);
        scan(9'd20, 8'd20, act, pix);
        check(!pix, "no swap before vblank rises (no tearing)");
        vblank_pulse;
        scan(9'd20, 8'd20, act, pix);
        check(act && pix, "new frame visible after vblank edge");

        /* soft RESET: overlay off, front 0, framebuffer untouched */
        wr(4'h0, 8'h80);
        rd(4'h0, d, oe); check(d == 8'h00, "soft reset clears OVERLAY_ENABLE");
        rd(4'h1, d, oe); check(d == 8'h00, "soft reset STATUS");

        /* ---- soft RESET during a DRAW_LINE must abort it (RTL-01) ---- */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back (buf 1) */
        line(9'd0, 8'd60, 9'd279, 8'd60, 8'h01); /* lit row 60 in back */
        wr(4'h0, 8'h0C); vblank_pulse;           /* row 60 now front */
        scan(9'd140, 8'd60, act, pix);
        check(act && pix, "pre-reset lit row visible");
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);        /* front back to buf 0 */
        wr(4'h0, 8'h09); wait_idle;              /* clear back (buf 1) */
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd23); wr(4'h7, 8'd60);        /* x1=279: low 0x17 */
        wr(4'h8, 8'h00);                         /* erase line */
        wr(4'h0, 8'h2A);                         /* DRAW_LINE | X1[8] | overlay */
        repeat (8) @(negedge clk);
        wr(4'h0, 8'h80);                         /* RESET mid-draw */
        rd(4'h1, d, oe);
        check(!d[0], "soft reset during DRAW_LINE: BUSY=0");
        repeat (600) @(negedge clk);             /* > remaining line time */
        rd(4'h1, d, oe);
        check(!d[0], "reset-aborted line stays idle");
        wr(4'h0, 8'h08);                         /* overlay on (front=0) */
        wr(4'h0, 8'h0C); vblank_pulse;           /* front becomes buf 1 */
        for (x = 0; x < 280; x = x + 1) begin
            scan(x[8:0], 8'd60, act, pix);
            check(act && !pix, "reset-aborted erase line wrote no lit pixels");
        end

        /* ---- coordinates >= 280 / >= 192 rejected, no alias (RTL-02) ---- */
        /* x0 = 280: low=0x18 + CTRL[4]=1 */
        wr(4'h4, 8'h18); wr(4'h5, 8'd40); wr(4'h6, 8'd40); wr(4'h7, 8'd40);
        wr(4'h8, 8'h01); wr(4'h0, 8'h1A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "x0=280 rejected (ERR, not BUSY)");
        rd(4'h4, d, oe); check(d == 8'h18, "X0 readback keeps low byte 0x18");
        /* x1 = 511: low=0xFF + CTRL[5]=1 */
        wr(4'h4, 8'd40); wr(4'h6, 8'hFF); wr(4'h0, 8'h2A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "x1=511 rejected (ERR, not BUSY)");
        /* x0 = 128 with CTRL[4]=0 must now be accepted */
        wr(4'h4, 8'h80); wr(4'h6, 8'h80); wr(4'h0, 8'h0A);
        check(busy, "x0=128 accepted for Config2 width 280");
        wait_idle;
        /* y0 = 192 rejected; y1 = 191 accepted; y1 = 246 rejected */
        wr(4'h4, 8'd40); wr(4'h5, 8'd192); wr(4'h6, 8'd40); wr(4'h7, 8'd40);
        wr(4'h0, 8'h0A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "y0=192 rejected (ERR, not BUSY)");
        wr(4'h5, 8'd40); wr(4'h7, 8'd191); wr(4'h0, 8'h0A);
        check(busy, "y1=191 accepted for Config2 height 192");
        wait_idle;
        wr(4'h7, 8'hF6); wr(4'h0, 8'h0A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "y1=246 rejected (ERR, not BUSY)");
        wr(4'h5, 8'd40); wr(4'h7, 8'd40);

        /* ---- scanout during DRAW_LINE BUSY must stay coherent (RTL-03) ----
         * Front pattern: vertical stripes, lit iff x is even.  Adjacent
         * pixels always differ, so pairing the held byte with the current
         * bit flips the pixel on every stolen cycle, at byte and row
         * crossings alike.  Present a new coordinate every clock across
         * byte (7->8, 255->256) and row boundaries while BUSY=1. */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back */
        for (pat_i = 0; pat_i < 280; pat_i = pat_i + 2)
            line(pat_i[8:0], 8'd0, pat_i[8:0], 8'd191, 8'h01);
        wr(4'h0, 8'h0C); vblank_pulse;           /* pattern now front */
        scan(9'd254, 8'd0, act, pix);  check(act && pix,  "busy-scan pattern (254,0) lit");
        scan(9'd255, 8'd0, act, pix);  check(act && !pix, "busy-scan pattern (255,0) dark");
        scan(9'd256, 8'd0, act, pix);  check(act && pix,  "busy-scan pattern (256,0) lit");
        scan(9'd257, 8'd0, act, pix);  check(act && !pix, "busy-scan pattern (257,0) dark");
        scan(9'd279, 8'd191, act, pix); check(act && !pix, "busy-scan pattern (279,191) dark");
        scan(9'd278, 8'd191, act, pix); check(act && pix,  "busy-scan pattern (278,191) lit");
        /* flush the scanout pipeline on a known lit pixel (0,0) */
        @(negedge clk); scan_x = 9'd0; scan_y = 8'd0;
        repeat (5) @(negedge clk);
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd23); wr(4'h7, 8'd60);        /* x1=279 */
        wr(4'h8, 8'h01); wr(4'h0, 8'h2A);         /* long DRAW_LINE, back buf */
        check(busy, "busy-scan line is drawing");
        bx = 7; by = 0;
        last_out = 1'b1; last_act = 1'b1;         /* flushed (0,0) pixel */
        out_m1 = 1'b1; out_m2 = 1'b1; act_m1 = 1'b1; act_m2 = 1'b1;
        for (bp = 0; bp < 700; bp = bp + 1) begin
            @(negedge clk);
            check(overlay_active == act_m2, "busy scanout active coherent");
            check(overlay_pixel == out_m2, "busy scanout pixel coherent");
            stolen_q = dut.eng_rd;
            scan_x = bx[8:0]; scan_y = by[7:0];
            cur_out = stolen_q ? last_out :
                      ((by < 192) ? pat(bx[8:0]) : 1'b0);
            cur_act = stolen_q ? last_act : (by < 192);
            out_m2 = out_m1; act_m2 = act_m1;
            out_m1 = cur_out; act_m1 = cur_act;
            last_out = cur_out; last_act = cur_act;
            bx = bx + 1;
            if (bx == 280) begin bx = 0; by = by + 1; if (by == 192) by = 0; end
        end
        wait_idle;

        /* ---- COLOR latched at DRAW_LINE accept (RTL-04) ---- */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back */
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd23); wr(4'h7, 8'd60);        /* x1=279 */
        wr(4'h8, 8'h01); wr(4'h0, 8'h2A);         /* lit line, back buf */
        check(busy, "color-latch lit line is drawing");
        repeat (4) @(negedge clk);
        wr(4'h8, 8'h00);                         /* invert COLOR during BUSY */
        check(busy, "color flip to erase lands during BUSY");
        wait_idle;
        wr(4'h0, 8'h0C); vblank_pulse;           /* line now front */
        for (ci = 0; ci < 280; ci = ci + 1) begin
            scan(ci[8:0], 8'd60, act, pix);
            check(act && pix, "COLOR latched at accept: lit line kept");
        end
        /* reverse: pre-lit back line erased, b0 flipped back mid-line */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back */
        line(9'd0, 8'd60, 9'd279, 8'd60, 8'h01); /* pre-lit back line */
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd23); wr(4'h7, 8'd60);
        wr(4'h8, 8'h00); wr(4'h0, 8'h2A);         /* erase line, back buf */
        check(busy, "color-latch erase line is drawing");
        repeat (4) @(negedge clk);
        wr(4'h8, 8'h01);                         /* invert COLOR during BUSY */
        check(busy, "color flip to lit lands during BUSY");
        wait_idle;
        wr(4'h0, 8'h0C); vblank_pulse;
        for (ci = 0; ci < 280; ci = ci + 1) begin
            scan(ci[8:0], 8'd60, act, pix);
            check(act && !pix, "COLOR latched at accept: erase line kept");
        end

        /* ---- program from the C reference ---- */
        wr(4'h0, 8'h80);
        wr(4'h0, 8'h08);
        ovl = 1'b1;
        fd = $fopen(dumpf, "w");
        pc = 0;
        while (prog[pc][63:56] != 8'h00 && pc < 2048) begin
            case (prog[pc][63:56])
                8'h01: begin wr(4'h0, 8'h09); wait_idle; end
                8'h02: line({prog[pc][8], prog[pc][55:48]},
                            prog[pc][47:40],
                            {prog[pc][9], prog[pc][39:32]},
                            prog[pc][31:24],
                            prog[pc][23:16]);
                8'h03: begin
                    wr(4'h0, 8'h0C); vblank_pulse;
                    rd(4'h1, d, oe); check(!d[3], "program swap completed");
                end
                8'h04: begin
                    lit = 0;
                    for (y = 0; y < 192; y = y + 1) begin
                        for (x = 0; x < 280; x = x + 1) begin
                            scan(x[8:0], y[7:0], act, pix);
                            check(act, "overlay active inside 280x192");
                            $fwrite(fd, "%0d", pix);
                            lit = lit + pix;
                        end
                        $fwrite(fd, "\n");
                    end
                    $display("dump: lit=%0d", lit);
                end
                8'h05: mark_start[prog[pc][55:48]] = busy_cyc;
                8'h06: begin
                    case (prog[pc][55:48])
                        8'd0: begin
                            $display("clear_cycles=%0d", busy_cyc - mark_start[0]);
                            check(busy_cyc - mark_start[0] == 6912,
                                  "program CLEAR cycles == 6912");
                        end
                        8'd1: $display("cube_12_edges_cycles=%0d",
                                       busy_cyc - mark_start[1]);
                        8'd2: $display("mesh64_128_edges_cycles=%0d",
                                       busy_cyc - mark_start[2]);
                        default: ;
                    endcase
                end
                8'h07: begin
                    rd(4'h1, d, oe);
                    check(d[5] && !d[0], "out-of-bounds line rejected (ERR, not BUSY)");
                end
                default: check(1'b0, "bad program op");
            endcase
            pc = pc + 1;
        end
        $fclose(fd);

        /* ---- legacy 128x120 parameterization check ---- */
        l_wr(4'h9, 8'h02); l_rd(4'hA, d, oe);
        check(oe && d == 8'd128, "legacy CAP FB_WIDTH_LO=128");
        l_wr(4'h9, 8'h03); l_rd(4'hA, d, oe);
        check(oe && d == 8'd0, "legacy CAP FB_WIDTH_HI=0");
        l_wr(4'h9, 8'h04); l_rd(4'hA, d, oe);
        check(oe && d == 8'd120, "legacy CAP FB_HEIGHT_LO=120");
        l_wr(4'h9, 8'h0E); l_rd(4'hA, d, oe);
        check(oe && d == 8'd16, "legacy CAP FB_STRIDE=16");
        l_wr(4'h9, 8'h08); l_rd(4'hA, d, oe);
        check(oe && d == 8'd9, "legacy CAP RING_AW=9");
        lclear_delta = l_busy_cyc;
        l_wr(4'h0, 8'h09); l_wait_idle;
        lclear_delta = l_busy_cyc - lclear_delta;
        check(lclear_delta == 1920, "legacy CLEAR is 1,920 BUSY cycles");
        l_wr(4'h4, 8'd0); l_wr(4'h5, 8'd0); l_wr(4'h6, 8'd127); l_wr(4'h7, 8'd119);
        l_wr(4'h8, 8'h01); l_wr(4'h0, 8'h0A); l_wait_idle;
        l_wr(4'h0, 8'h0C); l_vblank_pulse;
        l_scan(9'd127, 8'd119, act, pix); check(act && pix, "legacy (127,119) lit");
        l_scan(9'd128, 8'd0, act, pix); check(!act, "legacy x=128 inactive");
        l_wr(4'h4, 8'h80); l_wr(4'h5, 8'd40); l_wr(4'h6, 8'd40); l_wr(4'h7, 8'd40);
        l_wr(4'h0, 8'h0A); l_rd(4'h1, d, oe);
        check(d[5] && !d[0], "legacy x0=128 rejected");
        l_wr(4'h4, 8'd40); l_wr(4'h5, 8'd40); l_wr(4'h6, 8'd40); l_wr(4'h7, 8'd192);
        l_wr(4'h0, 8'h0A); l_rd(4'h1, d, oe);
        check(d[5] && !d[0], "legacy y1=192 rejected");
        l_wr(4'h5, 8'd40); l_wr(4'h7, 8'd119); l_wr(4'h0, 8'h0A);
        check(l_busy, "legacy max coord accepted");
        l_wait_idle;

        if (fails == 0) $display("TB_RASTER PASS ops=%0d", pc);
        else $display("TB_RASTER FAIL %0d", fails);
        $finish;
    end
endmodule
`default_nettype wire

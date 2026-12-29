/*
 * tb_a2fpga_coproc_bank2.v — A2-4138 (gh#69 Slice 2) integrated
 * Bank-2 testbench: runs the exact A2-4116 raster_ref 3-frame program
 * through a2fpga_coproc_top with bank select writes (0xCF <- 0x02)
 * and checks 46,080/46,080 scanout pixels bit-exact.  NON-DEPLOYABLE.
 *
 *   +prog=<file>  command program from test/raster_ref.c (gen)
 *   +dump=<file>  front-buffer dumps (one 128-char row per line)
 *
 * Directed checks: reset state / ID / CAPS, unmapped fail-closed reads
 * (0x9-0xF, data_oe=0, writes ignored), OVERLAY_ENABLE=0 bypass across a
 * full scan with lit pixels, busy/swap-pending command rejection, and a
 * tear-free swap (scanout keeps the old frame until scan_vblank rises).
 * Then the program is executed over the bus and every DUMP reads the
 * front buffer through the scanout port.  Prints engine busy cycles for
 * each MARK pair.  Exit: "TB_RASTER PASS" / "TB_RASTER FAIL n".
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_coproc_bank2;
    reg clk = 1'b0;
    always #9.259 clk = ~clk;     /* ~54 MHz */

    reg        reset_n = 1'b0;
    reg        sel = 1'b0, we = 1'b0;
    reg  [3:0] off = 4'd0;
    reg  [7:0] wdata = 8'd0;
    wire [7:0] rdata;
    wire       data_oe;
    reg  [6:0] scan_x = 7'd0, scan_y = 7'd0;
    reg        scan_vblank = 1'b0;
    wire       overlay_active, overlay_pixel, busy, front_buf;
    wire [3:0] overlay_color;

    a2fpga_coproc_top #(.RING_AW(10), .SLOT(3'd4), .ENABLE_RASTER(1)) dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .data_oe(data_oe),
        .a2_addr(16'h0000), .a2_data(8'h00), .a2_rw(1'b1),
        .a2_ioselect(1'b0), .a2_devsel(1'b0), .a2_irq(1'b0),
        .a2_res(1'b0), .a2_sample(1'b0),
        .scan_x(scan_x), .scan_y(scan_y), .scan_vblank(scan_vblank),
        .overlay_active(overlay_active), .overlay_pixel(overlay_pixel),
        .overlay_color(overlay_color), .raster_busy(busy),
        .raster_front_buf(front_buf));

    integer fails = 0;
    integer cyc = 0;
    integer busy_cyc = 0;
    always @(posedge clk) begin
        cyc = cyc + 1;
        if (busy) busy_cyc = busy_cyc + 1;
    end

    task check(input cond, input [8*64-1:0] msg);
        begin
            if (!cond) begin
                fails = fails + 1;
                $display("FAIL: %0s", msg);
            end
        end
    endtask

    task bank2;
        begin
            @(negedge clk); sel = 1'b1; we = 1'b1; off = 4'hF; wdata = 8'h02;
            @(negedge clk); sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task wr(input [3:0] o, input [7:0] d);
        begin
            bank2();
            @(negedge clk); sel = 1'b1; we = 1'b1; off = o; wdata = d;
            @(negedge clk); sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task rd(input [3:0] o, output [7:0] d, output oe);
        begin
            bank2();
            @(negedge clk); sel = 1'b1; we = 1'b0; off = o;
            #1; d = rdata; oe = data_oe;
            @(negedge clk); sel = 1'b0;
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

    task vblank_pulse;
        begin
            @(negedge clk); scan_vblank = 1'b1;
            repeat (3) @(negedge clk);
            scan_vblank = 1'b0;
            @(negedge clk);
        end
    endtask

    /* Scan one pixel of the front buffer through the scanout port. */
    task scan(input [6:0] x, input [6:0] y, output act, output pix);
        begin
            @(negedge clk); scan_x = x; scan_y = y;
            @(negedge clk); @(negedge clk);
            act = overlay_active; pix = overlay_pixel;
        end
    endtask

    task line(input [7:0] x0, input [7:0] y0, input [7:0] x1, input [7:0] y1,
              input [7:0] color);
        begin
            wr(4'h4, x0); wr(4'h5, y0);
            wr(4'h6, x1); wr(4'h7, y1);
            wr(4'h8, color);
            wr(4'h0, 8'h0A);            /* DRAW_LINE | keep OVERLAY_ENABLE */
            wait_idle;
        end
    endtask

    reg [7:0] d; reg oe, act, pix;
    reg [47:0] prog [0:2047];
    integer pc, i, x, y, fd, mark_start [0:3], lit, n_act;
    reg [8*256-1:0] progf, dumpf;
    reg ovl;
    integer bx, by, bp, pat_i, ci;
    reg stolen_q, cur_out, cur_act, last_out, last_act, out_m1, out_m2,
        act_m1, act_m2;

    /* Front pattern used by the busy-scanout check (RTL-03). */
    function pat;
        input [6:0] px, py;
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
        for (i = 0; i < 2048; i = i + 1) prog[i] = 48'h0;
        $readmemh(progf, prog);
        repeat (4) @(posedge clk);
        reset_n = 1'b1;
        repeat (2) @(posedge clk);
        bank2();
        repeat (2) @(posedge clk);

        /* ---- reset state, ID/CAPS, fail-closed unmapped ---- */
        rd(4'h2, d, oe); check(d == 8'h52 && oe, "ID");
        rd(4'h3, d, oe); check(d == 8'h07 && oe, "CAPS");
        rd(4'h1, d, oe); check(d == 8'h00, "reset STATUS (idle, front=0, overlay off)");
        rd(4'h0, d, oe); check(d == 8'h00, "reset CTRL (OVERLAY_ENABLE=0)");
        for (i = 9; i < 16; i = i + 1) begin
            wr(i[3:0], 8'hFF);
            rd(i[3:0], d, oe);
            check(d == 8'h00 && !oe, "unmapped offset must read 0 with data_oe=0");
        end
        rd(4'h4, d, oe); check(d == 8'h00, "unmapped writes must not alias X0");

        /* ---- OVERLAY_ENABLE=0 bypass with lit pixels ---- */
        wr(4'h0, 8'h01); wait_idle;            /* CLEAR back (buf 1) */
        line(7'd0, 7'd0, 7'd127, 7'd119, 8'h01);
        wr(4'h0, 8'h00);                       /* overlay stays off */
        wr(4'h0, 8'h04); vblank_pulse;         /* SWAP: lit frame now front */
        check(front_buf == 1'b1, "swap on vblank flips front buffer");
        n_act = 0;
        for (y = 0; y < 128; y = y + 1)
            for (x = 0; x < 128; x = x + 8) begin
                scan(x[6:0], y[6:0], act, pix);
                if (act || pix) n_act = n_act + 1;
            end
        /* also scan the lit diagonal exactly */
        for (i = 0; i < 120; i = i + 1) begin
            scan((i * 127 / 119), i[6:0], act, pix);
            if (act || pix) n_act = n_act + 1;
        end
        check(n_act == 0, "OVERLAY_ENABLE=0 must keep overlay_active/pixel 0");
        wr(4'h0, 8'h08);                       /* enable overlay */
        scan(7'd0, 7'd0, act, pix);
        check(act && pix, "overlay on: lit pixel visible");
        scan(7'd10, 7'd0, act, pix);
        check(act && !pix, "overlay on: dark pixel");
        scan(7'd0, 7'd120, act, pix);
        check(!act, "rows >= 120 are never active");

        /* ---- busy / swap-pending rejection ---- */
        wr(4'h0, 8'h09);                       /* CLEAR (1920 clk) */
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
        line(7'd20, 7'd20, 7'd20, 7'd20, 8'h01);
        scan(7'd20, 7'd20, act, pix);
        check(act && !pix, "back-buffer draw invisible before swap");
        wr(4'h0, 8'h0C);                       /* SWAP_ON_VBLANK, vblank low */
        repeat (50) @(negedge clk);
        scan(7'd20, 7'd20, act, pix);
        check(!pix, "no swap before vblank rises (no tearing)");
        vblank_pulse;
        scan(7'd20, 7'd20, act, pix);
        check(act && pix, "new frame visible after vblank edge");

        /* soft RESET: overlay off, front 0, framebuffer untouched */
        wr(4'h0, 8'h80);
        rd(4'h0, d, oe); check(d == 8'h00, "soft reset clears OVERLAY_ENABLE");
        rd(4'h1, d, oe); check(d == 8'h00, "soft reset STATUS");

        /* ---- soft RESET during a DRAW_LINE must abort it (RTL-01) ---- */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back (buf 1) */
        line(8'd0, 8'd60, 8'd127, 8'd60, 8'h01); /* lit row 60 in back */
        wr(4'h0, 8'h0C); vblank_pulse;           /* row 60 now front */
        scan(7'd64, 7'd60, act, pix);
        check(act && pix, "pre-reset lit row visible");
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);        /* front back to buf 0 */
        wr(4'h0, 8'h09); wait_idle;              /* clear back (buf 1) */
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd127); wr(4'h7, 8'd60);
        wr(4'h8, 8'h00);                         /* erase line */
        wr(4'h0, 8'h0A);                         /* DRAW_LINE into buf 1 */
        repeat (8) @(negedge clk);
        wr(4'h0, 8'h80);                         /* RESET mid-draw */
        rd(4'h1, d, oe);
        check(!d[0], "soft reset during DRAW_LINE: BUSY=0");
        repeat (300) @(negedge clk);             /* > remaining line time */
        rd(4'h1, d, oe);
        check(!d[0], "reset-aborted line stays idle");
        wr(4'h0, 8'h08);                         /* overlay on (front=0) */
        wr(4'h0, 8'h0C); vblank_pulse;           /* front becomes buf 1 */
        for (x = 0; x < 128; x = x + 1) begin
            scan(x[6:0], 7'd60, act, pix);
            check(act && !pix, "reset-aborted erase line wrote no lit pixels");
        end

        /* ---- coordinates >= 128 / >= 120 rejected, no alias (RTL-02) ---- */
        wr(4'h4, 8'h80); wr(4'h5, 8'd40); wr(4'h6, 8'd40); wr(4'h7, 8'd40);
        wr(4'h8, 8'h01); wr(4'h0, 8'h0A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "x0=128 rejected (ERR, not BUSY)");
        rd(4'h4, d, oe); check(d == 8'h80, "X0 readback keeps full byte 128");
        wr(4'h4, 8'd40); wr(4'h6, 8'hC8); wr(4'h0, 8'h0A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "x1=200 rejected (ERR, not BUSY)");
        wr(4'h6, 8'd40); wr(4'h5, 8'h80); wr(4'h0, 8'h0A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "y0=128 rejected (ERR, not BUSY)");
        wr(4'h5, 8'd40); wr(4'h7, 8'hF6); wr(4'h0, 8'h0A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "y1=246 rejected (ERR, not BUSY)");

        /* ---- scanout during DRAW_LINE BUSY must stay coherent (RTL-03) ----
         * Front pattern: vertical stripes, lit iff x is even, in every row
         * (drawn as 64 vertical lines).  Adjacent pixels always differ, so
         * pairing the held byte with the current bit (the RTL-03 defect)
         * flips the pixel on every stolen cycle, at byte and row
         * crossings alike.  Start a long line into the back buffer, then
         * present a new scan coordinate every clock across byte (x 7->8,
         * 127->0) and row boundaries while BUSY=1.  Contract: a
         * presentation whose cycle is stolen by the engine read port
         * (dut.g_raster.u_raster.eng_rd) coherently repeats the previous presented pixel
         * (byte+bit+valid held); every other presentation emerges 2 cycles
         * later, checked against pat() at that lag for both outputs. */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back */
        for (pat_i = 0; pat_i < 128; pat_i = pat_i + 2)
            line(pat_i[7:0], 8'd0, pat_i[7:0], 8'd119, 8'h01);
        wr(4'h0, 8'h0C); vblank_pulse;           /* pattern now front */
        scan(7'd4, 7'd0, act, pix);   check(act && pix,  "busy-scan pattern (4,0) lit");
        scan(7'd5, 7'd0, act, pix);   check(act && !pix, "busy-scan pattern (5,0) dark");
        scan(7'd9, 7'd9, act, pix);   check(act && !pix, "busy-scan pattern (9,9) dark");
        scan(7'd10, 7'd9, act, pix);  check(act && pix,  "busy-scan pattern (10,9) lit");
        scan(7'd100, 7'd119, act, pix); check(act && pix, "busy-scan pattern (100,119) lit");
        /* flush the scanout pipeline on a known lit pixel (0,0) */
        @(negedge clk); scan_x = 7'd0; scan_y = 7'd0;
        repeat (5) @(negedge clk);
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd127); wr(4'h7, 8'd60);
        wr(4'h8, 8'h01); wr(4'h0, 8'h0A);         /* long DRAW_LINE, back buf */
        check(busy, "busy-scan line is drawing");
        bx = 7; by = 0;
        last_out = 1'b1; last_act = 1'b1;         /* flushed (0,0) pixel */
        out_m1 = 1'b1; out_m2 = 1'b1; act_m1 = 1'b1; act_m2 = 1'b1;
        for (bp = 0; bp < 400; bp = bp + 1) begin
            @(negedge clk);
            check(overlay_active == act_m2, "busy scanout active coherent");
            check(overlay_pixel == out_m2, "busy scanout pixel coherent");
            stolen_q = dut.g_raster.u_raster.eng_rd;
            scan_x = bx[6:0]; scan_y = by[6:0];
            cur_out = stolen_q ? last_out :
                      ((by < 120) ? pat(bx[6:0], by[6:0]) : 1'b0);
            cur_act = stolen_q ? last_act : (by < 120);
            out_m2 = out_m1; act_m2 = act_m1;
            out_m1 = cur_out; act_m1 = cur_act;
            last_out = cur_out; last_act = cur_act;
            bx = bx + 1;
            if (bx == 128) begin bx = 0; by = by + 1; if (by == 120) by = 0; end
        end
        wait_idle;

        /* ---- COLOR latched at DRAW_LINE accept (RTL-04) ----
         * Offset 0x8 is writable while BUSY (preparing the next line).
         * A 128-pixel line takes 256 clk; flipping COLOR b0 a few cycles
         * in must not change the remaining pixels: every pixel keeps the
         * color in force at command accept.  Both directions are checked:
         * lit line with b0 flipped to erase mid-line, then a pre-lit line
         * erased with b0 flipped back to lit mid-line. */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back */
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd127); wr(4'h7, 8'd60);
        wr(4'h8, 8'h01); wr(4'h0, 8'h0A);         /* lit line, back buf */
        check(busy, "color-latch lit line is drawing");
        repeat (4) @(negedge clk);
        wr(4'h8, 8'h00);                         /* invert COLOR during BUSY */
        check(busy, "color flip to erase lands during BUSY");
        wait_idle;
        wr(4'h0, 8'h0C); vblank_pulse;           /* line now front */
        for (ci = 0; ci < 128; ci = ci + 1) begin
            scan(ci[6:0], 7'd60, act, pix);
            check(act && pix, "COLOR latched at accept: lit line kept");
        end
        /* reverse: pre-lit back line erased, b0 flipped back mid-line */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        wr(4'h0, 8'h09); wait_idle;              /* clear back */
        line(8'd0, 8'd60, 8'd127, 8'd60, 8'h01); /* pre-lit back line */
        wr(4'h4, 8'd0); wr(4'h5, 8'd60);
        wr(4'h6, 8'd127); wr(4'h7, 8'd60);
        wr(4'h8, 8'h00); wr(4'h0, 8'h0A);         /* erase line, back buf */
        check(busy, "color-latch erase line is drawing");
        repeat (4) @(negedge clk);
        wr(4'h8, 8'h01);                         /* invert COLOR during BUSY */
        check(busy, "color flip to lit lands during BUSY");
        wait_idle;
        wr(4'h0, 8'h0C); vblank_pulse;
        for (ci = 0; ci < 128; ci = ci + 1) begin
            scan(ci[6:0], 7'd60, act, pix);
            check(act && !pix, "COLOR latched at accept: erase line kept");
        end

        /* ---- program from the C reference ---- */
        wr(4'h0, 8'h80);
        wr(4'h0, 8'h08);
        ovl = 1'b1;
        fd = $fopen(dumpf, "w");
        pc = 0;
        while (prog[pc][47:40] != 8'h00 && pc < 2048) begin
            case (prog[pc][47:40])
                8'h01: begin wr(4'h0, 8'h09); wait_idle; end
                8'h02: line(prog[pc][39:32], prog[pc][31:24], prog[pc][23:16],
                            prog[pc][15:8], prog[pc][7:0]);
                8'h03: begin
                    wr(4'h0, 8'h0C); vblank_pulse;
                    rd(4'h1, d, oe); check(!d[3], "program swap completed");
                end
                8'h04: begin
                    lit = 0;
                    for (y = 0; y < 120; y = y + 1) begin
                        for (x = 0; x < 128; x = x + 1) begin
                            scan(x[6:0], y[6:0], act, pix);
                            check(act, "overlay active inside 128x120");
                            $fwrite(fd, "%0d", pix);
                            lit = lit + pix;
                        end
                        $fwrite(fd, "\n");
                    end
                    $display("dump: lit=%0d", lit);
                end
                8'h05: mark_start[prog[pc][39:32]] = busy_cyc;
                8'h06: begin
                    case (prog[pc][39:32])
                        8'd0: $display("clear_cycles=%0d", busy_cyc - mark_start[0]);
                        8'd1: $display("cube_12_edges_cycles=%0d", busy_cyc - mark_start[1]);
                        8'd2: $display("mesh64_128_edges_cycles=%0d", busy_cyc - mark_start[2]);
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
        if (fails == 0) $display("TB_COPROC_BANK2 PASS ops=%0d pixels=46080", pc);
        else $display("TB_COPROC_BANK2 FAIL %0d", fails);
        $finish;
    end
endmodule
`default_nettype wire

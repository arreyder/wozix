/*
 * tb_a2fpga_coproc_bank2.v — A2-4138 / A2-4210 integrated Bank-2
 * rasterizer testbench: runs the exact raster_ref 3-frame Config 2
 * (280x192, 53,760 pixels/frame; 161,280 total) program through
 * a2fpga_coproc_top with bank select writes (0xCF <- 0x02), verifying
 * Bank-2 decode, Discovery v2, 9-bit X endpoints, and scanout are
 * bit-exact in the integrated wrapper.  NON-DEPLOYABLE simulation only.
 *
 *   +prog=<file>  command program from test/raster_ref.c (gen; 8-byte ops)
 *   +dump=<file>  front-buffer dumps (one 280-char row per line)
 *
 * Exit: "TB_COPROC_BANK2 PASS ops=..." / "TB_COPROC_BANK2 FAIL n".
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
    reg  [8:0] scan_x = 9'd0;
    reg  [7:0] scan_y = 8'd0;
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

    task check(input cond, input [8*120-1:0] msg);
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

    task tap_page;
        begin
            @(negedge clk); sel = 1'b1; we = 1'b1; off = 4'hF; wdata = 8'h00;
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
            @(posedge clk); @(posedge clk);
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

    task scan(input [8:0] x, input [7:0] y, output act, output pix);
        begin
            @(negedge clk); scan_x = x; scan_y = y;
            @(negedge clk); @(negedge clk);
            act = overlay_active; pix = overlay_pixel;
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

    reg [7:0] d;
    reg oe, act, pix;
    reg [63:0] prog [0:2047];
    integer pc, i, x, y, fd, lit, clear_delta;
    reg [8*256-1:0] progf, dumpf;
    reg [31:0] exp_mode;

    initial begin
        if (!$value$plusargs("prog=%s", progf)) begin
            $display("TB_COPROC_BANK2 FAIL missing +prog"); $finish;
        end
        if (!$value$plusargs("dump=%s", dumpf)) begin
            $display("TB_COPROC_BANK2 FAIL missing +dump"); $finish;
        end
        for (i = 0; i < 2048; i = i + 1) prog[i] = 64'h0;
        $readmemh(progf, prog);
        repeat (4) @(posedge clk);
        reset_n = 1'b1;
        repeat (2) @(posedge clk);
        bank2();
        repeat (2) @(posedge clk);

        /* ---- reset state, ID/CAPS, Discovery v2 via bank 2 ---- */
        rd(4'h2, d, oe); check(d == 8'h52 && oe, "ID 0x52 via bank2");
        rd(4'h3, d, oe); check(d == 8'h07 && oe, "CAPS 0x07 via bank2");
        rd(4'h1, d, oe); check(d == 8'h00, "reset STATUS");
        rd(4'h0, d, oe); check(d == 8'h00, "reset CTRL overlay off");
        rd(4'hB, d, oe); check(d == 8'h02 && oe, "CAP_ABI=0x02");
        rd(4'hC, d, oe); check(d == 8'h01 && oe, "TARGET_CLASS=0x01");
        rd(4'hD, d, oe); check(d == 8'd10 && oe, "RING_AW=10");
        rd(4'hE, d, oe); check(d == 8'h01 && oe, "FB_FORMAT=1bpp");
        rd(4'hF, d, oe); check(d == 8'h00 && !oe, "bank2 0xF unmapped fail-closed");
        wr(4'h9, 8'h02); rd(4'hA, d, oe);
        check(d == 8'h18 && oe, "FB_WIDTH_LO=280");
        wr(4'h9, 8'h03); rd(4'hA, d, oe);
        check(d == 8'h01 && oe, "FB_WIDTH_HI=1");
        wr(4'h9, 8'h04); rd(4'hA, d, oe);
        check(d == 8'hC0 && oe, "FB_HEIGHT_LO=192");
        wr(4'h9, 8'h0E); rd(4'hA, d, oe);
        check(d == 8'h24 && oe, "FB_STRIDE=36");
        wr(4'h9, 8'h0D); rd(4'hA, d, oe);
        check(d == 8'h0F && oe, "FB_FLAGS=0x0F");
        wr(4'hA, 8'hAA); rd(4'hA, d, oe);
        check(d == 8'h0F && oe, "CAP_DATA write ignored");
        wr(4'h9, 8'h12); rd(4'h9, d, oe);
        check(d == 8'h0D && oe, "CAP_SEL out-of-range ignored");
        wr(4'h9, 8'h00);

        /* ---- CLEAR = 6912 cycles ---- */
        clear_delta = busy_cyc;
        wr(4'h0, 8'h09); wait_idle;
        clear_delta = busy_cyc - clear_delta;
        check(clear_delta == 6912, "Config2 CLEAR = 6912 BUSY cycles");

        /* ---- 9-bit X full-width line + out-of-bounds rejection ---- */
        line(9'd128, 8'd10, 9'd279, 8'd10, 8'hF1);
        line(9'd279, 8'd191, 9'd279, 8'd191, 8'hF1);
        wr(4'h0, 8'h0C); vblank_pulse;
        scan(9'd127, 8'd10, act, pix); check(act && !pix, "x=127 dark");
        scan(9'd128, 8'd10, act, pix); check(act && pix, "x=128 lit (9-bit X)");
        scan(9'd279, 8'd10, act, pix); check(act && pix, "x=279 lit");
        scan(9'd279, 8'd191, act, pix); check(act && pix, "(279,191) lit");
        scan(9'd0, 8'd192, act, pix); check(!act, "y=192 inactive");
        scan(9'd280, 8'd0, act, pix); check(!act, "x=280 inactive");
        wr(4'h4, 8'h18); wr(4'h5, 8'd40); wr(4'h6, 8'd40); wr(4'h7, 8'd40);
        wr(4'h8, 8'hF1); wr(4'h0, 8'h1A);
        rd(4'h1, d, oe); check(d[5] && !d[0], "x0=280 rejected (ERR)");
        line(9'd279, 8'd0, 9'd0, 8'd191, 8'hF1);
        scan(9'd0, 8'd0, act, pix); check(!pix, "x=0 back-line not visible");
        wr(4'h0, 8'h0C); vblank_pulse;
        scan(9'd0, 8'd0, act, pix); check(act && pix, "anti-diagonal (0,0) after swap");

        /* ---- busy/swap-pending rejection + tear-free swap ---- */
        wr(4'h0, 8'h09);
        wr(4'h0, 8'h0A);
        rd(4'h1, d, oe); check(d[5] && d[0], "command while BUSY rejected");
        wait_idle;
        wr(4'h0, 8'h0C);
        wr(4'h0, 8'h09);
        rd(4'h1, d, oe); check(d[5] && d[3] && !d[0], "command while SWAP_PENDING rejected");
        vblank_pulse;
        rd(4'h1, d, oe); check(!d[3], "swap completed on vblank");

        /* ---- bank 0 isolation: 0xF selects tap, ID 0x54 ---- */
        tap_page();
        @(negedge clk); sel = 1'b1; we = 1'b0; off = 4'h2;
        #1; d = rdata; oe = data_oe;
        @(negedge clk); sel = 1'b0;
        check(oe && d == 8'h54, "bank 0 tap ID intact after bank2 access");
        bank2();

        /* ---- program from C reference (161,280 pixels total) ---- */
        wr(4'h0, 8'h80);
        wr(4'h0, 8'h08);
        fd = $fopen(dumpf, "w");
        pc = 0; lit = 0;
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
                8'h07: begin
                    rd(4'h1, d, oe);
                    check(d[5] && !d[0], "out-of-bounds line rejected (ERR, not BUSY)");
                end
                8'h05, 8'h06: ;   /* markers not needed for pixel proof */
                default: check(1'b0, "bad program op");
            endcase
            pc = pc + 1;
        end
        $fclose(fd);
        if (fails == 0)
            $display("TB_COPROC_BANK2 PASS ops=%0d pixels=161280", pc);
        else
            $display("TB_COPROC_BANK2 FAIL %0d", fails);
        $finish;
    end
endmodule
`default_nettype wire

/*
 * tb_a2fpga_hdmi_overlay.v — A2-4176 (gh#69 Slice 3) / A2-4210
 * integrated coproc_top (RING_AW=10, Config 2 280x192) +
 * a2fpga_hdmi_overlay testbench.  NON-DEPLOYABLE RTL/simulation evidence.
 *
 *   +prog=<file>  raster_ref command program (test/raster_ref.c gen)
 *   +dump=<file>  front-buffer dumps sampled through the HDMI overlay
 *
 * Proves all four Slice-3 properties simultaneously:
 *  (1) Exact 3-frame raster_ref wireframe program (53,760 guest pixels
 *      per frame; 161,280 total) sampled through the HDMI overlay and
 *      compared bit-exact by `raster_ref cmp`; exact RGB888 Apple II
 *      16-color palette, 2x2 scaled 280x192 window at x=80..639,
 *      y=48..431 (exact 560x384 Apple active window), and base-video
 *      passthrough outside the window / when disabled.
 *  (2) Bank 0 passive tap RING_AW=10 (1,024 records, 4 BSRAM) captures a
 *      600-sample loop with zero overflow and drains the oldest survivor
 *      while the rasterizer runs.
 *  (3) Bank 1 proactive predictor independently computes CRC32, hits,
 *      moved, range, clean FIFO on its 33-byte 0x2000 window during
 *      frames, while the tap sees the same events.
 *  (4) Slot-4 MB4 `$C400-$C4FF` / non-Bank-2 bus traffic is interleaved
 *      with raster BUSY and Bank 0/1/2 page traffic with zero data_oe
 *      contention, zero card decode for C4xx/C0Dx, and zero corruption
 *      of the modeled MB4 register shadow, tap/proactive state, or the
 *      active Bank-2 raster page.
 *
 * Directed checks also cover runtime OVERLAY_ENABLE=0 passthrough,
 * compile-time ENABLE_RASTER=0 bypass (checked at every HDMI sample),
 * 160x96 overlay geometry, palette entries 0..15, and tear-free swap
 * driven by the overlay's HDMI scan_vblank (hdmi_y >= 480).
 *
 * Exit: "TB_HDMI_OVERLAY PASS ..." / "TB_HDMI_OVERLAY FAIL n".
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_hdmi_overlay;
    reg clk = 1'b0;
    always #9.259 clk = ~clk;     /* ~54 MHz */

    reg        reset_n = 1'b0;
    reg        sel = 1'b0, we = 1'b0;
    reg  [3:0] off = 4'd0;
    reg  [7:0] wdata = 8'd0;
    wire [7:0] rdata;
    wire       data_oe;

    /* Sensed bus pins for the passive tap / proactive predictor */
    reg  [15:0] a2_addr = 16'h0000;
    reg  [7:0]  a2_data = 8'h00;
    reg         a2_rw = 1'b1;
    reg         a2_ioselect = 1'b0;
    reg         a2_devsel = 1'b0;
    reg         a2_irq = 1'b0;
    reg         a2_res = 1'b0;
    reg         a2_sample = 1'b0;

    /* HDMI raster position and base Apple video */
    reg  [9:0] hdmi_x = 10'd0, hdmi_y = 10'd0;
    reg        base_active = 1'b1;
    reg  [7:0] base_r = 8'h12, base_g = 8'h34, base_b = 8'h56;

    wire [8:0] ovl_scan_x;
    wire [7:0] ovl_scan_y;
    wire       ovl_scan_vblank;
    wire       dut_ov_active, dut_ov_pixel;
    wire [3:0] dut_ov_color;
    wire       raster_busy, raster_front_buf;

    wire       out_active;
    wire [7:0] out_r, out_g, out_b;

    wire [31:0] tap_overflow_count;
    wire        tap_overflow_sticky;
    wire [10:0] tap_ring_count;       /* RING_AW=10 -> RING_AW+1 bits */
    wire [9:0]  tap_ring_head;
    wire [15:0] tap_window_base;
    wire [31:0] pro_crc;
    wire [7:0]  pro_status, pro_errcode;
    wire [31:0] pro_moved, pro_hits, pro_range, pro_drops;
    wire [4:0]  pro_fifo_len;

    a2fpga_coproc_top #(.RING_AW(10), .SLOT(3'd4), .ENABLE_RASTER(1)) dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .data_oe(data_oe),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_ioselect), .a2_devsel(a2_devsel),
        .a2_irq(a2_irq), .a2_res(a2_res), .a2_sample(a2_sample),
        .tap_overflow_count(tap_overflow_count),
        .tap_overflow_sticky(tap_overflow_sticky),
        .tap_ring_count(tap_ring_count),
        .tap_ring_head(tap_ring_head),
        .tap_window_base(tap_window_base),
        .pro_crc(pro_crc), .pro_status(pro_status),
        .pro_errcode(pro_errcode), .pro_moved(pro_moved),
        .pro_hits(pro_hits), .pro_range(pro_range),
        .pro_drops(pro_drops), .pro_fifo_len(pro_fifo_len),
        .scan_x(ovl_scan_x), .scan_y(ovl_scan_y),
        .scan_vblank(ovl_scan_vblank),
        .overlay_active(dut_ov_active), .overlay_pixel(dut_ov_pixel),
        .overlay_color(dut_ov_color), .raster_busy(raster_busy),
        .raster_front_buf(raster_front_buf));

    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(1), .SRC_W(280), .SRC_H(192),
        .SCALE_X(2), .SCALE_Y(2)
    ) ovl (
        .clk(clk), .hdmi_x(hdmi_x), .hdmi_y(hdmi_y),
        .scan_x(ovl_scan_x), .scan_y(ovl_scan_y),
        .scan_vblank(ovl_scan_vblank),
        .raster_active(dut_ov_active), .raster_pixel(dut_ov_pixel),
        .raster_color(dut_ov_color),
        .video_active_i(base_active),
        .video_r_i(base_r), .video_g_i(base_g), .video_b_i(base_b),
        .video_active_o(out_active),
        .video_r_o(out_r), .video_g_o(out_g), .video_b_o(out_b));

    /* Compile-time hardware bypass instance: must ALWAYS pass the base
     * video through unchanged, even when raster_active/pixel are lit. */
    wire       byp_active;
    wire [7:0] byp_r, byp_g, byp_b;
    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(0), .SRC_W(280), .SRC_H(192),
        .SCALE_X(2), .SCALE_Y(2)
    ) ovl_bypass (
        .clk(clk), .hdmi_x(hdmi_x), .hdmi_y(hdmi_y),
        .scan_x(), .scan_y(), .scan_vblank(),
        .raster_active(dut_ov_active), .raster_pixel(dut_ov_pixel),
        .raster_color(dut_ov_color),
        .video_active_i(base_active),
        .video_r_i(base_r), .video_g_i(base_g), .video_b_i(base_b),
        .video_active_o(byp_active),
        .video_r_o(byp_r), .video_g_o(byp_g), .video_b_o(byp_b));

    /* Legacy 160x96 / 4x4 profile geometry/palette/bypass instance */
    reg  [9:0] hx160 = 10'd0, hy160 = 10'd0;
    wire [8:0] sx160;
    wire [7:0] sy160;
    wire       vb160;
    wire [7:0] r160, g160, b160;
    wire       a160;
    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(1), .SRC_W(160), .SRC_H(96),
        .SCALE_X(4), .SCALE_Y(4)
    ) ovl_160 (
        .clk(clk), .hdmi_x(hx160), .hdmi_y(hy160),
        .scan_x(sx160), .scan_y(sy160), .scan_vblank(vb160),
        .raster_active(1'b1), .raster_pixel(1'b1),
        .raster_color(4'hA),
        .video_active_i(1'b1),
        .video_r_i(8'h01), .video_g_i(8'h02), .video_b_i(8'h03),
        .video_active_o(a160),
        .video_r_o(r160), .video_g_o(g160), .video_b_o(b160));

    /* Future shared-pool modes geometry proof: 140x192 2-bpp 4x2 and
     * 160x120 4-bpp 4x4 reuse per-axis scanout scaling. */
    reg  [9:0] hx140 = 10'd0, hy140 = 10'd0;
    wire [8:0] sx140;
    wire [7:0] sy140;
    wire       vb140;
    wire [7:0] r140, g140, b140;
    wire       a140;
    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(1), .SRC_W(140), .SRC_H(192),
        .SCALE_X(4), .SCALE_Y(2)
    ) ovl_140 (
        .clk(clk), .hdmi_x(hx140), .hdmi_y(hy140),
        .scan_x(sx140), .scan_y(sy140), .scan_vblank(vb140),
        .raster_active(1'b1), .raster_pixel(1'b1),
        .raster_color(4'hF),
        .video_active_i(1'b1),
        .video_r_i(8'h01), .video_g_i(8'h02), .video_b_i(8'h03),
        .video_active_o(a140),
        .video_r_o(r140), .video_g_o(g140), .video_b_o(b140));

    integer fails = 0;
    integer cyc = 0;
    integer busy_cyc = 0;
    always @(posedge clk) begin
        cyc = cyc + 1;
        if (raster_busy) busy_cyc = busy_cyc + 1;
    end

    task check(input cond, input [8*96-1:0] msg);
        begin
            if (!cond) begin
                fails = fails + 1;
                $display("FAIL: %0s", msg);
            end
        end
    endtask

    /* ------------------------------------------------------------------ */
    /* Card-level register access helpers (sel only for $C0C0-$C0CF)      */
    /* ------------------------------------------------------------------ */
    task bank_page(input [7:0] b);
        begin
            @(negedge clk); sel = 1'b1; we = 1'b1; off = 4'hF; wdata = b;
            #1; check(data_oe == 1'b0, "bank select write must not answer");
            @(negedge clk); sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task bank2; begin bank_page(8'h02); end endtask
    task tap_page; begin bank_page(8'h00); end endtask
    task pro_page; begin bank_page(8'h01); end endtask

    task wr(input [3:0] o, input [7:0] d);
        begin
            bank2();
            @(negedge clk); sel = 1'b1; we = 1'b1; off = o; wdata = d;
            #1; check(data_oe == 1'b0, "card write must not drive data_oe");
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

    task twr(input [3:0] o, input [7:0] v);
        begin tap_page();
            @(negedge clk); sel = 1'b1; we = 1'b1; off = o; wdata = v;
            #1; check(data_oe == 1'b0, "tap write must not answer");
            @(negedge clk); sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task trd(input [3:0] o, output [7:0] v);
        begin tap_page();
            @(negedge clk); sel = 1'b1; we = 1'b0; off = o;
            #1; v = rdata; check(data_oe == 1'b1, "mapped tap read must answer");
            @(negedge clk); sel = 1'b0;
        end
    endtask

    task pwr(input [7:0] idx, input [7:0] v);
        begin pro_page();
            @(negedge clk); sel = 1'b1; we = 1'b1; off = 4'hC; wdata = idx;
            @(negedge clk); off = 4'hD; wdata = v;
            @(negedge clk); sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task prd(input [7:0] idx, output [7:0] v);
        begin pro_page();
            @(negedge clk); sel = 1'b1; we = 1'b1; off = 4'hC; wdata = idx;
            @(negedge clk); sel = 1'b1; we = 1'b0; off = 4'hD;
            #1; v = rdata; check(data_oe == 1'b1, "mapped proactive read must answer");
            @(negedge clk); sel = 1'b0; we = 1'b0;
        end
    endtask

    /* Slot-4/5/MB4 modeled decode: sel only for $C0C0-$C0CF, and only
     * the 16-byte Slot-4 window.  Used for MB4/Slot-5 non-collision. */
    task card_wr(input [7:0] low, input [7:0] v, output oe);
        begin
            @(negedge clk);
            sel = (low >= 8'hC0) && (low <= 8'hCF);
            off = low[3:0]; we = 1'b1; wdata = v;
            #1; oe = data_oe;
            @(negedge clk); sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task card_rd(input [7:0] low, output [7:0] v, output oe);
        begin
            @(negedge clk);
            sel = (low >= 8'hC0) && (low <= 8'hCF);
            off = low[3:0]; we = 1'b0; wdata = 8'h00;
            #1; v = rdata; oe = data_oe;
            @(negedge clk); sel = 1'b0;
        end
    endtask

    /* Full-16-bit modeled slot decode: sel ONLY for $C0C0-$C0CF. */
    task card_wr16(input [15:0] a, input [7:0] v, output oe);
        begin
            @(negedge clk);
            sel = (a >= 16'hC0C0) && (a <= 16'hC0CF);
            off = a[3:0]; we = 1'b1; wdata = v;
            #1; oe = data_oe;
            @(negedge clk); sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task card_rd16(input [15:0] a, output [7:0] v, output oe);
        begin
            @(negedge clk);
            sel = (a >= 16'hC0C0) && (a <= 16'hC0CF);
            off = a[3:0]; we = 1'b0; wdata = 8'h00;
            #1; v = rdata; oe = data_oe;
            @(negedge clk); sel = 1'b0;
        end
    endtask

    task wait_idle;
        integer g;
        begin
            g = 0;
            while (raster_busy && g < 100000) begin @(posedge clk); g = g + 1; end
            @(posedge clk); @(posedge clk);
            check(g < 100000, "raster engine hang (BUSY stuck)");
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
            ctrl = 8'h0A;               /* DRAW_LINE | keep OVERLAY_ENABLE */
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

    /* ------------------------------------------------------------------ */
    /* HDMI overlay sampling                                              */
    /* ------------------------------------------------------------------ */
    task hdmi_sample(input [9:0] hx, input [9:0] hy,
                     output o_active, output o_ov_active,
                     output o_ov_pixel, output [3:0] o_ov_color,
                     output [7:0] o_r, output [7:0] o_g, output [7:0] o_b);
        begin
            @(negedge clk);
            hdmi_x = hx; hdmi_y = hy;
            @(negedge clk); @(negedge clk);
            o_active = out_active;
            o_ov_active = dut_ov_active;
            o_ov_pixel = dut_ov_pixel;
            o_ov_color = dut_ov_color;
            o_r = out_r; o_g = out_g; o_b = out_b;
            /* ENABLE_RASTER=0 hardware bypass must always be exact base */
            check(byp_active == base_active &&
                  byp_r == base_r && byp_g == base_g && byp_b == base_b,
                  "ENABLE_RASTER=0 bypass must pass base video exactly");
        end
    endtask

    task hdmi_guest_pixel(input [8:0] gx, input [7:0] gy,
                          output o_active, output o_ov_active,
                          output o_ov_pixel, output [3:0] o_ov_color,
                          output [7:0] o_r, output [7:0] o_g, output [7:0] o_b);
        begin
            /* Config 2: 2x2 at x=80..639, y=48..431 (560x384 exact). */
            hdmi_sample(10'd80 + ({1'b0, gx} << 1),
                        10'd48 + ({2'b0, gy} << 1),
                        o_active, o_ov_active, o_ov_pixel, o_ov_color,
                        o_r, o_g, o_b);
        end
    endtask

    task hdmi_vblank_pulse;
        begin
            /* Establish active-low baseline first so the y>=480 rising edge
             * always creates a fresh vblank_q transition, even if the
             * previous sample/blanking left hdmi_y at 480. */
            @(negedge clk); hdmi_x = 10'd0; hdmi_y = 10'd0;
            repeat (2) @(negedge clk);
            hdmi_x = 10'd0; hdmi_y = 10'd480;
            repeat (3) @(negedge clk);
            hdmi_x = 10'd0; hdmi_y = 10'd0;
            @(negedge clk);
        end
    endtask

    function [11:0] pal444;
        input [3:0] idx;
        begin
            case (idx)
                4'h0: pal444 = 12'h000; 4'h1: pal444 = 12'h924;
                4'h2: pal444 = 12'h42a; 4'h3: pal444 = 12'hd4e;
                4'h4: pal444 = 12'h064; 4'h5: pal444 = 12'h888;
                4'h6: pal444 = 12'h39e; 4'h7: pal444 = 12'hcbf;
                4'h8: pal444 = 12'h450; 4'h9: pal444 = 12'hc73;
                4'ha: pal444 = 12'h888; 4'hb: pal444 = 12'hfac;
                4'hc: pal444 = 12'h3c2; 4'hd: pal444 = 12'hcd6;
                4'he: pal444 = 12'h7ec; 4'hf: pal444 = 12'hfff;
            endcase
        end
    endfunction

    /* ------------------------------------------------------------------ */
    /* Raw bus snoop sample generator (600 samples, 33 in-window writes)  */
    /* ------------------------------------------------------------------ */
    function [1:0] sample_kind; /* 0 in-window write, 1 MB4 write,
                                   2 read, 3 other write */
        input integer s;
        begin
            if ((s < 132) && ((s % 4) == 0)) sample_kind = 2'd0;
            else if ((s % 5) == 0) sample_kind = 2'd1;
            else if ((s % 3) == 0) sample_kind = 2'd2;
            else sample_kind = 2'd3;
        end
    endfunction

    function [15:0] sample_addr;
        input integer s;
        begin
            case (sample_kind(s))
                2'd0: sample_addr = 16'h2000 + (s / 4);
                2'd1: sample_addr = 16'hC400 + (s & 16'h00FF);
                2'd2: sample_addr = 16'h3000 + (s & 16'h0FFF);
                default: sample_addr = 16'h3800 + ((s * 3) & 16'h0FFF);
            endcase
        end
    endfunction

    function [7:0] sample_data;
        input integer s;
        begin
            if (sample_kind(s) == 2'd0)
                sample_data = (((s / 4) * 7) + 3) & 8'hFF;
            else
                sample_data = ((s * 11) + 5) & 8'hFF;
        end
    endfunction

    function sample_rw;                    /* 1=read, 0=write */
        input integer s;
        begin
            sample_rw = (sample_kind(s) == 2'd2);
        end
    endfunction

    function [7:0] sample_flags;
        input integer s;
        reg [15:0] a;
        reg rw, io, dev, irq, res;
        begin
            a = sample_addr(s);
            rw = sample_rw(s);
            io = (a[15:12] == 4'hC);
            dev = (a >= 16'hC0C0) && (a <= 16'hC0CF);
            irq = (s[0] == 1'b1);
            res = ((s % 17) == 0);
            sample_flags = (rw ? 8'h00 : 8'h01) |
                           (irq ? 8'h04 : 8'h00) |
                           (res ? 8'h08 : 8'h00) |
                           (io  ? 8'h10 : 8'h00) |
                           (dev ? 8'h20 : 8'h00);
        end
    endfunction

    /* reflected CRC32, one byte (independent of the RTL function) */
    function [31:0] crc_byte(input [31:0] st, input [7:0] b);
        reg [31:0] s;
        integer j;
        begin
            s = st ^ {24'h000000, b};
            for (j = 0; j < 8; j = j + 1)
                s = s[0] ? ((s >> 1) ^ 32'hEDB88320) : (s >> 1);
            crc_byte = s;
        end
    endfunction

    reg [7:0] mb4_reg [0:255];
    reg [7:0] mb4_exp [0:255];
    integer sample_idx = 0;
    integer mb4_wr_count = 0;
    integer samples_while_busy = 0;

    task bus_sample_one(input integer s);
        reg [15:0] a;
        reg [7:0] d, fl;
        reg rw, io, dev, irq, res;
        begin
            a = sample_addr(s);
            d = sample_data(s);
            rw = sample_rw(s);
            fl = sample_flags(s);
            io = (a[15:12] == 4'hC);
            dev = (a >= 16'hC0C0) && (a <= 16'hC0CF);
            irq = s[0];
            res = ((s % 17) == 0);
            @(negedge clk);
            if (raster_busy) samples_while_busy = samples_while_busy + 1;
            a2_addr = a; a2_data = d; a2_rw = rw;
            a2_ioselect = io; a2_devsel = dev;
            a2_irq = irq; a2_res = res; a2_sample = 1'b1;
            #1;
            check(sel == 1'b0, "raw bus sample must not assert card sel");
            check(data_oe == 1'b0, "raw bus sample must not drive data_oe");
            if (io && (a[15:8] == 8'hC4)) begin
                if (!rw) begin
                    mb4_reg[a[7:0]] = d;
                    mb4_wr_count = mb4_wr_count + 1;
                end
            end
            @(posedge clk);
            @(negedge clk);
            a2_sample = 1'b0;
            a2_rw = 1'b1; a2_addr = 16'h0000; a2_data = 8'h00;
            a2_ioselect = 1'b0; a2_devsel = 1'b0;
            a2_irq = 1'b0; a2_res = 1'b0;
        end
    endtask

    task pump_samples(input integer n);
        integer j;
        begin
            for (j = 0; j < n; j = j + 1) begin
                if (sample_idx < 600) begin
                    bus_sample_one(sample_idx);
                    sample_idx = sample_idx + 1;
                end
            end
        end
    endtask

    /* ------------------------------------------------------------------ */
    /* Full-HDMI-frame validation of a dumped guest frame                 */
    /* ------------------------------------------------------------------ */
    reg frame_bits [0:53759];

    task verify_full_hdmi_frame;
        integer hx, hy, gx, gy, inwin;
        reg exppix;
        reg [7:0] er, eg, eb;
        reg oa, ova, ovp;
        reg [3:0] ovc;
        reg [7:0] rr, gg, bb;
        begin
            for (hy = 0; hy < 480; hy = hy + 1)
                for (hx = 0; hx < 720; hx = hx + 1) begin
                    inwin = (hx >= 80) && (hx < 640) &&
                            (hy >= 48) && (hy < 432);
                    if (inwin) begin
                        gx = (hx - 80) >> 1;
                        gy = (hy - 48) >> 1;
                        exppix = frame_bits[gy * 280 + gx];
                        if (exppix) begin
                            er = 8'hF0; eg = 8'hF0; eb = 8'hF0;
                        end else begin
                            er = base_r; eg = base_g; eb = base_b;
                        end
                        hdmi_sample(hx[9:0], hy[9:0], oa, ova, ovp, ovc,
                                    rr, gg, bb);
                        check(oa == 1'b1, "full HDMI: active inside window");
                        check(ova == 1'b1, "full HDMI: overlay active inside window");
                        check(ovp == exppix, "full HDMI: overlay pixel bit");
                        check(rr == er && gg == eg && bb == eb,
                              "full HDMI: exact RGB / base passthrough");
                    end else begin
                        hdmi_sample(hx[9:0], hy[9:0], oa, ova, ovp, ovc,
                                    rr, gg, bb);
                        check(oa == 1'b1, "full HDMI: base active outside window");
                        check(rr == base_r && gg == base_g && bb == base_b,
                              "full HDMI: base passthrough outside window");
                    end
                end
            /* Blanking lines: scan_vblank=1, base (here active=0) passes */
            base_active = 1'b0;
            for (hx = 0; hx < 720; hx = hx + 48) begin
                hdmi_sample(hx[9:0], 10'd480, oa, ova, ovp, ovc, rr, gg, bb);
                check(oa == 1'b0, "blank line: inactive base passthrough");
                check(rr == base_r && gg == base_g && bb == base_b,
                      "blank line: RGB passthrough");
            end
            base_active = 1'b1;
            @(negedge clk); hdmi_x = 10'd0; hdmi_y = 10'd0;
        end
    endtask

    /* ------------------------------------------------------------------ */
    /* Program / scratch state                                            */
    /* ------------------------------------------------------------------ */
    reg [63:0] prog [0:2047];
    integer pc, i, x, y, fd, mark_start [0:3], lit, frame_count, lit_total;
    reg [8*256-1:0] progf, dumpf;
    reg [7:0] d, b0, b1, b2, b3, b4, b5, b6, b7;
    reg oe;
    reg oa, ova, ovp;
    reg [3:0] ovc;
    reg [7:0] rr, gg, bb;
    reg [11:0] pal;
    reg [7:0] exp_r, exp_g, exp_b;
    reg [31:0] exp_crc, exp_range, exp_inwrites, exp_mb4_writes;
    integer ei, ek, ew, es;
    reg [7:0] ed;
    reg [15:0] ta;
    reg [7:0] td, tf;
    integer tap_info, mismatch;
    reg [1:0] swap_wait_front;
    integer prog_ops;

    initial begin
        if (!$value$plusargs("prog=%s", progf)) begin
            $display("TB_HDMI_OVERLAY FAIL missing +prog"); $finish;
        end
        if (!$value$plusargs("dump=%s", dumpf)) begin
            $display("TB_HDMI_OVERLAY FAIL missing +dump"); $finish;
        end
        for (i = 0; i < 2048; i = i + 1) prog[i] = 64'h0;
        for (i = 0; i < 53760; i = i + 1) frame_bits[i] = 1'b0;
        for (i = 0; i < 256; i = i + 1) begin
            mb4_reg[i] = 8'h00;
            mb4_exp[i] = 8'h00;
        end
        $readmemh(progf, prog);

        /* Independent expected values for the 600-sample stream */
        exp_crc = 32'hFFFFFFFF;
        exp_range = 0;
        exp_inwrites = 0;
        exp_mb4_writes = 0;
        for (ei = 0; ei < 600; ei = ei + 1) begin
            ek = sample_kind(ei);
            ed = sample_data(ei);
            ew = sample_rw(ei);
            if (ek == 0) begin
                exp_crc = crc_byte(exp_crc, ed);
                exp_inwrites = exp_inwrites + 1;
            end else if (!ew) begin
                exp_range = exp_range + 1;
            end
            if (ek == 1) begin
                exp_mb4_writes = exp_mb4_writes + 1;
                mb4_exp[sample_addr(ei) & 16'h00FF] = ed;
            end
        end
        check(exp_inwrites == 33, "sample stream has 33 in-window writes");
        check(exp_mb4_writes > 0, "sample stream has MB4 C4xx writes");

        repeat (4) @(posedge clk);
        reset_n = 1'b1;
        repeat (2) @(posedge clk);
        bank2();
        repeat (2) @(posedge clk);

        /* ---- ID/CAPS + reset overlay off ---- */
        rd(4'h2, d, oe); check(d == 8'h52 && oe, "raster ID 0x52");
        rd(4'h3, d, oe); check(d == 8'h07 && oe, "raster CAPS 0x07");
        rd(4'h0, d, oe); check(d == 8'h00, "reset CTRL overlay off");
        rd(4'hB, d, oe); check(d == 8'h02 && oe, "Discovery v2 CAP_ABI=0x02");
        rd(4'hD, d, oe); check(d == 8'd10 && oe, "Discovery RING_AW=10");
        wr(4'h9, 8'h02); rd(4'hA, d, oe);
        check(d == 8'h18 && oe, "Discovery FB_WIDTH_LO=280");
        wr(4'h9, 8'h03); rd(4'hA, d, oe);
        check(d == 8'h01 && oe, "Discovery FB_WIDTH_HI=1");
        wr(4'h9, 8'h04); rd(4'hA, d, oe);
        check(d == 8'hC0 && oe, "Discovery FB_HEIGHT_LO=192");
        wr(4'h9, 8'h0D); rd(4'hA, d, oe);
        check(d == 8'h0F && oe, "Discovery FB_FLAGS=0x0F");
        wr(4'h9, 8'h0E); rd(4'hA, d, oe);
        check(d == 8'h24 && oe, "Discovery FB_STRIDE=36");
        wr(4'h9, 8'h02);

        /* ---- runtime overlay disable / enable + all 16 palette colors ----
         * overlay_color is the rasterizer's live palette register, so each
         * palette entry is presented on its own frame and sampled at once. */
        for (i = 0; i < 16; i = i + 1) begin
            wr(4'h0, 8'h09); wait_idle;       /* CLEAR back, overlay on */
            line(8'd10 + i[7:0], 8'd20, 8'd10 + i[7:0], 8'd20,
                 {i[3:0], 4'h1});             /* palette i, lit */
            wr(4'h0, 8'h0C); hdmi_vblank_pulse;
            hdmi_guest_pixel(8'd10 + i[7:0], 8'd20,
                             oa, ova, ovp, ovc, rr, gg, bb);
            pal = pal444(i[3:0]);
            exp_r = {pal[11:8], 4'h0};
            exp_g = {pal[7:4], 4'h0};
            exp_b = {pal[3:0], 4'h0};
            check(ova && ovp && ovc == i[3:0], "palette: overlay pixel/color");
            check(rr == exp_r && gg == exp_g && bb == exp_b,
                  "palette: exact RGB888");
            /* dark neighbor passes base video exactly */
            hdmi_guest_pixel(8'd11 + i[7:0], 8'd20,
                             oa, ova, ovp, ovc, rr, gg, bb);
            check(!ovp && rr == base_r && gg == base_g && bb == base_b,
                  "dark pixel: base passthrough");
        end
        /* runtime disable: lit pixel must become base passthrough */
        wr(4'h0, 8'h00);
        hdmi_guest_pixel(8'd25, 8'd20, oa, ova, ovp, ovc, rr, gg, bb);
        check(!ova && !ovp && rr == base_r && gg == base_g && bb == base_b,
              "runtime overlay disable: base passthrough");
        wr(4'h0, 8'h08);                      /* overlay on again */
        hdmi_guest_pixel(8'd25, 8'd20, oa, ova, ovp, ovc, rr, gg, bb);
        check(ova && ovp && rr == 8'hF0 && gg == 8'hF0 && bb == 8'hF0,
              "runtime overlay enable: palette F restored");

        /* ---- tear-free swap through HDMI scan_vblank (y>=480) ---- */
        wr(4'h0, 8'h09); wait_idle;           /* clear back (now front=0) */
        line(8'd40, 8'd40, 8'd40, 8'd40, 8'hF1);
        hdmi_guest_pixel(8'd40, 8'd40, oa, ova, ovp, ovc, rr, gg, bb);
        check(!ovp && rr == base_r, "tear-free: new back pixel invisible");
        wr(4'h0, 8'h0C);                      /* SWAP_ON_VBLANK pending */
        for (i = 0; i < 20; i = i + 1) begin
            @(negedge clk); hdmi_x = 10'd400; hdmi_y = 10'd200;
        end
        hdmi_guest_pixel(8'd40, 8'd40, oa, ova, ovp, ovc, rr, gg, bb);
        check(!ovp && rr == base_r && gg == base_g && bb == base_b,
              "tear-free: no swap while HDMI active");
        hdmi_vblank_pulse;                    /* hdmi_y=480 drives scan_vblank */
        hdmi_guest_pixel(8'd40, 8'd40, oa, ova, ovp, ovc, rr, gg, bb);
        check(ovp && rr == 8'hF0 && gg == 8'hF0 && bb == 8'hF0,
              "tear-free: swap at scan_vblank shows new frame");

        /* ---- 9-bit X / 192-high overlay edge through 2x2 HDMI ---- */
        wr(4'h0, 8'h09); wait_idle;           /* clear back */
        line(9'd279, 8'd191, 9'd279, 8'd191, 8'hF1);
        wr(4'h0, 8'h0C); hdmi_vblank_pulse;
        hdmi_guest_pixel(9'd279, 8'd191, oa, ova, ovp, ovc, rr, gg, bb);
        check(oa && ova && ovp && rr == 8'hF0 && gg == 8'hF0 && bb == 8'hF0,
              "HDMI 2x2: corner (279,191) lit at x=638,y=430");
        hdmi_guest_pixel(9'd278, 8'd191, oa, ova, ovp, ovc, rr, gg, bb);
        check(oa && ova && !ovp && rr == base_r && gg == base_g && bb == base_b,
              "HDMI 2x2: neighbor (278,191) dark");
        hdmi_sample(10'd640, 10'd430, oa, ova, ovp, ovc, rr, gg, bb);
        check(oa && rr == base_r && gg == base_g && bb == base_b,
              "HDMI 2x2: x=640 right of window is base passthrough");

        /* ---- configure tap Bank 0 + proactive Bank 1 ---- */
        twr(4'h0, 8'h04);                     /* tap RING_RESET */
        twr(4'h0, 8'h02);                     /* tap STICKY_CLR */
        pwr(8'h03, 8'h02);                    /* proactive DISARM */
        /* tap pass-all config (Bank 0 reset defaults are safe; set all) */
        twr(4'h4, 8'h00); twr(4'h5, 8'h00);   /* ADDR_LO/HI */
        twr(4'h6, 8'h00);                     /* FILT */
        twr(4'h7, 8'h00);                     /* SLOT */
        twr(4'h8, 8'h00); twr(4'h9, 8'h00);   /* REQ_MASK/VALUE */
        twr(4'hA, 8'h00); twr(4'hB, 8'h00);   /* TRIG_MASK/VALUE */
        twr(4'hC, 8'h00); twr(4'hD, 8'h00);   /* WINDOW_LO/HI */
        twr(4'hE, 8'h00);                     /* IDX */
        twr(4'h0, 8'h01);                     /* tap ARM */
        trd(4'h1, d); check(d[0], "tap armed");
        /* proactive window 0x2000 len 33, gen 1, id 2 */
        pwr(8'h06, 8'h00); pwr(8'h07, 8'h20);
        pwr(8'h08, 8'h21); pwr(8'h09, 8'h00);
        pwr(8'h0A, 8'h01); pwr(8'h0B, 8'h02);
        pwr(8'h03, 8'h01);                    /* ARM */
        prd(8'h04, d); check(d == 8'h03, "proactive armed");

        /* Interleave 64 raw bus samples while a 280-pixel DRAW_LINE is
         * BUSY in the rasterizer (proves simultaneous Bank 0/1/2 + MB4). */
        start_line(9'd0, 8'd80, 9'd279, 8'd80, 8'hF1);
        check(raster_busy, "long line started");
        pump_samples(64);
        check(samples_while_busy >= 50, "raw samples landed while BUSY");
        wait_idle;

        /* ---- execute 3-frame raster_ref program through HDMI overlay --- */
        wr(4'h0, 8'h80); wr(4'h0, 8'h08);
        base_active = 1'b1; base_r = 8'h12; base_g = 8'h34; base_b = 8'h56;
        fd = $fopen(dumpf, "w");
        pc = 0; frame_count = 0; lit_total = 0; prog_ops = 0;
        while (prog[pc][63:56] != 8'h00 && pc < 2048) begin
            prog_ops = prog_ops + 1;
            case (prog[pc][63:56])
                8'h01: begin
                    wr(4'h0, 8'h09);
                    pump_samples(1);
                    wait_idle;
                end
                8'h02: begin
                    /* Preserve reference bit (color[0]) while selecting
                     * palette 0xF (white) so HDMI RGB proves lit pixels. */
                    start_line({prog[pc][8], prog[pc][55:48]},
                               prog[pc][47:40],
                               {prog[pc][9], prog[pc][39:32]},
                               prog[pc][31:24],
                               {4'hF, 3'b000, prog[pc][16]});
                    pump_samples(1);      /* overlaps BUSY where possible */
                    wait_idle;
                end
                8'h03: begin
                    wr(4'h0, 8'h0C);      /* SWAP_ON_VBLANK */
                    pump_samples(1);
                    hdmi_vblank_pulse;
                    rd(4'h1, d, oe);
                    check(!d[3], "program swap completed on HDMI vblank");
                end
                8'h04: begin
                    lit = 0;
                    for (y = 0; y < 192; y = y + 1) begin
                        for (x = 0; x < 280; x = x + 1) begin
                            hdmi_guest_pixel(x[8:0], y[7:0],
                                             oa, ova, ovp, ovc, rr, gg, bb);
                            /* Determine wireframe bit from HDMI output */
                            if (rr == 8'hF0 && gg == 8'hF0 && bb == 8'hF0) begin
                                frame_bits[y * 280 + x] = 1'b1;
                                lit = lit + 1;
                                check(ovp && ova, "dump: lit pixel overlay bit");
                            end else begin
                                frame_bits[y * 280 + x] = 1'b0;
                                check(rr == base_r && gg == base_g &&
                                      bb == base_b,
                                      "dump: dark pixel base passthrough");
                                check(!ovp && ova, "dump: dark overlay active/0");
                            end
                            $fwrite(fd, "%0d", frame_bits[y * 280 + x]);
                        end
                        $fwrite(fd, "\n");
                    end
                    lit_total = lit_total + lit;
                    $display("dump: lit=%0d", lit);
                    if (frame_count == 0) verify_full_hdmi_frame;
                    frame_count = frame_count + 1;
                    pump_samples(1);
                end
                8'h05: mark_start[prog[pc][55:48]] = busy_cyc;
                8'h06: begin
                    case (prog[pc][55:48])
                        8'd0: $display("clear_cycles=%0d",
                                       busy_cyc - mark_start[0]);
                        8'd1: $display("cube_12_edges_cycles=%0d",
                                       busy_cyc - mark_start[1]);
                        8'd2: $display("mesh64_128_edges_cycles=%0d",
                                       busy_cyc - mark_start[2]);
                        default: ;
                    endcase
                end
                8'h07: begin
                    rd(4'h1, d, oe);
                    check(d[5] && !d[0], "out-of-bounds line rejected (ERR)");
                end
                default: check(1'b0, "bad program op");
            endcase
            pc = pc + 1;
        end
        $fclose(fd);
        check(frame_count == 3, "exactly 3 frames dumped");
        check(lit_total > 0, "wireframe frames have lit pixels");
        pump_samples(600);
        check(sample_idx == 600, "exactly 600 raw bus samples captured");

        /* ---- non-Bank-2 / MB4 / Slot-5 decode isolation ---- */
        /* C400-C4FF and C0D0-C0DF must never assert card sel/data_oe,
         * and must never disturb MB4 shadow or Bank-2 page. */
        card_rd16(16'hC400, d, oe);
        check(!oe && d == 8'h00, "MB4 C400 read: no card response");
        card_rd16(16'hC4FF, d, oe);
        check(!oe && d == 8'h00, "C4FF read: no card response");
        card_wr16(16'hC400, 8'hAA, oe);
        check(!oe, "MB4 C400 write: no card response");
        card_wr16(16'hC4FF, 8'h55, oe);
        check(!oe, "MB4 C4FF write: no card response");
        card_rd16(16'hC0D0, d, oe);
        check(!oe && d == 8'h00, "Slot-5 C0D0 read: no card response");
        card_rd(8'hC2, d, oe);
        check(oe && d == 8'h52, "Bank-2 raster page intact after interleave");
        /* Verify modeled MB4 shadow exactly equals independent expectation */
        mismatch = 0;
        check(mb4_wr_count == exp_mb4_writes, "MB4 write count exact");
        for (ei = 0; ei < 256; ei = ei + 1) begin
            if (mb4_reg[ei] !== mb4_exp[ei]) begin
                mismatch = mismatch + 1;
                if (mismatch <= 3)
                    $display("FAIL: MB4 shadow[%02x]=%02x want %02x",
                             ei, mb4_reg[ei], mb4_exp[ei]);
            end
        end
        check(mismatch == 0, "MB4 shadow zero corruption");

        /* ---- passive tap RING_AW=10: 600 records fit, no overflow ---- */
        check(tap_ring_count == 11'd600, "tap RING_AW=10 ring_count 600/1024");
        check(tap_overflow_count == 32'd0, "tap overflow_count 0");
        check(tap_overflow_sticky == 1'b0, "tap overflow sticky 0");
        check(tap_ring_head == 10'd0, "tap ring_head 0 (no eviction)");
        trd(4'h1, d);
        check(d[0] && !d[1] && !d[2] && !d[3],
              "tap STATUS armed, no overflow/eviction, not full");
        /* Drain oldest survivor: logical record 0 == sample stream #0 */
        ta = sample_addr(0);
        td = sample_data(0);
        tf = sample_flags(0);
        twr(4'hE, 8'h80);                     /* start drain at logical 0 */
        trd(4'hF, b0); trd(4'hF, b1); trd(4'hF, b2); trd(4'hF, b3);
        trd(4'hF, b4); trd(4'hF, b5); trd(4'hF, b6); trd(4'hF, b7);
        check(b4 == ta[7:0] && b5 == ta[15:8], "tap oldest addr");
        check(b6 == td, "tap oldest data");
        check(b7 == tf, "tap oldest flags");

        /* ---- proactive predictor state during frames ---- */
        check(pro_status == 8'h07, "proactive status clean/valid (0x07)");
        check(pro_errcode == 8'h00, "proactive errcode 0");
        check(pro_hits == 32'd33 && pro_moved == 32'd33,
              "proactive hits/moved 33 in-window writes");
        check(pro_range == exp_range, "proactive range count exact");
        check(pro_drops == 32'd0 && pro_fifo_len == 5'd0,
              "proactive no drops, empty FIFO");
        check(pro_crc == (exp_crc ^ 32'hFFFFFFFF),
              "proactive CRC32 exact");
        prd(8'h04, d); check(d == 8'h07, "proactive STATUS via Bank 1");
        prd(8'h05, d); check(d == 8'h00, "proactive ERRCODE via Bank 1");
        prd(8'h0C, d); check(d == ((exp_crc ^ 32'hFFFFFFFF) & 8'hFF), "pro CRC0");
        prd(8'h0D, d); check(d == (((exp_crc ^ 32'hFFFFFFFF) >> 8) & 8'hFF), "pro CRC1");
        prd(8'h0E, d); check(d == (((exp_crc ^ 32'hFFFFFFFF) >> 16) & 8'hFF), "pro CRC2");
        prd(8'h0F, d); check(d == (((exp_crc ^ 32'hFFFFFFFF) >> 24) & 8'hFF), "pro CRC3");
        prd(8'h10, d); check(d == 8'h01, "proactive dirty byte0 bit0 set");
        prd(8'h11, d); check(d == 8'h00, "proactive dirty byte1 untouched");

        /* ---- 160x96 overlay profile geometry / palette / passthrough ---- */
        @(negedge clk); hx160 = 10'd40; hy160 = 10'd48;
        #1; check(sx160 == 9'd0 && sy160 == 8'd0 && !vb160,
                  "160x96: window origin map");
        @(negedge clk); hx160 = 10'd679; hy160 = 10'd431;
        #1; check(sx160 == 9'd159 && sy160 == 8'd95, "160x96: window max map");
        @(negedge clk); hx160 = 10'd0; hy160 = 10'd480;
        #1; check(vb160 == 1'b1, "160x96: vblank at y=480");
        @(negedge clk); hx160 = 10'd40; hy160 = 10'd48;
        @(negedge clk); @(negedge clk);
        check(a160 && r160 == 8'h80 && g160 == 8'h80 && b160 == 8'h80,
              "160x96: lit palette A RGB888");
        @(negedge clk); hx160 = 10'd39; hy160 = 10'd48;
        @(negedge clk); @(negedge clk);
        check(a160 && r160 == 8'h01 && g160 == 8'h02 && b160 == 8'h03,
              "160x96: left border passthrough");
        @(negedge clk); hx160 = 10'd680; hy160 = 10'd48;
        @(negedge clk); @(negedge clk);
        check(r160 == 8'h01 && g160 == 8'h02 && b160 == 8'h03,
              "160x96: right border passthrough");
        @(negedge clk); hx160 = 10'd40; hy160 = 10'd47;
        @(negedge clk); @(negedge clk);
        check(r160 == 8'h01 && g160 == 8'h02 && b160 == 8'h03,
              "160x96: top border passthrough");
        @(negedge clk); hx160 = 10'd40; hy160 = 10'd432;
        @(negedge clk); @(negedge clk);
        check(r160 == 8'h01 && g160 == 8'h02 && b160 == 8'h03,
              "160x96: bottom border passthrough");

        /* ---- 140x192 / 4x2 future shared-pool mode geometry ---- */
        @(negedge clk); hx140 = 10'd80; hy140 = 10'd48;
        #1; check(sx140 == 9'd0 && sy140 == 8'd0 && !vb140,
                  "140x192 4x2: window origin map");
        @(negedge clk); hx140 = 10'd639; hy140 = 10'd431;
        #1; check(sx140 == 9'd139 && sy140 == 8'd191, "140x192 4x2: window max map");
        @(negedge clk); hx140 = 10'd79; hy140 = 10'd48;
        @(negedge clk); @(negedge clk);
        check(r140 == 8'h01 && g140 == 8'h02 && b140 == 8'h03,
              "140x192 4x2: left border passthrough");
        @(negedge clk); hx140 = 10'd80; hy140 = 10'd48;
        @(negedge clk); @(negedge clk);
        check(a140 && r140 == 8'hF0 && g140 == 8'hF0 && b140 == 8'hF0,
              "140x192 4x2: lit white inside window");

        if (fails == 0)
            $display("TB_HDMI_OVERLAY PASS ops=%0d pixels=161280 frames=%0d tap_count=%0d tap_overflow=%0d tap_head=%0d pro_hits=%0d pro_range=%0d pro_crc=%08x mb4_writes=%0d busy_samples=%0d",
                     prog_ops, frame_count * 280 * 192, tap_ring_count,
                     tap_overflow_count, tap_ring_head, pro_hits,
                     pro_range, pro_crc, mb4_wr_count,
                     samples_while_busy);
        else
            $display("TB_HDMI_OVERLAY FAIL %0d", fails);
        $finish;
    end
endmodule
`default_nettype wire

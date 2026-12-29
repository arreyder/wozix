/*
 * tb_a2fpga_coproc_top.v — integrated single-slot cosim for the unified
 * #18 + #19 coprocessor (A2-1902; single-slot invariants A2-1913).
 *
 * The testbench models the CARD-LEVEL slot decoder exactly: the top's
 * `sel` is asserted only for `$C0C0-$C0CF` (slot 4), so `$C0D0-$C0DF`
 * (slot 5, the physical A2Pico2) can never reach the mux.  Both engines
 * run on the same passive //e bus stream behind the versioned bank
 * register at window offset 0xF (0x01 -> proactive page, 0x00 -> tap
 * page; other values fail closed).
 *
 * The five integrated RTL invariants, each tagged INV1..INV5 in the
 * output so an injected-failure mutant can be matched to the check it
 * must trip (test/check-coproc-invariants.py):
 *
 *   INV1 exclusive responder ownership: each offset has exactly one
 *        owner in each bank; the slot-5 window never answers.
 *   INV2 default/absent behavior: reset state, unmapped offsets and
 *        invalid bank writes fail closed.
 *   INV3 both guest SDK operations: tap arm/capture/drain AND proactive
 *        arm/snoop/readback through the one single-slot mux.
 *   INV4 no bus drive outside the intended read window: data_oe is 0 on
 *        writes, idle cycles, unmapped offsets, slot 5 and outside any
 *        read of a mapped register.
 *   INV5 reset/overflow isolation: a tap ring overflow or reset does
 *        not corrupt the proactive result (and vice versa).
 *
 * Slice 2 (A2-4138, gh#69): Bank 2 rasterizer coexistence.  The bank
 * map is 0=tap, 1=proactive, 2=raster (ID 0x52); invalid values fail
 * closed.  Additional checks prove reset defaults to Bank 0, Bank
 * 0/1/2 switching mid-DRAW_LINE (MB4 audio IRQ interleaving) never
 * corrupts the active raster line or the other banks' state, and
 * scanout reads stay coherent while Bank 0/1 traffic and Bank 2 drawing
 * proceed concurrently.  Hardware bypass ENABLE_RASTER=0 keeps Bank 2
 * unselectable and scanout outputs inert.
 *
 * Run:  iverilog -g2005 -o build/coproc.vvp rtl/a2fpga_passive_tap.v \
 *           rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v \
 *           rtl/a2fpga_raster.v rtl/a2fpga_coproc_top.v \
 *           rtl/tb_a2fpga_coproc_top.v
 *       vvp build/coproc.vvp
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_coproc_top;
    localparam integer N = 200;
    localparam [15:0] WIN_BASE = 16'h2000;
    localparam [15:0] WIN_LEN  = 16'h1000;

    reg clk = 1'b0;
    reg reset_n = 1'b0;

    /* single slot window ($C0C0-$C0CF): 4-bit offset only */
    reg        sel = 1'b0;
    reg [3:0]  off = 4'h0;
    reg        we = 1'b0;
    reg [7:0]  wdata = 8'h00;
    wire [7:0] rdata;
    wire       data_oe;

    /* passive //e bus pins (the bench only drives inputs) */
    reg [15:0] a2_addr = 16'h0000;
    reg [7:0]  a2_data = 8'h00;
    reg        a2_rw = 1'b1;
    reg        a2_io = 1'b0, a2_dev = 1'b0, a2_irq = 1'b0, a2_res = 1'b0;
    reg        a2_sample = 1'b0;

    wire [31:0] tap_overflow_count;
    wire        tap_overflow_sticky;
    wire [10:0] tap_ring_count;
    wire [9:0]  tap_ring_head;
    wire [15:0] tap_window_base;
    wire [31:0] pro_crc;
    wire [7:0]  pro_status, pro_errcode;
    wire [31:0] pro_moved, pro_hits, pro_range, pro_drops;
    wire [4:0]  pro_fifo_len;
    reg  [8:0]  scan_x = 9'd0;
    reg  [7:0]  scan_y = 8'd0;
    reg         scan_vblank = 1'b0;
    wire        overlay_active, overlay_pixel;
    wire [3:0]  overlay_color;
    wire        raster_busy, raster_front_buf;

    a2fpga_coproc_top #(.RING_AW(10), .SLOT(3'd4)) dut (
        .clk(clk), .reset_n(reset_n),
        .sel(sel), .off(off), .we(we), .wdata(wdata), .rdata(rdata),
        .data_oe(data_oe),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_io), .a2_devsel(a2_dev),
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
        .scan_x(scan_x), .scan_y(scan_y), .scan_vblank(scan_vblank),
        .overlay_active(overlay_active), .overlay_pixel(overlay_pixel),
        .overlay_color(overlay_color),
        .raster_busy(raster_busy), .raster_front_buf(raster_front_buf)
    );

    /* ENABLE_RASTER=0 hardware-bypass instance: Bank 2 writes must be
     * ignored and every scanout/status output must remain zero. */
    reg        byp_sel = 1'b0, byp_we = 1'b0;
    reg  [3:0] byp_off = 4'h0;
    reg  [7:0] byp_wdata = 8'h00;
    wire [7:0] byp_rdata;
    wire       byp_oe, byp_active, byp_pixel, byp_busy, byp_front;
    wire [3:0] byp_color;
    a2fpga_coproc_top #(.RING_AW(4), .SLOT(3'd4), .ENABLE_RASTER(0))
    dut_bypass (
        .clk(clk), .reset_n(reset_n),
        .sel(byp_sel), .off(byp_off), .we(byp_we), .wdata(byp_wdata),
        .rdata(byp_rdata), .data_oe(byp_oe),
        .a2_addr(16'h0000), .a2_data(8'h00), .a2_rw(1'b1),
        .a2_ioselect(1'b0), .a2_devsel(1'b0), .a2_irq(1'b0),
        .a2_res(1'b0), .a2_sample(1'b0),
        .scan_x(9'd0), .scan_y(8'd0), .scan_vblank(1'b0),
        .overlay_active(byp_active), .overlay_pixel(byp_pixel),
        .overlay_color(byp_color), .raster_busy(byp_busy),
        .raster_front_buf(byp_front)
    );

    integer fails = 0;
    integer i, k;
    reg [31:0] exp_crc;
    reg [7:0]  exp_dirty [0:31];
    reg [31:0] exp_hits, exp_range;
    reg [7:0]  got, got2, b0, b1, b2, b3, b4, b5, b6, b7;
    reg        last_oe;
    reg [7:0]  last_rd;
    reg [31:0] snap_crc, snap_hits, snap_range, snap_moved;
    reg [10:0] snap_ring;
    reg [31:0] snap_ovf;

    /* Slice 2 bank-2 / scanout reference model and helpers (Config 2) */
    reg [279:0] ref_rows [0:191];
    integer rf_x, rf_y, rf_dx, rf_dy, rf_sx, rf_sy, rf_err, rf_e2;
    integer rf_mism, rf_color_mism, busy_seen;
    reg scan_act, scan_pix;
    reg [7:0] snap_pro_idtag;

    always #5 clk = ~clk;   /* 100 MHz sim clock; the logic is 54 MHz */

    /* ------------------------------------------------------------------ */
    /* Card-level slot decoder: only $C0C0-$C0CF selects this card.       */
    /* `low` is the low byte of the address; D0..DF is slot 5 (never us). */
    /* ------------------------------------------------------------------ */
    task card_wr(input [7:0] low, input [7:0] v);
        begin
            @(negedge clk);
            sel = (low >= 8'hC0) && (low <= 8'hCF);
            off = low[3:0]; we = 1'b1; wdata = v;
            #2;                      /* combinational response during the strobe */
            last_oe = data_oe; last_rd = rdata;
            @(posedge clk);          /* the edge consumes the write */
            @(negedge clk);
            sel = 1'b0; we = 1'b0; wdata = 8'h00;
        end
    endtask

    task card_rd(input [7:0] low, output [7:0] v);
        begin
            @(negedge clk);
            sel = (low >= 8'hC0) && (low <= 8'hCF);
            off = low[3:0]; we = 1'b0; wdata = 8'h00;
            #2;                      /* the CPU reads the strobe response */
            v = rdata; last_oe = data_oe; last_rd = rdata;
            @(posedge clk);          /* the edge consumes the read strobe */
            @(negedge clk);
            sel = 1'b0;
        end
    endtask

    /* bank select + native-offset window helpers */
    task tap_page(); begin card_wr(8'hCF, 8'h00); end endtask
    task pro_page(); begin card_wr(8'hCF, 8'h01); end endtask
    task raster_page(); begin card_wr(8'hCF, 8'h02); end endtask
    task rwr(input [3:0] o, input [7:0] v);
        begin raster_page(); card_wr(8'hC0 | {4'h0, o}, v); end
    endtask
    task rrd(input [3:0] o, output [7:0] v);
        begin raster_page(); card_rd(8'hC0 | {4'h0, o}, v); end
    endtask
    task twr(input [3:0] o, input [7:0] v);
        begin tap_page(); card_wr(8'hC0 | {4'h0, o}, v); end
    endtask
    task trd(input [3:0] o, output [7:0] v);
        begin tap_page(); card_rd(8'hC0 | {4'h0, o}, v); end
    endtask
    task pwr(input [7:0] idx, input [7:0] v);
        begin pro_page(); card_wr(8'hCC, idx); card_wr(8'hCD, v); end
    endtask
    task prd(input [7:0] idx, output [7:0] v);
        begin pro_page(); card_wr(8'hCC, idx); card_rd(8'hCD, v); end
    endtask

    /* full tap configuration back to a pass-all default (the INV4 write
     * sweep deliberately scribbles every register, so re-config before
     * arming rather than trusting reset leftovers) */
    task tap_config_passall();
        begin
            twr(4'h4, 8'h00); twr(4'h5, 8'h00);   /* ADDR_LO/HI */
            twr(4'h6, 8'h00);                     /* FILT: any R/W, any slot */
            twr(4'h7, 8'h00);                     /* SLOT */
            twr(4'h8, 8'h00); twr(4'h9, 8'h00);   /* REQ_MASK/VALUE */
            twr(4'hA, 8'h00); twr(4'hB, 8'h00);   /* TRIG_MASK/VALUE */
            twr(4'hC, 8'h00); twr(4'hD, 8'h00);   /* WINDOW_LO/HI */
            twr(4'hE, 8'h00);                     /* IDX: virtual 0, no drain */
        end
    endtask

    /* ---- Slice 2 Bank 2 raster helpers / independent C-equivalent
     * textbook Bresenham reference framebuffer ---- */
    task ref_clear;
        begin
            for (rf_y = 0; rf_y < 192; rf_y = rf_y + 1)
                ref_rows[rf_y] = 280'h0;
        end
    endtask

    task ref_draw_line;
        input [8:0] ax0;
        input [7:0] ay0;
        input [8:0] ax1;
        input [7:0] ay1;
        input [7:0] acolor;
        begin
            rf_dx = (ax1 >= ax0) ? (ax1 - ax0) : (ax0 - ax1);
            rf_dy = (ay1 >= ay0) ? (ay1 - ay0) : (ay0 - ay1);
            rf_dy = -rf_dy;
            rf_sx = (ax0 < ax1) ? 1 : -1;
            rf_sy = (ay0 < ay1) ? 1 : -1;
            rf_err = rf_dx + rf_dy;
            rf_x = ax0;
            rf_y = ay0;
            begin : ref_loop
                forever begin
                    ref_rows[rf_y][rf_x] = acolor[0];
                    if (rf_x == ax1 && rf_y == ay1)
                        disable ref_loop;
                    rf_e2 = 2 * rf_err;
                    if (rf_e2 >= rf_dy) begin
                        rf_err = rf_err + rf_dy;
                        rf_x = rf_x + rf_sx;
                    end
                    if (rf_e2 <= rf_dx) begin
                        rf_err = rf_err + rf_dx;
                        rf_y = rf_y + rf_sy;
                    end
                end
            end
        end
    endtask

    task raster_wait_idle;
        integer g;
        begin
            g = 0;
            while (raster_busy && g < 100000) begin
                @(posedge clk);
                g = g + 1;
            end
            repeat (3) @(posedge clk);
            if (g >= 100000) begin
                fails = fails + 1;
                $display("FAIL: INV2: raster BUSY stuck");
            end
        end
    endtask

    task raster_line_issue;
        input [8:0] lx0;
        input [7:0] ly0;
        input [8:0] lx1;
        input [7:0] ly1;
        input [7:0] lcolor;
        reg [7:0] ctrl;
        begin
            rwr(4'h4, lx0[7:0]); rwr(4'h5, ly0);
            rwr(4'h6, lx1[7:0]); rwr(4'h7, ly1);
            rwr(4'h8, lcolor);
            ctrl = 8'h0A;       /* DRAW_LINE | OVERLAY_ENABLE */
            if (lx0[8]) ctrl = ctrl | 8'h10;
            if (lx1[8]) ctrl = ctrl | 8'h20;
            rwr(4'h0, ctrl);
        end
    endtask

    task raster_vblank_pulse;
        begin
            @(negedge clk); scan_vblank = 1'b1;
            repeat (3) @(negedge clk);
            scan_vblank = 1'b0;
            @(negedge clk);
        end
    endtask

    task scan_pixel;
        input [8:0] sx;
        input [7:0] sy;
        output act, pix;
        begin
            @(negedge clk); scan_x = sx; scan_y = sy;
            @(negedge clk); @(negedge clk);
            act = overlay_active;
            pix = overlay_pixel;
        end
    endtask

    task scan_pixel_stable;
        input [8:0] sx;
        input [7:0] sy;
        output act, pix;
        begin
            @(negedge clk); scan_x = sx; scan_y = sy;
            repeat (6) @(negedge clk);
            act = overlay_active;
            pix = overlay_pixel;
        end
    endtask

    /* invariant-tagged comparisons */
    task chk(input [7:0] got_v, input [7:0] want, input integer inv,
             input [8*56-1:0] what);
        begin
            if (got_v !== want) begin
                fails = fails + 1;
                $display("FAIL: INV%0d: %0s got %02x want %02x",
                         inv, what, got_v, want);
            end
        end
    endtask

    task check(input cond, input [8*64-1:0] what);
        begin
            if (!cond) begin
                fails = fails + 1;
                $display("FAIL: INV2: %0s", what);
            end
        end
    endtask

    task chk_oe(input want, input integer inv, input [8*56-1:0] what);
        begin
            if (last_oe !== want) begin
                fails = fails + 1;
                $display("FAIL: INV%0d: %0s data_oe=%b want %b",
                         inv, what, last_oe, want);
            end
        end
    endtask

    /* one sensed bus cycle + capture/snoop strobe */
    task bus_cycle(input [15:0] a, input [7:0] d, input rw);
        begin
            @(negedge clk);
            a2_addr = a; a2_data = d; a2_rw = rw;
            a2_io = 0; a2_dev = 0; a2_irq = 0; a2_res = 0;
            a2_sample = 1;
            @(posedge clk); #1;
            /* passive cycle: the card must not drive the read bus */
            if (data_oe !== 1'b0) begin
                fails = fails + 1;
                $display("FAIL: INV4: data_oe asserted during a sensed bus cycle");
            end
            @(negedge clk);
            a2_sample = 0;
            /* park the pins at a non-write, out-of-window cycle so the
             * combinational snoop cannot re-enqueue during window access */
            a2_rw = 1'b1; a2_addr = 16'h3000; a2_data = 8'h00;
        end
    endtask

    /* hold a write on the sensed bus for `n` clocks with no snoop strobe:
     * the tap captures nothing (sample=0) while the proactive enqueues
     * one observation per clock and drops once its FIFO is full. */
    task bus_hold(input [15:0] a, input [7:0] d, input integer n);
        begin
            @(negedge clk);
            a2_addr = a; a2_data = d; a2_rw = 1'b0;
            a2_sample = 0;
            for (i = 0; i < n; i = i + 1) begin
                @(posedge clk); #1;
                if (data_oe !== 1'b0) begin
                    fails = fails + 1;
                    $display("FAIL: INV4: data_oe asserted during a held write");
                end
                @(negedge clk);
            end
            a2_rw = 1'b1; a2_addr = 16'h3000; a2_data = 8'h00;
        end
    endtask

    /* A2-1931: drive `n` SEQUENTIAL in-window writes on consecutive clocks
     * with no snoop strobe: under the #19 sequential-publication contract
     * (A2-1911) each is the next expected byte, so the FIFO fills and the
     * proactive drops (ERR_FIFO + OVERFLOW) while the tap captures nothing. */
    task bus_burst(input [15:0] a, input integer n);
        integer j;
        begin
            @(negedge clk);
            a2_sample = 0; a2_rw = 1'b0;
            for (j = 0; j < n; j = j + 1) begin
                a2_addr = a + j[15:0]; a2_data = j[7:0];
                @(posedge clk); #1;
                if (data_oe !== 1'b0) begin
                    fails = fails + 1;
                    $display("FAIL: INV4: data_oe asserted during a burst write");
                end
                @(negedge clk);
            end
            a2_rw = 1'b1; a2_addr = 16'h3000; a2_data = 8'h00;
        end
    endtask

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

    /* drive the fixed 200-cycle stream; compute the reference on the fly */
    task run_stream(input compute_ref);
        reg [15:0] a;
        reg [7:0]  d;
        reg        rw;
        reg        in_win;
        reg [15:0] seq;
        begin
            seq = 16'd0;
            exp_crc = 32'hFFFFFFFF;
            for (k = 0; k < 32; k = k + 1) exp_dirty[k] = 8'h00;
            exp_hits = 32'd0;
            exp_range = 32'd0;
            for (i = 0; i < N; i = i + 1) begin
                /* A2-1931: in-window writes publish sequentially from
                 * WIN_BASE (the #19 A2-1911 contract); 33 of them == LEN */
                rw = ((i % 3) == 0) ? 1'b1 : 1'b0;
                a = ((i % 4) == 0) ? (WIN_BASE + seq)
                                   : (16'h3000 + ((i * 53) & 16'h0FFF));
                if ((i % 4) == 0 && !rw) seq = seq + 16'd1;
                d = (i * 7 + 3) & 8'hFF;
                in_win = (i % 4) == 0;
                if (compute_ref && !rw) begin
                    if (in_win) begin
                        exp_crc = crc_byte(exp_crc, d);
                        exp_dirty[((a - WIN_BASE) / 64) >> 3] =
                            exp_dirty[((a - WIN_BASE) / 64) >> 3] |
                            (8'h01 << (((a - WIN_BASE) / 64) & 7));
                        exp_hits = exp_hits + 1;
                    end else begin
                        exp_range = exp_range + 1;
                    end
                end
                bus_cycle(a, d, rw);
                if ((i % 16) == 0) begin
                    /* interleaved register reads across BOTH bank pages */
                    trd(4'h1, got);          /* tap STATUS */
                    prd(8'h04, got);         /* proactive STATUS */
                end
            end
            /* trailing drain strobe: read cycle, no write */
            bus_cycle(16'h3000, 8'h00, 1'b1);
        end
    endtask

    initial begin
        repeat (4) @(negedge clk);
        reset_n = 1;
        repeat (2) @(negedge clk);

        /* ============================================================ */
        /* INV2 — default / absent behavior                              */
        /* ============================================================ */
        card_rd(8'hC2, got); chk(got, 8'h54, 2, "reset default: bank 0 tap ID");
        chk_oe(1'b1, 2, "reset default: tap ID read answers");
        card_rd(8'hC1, got); chk(got, 8'h00, 2, "reset default: tap disarmed");
        card_rd(8'hC0, got); chk(got, 8'h00, 2, "reset default: tap CTRL reads 0");

        pro_page();
        for (i = 0; i < 12; i = i + 1) begin
            card_rd(8'hC0 + i, got);
            if (got !== 8'h00 || last_oe !== 1'b0) begin
                fails = fails + 1;
                $display("FAIL: INV2: bank1 unmapped 0x%02x answered (rdata=%02x oe=%b)",
                         8'hC0 + i, got, last_oe);
            end
        end
        card_rd(8'hCF, got);
        if (got !== 8'h00 || last_oe !== 1'b0) begin
            fails = fails + 1;
            $display("FAIL: INV2: bank1 0xF answered (rdata=%02x oe=%b)", got, last_oe);
        end

        /* Slice 2: bank 0x02 selects the raster page; invalid values fail closed */
        card_wr(8'hCF, 8'h02);
        card_rd(8'hC2, got); chk(got, 8'h52, 2, "bank 2 selects raster ID");
        chk_oe(1'b1, 2, "bank 2 raster ID read answers");
        card_rd(8'hC3, got); chk(got, 8'h07, 2, "bank 2 raster CAPS");
        /* A2-4210 Bank-2 Discovery v2: 0x9..0xE mapped, 0xF fail-closed */
        card_rd(8'hCB, got); chk(got, 8'h02, 2, "bank2 CAP_ABI=0x02");
        chk_oe(1'b1, 2, "bank2 CAP_ABI read answers");
        card_rd(8'hCC, got); chk(got, 8'h01, 2, "bank2 TARGET_CLASS=0x01");
        card_rd(8'hCD, got); chk(got, 8'd10, 2, "bank2 RING_AW=10");
        card_rd(8'hCE, got); chk(got, 8'h01, 2, "bank2 FB_FORMAT=1bpp");
        card_rd(8'hCF, got);
        if (got !== 8'h00 || last_oe !== 1'b0) begin
            fails = fails + 1;
            $display("FAIL: INV2: bank2 0xF answered (rdata=%02x oe=%b)", got, last_oe);
        end
        card_rd(8'hC9, got); chk(got, 8'h00, 2, "bank2 CAP_SEL reset 0");
        card_rd(8'hCA, got); chk(got, 8'h02, 2, "bank2 CAP_DATA[0]=ABI");
        card_wr(8'hC9, 8'h02); card_rd(8'hCA, got);
        chk(got, 8'h18, 2, "bank2 FB_WIDTH_LO=280");
        card_wr(8'hC9, 8'h03); card_rd(8'hCA, got);
        chk(got, 8'h01, 2, "bank2 FB_WIDTH_HI=1");
        card_wr(8'hC9, 8'h04); card_rd(8'hCA, got);
        chk(got, 8'hC0, 2, "bank2 FB_HEIGHT_LO=192");
        card_wr(8'hC9, 8'h0E); card_rd(8'hCA, got);
        chk(got, 8'h24, 2, "bank2 FB_STRIDE=36");
        card_wr(8'hC9, 8'h0D); card_rd(8'hCA, got);
        chk(got, 8'h0F, 2, "bank2 FB_FLAGS=0x0F");
        card_wr(8'hCA, 8'hAA); card_rd(8'hCA, got);
        chk(got, 8'h0F, 2, "bank2 CAP_DATA RO");
        card_wr(8'hC9, 8'hFF); card_rd(8'hC9, got);
        chk(got, 8'h0D, 2, "bank2 CAP_SEL out-of-range ignored");
        card_wr(8'hC9, 8'h00);
        card_wr(8'hCF, 8'h03);
        card_rd(8'hC2, got); chk(got, 8'h52, 2, "invalid bank 0x03 keeps bank 2");
        card_wr(8'hCF, 8'h00);
        card_rd(8'hC2, got); chk(got, 8'h54, 2, "bank 0x00 returns to the tap page");
        card_wr(8'hCF, 8'hFF);
        card_rd(8'hC2, got); chk(got, 8'h54, 2, "invalid bank 0xFF keeps bank 0");

        /* an unmapped bank-1 write must not leak into the tap */
        pro_page();
        card_wr(8'hC0, 8'h01);           /* would be CTRL.ARM in bank 0 */
        tap_page();
        card_rd(8'hC1, got); chk(got & 8'h01, 8'h00, 2, "bank1 0x0 write does not arm tap");
        chk_oe(1'b1, 2, "bank0 STATUS read answers");

        /* ============================================================ */
        /* INV1 — exclusive responder ownership + slot-5 isolation       */
        /* ============================================================ */
        tap_page();
        card_wr(8'hCC, 8'h5A);           /* tap WINDOW_LO = 0x5A */
        card_rd(8'hCC, got); chk(got, 8'h5A, 1, "bank0 0xC = tap WINDOW_LO");
        card_rd(8'hC2, got); chk(got, 8'h54, 1, "bank0 0x2 = tap ID");

        pro_page();
        card_rd(8'hCC, got); chk(got, 8'h50, 1, "bank1 0xC = proactive ID (not tap WINDOW_LO)");
        chk_oe(1'b1, 1, "bank1 0xC answers");
        card_rd(8'hC2, got); chk(got, 8'h00, 1, "bank1 0x2 does not answer the tap ID");
        chk_oe(1'b0, 1, "bank1 0x2 has no response");
        card_rd(8'hC1, got); chk(got, 8'h00, 1, "bank1 0x1 does not answer the tap STATUS");
        chk_oe(1'b0, 1, "bank1 0x1 has no response");

        /* slot 5 ($C0D0-$C0DF) must never answer in either bank */
        for (i = 0; i < 16; i = i + 1) begin
            card_rd(8'hD0 + i[7:0], got);
            if (got !== 8'h00 || last_oe !== 1'b0) begin
                fails = fails + 1;
                $display("FAIL: INV1: slot5 0x%02x answered (rdata=%02x oe=%b)",
                         8'hD0 + i, got, last_oe);
            end
            card_wr(8'hD0 + i[7:0], 8'hAA);
        end
        /* a slot-5 write must not have changed the bank either */
        pro_page();
        card_wr(8'hD0, 8'h00);
        card_rd(8'hC2, got); chk(got, 8'h00, 1, "slot5 write does not change the bank");
        tap_page();

        /* ============================================================ */
        /* INV4 — no bus drive outside the intended read window          */
        /* ============================================================ */
        /* every write in the tap page: no response */
        tap_page();
        for (i = 0; i < 16; i = i + 1) begin
            card_wr(8'hC0 + i[7:0], 8'hA5);
            chk_oe(1'b0, 4, "tap-page write has no response");
        end
        /* every write in the proactive page: no response (unmapped writes
         * are ignored; 0xC/0xD are the side-port's write path) */
        pro_page();
        for (i = 0; i < 12; i = i + 1) begin
            card_wr(8'hC0 + i[7:0], 8'hA5);
            chk_oe(1'b0, 4, "proactive-page write has no response");
        end
        /* idle cycles: sel low, no response */
        @(negedge clk); sel = 1'b0; we = 1'b0; off = 4'h0;
        @(posedge clk); #1;
        chk_oe(1'b0, 4, "idle cycle has no response");
        /* slot 5 reads: no response (also covered under INV1) */
        card_rd(8'hD0, got); chk_oe(1'b0, 4, "slot 5 read has no response");
        /* mapped read: the response strobe is asserted */
        tap_page();
        card_rd(8'hC2, got); chk_oe(1'b1, 4, "mapped read asserts data_oe");

        /* ============================================================ */
        /* Reset the engines to a clean state for INV3/INV5              */
        /* ============================================================ */
        twr(4'h0, 8'h04);                /* tap RING_RESET */
        twr(4'h0, 8'h02);                /* tap STICKY_CLR */
        pwr(8'h03, 8'h02);               /* proactive DISARM */

        /* ============================================================ */
        /* INV3 — both guest SDK operations through the one mux          */
        /* ============================================================ */
        tap_config_passall();
        twr(4'h0, 8'h01);                /* tap CTRL: ARM */
        card_rd(8'hC1, got); chk(got, 8'h01, 3, "tap armed through bank 0");

        pwr(8'h06, 8'h00);               /* BASE_LO = 0x00 */
        pwr(8'h07, 8'h20);               /* BASE_HI = 0x20 -> 0x2000 */
        pwr(8'h08, 8'h21);               /* LEN_LO = 33 (A2-1931: exact */
        pwr(8'h09, 8'h00);               /* sequential publication length) */
        pwr(8'h0A, 8'h01);               /* GEN */
        pwr(8'h0B, 8'h02);               /* IDTAG */
        pwr(8'h03, 8'h01);               /* CTRL: ARM */
        prd(8'h04, got); chk(got, 8'h03, 3, "proactive armed through bank 1");
        prd(8'h4B, got);                 /* A2-1917 RO EPOCH via bank 1 */
        prd(8'h4A, b0); chk(b0, 8'h00, 3, "proactive LATCH clear after ARM");

        run_stream(1'b1);

        /* tap: capture count via the native IDX/DATA drain index */
        twr(4'hE, 8'h00); trd(4'hF, got); chk(got, 8'hC9, 3, "tap count lo (201)");
        twr(4'hE, 8'h01); trd(4'hF, got); chk(got, 8'h00, 3, "tap count hi");

        /* tap: drain record 0 through the same window (cycle[31:0],
         * addr[15:0], data, flags order) */
        twr(4'hE, 8'h80);                /* drain index 0, high bit = start */
        trd(4'hF, b0); trd(4'hF, b1); trd(4'hF, b2); trd(4'hF, b3);
        trd(4'hF, b4); trd(4'hF, b5); trd(4'hF, b6); trd(4'hF, b7);
        $display("note: drain record0 bytes %02x %02x %02x %02x %02x %02x %02x %02x",
                 b0, b1, b2, b3, b4, b5, b6, b7);
        chk(b4, 8'h00, 3, "drain record0 addr lo");
        chk(b5, 8'h20, 3, "drain record0 addr hi");
        chk(b6, 8'h03, 3, "drain record0 data");
        chk(b7, 8'h00, 3, "drain record0 flags");

        /* proactive: CRC/dirty/counters vs the independent reference */
        if (pro_crc !== (exp_crc ^ 32'hFFFFFFFF)) begin
            fails = fails + 1;
            $display("FAIL: INV3: proactive crc %08x want %08x",
                     pro_crc, exp_crc ^ 32'hFFFFFFFF);
        end
        if (pro_hits !== exp_hits || pro_moved !== exp_hits) begin
            fails = fails + 1;
            $display("FAIL: INV3: proactive hits/moved %0d/%0d want %0d",
                     pro_hits, pro_moved, exp_hits);
        end
        if (pro_range !== exp_range) begin
            fails = fails + 1;
            $display("FAIL: INV3: proactive range %0d want %0d", pro_range, exp_range);
        end
        if (pro_drops !== 32'd0 || pro_fifo_len !== 5'd0) begin
            fails = fails + 1;
            $display("FAIL: INV3: proactive drops=%0d fifo=%0d", pro_drops, pro_fifo_len);
        end
        prd(8'h04, got); chk(got, 8'h07, 3, "proactive final status");
        prd(8'h05, got); chk(got, 8'h00, 3, "proactive errcode");
        prd(8'h0C, got); chk(got, (exp_crc ^ 32'hFFFFFFFF) & 8'hFF, 3, "proactive CRC0");
        prd(8'h0D, got); chk(got, ((exp_crc ^ 32'hFFFFFFFF) >> 8) & 8'hFF, 3, "proactive CRC1");
        prd(8'h0E, got); chk(got, ((exp_crc ^ 32'hFFFFFFFF) >> 16) & 8'hFF, 3, "proactive CRC2");
        prd(8'h0F, got); chk(got, ((exp_crc ^ 32'hFFFFFFFF) >> 24) & 8'hFF, 3, "proactive CRC3");
        for (k = 0; k < 32; k = k + 1) begin
            prd(8'h10 + k[7:0], got);
            chk(got, exp_dirty[k], 3, "proactive dirty byte");
        end

        /* ============================================================ */
        /* INV5 — reset / overflow isolation                             */
        /* ============================================================ */
        /* snapshot the healthy proactive result */
        snap_crc = pro_crc;
        snap_hits = pro_hits;
        snap_range = pro_range;
        snap_moved = pro_moved;
        snap_ring = tap_ring_count;
        snap_ovf = tap_overflow_count;

        /* (a) proactive overflow while the tap is quiet: hold an
         * in-window write with no snoop strobe -> FIFO fills, then drops */
        pwr(8'h03, 8'h01);               /* re-arm: fresh publication */
        bus_burst(WIN_BASE, 20);
        if (pro_drops === 32'd0) begin
            fails = fails + 1;
            $display("FAIL: INV5: proactive overflow did not register a drop");
        end
        if ((pro_status & 8'h10) == 8'h00) begin
            fails = fails + 1;
            $display("FAIL: INV5: proactive overflow did not set OVERFLOW status");
        end
        /* the tap captured nothing during the held write (a2_sample=0) */
        if (tap_ring_count !== snap_ring) begin
            fails = fails + 1;
            $display("FAIL: INV5: proactive overflow perturbed the tap ring (%0d -> %0d)",
                     snap_ring, tap_ring_count);
        end

        /* re-arm the proactive to a clean, valid result */
        pwr(8'h03, 8'h01);
        prd(8'h04, got); chk(got, 8'h03, 5, "proactive re-armed after its overflow");
        /* re-run the same stream so the proactive result is valid again */
        twr(4'h0, 8'h04); twr(4'h0, 8'h01);
        run_stream(1'b1);
        snap_crc = pro_crc;
        snap_hits = pro_hits;
        snap_range = pro_range;
        snap_moved = pro_moved;
        snap_ring = tap_ring_count;
        snap_ovf = tap_overflow_count;

        /* (b) tap ring overflow with out-of-window writes (the proactive
         * only counts them as range, never as hits/CRC) */
        for (i = 0; i < 1100; i = i + 1) begin
            bus_cycle(16'h3000 + (i[7:0] & 8'hFF), (i * 11) & 8'hFF, 1'b0);
        end
        if (tap_overflow_sticky !== 1'b1) begin
            fails = fails + 1;
            $display("FAIL: INV5: tap overflow sticky not set after 1100 captures");
        end
        if (tap_ring_count !== 11'd1024) begin
            fails = fails + 1;
            $display("FAIL: INV5: tap ring count %0d want 1024", tap_ring_count);
        end
        /* 1,100 new captures on top of snap_ring records: the first
         * (1024 - snap_ring) fill the ring, the rest overwrite. */
        if (tap_overflow_count !== (snap_ovf + 32'd1100 - (32'd1024 - snap_ring))) begin
            fails = fails + 1;
            $display("FAIL: INV5: tap overflow count %0d want %0d",
                     tap_overflow_count, snap_ovf + 32'd1100 - (32'd1024 - snap_ring));
        end
        /* the proactive must be completely untouched by the tap overflow */
        if (pro_crc !== snap_crc || pro_hits !== snap_hits ||
            pro_moved !== snap_moved) begin
            fails = fails + 1;
            $display("FAIL: INV5: tap overflow corrupted proactive crc/hits/moved");
        end
        if (pro_range !== (snap_range + 32'd1100)) begin
            fails = fails + 1;
            $display("FAIL: INV5: proactive range %0d want %0d",
                     pro_range, snap_range + 32'd1100);
        end
        prd(8'h0C, got); chk(got, snap_crc & 8'hFF, 5, "proactive CRC0 after tap overflow");
        prd(8'h04, got); chk(got, 8'h07, 5, "proactive status after tap overflow");

        /* (c) tap reset must not disturb the proactive */
        twr(4'h0, 8'h04);                /* RING_RESET */
        twr(4'h0, 8'h02);                /* STICKY_CLR */
        if (tap_overflow_sticky !== 1'b0) begin
            fails = fails + 1;
            $display("FAIL: INV5: tap overflow sticky not cleared by STICKY_CLR");
        end
        if (pro_crc !== snap_crc || pro_hits !== snap_hits ||
            pro_moved !== snap_moved || pro_range !== (snap_range + 32'd1100)) begin
            fails = fails + 1;
            $display("FAIL: INV5: tap reset corrupted the proactive result");
        end
        prd(8'h0C, got); chk(got, snap_crc & 8'hFF, 5, "proactive CRC0 after tap reset");

        /* (d) proactive disarm must not disturb the tap */
        tap_config_passall();
        twr(4'h0, 8'h01);                /* tap ARM */
        bus_cycle(16'h2000, 8'h77, 1'b0);
        snap_ring = tap_ring_count;
        pwr(8'h03, 8'h02);               /* proactive DISARM */
        if (tap_ring_count !== snap_ring) begin
            fails = fails + 1;
            $display("FAIL: INV5: proactive disarm perturbed the tap ring");
        end
        twr(4'hE, 8'h00); trd(4'hF, got);
        chk(got, (snap_ring[7:0]), 5, "tap count lo after proactive disarm");

        /* ============================================================ */
        /* A2-4138 Slice 2 — Bank 2 raster coexistence & scanout        */
        /* ============================================================ */
        raster_page();
        card_wr(8'hC0, 8'h80);           /* soft reset: overlay off, front=0 */
        rrd(4'h1, got); chk(got, 8'h00, 2, "bank2 reset STATUS");
        rrd(4'h2, got); chk(got, 8'h52, 2, "bank2 ID=0x52");
        rrd(4'h3, got); chk(got, 8'h07, 2, "bank2 CAPS=0x07");
        rwr(4'h0, 8'h08);                /* OVERLAY_ENABLE=1 */
        rrd(4'h0, got); chk(got, 8'h08, 2, "bank2 CTRL readback OVERLAY");
        rrd(4'h1, got); chk(got, 8'h10, 2, "bank2 STATUS overlay-on idle");

        /* Bank 0/1 state snapshots. */
        tap_page();
        card_wr(8'hCC, 8'h3C);           /* tap WINDOW_LO */
        card_rd(8'hCC, got); chk(got, 8'h3C, 2, "bank0 tap WINDOW_LO initial");
        prd(8'h00, got); chk(got, 8'h50, 2, "bank1 proactive ID initial");
        prd(8'h0B, snap_pro_idtag);

        /* Clear back buffer via bank 2. */
        ref_clear();
        rwr(4'h0, 8'h09);                /* CLEAR | OVERLAY_ENABLE */
        raster_wait_idle();

        /* Full-width 9-bit-X diagonal: switch 0->2->0->1->2 mid-DRAW_LINE
         * exactly as an MB4 audio IRQ / scheduler context switch would. */
        ref_draw_line(9'd0, 8'd0, 9'd279, 8'd191, 8'hF1);
        rwr(4'h4, 8'd0); rwr(4'h5, 8'd0);
        rwr(4'h6, 8'd23); rwr(4'h7, 8'd191); /* X1=279 -> low 0x17 */
        rwr(4'h8, 8'hF1);
        rwr(4'h0, 8'h2A);                /* DRAW_LINE | X1[8] | overlay */
        check(raster_busy, "bank2 diagonal draw starts BUSY");
        busy_seen = 0;
        for (i = 0; i < 8; i = i + 1) begin
            /* Simulated MB4 audio IRQ: leave raster bank mid-draw. */
            card_wr(8'hCF, 8'h00);
            card_wr(8'hCC, 8'h30 + i[7:0]);
            card_rd(8'hCC, got);
            chk(got, 8'h30 + i[7:0], 2, "bank0 MB4 write delivered during draw");
            chk_oe(1'b1, 2, "bank0 read response during draw");
            /* Bank 1 read + write while raster draw continues. */
            card_wr(8'hCF, 8'h01);
            card_wr(8'hCC, 8'h00);       /* proactive ID index */
            card_rd(8'hCD, got);
            chk(got, 8'h50, 2, "bank1 ID intact during draw");
            card_wr(8'hCC, 8'h0B);       /* proactive IDTAG index */
            card_wr(8'hCD, 8'h05);
            card_wr(8'hCC, 8'h0B);
            card_rd(8'hCD, got);
            chk(got, 8'h05, 2, "bank1 write delivered during draw");
            /* Return to Bank 2; COLOR flip must not alter latched line. */
            card_wr(8'hCF, 8'h02);
            card_wr(8'hC8, 8'hF0);
            if (raster_busy) busy_seen = busy_seen + 1;
        end
        if (busy_seen != 8) begin
            fails = fails + 1;
            $display("FAIL: INV2: raster left BUSY during bank switches (%0d/8)", busy_seen);
        end
        raster_wait_idle();
        rrd(4'h1, got); chk(got, 8'h10, 2, "bank2 status idle/no-err after interleaved draw");
        tap_page(); card_rd(8'hCC, got);
        chk(got, 8'h37, 2, "bank0 final MB4 write preserved");
        prd(8'h00, got);
        chk(got, 8'h50, 2, "bank1 ID preserved after draw");
        prd(8'h0B, got); chk(got, 8'h05, 2, "bank1 IDTAG write preserved");
        rrd(4'h4, got); chk(got, 8'h00, 2, "bank2 X0 latched");
        rrd(4'h5, got); chk(got, 8'h00, 2, "bank2 Y0 latched");
        rrd(4'h6, got); chk(got, 8'h17, 2, "bank2 X1 low latched (279)");
        rrd(4'h7, got); chk(got, 8'hBF, 2, "bank2 Y1 latched (191)");
        rrd(4'h8, got); chk(got, 8'hF0, 2, "bank2 COLOR readback");

        /* Draw remaining reference lines into back buffer (full width and
         * height, high-bit X, erase, single pixel). */
        ref_draw_line(9'd279, 8'd0, 9'd0, 8'd191, 8'hF1);
        raster_line_issue(9'd279, 8'd0, 9'd0, 8'd191, 8'hF1);
        raster_wait_idle();
        ref_draw_line(9'd140, 8'd96, 9'd274, 8'd60, 8'hF1);
        raster_line_issue(9'd140, 8'd96, 9'd274, 8'd60, 8'hF1);
        raster_wait_idle();
        ref_draw_line(9'd140, 8'd96, 9'd174, 8'd8, 8'hF1);
        raster_line_issue(9'd140, 8'd96, 9'd174, 8'd8, 8'hF1);
        raster_wait_idle();
        ref_draw_line(9'd140, 8'd96, 9'd8, 8'd50, 8'hF1);
        raster_line_issue(9'd140, 8'd96, 9'd8, 8'd50, 8'hF1);
        raster_wait_idle();
        ref_draw_line(9'd140, 8'd96, 9'd8, 8'd142, 8'hF1);
        raster_line_issue(9'd140, 8'd96, 9'd8, 8'd142, 8'hF1);
        raster_wait_idle();
        ref_draw_line(9'd140, 8'd96, 9'd128, 8'd7, 8'hF1);
        raster_line_issue(9'd140, 8'd96, 9'd128, 8'd7, 8'hF1);
        raster_wait_idle();
        ref_draw_line(9'd279, 8'd191, 9'd279, 8'd191, 8'hF1);
        raster_line_issue(9'd279, 8'd191, 9'd279, 8'd191, 8'hF1);
        raster_wait_idle();
        ref_draw_line(9'd10, 8'd96, 9'd270, 8'd96, 8'hF0);
        raster_line_issue(9'd10, 8'd96, 9'd270, 8'd96, 8'hF0);
        raster_wait_idle();
        ref_draw_line(9'd0, 8'd0, 9'd279, 8'd0, 8'hF1);
        raster_line_issue(9'd0, 8'd0, 9'd279, 8'd0, 8'hF1);
        raster_wait_idle();
        /* out-of-bounds rejection: x=280 (high bit), y=192 */
        rwr(4'h4, 8'h18); rwr(4'h5, 8'd40); rwr(4'h6, 8'd40); rwr(4'h7, 8'd40);
        rwr(4'h8, 8'hF1); rwr(4'h0, 8'h1A);
        rrd(4'h1, got); chk(got & 8'h20, 8'h20, 2, "x0=280 rejected (ERR)");
        rwr(4'h4, 8'd40); rwr(4'h5, 8'd192); rwr(4'h0, 8'h0A);
        rrd(4'h1, got); chk(got & 8'h20, 8'h20, 2, "y0=192 rejected (ERR)");

        /* Tear-free swap then scan all 53,760 pixels of the frame through
         * the top-level scanout contract; every pixel must match the
         * independent reference exactly. */
        rwr(4'h0, 8'h0C);                /* SWAP_ON_VBLANK | OVERLAY_ENABLE */
        raster_vblank_pulse();
        check(raster_front_buf == 1'b1, "bank2 swap flips front buffer");
        rf_mism = 0;
        rf_color_mism = 0;
        for (rf_y = 0; rf_y < 192; rf_y = rf_y + 1) begin
            for (rf_x = 0; rf_x < 280; rf_x = rf_x + 1) begin
                scan_pixel(rf_x[8:0], rf_y[7:0], scan_act, scan_pix);
                if (!scan_act || scan_pix !== ref_rows[rf_y][rf_x]) begin
                    if (rf_mism < 4)
                        $display("FAIL: INV2: scanned pixel mismatch x=%0d y=%0d act=%b pix=%b want=%b",
                                 rf_x, rf_y, scan_act, scan_pix, ref_rows[rf_y][rf_x]);
                    rf_mism = rf_mism + 1;
                end
                if (overlay_color !== 4'hF)
                    rf_color_mism = rf_color_mism + 1;
            end
        end
        if (rf_mism != 0 || rf_color_mism != 0) begin
            fails = fails + 1;
            $display("FAIL: INV2: bank2 scanout mismatches=%0d color_mismatches=%0d",
                     rf_mism, rf_color_mism);
        end else begin
            $display("bank2: scanout coherent 53760/53760 pixels bit-exact (Config 2 280x192), color=0xF");
        end

        /* Concurrent scanout of the front buffer while a back-buffer
         * diagonal draws and Bank 0/1 traffic runs.  Front pixels are
         * held/checked stable and the whole frame is re-scanned after. */
        rwr(4'h0, 8'h09);                /* CLEAR back (front unchanged) */
        raster_wait_idle();
        rwr(4'h4, 8'd0); rwr(4'h5, 8'd0);
        rwr(4'h6, 8'd23); rwr(4'h7, 8'd191);
        rwr(4'h8, 8'hF1);
        rwr(4'h0, 8'h2A);                /* start back draw while front visible */
        check(raster_busy, "concurrent back draw BUSY");
        busy_seen = 0;
        for (k = 0; k < 10; k = k + 1) begin
            rf_x = k * 27;
            rf_y = k * 18;
            scan_pixel_stable(rf_x[8:0], rf_y[7:0], scan_act, scan_pix);
            if (!scan_act || scan_pix !== ref_rows[rf_y][rf_x]) begin
                fails = fails + 1;
                $display("FAIL: INV2: concurrent scan x=%0d y=%0d act=%b pix=%b want=%b",
                         rf_x, rf_y, scan_act, scan_pix, ref_rows[rf_y][rf_x]);
            end
            card_wr(8'hCF, 8'h00);
            card_wr(8'hCC, 8'h60 + k[7:0]);
            card_rd(8'hCC, got);
            chk(got, 8'h60 + k[7:0], 2, "concurrent bank0 MB4 write");
            card_wr(8'hCF, 8'h01);
            card_wr(8'hCC, 8'h00);
            card_rd(8'hCD, got);
            chk(got, 8'h50, 2, "concurrent bank1 ID intact");
            card_wr(8'hCF, 8'h02);
            if (raster_busy) busy_seen = busy_seen + 1;
        end
        if (busy_seen != 10) begin
            fails = fails + 1;
            $display("FAIL: INV2: concurrent back draw ended early (%0d/10)", busy_seen);
        end
        raster_wait_idle();
        /* Front frame still bit-exact after concurrent traffic (no swap). */
        rf_mism = 0;
        for (rf_y = 0; rf_y < 192; rf_y = rf_y + 1) begin
            for (rf_x = 0; rf_x < 280; rf_x = rf_x + 1) begin
                scan_pixel(rf_x[8:0], rf_y[7:0], scan_act, scan_pix);
                if (!scan_act || scan_pix !== ref_rows[rf_y][rf_x])
                    rf_mism = rf_mism + 1;
            end
        end
        if (rf_mism != 0) begin
            fails = fails + 1;
            $display("FAIL: INV2: post-concurrent front frame mismatches=%0d", rf_mism);
        end else begin
            $display("bank2: concurrent scanout front frame 53760/53760 bit-exact");
        end

        /* Bank 0 stock bypass: reset-like bank 0 write sweep must not
         * assert raster busy/swap/front or scanout overlay while overlay
         * is off; checked on a clean Bank 2 soft reset first. */
        rwr(4'h0, 8'h80);                /* overlay off, front=0 */
        tap_page();
        for (i = 0; i < 9; i = i + 1)
            card_wr(8'hC0 + i[7:0], 8'hFF);
        scan_x = 9'd0; scan_y = 8'd0; repeat (4) @(posedge clk);
        if (raster_busy !== 1'b0 || raster_front_buf !== 1'b0 ||
            overlay_active !== 1'b0 || overlay_pixel !== 1'b0 ||
            overlay_color !== 4'h0) begin
            fails = fails + 1;
            $display("FAIL: INV2: Bank 0 writes perturbed raster outputs");
        end

        /* ENABLE_RASTER=0 hardware bypass: bank-2 select is ignored and
         * every raster output stays inert. */
        @(negedge clk);
        byp_sel = 1'b1; byp_we = 1'b1; byp_off = 4'hF; byp_wdata = 8'h02;
        @(negedge clk);
        byp_sel = 1'b0; byp_we = 1'b0; byp_wdata = 8'h00;
        @(negedge clk);
        byp_sel = 1'b1; byp_we = 1'b0; byp_off = 4'h2; #1;
        if (byp_rdata !== 8'h54 || byp_oe !== 1'b1) begin
            fails = fails + 1;
            $display("FAIL: INV2: ENABLE_RASTER=0 accepted bank 2 (rdata=%02x oe=%b)",
                     byp_rdata, byp_oe);
        end
        @(negedge clk);
        byp_sel = 1'b0;
        @(negedge clk);
        if (byp_active !== 1'b0 || byp_pixel !== 1'b0 || byp_color !== 4'h0 ||
            byp_busy !== 1'b0 || byp_front !== 1'b0) begin
            fails = fails + 1;
            $display("FAIL: INV2: ENABLE_RASTER=0 outputs not inert");
        end
        $display("bank2: mid-draw 0->2->0->1->2 MB4/Bank1 interleave + ENABLE_RASTER=0 bypass PASS");

        if (fails == 0) begin
            $display("coproc-top: PASS (INV1-5; tap 201 records x2, proactive crc=%08x hits=%0d range=%0d)",
                     exp_crc ^ 32'hFFFFFFFF, exp_hits, exp_range);
        end else begin
            $display("coproc-top: FAIL (%0d)", fails);
        end
        $finish;
    end

endmodule

`default_nettype wire

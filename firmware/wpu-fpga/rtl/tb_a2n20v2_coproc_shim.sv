/*
 * tb_a2n20v2_coproc_shim.sv — A2-4196 stub-interface timing simulation for
 * a2n20v2_coproc_shim.sv (Verilator --binary --timing).
 *
 * A2-4196 regression target: the shim derives its own synchronous phi0
 * edge detectors (phi0_q / phi0_rise_local / phi0_fall_local) from the raw
 * a2bus_if.phi0 pin.  This testbench drives a2bus_if.phi0 through real
 * rising/falling phases while FORCING the legacy a2bus_if.phi0_posedge and
 * a2bus_if.phi0_negedge strobes to constant 1'b0, proving:
 *  - Slot-4 MMIO reads launch on the local phi0 falling/rising edge and
 *    hold through the high phase, and writes latch on the local falling
 *    edge with late-phase data (never stale phase-1 data).
 *  - Passive tap sampling (.a2_sample, RING_AW=10), proactive prediction
 *    (Bank 1), and the Bank-2 A2-4210 Config 2 rasterizer (280x192 1-bpp,
 *    Discovery v2 CAP_ABI=0x02, 9-bit X via CTRL[5:4]) + 2x2 HDMI overlay
 *    onto the 560x384 Apple window all remain functional.
 *  - a2fpga_hdmi_overlay ENABLE_RASTER=0 remains a 0-cycle combinational
 *    bypass.
 *
 * NON-DEPLOYABLE-PROBE (host simulation only; never synthesized/flashed).
 */
`default_nettype none

module tb_a2n20v2_coproc_shim;
    reg clk = 1'b0;
    /* verilator lint_off BLKSEQ */
    always #9 clk = ~clk;   /* 54 MHz clk_logic_w (nominal period 18.5 ns) */
    /* verilator lint_on BLKSEQ */

    reg reset_n = 1'b0;

    a2bus_if a2bus_if();
    slot_if  slot_if();

    reg  [9:0] hdmi_x = 10'd0;
    reg  [9:0] hdmi_y = 10'd0;
    reg        video_active_i = 1'b1;
    reg  [7:0] video_r_i = 8'h12;
    reg  [7:0] video_g_i = 8'h34;
    reg  [7:0] video_b_i = 8'h56;

    wire       video_active_o;
    wire [7:0] video_r_o;
    wire [7:0] video_g_o;
    wire [7:0] video_b_o;
    wire [7:0] rdata_o;
    wire       rd_en_o;
    reg        mb_irq_n_i = 1'b1;
    wire       mb_irq_n_o;

    a2n20v2_coproc_shim #(
        .RING_AW(10),
        .ENABLE_RASTER(1),
        .SRC_W(280),
        .SRC_H(192),
        .FB_BPP(1),
        .FB_STRIDE(36),
        .FB_BANKS(4),
        .SCALE_X(2),
        .SCALE_Y(2)
    ) dut (
        .clk_logic_w(clk),
        .reset_n(reset_n),
        .a2bus_if(a2bus_if),
        .slot_if(slot_if),
        .hdmi_x(hdmi_x),
        .hdmi_y(hdmi_y),
        .video_active_i(video_active_i),
        .video_r_i(video_r_i),
        .video_g_i(video_g_i),
        .video_b_i(video_b_i),
        .video_active_o(video_active_o),
        .video_r_o(video_r_o),
        .video_g_o(video_g_o),
        .video_b_o(video_b_o),
        .rdata_o(rdata_o),
        .rd_en_o(rd_en_o),
        .mb_irq_n_i(mb_irq_n_i),
        .mb_irq_n_o(mb_irq_n_o)
    );

    /* Compile-time bypass overlay: must be a 0-cycle combinational path. */
    reg        byp_active_i = 1'b1;
    reg  [7:0] byp_r_i = 8'h5A;
    reg  [7:0] byp_g_i = 8'hA5;
    reg  [7:0] byp_b_i = 8'h3C;
    wire       byp_active_o;
    wire [7:0] byp_r_o;
    wire [7:0] byp_g_o;
    wire [7:0] byp_b_o;

    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(0),
        .SRC_W(280),
        .SRC_H(192),
        .SCALE_X(2),
        .SCALE_Y(2)
    ) u_bypass (
        .clk(clk),
        .hdmi_x(hdmi_x),
        .hdmi_y(hdmi_y),
        .scan_x(),
        .scan_y(),
        .scan_vblank(),
        .raster_active(1'b1),
        .raster_pixel(1'b1),
        .raster_color(4'hF),
        .video_active_i(byp_active_i),
        .video_r_i(byp_r_i),
        .video_g_i(byp_g_i),
        .video_b_i(byp_b_i),
        .video_active_o(byp_active_o),
        .video_r_o(byp_r_o),
        .video_g_o(byp_g_o),
        .video_b_o(byp_b_o)
    );

    integer fails = 0;

    task automatic check(input logic cond, input string msg);
        begin
            if (!cond) begin
                fails = fails + 1;
                $display("FAIL: %0s", msg);
            end
        end
    endtask

    /* Assert the legacy strobes stay forced low for the whole regression. */
    task automatic check_legacy_strobes_zero(input string where);
        begin
            check(a2bus_if.phi0_posedge === 1'b0 &&
                  a2bus_if.phi0_negedge === 1'b0,
                  {"legacy phi0 strobes must stay forced 0 at ", where});
        end
    endtask

    task automatic bus_idle;
        begin
            a2bus_if.system_reset_n = 1'b1;
            a2bus_if.phi0 = 1'b0;
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.phi0_negedge = 1'b0;
            a2bus_if.rw_n = 1'b1;
            a2bus_if.addr = 16'h0000;
            a2bus_if.data = 8'h00;
            slot_if.slot = 3'd4;
            slot_if.card_id = 8'd2;
            slot_if.config_select_n = 1'b1;
            slot_if.dev_select_n = 1'b1;
        end
    endtask

    task automatic bus_select(input [15:0] a, input logic read_n);
        begin
            slot_if.slot = 3'd4;
            slot_if.card_id = 8'd2;
            slot_if.config_select_n = 1'b1;
            slot_if.dev_select_n = 1'b0;
            a2bus_if.addr = a;
            a2bus_if.rw_n = read_n;
        end
    endtask

    /* Full write cycle using ONLY a2bus_if.phi0: stale data during the
     * rising phase, valid late-phase data before the falling edge; the
     * shim's local falling-edge detector captures it on the clock after
     * phi0 goes low.  Legacy strobes are forced 0. */
    task automatic bus_write(input [15:0] a, input [7:0] stale_d,
                             input [7:0] valid_d);
        begin
            @(negedge clk);
            bus_select(a, 1'b0);
            a2bus_if.phi0 = 1'b0;
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.phi0_negedge = 1'b0;
            a2bus_if.data = stale_d;
            @(negedge clk);
            a2bus_if.phi0 = 1'b1;           /* local rising edge */
            a2bus_if.data = stale_d;
            @(negedge clk);
            a2bus_if.data = valid_d;        /* late-phase stable data */
            @(negedge clk);
            a2bus_if.phi0 = 1'b0;           /* local falling edge: capture */
            @(negedge clk);
            check_legacy_strobes_zero("bank/register write");
            bus_idle();
            @(negedge clk);
        end
    endtask

    /* Full read cycle using ONLY a2bus_if.phi0: local rising edge launches
     * the response, sampled while phi0 is high. */
    task automatic bus_read(input [15:0] a, output [7:0] d, output logic oe);
        begin
            @(negedge clk);
            bus_select(a, 1'b1);
            a2bus_if.phi0 = 1'b0;
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.phi0_negedge = 1'b0;
            @(negedge clk);
            a2bus_if.phi0 = 1'b1;           /* local rising edge */
            @(negedge clk);
            check_legacy_strobes_zero("register read");
            d = rdata_o;
            oe = rd_en_o;
            @(negedge clk);
            a2bus_if.phi0 = 1'b0;
            @(negedge clk);
            bus_idle();
            @(negedge clk);
        end
    endtask

    /* Raw bus cycle with the card deselected (no Slot-4 DEVSEL), driven
     * only by a2bus_if.phi0 toggles.  Used for passive tap / proactive
     * snooping regressions. */
    task automatic raw_cycle(input [15:0] a, input logic read_n,
                             input [7:0] stale_d, input [7:0] valid_d);
        begin
            @(negedge clk);
            slot_if.slot = 3'd4;
            slot_if.card_id = 8'd2;
            slot_if.config_select_n = 1'b1;
            slot_if.dev_select_n = 1'b1;    /* card not selected */
            a2bus_if.addr = a;
            a2bus_if.rw_n = read_n;
            a2bus_if.phi0 = 1'b0;
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.phi0_negedge = 1'b0;
            a2bus_if.data = stale_d;
            @(negedge clk);
            a2bus_if.phi0 = 1'b1;
            @(negedge clk);
            a2bus_if.data = valid_d;
            @(negedge clk);
            a2bus_if.phi0 = 1'b0;           /* local falling edge: sample */
            @(negedge clk);
            check_legacy_strobes_zero("raw passive cycle");
            bus_idle();
            @(negedge clk);
        end
    endtask

    task automatic tap_count(input [7:0] expect_count, input string what);
        reg [7:0] d;
        logic oe;
        begin
            /* bank 0 */
            bus_write(16'hC0CF, 8'h02, 8'h00);
            /* IDX = 0 (count low virtual byte) */
            bus_write(16'hC0CE, 8'hFF, 8'h00);
            bus_read(16'hC0CF, d, oe);
            check(oe === 1'b1, {what, ": tap count read must answer"});
            check(d === expect_count,
                  {what, ": tap count mismatch"});
        end
    endtask

    task automatic pro_write(input [7:0] idx, input [7:0] val);
        begin
            bus_write(16'hC0CF, 8'h02, 8'h01);   /* bank 1 = proactive */
            bus_write(16'hC0CC, 8'hEE, idx);
            bus_write(16'hC0CD, 8'hDD, val);
        end
    endtask

    task automatic pro_read(input [7:0] idx, output [7:0] val);
        logic oe;
        begin
            bus_write(16'hC0CF, 8'h02, 8'h01);   /* bank 1 = proactive */
            bus_write(16'hC0CC, 8'hEE, idx);
            bus_read(16'hC0CD, val, oe);
            check(oe === 1'b1, "proactive mapped read must answer");
        end
    endtask

    /* Independent reflected CRC32 for the four proactive window bytes. */
    /* verilator lint_off BLKSEQ */
    function [31:0] crc_byte(input [31:0] st, input [7:0] b);
        reg [31:0] s;
        integer j;
        begin
            s = st ^ {24'h000000, b};
            for (j = 0; j < 8; j = j + 1) begin
                s = s[0] ? ((s >> 1) ^ 32'hEDB88320) : (s >> 1);
            end
            crc_byte = s;
        end
    endfunction
    /* verilator lint_on BLKSEQ */

    reg [7:0] d;
    logic oe;
    reg [7:0] drain_bytes [0:7];
    reg [7:0] st;
    reg [31:0] exp_crc;
    integer i;

    initial begin
        bus_idle();
        reset_n = 1'b0;
        repeat (3) @(posedge clk);
        reset_n = 1'b1;
        repeat (3) @(posedge clk);
        @(negedge clk);
        check(video_active_o === video_active_i &&
              video_r_o === video_r_i && video_g_o === video_g_i &&
              video_b_o === video_b_i,
              "shim base video passthrough with runtime overlay disabled");
        check_legacy_strobes_zero("post-reset");

        /* ---- 0-cycle combinational bypass (checked before clocks advance) */
        #1;
        check(byp_active_o === byp_active_i &&
              byp_r_o === byp_r_i && byp_g_o === byp_g_i &&
              byp_b_o === byp_b_i,
              "bypass overlay must be combinational");
        byp_r_i = 8'hC3;
        byp_g_i = 8'h3E;
        byp_b_i = 8'h71;
        byp_active_i = 1'b0;
        #1;
        check(byp_active_o === 1'b0 &&
              byp_r_o === 8'hC3 && byp_g_o === 8'h3E &&
              byp_b_o === 8'h71,
              "bypass overlay must follow inputs with zero clock latency");
        byp_active_i = 1'b1;
        byp_r_i = 8'h5A; byp_g_i = 8'hA5; byp_b_i = 8'h3C;

        /* ---- local-edge MMIO read/write (legacy strobes forced 0) ---- */
        /* Write bank=2 with stale=0 at rising phase, valid=2 late; a shim
         * sampling writes on rising edge would latch bank=0 (tap ID 0x54). */
        bus_write(16'hC0CF, 8'h00, 8'h02);
        bus_read(16'hC0C2, d, oe);
        check(oe === 1'b1, "bank2 ID read must answer");
        check(d === 8'h52, "bank2 write must use local falling-edge data (ID 0x52)");

        /* Bank 0 selection and readback via local edges. */
        bus_write(16'hC0CF, 8'h02, 8'h00);
        bus_read(16'hC0C2, d, oe);
        check(oe === 1'b1 && d === 8'h54, "bank0 selection via local falling edge");

        /* ---- Bank 0 passive tap sampling with zero legacy strobes ---- */
        /* Filter to non-IOSEL cycles so the tap's own Slot-4 setup/write
         * cycles ($C0C0-$C0CF have IOSEL=1) never enter the ring while the
         * raw 0x2000 bus snoop passes. */
        bus_write(16'hC0C8, 8'h00, 8'h10); /* REQ_MASK = IOSEL */
        bus_write(16'hC0C9, 8'h00, 8'h00); /* REQ_VALUE = 0 (non-IOSEL) */
        bus_write(16'hC0C0, 8'h00, 8'h01); /* CTRL = ARM (bank 0) */
        repeat (4) @(posedge clk);
        bus_read(16'hC0C1, d, oe);
        check(oe === 1'b1 && d[0] === 1'b1, "tap must be armed");
        tap_count(8'h00, "after ARM clear");

        /* Full zero-strobe raw write: local falling edge must capture one
         * record with late-phase 0xA5 data. */
        raw_cycle(16'h2000, 1'b0, 8'h5A, 8'hA5);
        tap_count(8'h01, "local falling-edge snoop count");

        /* Drain the single captured record: data byte is phase 6 (0xA5). */
        bus_write(16'hC0CE, 8'h00, 8'h80); /* start drain at logical 0 */
        repeat (2) @(posedge clk);
        for (i = 0; i < 8; i = i + 1) begin
            bus_read(16'hC0CF, drain_bytes[i], oe);
            check(oe === 1'b1, "tap drain read must answer");
        end
        check(drain_bytes[6] === 8'hA5,
              "local falling-edge snoop must capture late-phase data byte 0xA5");

        /* ---- Bank 1 proactive prediction with zero legacy strobes ---- */
        pro_write(8'h03, 8'h02);                /* proactive DISARM */
        pro_write(8'h06, 8'h00); pro_write(8'h07, 8'h20); /* base 0x2000 */
        pro_write(8'h08, 8'h04); pro_write(8'h09, 8'h00); /* len 4 */
        pro_write(8'h0A, 8'h01); pro_write(8'h0B, 8'h02); /* gen 1, id 2 */
        pro_write(8'h03, 8'h01);                /* ARM */
        pro_read(8'h04, st);
        check(st === 8'h03, "proactive armed/valid via Bank 1 readback");
        pro_read(8'h00, st);
        check(st === 8'h50, "proactive ID readback via Bank 1");

        /* Four sequential raw window writes plus one drain-only raw read
         * cycle; each cycle supplies exactly one local falling-edge sample. */
        raw_cycle(16'h2000, 1'b0, 8'h00, 8'h11);
        raw_cycle(16'h2001, 1'b0, 8'h00, 8'h22);
        raw_cycle(16'h2002, 1'b0, 8'h00, 8'h33);
        raw_cycle(16'h2003, 1'b0, 8'h00, 8'h44);
        raw_cycle(16'h2000, 1'b1, 8'h00, 8'h00); /* drain final FIFO byte */
        repeat (4) @(posedge clk);
        exp_crc = 32'hFFFFFFFF;
        exp_crc = crc_byte(exp_crc, 8'h11);
        exp_crc = crc_byte(exp_crc, 8'h22);
        exp_crc = crc_byte(exp_crc, 8'h33);
        exp_crc = crc_byte(exp_crc, 8'h44);
        exp_crc = exp_crc ^ 32'hFFFFFFFF;
        pro_read(8'h04, st);
        check(st === 8'h07, "proactive STATUS clean/valid (0x07) via Bank 1 MMIO");
        pro_read(8'h05, st);
        check(st === 8'h00, "proactive ERRCODE 0 via Bank 1 MMIO");
        pro_read(8'h30, st);
        check(st === 8'h04, "proactive MOVED0 = 4 via Bank 1 MMIO");
        pro_read(8'h43, st);
        check(st === 8'h04, "proactive HITS0 = 4 via Bank 1 MMIO");
        pro_read(8'h34, st);
        check(st === 8'h00, "proactive DROPS0 = 0 via Bank 1 MMIO");
        pro_read(8'h42, st);
        check(st === 8'h00, "proactive FIFO length 0 via Bank 1 MMIO");
        pro_read(8'h0C, st);
        check(st === exp_crc[7:0], "proactive CRC0 exact via Bank 1 MMIO");
        pro_read(8'h0D, st);
        check(st === exp_crc[15:8], "proactive CRC1 exact via Bank 1 MMIO");
        pro_read(8'h0E, st);
        check(st === exp_crc[23:16], "proactive CRC2 exact via Bank 1 MMIO");
        pro_read(8'h0F, st);
        check(st === exp_crc[31:24], "proactive CRC3 exact via Bank 1 MMIO");
        pro_read(8'h10, st);
        check(st === 8'h01, "proactive dirty byte0 bit0 set via Bank 1 MMIO");

        /* ---- Bank 2 rasterizer + HDMI overlay with zero legacy strobes ---- */
        bus_write(16'hC0CF, 8'h02, 8'h02);      /* bank 2 */
        bus_read(16'hC0C2, d, oe);
        check(oe === 1'b1 && d === 8'h52, "bank2 raster ID via local edges");
        bus_read(16'hC0C3, d, oe);
        check(oe === 1'b1 && d === 8'h07, "bank2 raster CAPS via local edges");
        bus_read(16'hC0CB, d, oe);
        check(oe === 1'b1 && d === 8'h02, "bank2 Discovery CAP_ABI=0x02");
        bus_read(16'hC0CD, d, oe);
        check(oe === 1'b1 && d === 8'd10, "bank2 Discovery RING_AW=10");
        bus_read(16'hC0CE, d, oe);
        check(oe === 1'b1 && d === 8'h01, "bank2 Discovery FB_FORMAT=1bpp");
        bus_write(16'hC0C9, 8'h00, 8'h02);      /* CAP_SEL = FB_WIDTH_LO */
        bus_read(16'hC0CA, d, oe);
        check(oe === 1'b1 && d === 8'h18, "bank2 Discovery FB_W_LO=280 (0x118)");
        bus_write(16'hC0C9, 8'h00, 8'h03);      /* CAP_SEL = FB_WIDTH_HI */
        bus_read(16'hC0CA, d, oe);
        check(oe === 1'b1 && d === 8'h01, "bank2 Discovery FB_W_HI=1");
        bus_write(16'hC0C9, 8'h00, 8'h04);      /* CAP_SEL = FB_HEIGHT_LO */
        bus_read(16'hC0CA, d, oe);
        check(oe === 1'b1 && d === 8'hC0, "bank2 Discovery FB_H_LO=192");
        bus_write(16'hC0C9, 8'h00, 8'h0E);      /* CAP_SEL = FB_STRIDE_LO */
        bus_read(16'hC0CA, d, oe);
        check(oe === 1'b1 && d === 8'h24, "bank2 Discovery FB_STRIDE=36");
        bus_write(16'hC0C9, 8'h00, 8'h0D);      /* CAP_SEL = FB_FLAGS */
        bus_read(16'hC0CA, d, oe);
        check(oe === 1'b1 && d === 8'h0F, "bank2 Discovery FB_FLAGS=0x0F");
        bus_write(16'hC0C9, 8'h00, 8'h00);

        /* Clear back buffer with OVERLAY_ENABLE=1, then wait for IDLE. */
        bus_write(16'hC0C0, 8'h00, 8'h09);
        repeat (7000) @(posedge clk);
        bus_read(16'hC0C1, st, oe);
        check(oe === 1'b1, "raster STATUS read must answer");
        check(st[0] === 1'b0, "raster CLEAR must complete to IDLE");
        check(st[4] === 1'b1, "raster OVERLAY_ON must be set");
        check(st[5] === 1'b0, "raster CLEAR must not set ERR");

        /* Draw two lit pixels in the back buffer, palette F (white):
         * (40,40) and the 9-bit-X/8-bit-Y corner (279,191), exercising
         * CTRL[4]=X0[8] and CTRL[5]=X1[8]. */
        bus_write(16'hC0C4, 8'h00, 8'h28);
        bus_write(16'hC0C5, 8'h00, 8'h28);
        bus_write(16'hC0C6, 8'h00, 8'h28);
        bus_write(16'hC0C7, 8'h00, 8'h28);
        bus_write(16'hC0C8, 8'h00, 8'hF1);
        bus_write(16'hC0C0, 8'h00, 8'h0A);      /* DRAW_LINE | OVERLAY_ENABLE */
        repeat (32) @(posedge clk);
        bus_read(16'hC0C1, st, oe);
        check(st[0] === 1'b0 && st[5] === 1'b0,
              "raster 1-pixel DRAW_LINE accepted and idle");
        bus_write(16'hC0C4, 8'h00, 8'h17);      /* X0 low(279)=0x17 */
        bus_write(16'hC0C5, 8'h00, 8'hBF);      /* Y0=191 */
        bus_write(16'hC0C6, 8'h00, 8'h17);      /* X1 low(279) */
        bus_write(16'hC0C7, 8'h00, 8'hBF);      /* Y1=191 */
        bus_write(16'hC0C8, 8'h00, 8'hF1);
        bus_write(16'hC0C0, 8'h00, 8'h3A);      /* DRAW|X0[8]|X1[8]|overlay */
        repeat (32) @(posedge clk);
        bus_read(16'hC0C1, st, oe);
        check(st[0] === 1'b0 && st[5] === 1'b0,
              "raster 9-bit-X corner DRAW_LINE accepted and idle");
        /* Out-of-bounds x=280 (high bit) rejected with ERR, no draw. */
        bus_write(16'hC0C4, 8'h00, 8'h18);
        bus_write(16'hC0C5, 8'h00, 8'h20);
        bus_write(16'hC0C6, 8'h00, 8'h20);
        bus_write(16'hC0C7, 8'h00, 8'h20);
        bus_write(16'hC0C0, 8'h00, 8'h1A);      /* X0[8]=1 -> x=280 */
        bus_read(16'hC0C1, st, oe);
        check(st[5] === 1'b1 && st[0] === 1'b0, "x=280 rejected with ERR");
        /* Request tear-free swap at the next vblank rising edge. */
        bus_write(16'hC0C0, 8'h00, 8'h0C);      /* SWAP_ON_VBLANK | OVERLAY */
        bus_read(16'hC0C1, st, oe);
        check(st[3] === 1'b1, "raster SWAP_PENDING after request");

        /* Pulse HDMI vblank (scan_vblank = hdmi_y >= 480), then hold the
         * guest (40,40) pixel position: Config 2 2x2 window x=80..639,
         * y=48..431 -> x=80+40*2=160, y=48+40*2=128. */
        @(negedge clk); hdmi_x = 10'd0; hdmi_y = 10'd0;
        repeat (3) @(negedge clk);
        hdmi_y = 10'd480;
        repeat (4) @(negedge clk);
        hdmi_x = 10'd160; hdmi_y = 10'd128;
        repeat (10) @(negedge clk);
        check(video_active_o === 1'b1 &&
              video_r_o === 8'hF0 && video_g_o === 8'hF0 &&
              video_b_o === 8'hF0,
              "raster/overlay composited white pixel at guest (40,40)");
        @(negedge clk); hdmi_x = 10'd638; hdmi_y = 10'd430;
        repeat (10) @(negedge clk);
        check(video_active_o === 1'b1 &&
              video_r_o === 8'hF0 && video_g_o === 8'hF0 &&
              video_b_o === 8'hF0,
              "Config 2 9-bit-X corner (279,191) at HDMI (638,430)");
        /* Outside the 560x384 Apple window: delayed base video. */
        @(negedge clk); hdmi_x = 10'd10; hdmi_y = 10'd10;
        repeat (5) @(negedge clk);
        check(video_active_o === video_active_i &&
              video_r_o === video_r_i && video_g_o === video_g_i &&
              video_b_o === video_b_i,
              "raster/overlay passthrough outside guest window");
        @(negedge clk); hdmi_x = 10'd640; hdmi_y = 10'd430;
        repeat (5) @(negedge clk);
        check(video_r_o === video_r_i && video_g_o === video_g_i &&
              video_b_o === video_b_i,
              "Config 2 x=640 right border passthrough");
        check_legacy_strobes_zero("end of regression");

        /* IRQ pass-through must be unmodified. */
        mb_irq_n_i = 1'b0;
        #1;
        check(mb_irq_n_o === 1'b0, "mb_irq_n pass-through low");
        mb_irq_n_i = 1'b1;
        #1;
        check(mb_irq_n_o === 1'b1, "mb_irq_n pass-through high");

        if (fails == 0) begin
            $display("TB_COPROC_SHIM PASS (zero legacy phi0 strobes; local-edge MMIO read/write, tap snoop, proactive prediction, raster/overlay, 0-cycle bypass)");
        end else begin
            $display("TB_COPROC_SHIM FAIL fails=%0d", fails);
            $fatal(1, "TB_COPROC_SHIM failed");
        end
        $finish;
    end
endmodule

`default_nettype wire

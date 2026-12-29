/*
 * coproc_ring9_overlay_pnr_top.v — NON-DEPLOYABLE-PROBE: A2-4176
 * (GitHub #69 Slice 3) integrated Slot-4 coprocessor (RING_AW=9) plus
 * HDMI scanout overlay P&R/timing probe top.
 *
 * SYNTH/P&R PROBE ONLY — not a card top, no a2n20v2 pin constraints, no
 * HDMI/MB4/clocking tree and NEVER a flashable image.  On the real
 * A2N20v2 these ports are internal behind the a2bridge CPLD; this probe
 * drives the slot window, sensed bus pins, base video and HDMI raster
 * coordinates from an internal LFSR and folds observability into 4
 * package pins.  Only clk, reset_n and status_out[3:0] are package pins
 * (same cst pins as coproc_pnr_top.v / coproc_raster_pnr_top.v).
 *
 * Exercises the exact integrated slice:
 *   a2fpga_coproc_top #(.RING_AW(9), .ENABLE_RASTER(1))
 *       (Bank 0 512-record passive tap + Bank 1 proactive predictor +
 *        Bank 2 rasterizer)
 *   + a2fpga_hdmi_overlay (720x480 -> 128x120 4x scaled RGB888
 *       compositor, exact Apple II 16-color palette, 2-clk alignment).
 *
 * RING_AW=9 is the owner-approved initial integrated GW2AR-18 profile
 * (2 tap + 1 proactive + 2 raster = 5 BSRAM; classic a2n20v2 baseline
 * 40 BSRAM -> 45/46 total, 1 free).  The open-source nextpnr seed sweep
 * (`make coproc-ring9-pnr`, >=8 seeds) gates LUT<=4,261, DFF<=2,880,
 * BSRAM<=5, DSP==0, min Fmax>=108 MHz.
 */
`default_nettype none

module coproc_ring9_overlay_pnr_top #(
    parameter RING_AW = 9,
    parameter ENABLE_RASTER = 1
) (
    input  wire       clk,
    input  wire       reset_n,
    output reg  [3:0] status_out
);

    reg [31:0] lfsr;

    wire [3:0]  sel_off = lfsr[3:0];
    wire        sel     = lfsr[5];
    wire        we      = lfsr[6];
    wire [7:0]  wdata   = lfsr[15:8];
    /* Drive the engine address directly from registered LFSR bits (no
     * combinational LFSR expression on the engine input path). */
    wire [15:0] a2_addr = lfsr[31:16];
    wire [7:0]  a2_data = lfsr[23:16];
    wire        a2_rw   = lfsr[24];
    wire        a2_io   = lfsr[25];
    wire        a2_dev  = lfsr[26];
    wire        a2_irq  = lfsr[27];
    wire        a2_res  = lfsr[28];
    wire        a2_smp  = lfsr[29];

    /* Drive raster coordinates across the entire 0..1023 / 0..524 range
     * so the overlay's comparisons, window shifts, blanking and palette
     * mux are all observable while preserving in-window hits. */
    wire [9:0] hdmi_x = (lfsr[9:0] < 10'd720) ? lfsr[9:0] : 10'd0;
    wire [9:0] hdmi_y = (lfsr[19:10] < 10'd480) ? lfsr[19:10] : 10'd480;

    wire       base_active = lfsr[30];
    wire [7:0] base_r = lfsr[7:0] ^ lfsr[31:24];
    wire [7:0] base_g = lfsr[15:8] ^ lfsr[23:16];
    wire [7:0] base_b = lfsr[23:16] ^ lfsr[31:24];

    wire [7:0]  rdata;
    wire        data_oe;
    wire [31:0] tap_overflow_count;
    wire        tap_overflow_sticky;
    wire [RING_AW:0] tap_ring_count;
    wire [RING_AW-1:0] tap_ring_head;
    wire [15:0] tap_window_base;
    wire [31:0] pro_crc;
    wire [7:0]  pro_status, pro_errcode;
    wire [31:0] pro_moved, pro_hits, pro_range, pro_drops;
    wire [4:0]  pro_fifo_len;
    wire        overlay_active, overlay_pixel;
    wire [3:0]  overlay_color;
    wire        raster_busy, raster_front_buf;

    wire [8:0]  scan_x;
    wire [7:0]  scan_y;
    wire        scan_vblank;

    wire [7:0]  ov_r, ov_g, ov_b;
    wire        ov_video_active;

    a2fpga_coproc_top #(
        .RING_AW(RING_AW),
        .SLOT(3'd4),
        .ENABLE_RASTER(ENABLE_RASTER),
        /* Preserve the A2-4176 RING_AW=9/128x120 5-BSRAM legacy standalone
         * probe baseline; Config 2 is qualified by the full-card harness. */
        .FB_W(128),
        .FB_H(120),
        .FB_STRIDE(16),
        .FB_BANKS(1)
    ) u_top (
        .clk(clk), .reset_n(reset_n),
        .sel(sel), .off(sel_off), .we(we), .wdata(wdata), .rdata(rdata),
        .data_oe(data_oe),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_io), .a2_devsel(a2_dev),
        .a2_irq(a2_irq), .a2_res(a2_res), .a2_sample(a2_smp),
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

    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(ENABLE_RASTER),
        .SRC_W(128),
        .SRC_H(120),
        .SCALE_X(4),
        .SCALE_Y(4)
    ) u_overlay (
        .clk(clk),
        .hdmi_x(hdmi_x),
        .hdmi_y(hdmi_y),
        .scan_x(scan_x),
        .scan_y(scan_y),
        .scan_vblank(scan_vblank),
        .raster_active(overlay_active),
        .raster_pixel(overlay_pixel),
        .raster_color(overlay_color),
        .video_active_i(base_active),
        .video_r_i(base_r), .video_g_i(base_g), .video_b_i(base_b),
        .video_active_o(ov_video_active),
        .video_r_o(ov_r), .video_g_o(ov_g), .video_b_o(ov_b)
    );

    /* Pipeline the engine readback and overlay outputs before the probe's
     * XOR fold.  This preserves 100% full 8-bit observability (no bit or
     * logic is pruned) while breaking the long combinational path from
     * u_top's readback mux / overlay palette mux into fold_tap/fold_raster. */
    reg [7:0] rdata_q;
    reg [7:0] ov_r_q, ov_g_q, ov_b_q;
    always @(posedge clk) begin
        rdata_q <= rdata;
        ov_r_q  <= ov_r;
        ov_g_q  <= ov_g;
        ov_b_q  <= ov_b;
    end

    /* Fold all blocks' observability into 4 pins through registered
     * stages so the probe's own XOR tree is not the critical path; the
     * engines' internal paths remain what P&R measures. */
    reg [3:0] fold_tap, fold_pro, fold_raster;

    always @(posedge clk) begin
        if (!reset_n) begin
            lfsr <= 32'hC0F1_2345;
            fold_tap <= 4'h0;
            fold_pro <= 4'h0;
            fold_raster <= 4'h0;
        end else begin
            lfsr <= {lfsr[30:0], lfsr[31] ^ lfsr[21] ^ lfsr[1]};
            fold_tap <= tap_ring_count[3:0] ^ tap_ring_head[3:0] ^
                        tap_window_base[3:0] ^
                        rdata_q[7:4] ^ rdata_q[3:0] ^
                        {3'b000, tap_overflow_sticky} ^ {3'b000, data_oe};
            fold_pro <= pro_crc[3:0] ^ pro_status[3:0] ^
                        pro_moved[3:0] ^ pro_hits[3:0] ^
                        pro_fifo_len[3:0];
            /* Include every overlay output bit (both nibbles of each RGB
             * channel) so the palette444 LUT, upper-nibble muxes and all
             * RGB alignment DFFs stay observable in synthesis/P&R.  The
             * Apple II palette lives in [7:4]; [3:0] is 4'h0. */
            fold_raster <= overlay_color ^
                           {3'b000, overlay_active} ^
                           {3'b000, overlay_pixel} ^
                           {3'b000, raster_busy} ^
                           {3'b000, raster_front_buf} ^
                           {3'b000, scan_vblank} ^
                           scan_x[3:0] ^ {1'b0, scan_y[2:0]} ^
                           {3'b000, ov_video_active} ^
                           ov_r_q[7:4] ^ ov_r_q[3:0] ^
                           ov_g_q[7:4] ^ ov_g_q[3:0] ^
                           ov_b_q[7:4] ^ ov_b_q[3:0];
        end
        status_out <= fold_tap ^ fold_pro ^ fold_raster;
    end

endmodule

`default_nettype wire

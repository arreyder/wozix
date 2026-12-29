/*
 * a2n20v2_coproc_shim.sv — A2-4176 (GitHub #69 Slice 3) full-card
 * a2n20v2 integration shim for the unified Slot-4 coprocessor + HDMI
 * scanout overlay.
 *
 * ************************************************************************
 * NON-DEPLOYABLE-PROBE.  This shim is an integration design-under-test for the
 * A2N20v2 classic build (GW2AR-18).  It has NOT passed vendor Gowin EDA
 * gw_sh full-card synthesis/P&R/timing closure and must NEVER be flashed
 * or deployed without that signoff and separate explicit owner approval.
 * ************************************************************************
 *
 * Pin-exact hookup contract against upstream read-only
 * boards/a2n20v2/hdl/top.sv (classic 720x480 HDMI + virtual Mockingboard
 * + SuperSerial + Slot-4 window):
 *
 *  - Runs entirely on clk_logic_w (54 MHz, clk_logic PLL output).
 *  - Taps `a2bus_if` read-only pins: addr, data, raw rw_n (1=read,
 *    0=write) and raw `phi0`.  A2-4196: derives synchronous local edge
 *    detectors (`phi0_q`, `phi0_rise_local`, `phi0_fall_local`) directly
 *    from `a2bus_if.phi0` inside this clk_logic-domain shim.  The legacy
 *    `a2bus_if.phi0_posedge`/`phi0_negedge` strobes are NOT used: Gowin
 *    1.9.11.03 synthesized them to constant 0 through the upstream
 *    cdc_denoise path and silently pruned the tap/proactive readback
 *    logic.  `phi0_rise_local` launches read responses; `phi0_fall_local`
 *    captures writes and passive bus snooping (65C02 late-phase data is
 *    valid at phi0 falling edge, not at the start of phi0).  Preserves
 *    Bank 0 passive tap (RING_AW=9, 512 records = 2 BSRAM; RING_AW=10,
 *    1,024 records = 4 BSRAM; A2-4210 shipping default is 10) and Bank 1
 *    proactive predictor (1 BSRAM).  Bank 2 default is A2-4210 Config 2:
 *    280x192 1-bpp double-buffered, 36-byte stride, 4 x 2,048 B banks per
 *    buffer = 8 SDPB BSRAMs, with Discovery v2 (CAP_ABI=0x02).
 *    No Apple bus address/data/R/W drive; only the Slot-4 mapped read
 *    response `rd_en_o` / `rdata_o` is returned to top.sv's existing
 *    data_out mux.
 *  - Decodes ONLY Slot-4 DEVSEL `$C0C0-$C0CF` (slot_if.slot==4,
 *    card_id==2, dev_select_n low, normal config).  `$C400-$C4FF` MB4
 *    IOSEL is never decoded and `$C0D0-$C0DF` (Slot 5) is never decoded.
 *    Reads launch on the single-cycle local rising-edge detector and are
 *    held through phi0 so top.sv's existing data_out sampling sees a
 *    stable response; register writes and `.a2_sample` snooping use the
 *    single-cycle local falling-edge detector when `a2bus_if.data` is
 *    stable (never on the rising edge).
 *  - Passes Slot-4 IRQ (mb_irq_n_i -> mb_irq_n_o) straight through; the
 *    shim never drives/combines/steals the Slot-4 IRQ line.  In the
 *    top.sv hookup the existing `irq_n_w = mb_irq_n && vdp_irq_n &&
 *    ssc_irq_n` becomes `coproc_mb_irq_n && vdp_irq_n && ssc_irq_n`
 *    where coproc_mb_irq_n == mb_irq_n.
 *  - Taps the pixel-stream Apple video (base RGB + active) on clk_logic_w
 *    and composites the Bank-2 1-bpp overlay via a2fpga_hdmi_overlay
 *    (HDMI hdmi_x/hdmi_y from top.sv's clk_logic raster counters).  The
 *    Config-2 default maps 280x192 at exact 2x2 scale onto the 560x384
 *    Apple active window (x=80..639, y=48..431 on 720x480).  The overlay's
 *    2-clk_logic (1-clk_pixel) pipeline matches a2fpga_raster scanout; the
 *    top.sv hookup advances hdmi_x/hdmi_y by a 1-pixel lookahead (2
 *    clk_logic cycles) when ENABLE_RASTER=1 so both base video and
 *    overlay land on the current HDMI pixel, then registers the
 *    composited pixel before the existing clk_logic->clk_pixel CDC.
 *  - ENABLE_RASTER=0 is a compile-time hardware bypass: Bank 2 is
 *    unselectable, the rasterizer is removed by generate, the overlay is
 *    a 0-cycle combinational base-video passthrough, and the top hookup
 *    disables its lookahead so bypass timing is unchanged.  Bank 0/1
 *    stay active.
 *
 * The full-card hookup is applied by synth/run_a2n20v2_ring9_gowin.tcl
 * using synth/a2n20v2_top_ring9.patch against a temporary copy of
 * upstream-cache/a2fpga_core (the upstream tree is NEVER modified).
 */
`default_nettype none

module a2n20v2_coproc_shim #(
    parameter integer RING_AW = 10,
    parameter integer ENABLE_RASTER = 1,
    /* A2-4210 Config 2 default: 280x192 1-bpp double-buffered, 36-byte
     * zero-DSP stride, 4 x 2,048 B banks/buffer (8 SDPB BSRAMs), 2x2 HDMI
     * onto the 560x384 Apple active window.  Overrides preserve the
     * 128x120/4x4 legacy parameterization and the future shared-pool
     * 140x192 2-bpp / 160x120 4-bpp profiles. */
    parameter integer SRC_W = 280,
    parameter integer SRC_H = 192,
    parameter integer FB_BPP = 1,
    parameter integer FB_STRIDE = 36,
    parameter integer FB_BANKS = 4,
    parameter integer SCALE_X = 2,
    parameter integer SCALE_Y = 2
) (
    input  wire       clk_logic_w,
    input  wire       reset_n,

    a2bus_if.slave    a2bus_if,
    slot_if.card      slot_if,

    /* HDMI raster position (clk_logic domain, from top.sv hdmi_x_logic_r
     * / hdmi_y_logic_r) */
    input  wire [9:0] hdmi_x,
    input  wire [9:0] hdmi_y,

    /* Base Apple video stream to composite over (clk_logic domain) */
    input  wire       video_active_i,
    input  wire [7:0] video_r_i,
    input  wire [7:0] video_g_i,
    input  wire [7:0] video_b_i,

    output wire       video_active_o,
    output wire [7:0] video_r_o,
    output wire [7:0] video_g_o,
    output wire [7:0] video_b_o,

    /* Slot-4 read response to top.sv data_out mux */
    output wire [7:0] rdata_o,
    output wire       rd_en_o,

    /* Slot-4 IRQ pass-through (observed by tap, never altered) */
    input  wire       mb_irq_n_i,
    output wire       mb_irq_n_o
);

    /* ------------------------------------------------------------------ */
    /* Slot-4 `$C0C0-$C0CF` DEVSEL decode + single-cycle access strobe    */
    /* ------------------------------------------------------------------ */
    wire slot4_devsel = slot_if.config_select_n &&
                        (slot_if.slot == 3'd4) &&
                        (slot_if.card_id == 8'd2) &&
                        !slot_if.dev_select_n;
    /* A2-4196: local synchronous phi0 edge detectors.  Gowin EDA
     * 1.9.11.03 synthesized the upstream a2bus_if.phi0_posedge/negedge
     * cdc_denoise strobes to constant 0 in this full-card flow, which
     * silently deleted the tap/proactive readback path.  Sampling the
     * raw clk_logic-domain phi0 pin locally keeps the edge strobes
     * observable to the vendor tool and is verified zero-strobe-clean
     * by tb_a2n20v2_coproc_shim.sv. */
    reg phi0_q;
    always @(posedge clk_logic_w or negedge reset_n) begin
        if (!reset_n) begin
            phi0_q <= 1'b0;
        end else begin
            phi0_q <= a2bus_if.phi0;
        end
    end
    wire phi0_rise_local = a2bus_if.phi0 && !phi0_q;
    wire phi0_fall_local = !a2bus_if.phi0 && phi0_q;

    /* Legacy cdc_denoise strobes are intentionally unused (see above);
     * reference them in a constant-0 wire to keep Verilator -Wall clean
     * without creating any logic or Gowin preservation dependency. */
    /* verilator lint_off UNUSEDSIGNAL */
    wire unused_legacy_phi0_strobes =
        &{1'b0, a2bus_if.phi0_posedge, a2bus_if.phi0_negedge};
    /* verilator lint_on UNUSEDSIGNAL */

    /* Read responses launch at the local start of phi0; write data and
     * passive bus snoop are only valid late in phi0 and use the local
     * falling-edge detector when a2bus_if.data is stable. */
    wire coproc_read_sel = a2bus_if.system_reset_n && slot4_devsel &&
                           a2bus_if.rw_n && phi0_rise_local;
    wire coproc_write_sel = a2bus_if.system_reset_n && slot4_devsel &&
                            !a2bus_if.rw_n && phi0_fall_local;

    /* The proactive predictor treats bus_we as a one-observation strobe
     * (same contract as a2_sample): its enqueue logic advances on every
     * clk where bus_we is asserted.  Present raw rw_n only during the
     * single-cycle local falling-edge sample so a real multi-clk phi0
     * high phase cannot enqueue duplicate writes; during the sample
     * cycle this equals the raw rw_n for both tap flags and proactive. */
    wire phi0_sample_rw_n = a2bus_if.rw_n || !phi0_fall_local;
    wire coproc_sel = coproc_read_sel || coproc_write_sel;
    wire coproc_we  = !a2bus_if.rw_n; /* raw pin: 1=READ, 0=WRITE */

    /* Sensed pins for Bank 0 passive flags (replica decode only; nothing
     * is driven onto the bus). */
    wire a2_ioselect = (a2bus_if.addr[15:12] == 4'hC);
    wire a2_devsel   = (slot_if.slot == 3'd4) && !slot_if.dev_select_n;
    wire a2_irq      = !mb_irq_n_i;
    wire a2_res      = !a2bus_if.system_reset_n;

    /* Slot-4 IRQ pass-through; the shim never drives the IRQ line. */
    assign mb_irq_n_o = mb_irq_n_i;

    /* ------------------------------------------------------------------ */
    /* Unified coprocessor (Bank 0 tap, Bank 1 proactive, Bank 2 raster)  */
    /* ------------------------------------------------------------------ */
    wire [7:0]  coproc_rdata;
    wire        coproc_data_oe;
    wire        ov_scan_vblank;
    wire [8:0]  ov_scan_x;
    wire [7:0]  ov_scan_y;
    wire        ov_active;
    wire        ov_pixel;
    wire [3:0]  ov_color;

    a2fpga_coproc_top #(
        .RING_AW(RING_AW),
        .SLOT(3'd4),
        .ENABLE_RASTER(ENABLE_RASTER),
        .FB_W(SRC_W),
        .FB_H(SRC_H),
        .FB_BPP(FB_BPP),
        .FB_STRIDE(FB_STRIDE),
        .FB_BANKS(FB_BANKS)
    ) u_coproc (
        .clk(clk_logic_w),
        .reset_n(reset_n),
        .sel(coproc_sel),
        .off(a2bus_if.addr[3:0]),
        .we(coproc_we),
        .wdata(a2bus_if.data),
        .rdata(coproc_rdata),
        .data_oe(coproc_data_oe),
        .a2_addr(a2bus_if.addr),
        .a2_data(a2bus_if.data),
        .a2_rw(phi0_sample_rw_n),
        .a2_ioselect(a2_ioselect),
        .a2_devsel(a2_devsel),
        .a2_irq(a2_irq),
        .a2_res(a2_res),
        .a2_sample(phi0_fall_local),
        .tap_overflow_count(),
        .tap_overflow_sticky(),
        .tap_ring_count(),
        .tap_ring_head(),
        .tap_window_base(),
        .pro_crc(),
        .pro_status(),
        .pro_errcode(),
        .pro_moved(),
        .pro_hits(),
        .pro_range(),
        .pro_drops(),
        .pro_fifo_len(),
        .scan_x(ov_scan_x),
        .scan_y(ov_scan_y),
        .scan_vblank(ov_scan_vblank),
        .overlay_active(ov_active),
        .overlay_pixel(ov_pixel),
        .overlay_color(ov_color),
        .raster_busy(),
        .raster_front_buf()
    );

    /* Capture the mapped read response on the single-cycle access strobe
     * and hold it for the remainder of phi0; bus write/read side effects
     * occur exactly once per Apple II cycle. */
    reg [7:0] rdata_hold_r;
    reg       rd_hold_r;

    always @(posedge clk_logic_w or negedge reset_n) begin
        if (!reset_n) begin
            rdata_hold_r <= 8'h00;
            rd_hold_r <= 1'b0;
        end else if (!a2bus_if.phi0) begin
            rd_hold_r <= 1'b0;
        end else if (coproc_read_sel) begin
            rdata_hold_r <= coproc_rdata;
            rd_hold_r <= !coproc_we && coproc_data_oe;
        end
    end

    assign rdata_o = rdata_hold_r;
    assign rd_en_o = rd_hold_r && a2bus_if.phi0;

    /* ------------------------------------------------------------------ */
    /* HDMI scanout overlay compositor                                    */
    /* ------------------------------------------------------------------ */
    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(ENABLE_RASTER),
        .SRC_W(SRC_W),
        .SRC_H(SRC_H),
        .SCALE_X(SCALE_X),
        .SCALE_Y(SCALE_Y)
    ) u_overlay (
        .clk(clk_logic_w),
        .hdmi_x(hdmi_x),
        .hdmi_y(hdmi_y),
        .scan_x(ov_scan_x),
        .scan_y(ov_scan_y),
        .scan_vblank(ov_scan_vblank),
        .raster_active(ov_active),
        .raster_pixel(ov_pixel),
        .raster_color(ov_color),
        .video_active_i(video_active_i),
        .video_r_i(video_r_i),
        .video_g_i(video_g_i),
        .video_b_i(video_b_i),
        .video_active_o(video_active_o),
        .video_r_o(video_r_o),
        .video_g_o(video_g_o),
        .video_b_o(video_b_o)
    );

endmodule

`default_nettype wire

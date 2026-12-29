/*
 * coproc_raster_pnr_top.v — NON-DEPLOYABLE-PROBE: integrated Slot-4
 * coprocessor + Bank-2 rasterizer P&R/timing probe top (A2-4138,
 * GitHub #69 Slice 2).  SYNTH/P&R PROBE ONLY — not a card top and
 * never a flashable image.  On the real A2N20v2 these ports are
 * internal behind the a2bridge CPLD; this probe drives the single-slot
 * window, passive bus pins and raster scanout inputs from an internal
 * LFSR and folds observability into 4 package pins.  Only clk, reset_n
 * and status_out[3:0] are package pins (same cst as coproc_pnr_top.v).
 *
 * The rasterizer is on Bank 2 (`$C0CF <- 0x02`), alongside Bank 0
 * (passive tap) and Bank 1 (proactive engine) through the one shared
 * a2fpga_coproc_top decoder.  RING_AW defaults to the shipping 10
 * (1,024-record tap = 4 BSRAM); parameter overrides are used only for
 * explicit resource-closure studies and are recorded in rtl/README.md.
 */
`default_nettype none

module coproc_raster_pnr_top #(
    parameter RING_AW = 10,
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
    wire [15:0] a2_addr = lfsr[31:16] ^ {lfsr[7:0], lfsr[15:8]};
    wire [7:0]  a2_data = lfsr[23:16];
    wire        a2_rw   = lfsr[24];
    wire        a2_io   = lfsr[25];
    wire        a2_dev  = lfsr[26];
    wire        a2_irq  = lfsr[27];
    wire        a2_res  = lfsr[28];
    wire        a2_smp  = lfsr[29];
    wire [8:0]  scan_x  = {2'b00, (lfsr[6:0] ^ lfsr[15:9])};
    wire [7:0]  scan_y  = {1'b0, (lfsr[22:16] ^ lfsr[30:24])};
    wire        scan_vblank = lfsr[4];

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

    a2fpga_coproc_top #(
        .RING_AW(RING_AW),
        .SLOT(3'd4),
        .ENABLE_RASTER(ENABLE_RASTER),
        /* Preserve the A2-4138 128x120/2-BSRAM legacy standalone probe
         * baseline; Config 2 is qualified by the full-card harness. */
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

    /* Fold all three banks' observability into 4 pins through two
     * registered stages so the probe's own XOR tree is not the critical
     * path; the engines' internal paths remain what P&R measures. */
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
                        tap_window_base[3:0] ^ rdata[3:0] ^
                        {3'b000, tap_overflow_sticky} ^ {3'b000, data_oe};
            fold_pro <= pro_crc[3:0] ^ pro_status[3:0] ^
                        pro_moved[3:0] ^ pro_hits[3:0] ^
                        pro_fifo_len[3:0];
            fold_raster <= overlay_color ^
                           {3'b000, overlay_active} ^
                           {3'b000, overlay_pixel} ^
                           {3'b000, raster_busy} ^
                           {3'b000, raster_front_buf};
        end
        status_out <= fold_tap ^ fold_pro ^ fold_raster;
    end

endmodule

`default_nettype wire

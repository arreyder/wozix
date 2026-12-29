/*
 * a2fpga_hdmi_overlay.v — A2-4176/A2-4210 pure Verilog-2005 HDMI
 * scanout mapper + RGB888 overlay compositor.
 *
 * ************************************************************************
 * NON-DEPLOYABLE-PROBE.  Design-under-test for the A2N20v2 full-card integration
 * shim and RTL/simulation evidence only.  It must NEVER be flashed or
 * deployed without a vendor gw_sh full-card synthesis/P&R/timing signoff
 * and separate explicit owner approval.
 * ************************************************************************
 *
 * Default geometry is A2-4210 Config 2:
 *   SRC_W x SRC_H = 280 x 192, SCALE_X=2, SCALE_Y=2, DST=720x480
 *     -> 560 x 384 at x=[80,639], y=[48,431]: exact Apple //e 560x384
 *        active HDMI window (2x2 integer scale, 0 fractional scaling).
 *   Previous 128x120 / 4x4 -> 512x480 at x=[104,615], y=[0,479] and
 *   160x96 / 4x4 -> 640x384 at x=[40,679], y=[48,431] remain available
 *   through SRC_W/SRC_H/SCALE_X/SCALE_Y parameter overrides.
 *
 * Per-axis integer scaling (SCALE_X/SCALE_Y powers of two: 1/2/4/8) is
 * factored for the shared-pool future 140x192 2-bpp (4x2) and 160x120
 * 4-bpp (4x4) modes.  scan_x[8:0]/scan_y[7:0] are combinational from
 * hdmi_x/hdmi_y (the rasterizer registers them internally: 2 clk latency
 * to overlay_active/overlay_pixel/overlay_color).  With ENABLE_RASTER != 0
 * the base video RGB, active flag and in-window flag are delayed through a
 * matching 2-stage pipeline so the composited output is pixel-aligned with
 * the input:
 *
 *   output = (ENABLE_RASTER != 0 && in_window && raster_active &&
 *             raster_pixel) ? Apple-II-LoRes-RGB888(raster_color)
 *                            : delayed base video
 *
 * ENABLE_RASTER=0 is a 0-cycle combinational transparent passthrough of the
 * base Apple video inputs (no pipeline registers, palette LUT or output
 * mux); the top-level integration disables its 1-pixel HDMI lookahead in
 * that mode.  ENABLE_RASTER!=0 has fixed 2-clk_logic (1-clk_pixel) pipeline
 * latency, compensated by the top-level hdmi_x/hdmi_y lookahead.  At
 * runtime raster_active=0 (OVERLAY_ENABLE=0 / reset) passes the base video
 * through the 2-stage pipeline.  scan_vblank is high for hdmi_y >= 480 so
 * the rasterizer swaps front/back on the active-frame boundary (tear-free
 * presentation).
 *
 * RGB palette: standard Apple II 16-color Lo-Res sRGB 4-bit-per-channel
 * palette from a2fpga_core/hdl/video/apple_video_gen.sv, expanded to
 * RGB888 as {nibble, 4'h0} exactly like a2n20v2 top.sv border and
 * apple_video_gen output.
 *
 * Pure synthesizable Verilog-2005: 0 BSRAM, 0 DSP, only small LUT/DFF.
 */
`default_nettype none

module a2fpga_hdmi_overlay #(
    parameter integer ENABLE_RASTER = 1,
    parameter integer SRC_W = 280,   /* guest raster width  (<= 512) */
    parameter integer SRC_H = 192,   /* guest raster height (<= 256) */
    parameter integer DST_W = 720,   /* HDMI active width */
    parameter integer DST_H = 480,   /* HDMI active height */
    parameter integer SCALE_X = 2,   /* integer X scale (1/2/4/8) */
    parameter integer SCALE_Y = 2    /* integer Y scale (1/2/4/8) */
) (
    input  wire       clk,           /* 54 MHz clk_logic */

    input  wire [9:0] hdmi_x,        /* 0..719 active, 720..857 blank */
    input  wire [9:0] hdmi_y,        /* 0..479 active, 480..524 vblank */

    output wire [8:0] scan_x,        /* guest X, 0..SRC_W-1 (Config2 0..279) */
    output wire [7:0] scan_y,        /* guest Y, 0..SRC_H-1 (Config2 0..191) */
    output wire       scan_vblank,   /* active-frame vertical blank */

    input  wire       raster_active, /* registered raster overlay_active */
    input  wire       raster_pixel,  /* registered raster overlay_pixel */
    input  wire [3:0] raster_color,  /* registered 4-bit palette index */

    input  wire       video_active_i,
    input  wire [7:0] video_r_i,
    input  wire [7:0] video_g_i,
    input  wire [7:0] video_b_i,

    output wire       video_active_o,
    output wire [7:0] video_r_o,
    output wire [7:0] video_g_o,
    output wire [7:0] video_b_o
);

    localparam integer WIN_W = SRC_W * SCALE_X;
    localparam integer WIN_H = SRC_H * SCALE_Y;
    localparam integer WIN_X0 = (DST_W - WIN_W) / 2;
    localparam integer WIN_Y0 = (DST_H - WIN_H) / 2;
    localparam integer WIN_X1 = WIN_X0 + WIN_W;
    localparam integer WIN_Y1 = WIN_Y0 + WIN_H;

    localparam [9:0] WIN_X0_W = WIN_X0[9:0];
    localparam [9:0] WIN_Y0_W = WIN_Y0[9:0];
    localparam [9:0] WIN_X1_W = WIN_X1[9:0];
    localparam [9:0] WIN_Y1_W = WIN_Y1[9:0];
    localparam [9:0] DST_H_W  = DST_H[9:0];
    localparam integer X_SHIFT = (SCALE_X == 8) ? 3 :
                                 (SCALE_X == 4) ? 2 :
                                 (SCALE_X == 2) ? 1 : 0;
    localparam integer Y_SHIFT = (SCALE_Y == 8) ? 3 :
                                 (SCALE_Y == 4) ? 2 :
                                 (SCALE_Y == 2) ? 1 : 0;

    /* ------------------------------------------------------------------ */
    /* HDMI -> guest raster scan coordinate mapping (per-axis integer)    */
    /* ------------------------------------------------------------------ */
    wire win_x = (hdmi_x >= WIN_X0_W) && (hdmi_x < WIN_X1_W);
    wire win_y;
    generate
        if (WIN_Y0 == 0) begin : g_win_y_top
            assign win_y = (hdmi_y < WIN_Y1_W);
        end else begin : g_win_y_center
            assign win_y = (hdmi_y >= WIN_Y0_W) && (hdmi_y < WIN_Y1_W);
        end
    endgenerate
    /* verilator lint_off UNUSEDSIGNAL */
    wire [9:0] rel_x = hdmi_x - WIN_X0_W;
    wire [9:0] rel_y = hdmi_y - WIN_Y0_W;
    /* verilator lint_on UNUSEDSIGNAL */
    /* verilator lint_off UNUSEDSIGNAL */
    wire [9:0] scan_x_wide = rel_x >> X_SHIFT;
    wire [9:0] scan_y_wide = rel_y >> Y_SHIFT;
    /* verilator lint_on UNUSEDSIGNAL */

    assign scan_x = win_x ? scan_x_wide[8:0] : 9'd0;
    assign scan_y = win_y ? scan_y_wide[7:0] : 8'd0;

    /* Vertical blank for the 720x480 active frame.  HDMI lines 480..524
     * are blanking, so the rising edge of scan_vblank is the tear-free
     * SWAP_ON_VBLANK boundary. */
    assign scan_vblank = (hdmi_y >= DST_H_W);

    /* ------------------------------------------------------------------ */
    /* Standard Apple II 16-color Lo-Res palette (RGB444 -> RGB888)       */
    /* Source: a2fpga_core/hdl/video/apple_video_gen.sv palette_rgb_r.    */
    /* ------------------------------------------------------------------ */
    function [11:0] palette444;
        input [3:0] idx;
        begin
            case (idx)
                4'h0: palette444 = 12'h000; /* Black */
                4'h1: palette444 = 12'h924; /* Magenta */
                4'h2: palette444 = 12'h42a; /* Dark Blue */
                4'h3: palette444 = 12'hd4e; /* Purple */
                4'h4: palette444 = 12'h064; /* Dark Green */
                4'h5: palette444 = 12'h888; /* Dark Gray */
                4'h6: palette444 = 12'h39e; /* Blue */
                4'h7: palette444 = 12'hcbf; /* Light Blue */
                4'h8: palette444 = 12'h450; /* Brown */
                4'h9: palette444 = 12'hc73; /* Orange */
                4'ha: palette444 = 12'h888; /* Light Gray */
                4'hb: palette444 = 12'hfac; /* Pink */
                4'hc: palette444 = 12'h3c2; /* Green */
                4'hd: palette444 = 12'hcd6; /* Yellow */
                4'he: palette444 = 12'h7ec; /* Aquamarine */
                4'hf: palette444 = 12'hfff; /* White */
            endcase
        end
    endfunction

    generate
        if (ENABLE_RASTER == 0) begin : g_bypass
            /* 0-cycle combinational base-video passthrough: no pipeline
             * registers, palette LUT or output mux in bypass builds. */
            /* verilator lint_off UNUSEDSIGNAL */
            wire unused_bypass_inputs = &{1'b0, clk, raster_active,
                                           raster_pixel, raster_color,
                                           win_x, win_y, rel_x, rel_y,
                                           scan_x_wide, scan_y_wide};
            /* verilator lint_on UNUSEDSIGNAL */
            assign video_active_o = video_active_i;
            assign video_r_o      = video_r_i;
            assign video_g_o      = video_g_i;
            assign video_b_o      = video_b_i;
        end else begin : g_overlay
            /* Two-clock alignment pipeline (matches a2fpga_raster scanout
             * regs and the registered overlay_active/pixel/color outputs). */
            wire in_window = win_x && win_y;
            reg [7:0] r_d1, r_d2;
            reg [7:0] g_d1, g_d2;
            reg [7:0] b_d1, b_d2;
            reg       active_d1, active_d2;
            reg       win_d1, win_d2;

            always @(posedge clk) begin
                r_d1 <= video_r_i;
                g_d1 <= video_g_i;
                b_d1 <= video_b_i;
                active_d1 <= video_active_i;
                win_d1 <= in_window;

                r_d2 <= r_d1;
                g_d2 <= g_d1;
                b_d2 <= b_d1;
                active_d2 <= active_d1;
                win_d2 <= win_d1;
            end

            wire [11:0] pal_444 = palette444(raster_color);
            wire [7:0]  pal_r = {pal_444[11:8], 4'h0};
            wire [7:0]  pal_g = {pal_444[7:4],  4'h0};
            wire [7:0]  pal_b = {pal_444[3:0],  4'h0};

            /* Runtime overlay disable/enable and pixels outside the centered
             * source window (or unpainted) pass the delayed base video. */
            wire overlay_hit = win_d2 && raster_active && raster_pixel;

            assign video_r_o      = overlay_hit ? pal_r : r_d2;
            assign video_g_o      = overlay_hit ? pal_g : g_d2;
            assign video_b_o      = overlay_hit ? pal_b : b_d2;
            assign video_active_o = active_d2 | overlay_hit;
        end
    endgenerate

endmodule

`default_nettype wire

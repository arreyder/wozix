/*
 * a2fpga_raster.v — Slot-4 A2FPGA-local hardware wireframe rasterizer,
 * Slice 1 (A2-4116, GitHub #69, simulation-first).
 *
 * ************************************************************************
 * NON-DEPLOYABLE.  Simulation / standalone-synthesis design-under-test
 * only.  It must NEVER be flashed to a Slot-4 card without a separate
 * integrated HDMI + MB4 + passive-tap + rasterizer synthesis with timing
 * closure, an OVERLAY_ENABLE=0 bypass proof, and explicit owner approval.
 * ************************************************************************
 *
 * BUS WINDOW.  Single slot, `off[3:0]` only (DEVSEL `$C0C0-$C0CF` for
 * SLOT=4).  There is NO IOSEL (`$C400-$C4FF`) decode anywhere, so the MB4
 * Mockingboard VIAs at `$C400-$C4FF` are never touched.  In the unified
 * coproc this page is bank 2 (`$C0CF` <- 0x02); offset 0xF stays unmapped
 * here because it is the shared bank-select register in a2fpga_coproc_top.
 * `sel` must be the (DEVSEL && bank == 2) strobe supplied by that wrapper.
 *
 *   0x0 CTRL    W: b0 CLEAR (back buffer), b1 DRAW_LINE (X0,Y0)-(X1,Y1)
 *                  into back buffer, b2 SWAP_ON_VBLANK, b3 OVERLAY_ENABLE
 *                  (level, stored), b7 RESET (soft; framebuffer untouched)
 *               R: b3 OVERLAY_ENABLE
 *   0x1 STATUS  R: b0 BUSY, b1 VBLANK, b2 FRONT_BUF, b3 SWAP_PENDING,
 *                  b4 OVERLAY_ON, b5 ERR (last command rejected)
 *   0x2 ID      R: 0x52 ('R')
 *   0x3 CAPS    R: 0x07 = b0 1 bpp, b1 double-buffered, b2 128x120
 *   0x4 X0  0x5 Y0  0x6 X1  0x7 Y1   R/W line endpoints
 *   0x8 COLOR   R/W b0 pixel on(1)/off(0), b7..4 palette index (scanout tint)
 *   0x9-0xF     unmapped: read 0x00 with data_oe=0, writes ignored
 *
 * Commands are accepted only when idle and no swap is pending; otherwise
 * (or with any coordinate x >= 128 / y >= 120) they are rejected: ERR=1,
 * BUSY stays 0, no pixel is written in either buffer.  Software waits for
 * SWAP_PENDING=0 before drawing the next frame, which makes every draw a
 * back-buffer draw: scanout never sees a partially drawn frame.  A
 * DRAW_LINE accept latches the endpoints and COLOR b0 (draw_on); offset
 * 0x8 stays writable while BUSY (preparing the next line) and must not
 * change the line in flight (RTL-04).
 *
 * FRAMEBUFFER.  2 x 128x120 1 bpp, byte packed: addr = {buf, y[6:0],
 * x[6:3]}, bit = x[2:0] (shift-only addressing, 0 multipliers, 0 DSP).
 * Inferred as a 4096 x 8 simple dual-port RAM (engine port: synchronous
 * read + write; scanout port: synchronous read) = 32,768 bits <= two
 * GW2AR-18 DPX9B BSRAMs.  Rows 120..127 of each buffer are never used.
 * CLEAR writes 16 bytes x 120 rows = 1,920 cycles.  DRAW_LINE is an
 * all-octant integer Bresenham with one byte read-modify-write per pixel
 * (2 clk per pixel); 1 pixel/clk would need bit-granular write enables,
 * which DPX9B does not provide (Slice 1 trade-off).
 *
 * SCANOUT.  scan_x/scan_y address the FRONT buffer only; overlay_active,
 * overlay_pixel and overlay_color are registered (1 clk after scan_x/y).
 * With OVERLAY_ENABLE=0 (reset) overlay_active and overlay_pixel are
 * strictly 0: 100% stock //e video bypass.  SWAP_ON_VBLANK flips
 * front/back on the next rising edge of scan_vblank.  DRAW_LINE steals
 * port B for one cycle in two (S_LRD); on a stolen cycle the scanout
 * metadata (byte in scan_hold, bit index sbit_q, valid sin_q) is held
 * together, so the output coherently repeats the previous pixel instead
 * of pairing the held byte with the new cycle's bit/row (RTL-03).
 */
`default_nettype none

module a2fpga_raster (
    input  wire       clk,        /* 54 MHz clk_logic */
    input  wire       reset_n,

    input  wire       sel,        /* DEVSEL && bank==2, off[3:0] only */
    input  wire [3:0] off,
    input  wire       we,
    input  wire [7:0] wdata,
    output reg  [7:0] rdata,
    output wire       data_oe,

    input  wire [6:0] scan_x,
    input  wire [6:0] scan_y,
    input  wire       scan_vblank,
    output reg        overlay_active,
    output reg        overlay_pixel,
    output reg  [3:0] overlay_color,

    output wire       busy,
    output reg        front_buf
);
    localparam [7:0] ID_VAL = 8'h52;
    localparam [7:0] CAPS_VAL = 8'h07;
    localparam [2:0] S_IDLE = 3'd0, S_CLEAR = 3'd1, S_LRD = 3'd2,
                     S_LWR = 3'd3;

    reg  [7:0] fb [0:4095];

    reg  [2:0] state;
    reg        overlay_en, swap_pending, err, vblank_q, color_on, draw_on;
    reg  [3:0] palette;
    reg  [7:0] x0, y0, x1, y1;    /* full byte kept: bit 7 >= 128 is OOB */
    reg        tgt;                 /* buffer being drawn/cleared */
    reg  [10:0] clr_cnt;            /* 0..1919 */
    reg  [6:0]  cx, cy, ex, ey;
    reg         sxn, syn;           /* step direction: 1 = negative */
    reg  signed [10:0] dx, dy, errv;
    reg  [7:0]  eq;
    wire [7:0]  pmask = 8'b1 << cx[2:0];
    reg  [7:0]  sq;
    reg  [2:0]  sbit_q;
    reg         sin_q;

    wire mapped = (off <= 4'h8);
    assign data_oe = sel && !we && mapped;
    assign busy = (state != S_IDLE);

    /* Register read mux (combinational, fail closed). */
    always @(*) begin
        rdata = 8'h00;
        if (sel && !we) begin
            case (off)
                4'h0: rdata = {4'b0, overlay_en, 3'b0};
                4'h1: rdata = {2'b0, err, overlay_en, swap_pending, front_buf,
                               scan_vblank, busy};
                4'h2: rdata = ID_VAL;
                4'h3: rdata = CAPS_VAL;
                4'h4: rdata = x0;
                4'h5: rdata = y0;
                4'h6: rdata = x1;
                4'h7: rdata = y1;
                4'h8: rdata = {palette, 3'b0, color_on};
                default: rdata = 8'h00;
            endcase
        end
    end

    /* BSRAM port A: engine WRITE only (CLEAR bytes, line RMW write-back).
     * BSRAM port B: READ, shared: the engine's read of the current
     * pixel's byte in S_LRD (one cycle per pixel) has priority; every
     * other cycle reads the scanout byte of the FRONT buffer.  Keeping
     * port A write-only lets the 4096 x 8 array map to two GW2AR-18
     * BSRAMs (a read on both ports needs four).  A stolen scanout read
     * holds the previous scanout byte for that one cycle (see below). */
    wire [11:0] clr_addr = {tgt, clr_cnt[10:4], clr_cnt[3:0]};
    wire [11:0] raddr = {tgt, cy, cx[6:3]};
    wire [11:0] scan_addr = {front_buf, scan_y, scan_x[6:3]};
    wire        eng_rd = (state == S_LRD);
    wire [11:0] pa_addr = (state == S_CLEAR) ? clr_addr : raddr;
    /* Soft reset (CTRL b7) aborts the engine this very cycle: no state
     * advance and no port-A write may land after it is taken. */
    wire        soft_reset = sel && we && (off == 4'h0) && wdata[7];
    wire        pa_we = !soft_reset &&
                        ((state == S_CLEAR) || (state == S_LWR));
    wire [7:0]  pa_din = (state == S_CLEAR) ? 8'h00 :
                         (draw_on ? (eq | pmask) : (eq & ~pmask));
    wire [11:0] pb_addr = eng_rd ? raddr : scan_addr;
    reg  [7:0]  qb;
    reg         qb_scan;          /* qb holds a scanout byte */
    reg  [7:0]  scan_hold;
    always @(posedge clk) begin
        if (pa_we)
            fb[pa_addr] <= pa_din;
    end
    always @(posedge clk)
        qb <= fb[pb_addr];
    always @(posedge clk) begin
        qb_scan <= !eng_rd;
        if (qb_scan)
            scan_hold <= qb;
    end
    always @(*) eq = qb;
    always @(*) sq = qb_scan ? qb : scan_hold;

    /* Scanout output stage (aligned with sq). */
    always @(posedge clk) begin
        if (!reset_n) begin
            sbit_q <= 3'd0;
            sin_q <= 1'b0;
            overlay_active <= 1'b0;
            overlay_pixel <= 1'b0;
            overlay_color <= 4'd0;
        end else begin
            /* Hold scanout metadata with the byte on a stolen cycle:
             * sq falls back to scan_hold (previous scan byte), so
             * sbit_q/sin_q must hold too, repeating the previous pixel
             * coherently.  eng_rd here is the cycle whose pb_addr read
             * (and qb_scan/sq pairing) is being registered on this edge. */
            if (!eng_rd) begin
                sbit_q <= scan_x[2:0];
                sin_q <= overlay_en && !scan_vblank && (scan_y < 7'd120);
            end
            overlay_active <= 1'b0;
            overlay_pixel <= 1'b0;
            overlay_color <= 4'd0;
            if (sin_q) begin
                overlay_active <= 1'b1;
                overlay_pixel <= sq[sbit_q];
                overlay_color <= palette;
            end
        end
    end

    /* Coordinates are full bytes: x >= 128 or y >= 120 (incl. bit 7)
     * is rejected with ERR and no pixel written (header contract).  The
     * Bresenham deltas use only the low 7 bits, which is exact for every
     * accepted coordinate pair. */
    wire bad_coords = (x0 >= 8'd128) || (x1 >= 8'd128) ||
                      (y0 >= 8'd120) || (y1 >= 8'd120);
    wire signed [10:0] adx = (x1[6:0] >= x0[6:0])
                        ? $signed({4'b0, x1[6:0] - x0[6:0]})
                        : $signed({4'b0, x0[6:0] - x1[6:0]});
    wire signed [10:0] ady = (y1[6:0] >= y0[6:0])
                        ? $signed({4'b0, y1[6:0] - y0[6:0]})
                        : $signed({4'b0, y0[6:0] - y1[6:0]});
    wire signed [10:0] e2 = errv <<< 1;
    wire step_x = (e2 >= dy);
    wire step_y = (e2 <= dx);

    always @(posedge clk) begin
        if (!reset_n) begin
            state <= S_IDLE;
            overlay_en <= 1'b0;
            swap_pending <= 1'b0;
            err <= 1'b0;
            front_buf <= 1'b0;
            vblank_q <= 1'b0;
            color_on <= 1'b1;
            draw_on <= 1'b1;
            palette <= 4'd15;
            x0 <= 8'd0; y0 <= 8'd0; x1 <= 8'd0; y1 <= 8'd0;
            tgt <= 1'b1;
            clr_cnt <= 11'd0;
        end else begin
            vblank_q <= scan_vblank;
            if (swap_pending && scan_vblank && !vblank_q) begin
                front_buf <= ~front_buf;
                swap_pending <= 1'b0;
            end

            if (sel && we) begin
                case (off)
                    4'h0: begin
                        if (wdata[7]) begin
                            state <= S_IDLE;
                            overlay_en <= 1'b0;
                            swap_pending <= 1'b0;
                            err <= 1'b0;
                            front_buf <= 1'b0;
                            color_on <= 1'b1;
                            draw_on <= 1'b1;
                            palette <= 4'd15;
                            x0 <= 8'd0; y0 <= 8'd0; x1 <= 8'd0; y1 <= 8'd0;
                        end else begin
                            overlay_en <= wdata[3];
                            if (wdata[0] || wdata[1] || wdata[2]) begin
                                if (state != S_IDLE || swap_pending ||
                                    (wdata[0] + wdata[1] + wdata[2]) != 2'd1) begin
                                    err <= 1'b1;
                                end else if (wdata[2]) begin
                                    swap_pending <= 1'b1;
                                    err <= 1'b0;
                                end else if (wdata[0]) begin
                                    tgt <= ~front_buf;
                                    clr_cnt <= 11'd0;
                                    state <= S_CLEAR;
                                    err <= 1'b0;
                                end else if (bad_coords) begin
                                    err <= 1'b1;
                                end else begin
                                    tgt <= ~front_buf;
                                    /* Latch COLOR b0 with the endpoints
                                     * (RTL-04): offset 0x8 stays writable
                                     * while BUSY, so pa_din must use the
                                     * color in force at command accept,
                                     * not the live register. */
                                    draw_on <= color_on;
                                    cx <= x0[6:0]; cy <= y0[6:0]; ex <= x1[6:0]; ey <= y1[6:0];
                                    dx <= adx;
                                    dy <= -ady;
                                    sxn <= (x1[6:0] < x0[6:0]);
                                    syn <= (y1[6:0] < y0[6:0]);
                                    errv <= adx - ady;
                                    state <= S_LRD;
                                    err <= 1'b0;
                                end
                            end
                        end
                    end
                    4'h4: x0 <= wdata;
                    4'h5: y0 <= wdata;
                    4'h6: x1 <= wdata;
                    4'h7: y1 <= wdata;
                    4'h8: begin color_on <= wdata[0]; palette <= wdata[7:4]; end
                    default: ;   /* unmapped (incl. 0xF bank reg): ignored */
                endcase
            end

            /* Soft reset has priority over the engine FSM: the case below
             * must not overwrite the S_IDLE it just took (last assignment
             * wins), or an in-flight line keeps drawing into the reset
             * buffer with color_on forced back on. */
            if (!soft_reset) case (state)
                S_CLEAR: begin
                    if (clr_cnt == 11'd1919)
                        state <= S_IDLE;
                    clr_cnt <= clr_cnt + 11'd1;
                end
                S_LRD: state <= S_LWR;   /* byte of (cx,cy) is being read */
                S_LWR: begin
                    /* eq = fb[raddr]; pa_din (modified byte) is written
                     * on this edge through port A. */
                    if (cx == ex && cy == ey) begin
                        state <= S_IDLE;
                    end else begin
                        errv <= errv + (step_x ? dy : 11'sd0)
                                     + (step_y ? dx : 11'sd0);
                        if (step_x) cx <= sxn ? cx - 7'd1 : cx + 7'd1;
                        if (step_y) cy <= syn ? cy - 7'd1 : cy + 7'd1;
                        state <= S_LRD;
                    end
                end
                default: ;
            endcase
        end
    end
endmodule
`default_nettype wire

/*
 * a2fpga_raster.v — Slot-4 A2FPGA-local hardware wireframe rasterizer.
 *
 * A2-4116 Slice 1 + A2-4210 Config 2 (280x192 1-bpp, 4 x 2,048 B bank-split
 * per buffer = 8 Gowin SDPB BSRAMs, 0 DSP, double-buffered) + Bank-2
 * Discovery v2 (CAP_ABI=0x02).
 *
 * ************************************************************************
 * NON-DEPLOYABLE.  Simulation / standalone-synthesis / vendor-gw_sh
 * qualification design-under-test only.  It must NEVER be flashed to a
 * Slot-4 card without a separate integrated HDMI + MB4 + passive-tap +
 * rasterizer synthesis with timing closure, an OVERLAY_ENABLE=0 bypass
 * proof, and explicit owner approval.
 * ************************************************************************
 *
 * PARAMETERS (defaults are Config 2; legacy 128x120 is preserved by
 * overriding FB_W=128, FB_H=120, FB_STRIDE=16, FB_BANKS=1 for the legacy
 * standalone PnR probes):
 *   FB_W, FB_H       guest pixel geometry (default 280 x 192)
 *   FB_BPP           bits per pixel (1; 2/4 hooks share the same bank pool)
 *   FB_STRIDE        padded bytes per row (36 = 32+4, zero-DSP y*36;
 *                    legacy 16; future 140x192x2bpp 36, 160x120x4bpp 80)
 *   FB_BANKS         2,048-byte BSRAM banks per buffer (Config2 4 -> 8
 *                    total double-buffered; legacy 1 -> 2 total)
 *   RING_AW          reported Bank-2 tap ring width (9 or 10)
 *   TARGET_CLASS     reported discovery target (0x01 = A2N20V2)
 *
 * BUS WINDOW.  Single slot, `off[3:0]` only (DEVSEL `$C0C0-$C0CF` for
 * SLOT=4).  There is NO IOSEL (`$C400-$C4FF`) decode anywhere, so the MB4
 * Mockingboard VIAs at `$C400-$C4FF` are never touched.  In the unified
 * coproc this page is bank 2 (`$C0CF` <- 0x02); offset 0xF stays unmapped
 * here because it is the shared bank-select register in a2fpga_coproc_top.
 *
 *   0x0 CTRL    W: b0 CLEAR (back buffer), b1 DRAW_LINE (X0,Y0)-(X1,Y1)
 *                  into back buffer, b2 SWAP_ON_VBLANK, b3 OVERLAY_ENABLE
 *                  (level, stored), b7 RESET (soft; framebuffer untouched);
 *                  on DRAW_LINE b4 = X0[8], b5 = X1[8] (9-bit X, Y 8-bit).
 *               R: b3 OVERLAY_ENABLE (legacy readback unchanged)
 *   0x1 STATUS  R: b0 BUSY, b1 VBLANK, b2 FRONT_BUF, b3 SWAP_PENDING,
 *                  b4 OVERLAY_ON, b5 ERR (last command rejected)
 *   0x2 ID      R: 0x52 ('R')
 *   0x3 CAPS    R: 0x07 (legacy word: b0 1bpp, b1 double-buffer, b2 128x120;
 *                  true Config 2 geometry is in the Discovery v2 table)
 *   0x4 X0  0x5 Y0  0x6 X1  0x7 Y1   R/W line endpoint low bytes
 *   0x8 COLOR   R/W b0 pixel on(1)/off(0), b7..4 palette index (scanout tint)
 *   0x9 CAP_SEL R/W indexed field selector 0x00..0x11 (out-of-range ignored)
 *   0xA CAP_DATA R: indexed value selected by CAP_SEL; writes ignored (RO)
 *   0xB CAP_ABI R: 0x02 (Discovery v2)
 *   0xC TARGET_CLASS R: 0x01 (A2N20V2)
 *   0xD RING_AW R: RING_AW parameter
 *   0xE FB_FORMAT R: {palette_format[3:0], bpp[3:0]} = 0x01
 *   0xF         shared bank-select in coproc_top: unmapped here, fail closed
 *
 * Commands are accepted only when idle and no swap is pending; otherwise
 * (or with x >= FB_W / y >= FB_H) they are rejected: ERR=1, BUSY stays 0,
 * no pixel is written in either buffer.  Software waits for SWAP_PENDING=0
 * before drawing the next frame, which makes every draw a back-buffer draw:
 * scanout never sees a partially drawn frame.  A DRAW_LINE accept latches
 * the endpoints and COLOR b0 (draw_on); offset 0x8 stays writable while
 * BUSY (preparing the next line) and must not change the line in flight.
 *
 * FRAMEBUFFER.  Double-buffered 1-bpp byte-packed, address =
 * {buf, bank, offset}; 2,048 B per BSRAM bank.  Config 2 uses 4 banks per
 * buffer (8,192 B allocated; 36*192 = 6,912 B cleared) = 16,384 x 8 =
 * 8 x 16 Kbit Gowin SDPB BSRAMs, 0 DSP.  Legacy 128x120 uses 1 bank per
 * buffer = 4,096 x 8 = 2 BSRAMs.  The same bank-split pool and byte
 * address path support future 140x192 2-bpp (36 B stride, 4 banks/buf =
 * 8 BSRAMs double) and 160x120 4-bpp (80 B stride, 5 banks/buf = 10
 * BSRAMs double) via FB_BPP/FB_STRIDE/FB_BANKS without changing MMIO ABI
 * or scanout.  Row address is shift-add (36 = 32+4; 16 = 16; 72/80/288
 * also shift-add) -> 0 multipliers.  CLEAR writes 36 * 192 = 6,912 bytes
 * = 128.0 us @ 54 MHz.  DRAW_LINE is all-octant integer Bresenham with
 * byte RMW (2 clk/pixel).  Sub-byte 2/4-bpp modes reuse this RMW path and
 * widen the bit mask/color slot below (future mode-selectable work).
 *
 * SCANOUT.  scan_x[8:0]/scan_y[7:0] address the FRONT buffer only;
 * overlay_active, overlay_pixel and overlay_color are registered (1 clk
 * after scan_x/y).  With OVERLAY_ENABLE=0 (reset) overlay_active and
 * overlay_pixel are strictly 0: 100% stock //e video bypass.
 * SWAP_ON_VBLANK flips front/back on the next rising edge of scan_vblank.
 * DRAW_LINE steals port B for one cycle in two (S_LRD); on a stolen cycle
 * the scanout metadata (byte in scan_hold, bit index sbit_q, valid sin_q)
 * is held together, so the output coherently repeats the previous pixel
 * instead of pairing the held byte with the new cycle's bit/row.
 */
`default_nettype none

module a2fpga_raster #(
    parameter integer FB_W = 280,
    parameter integer FB_H = 192,
    parameter integer FB_BPP = 1,
    parameter integer FB_STRIDE = 36,
    parameter integer FB_BANKS = 4,
    parameter integer RING_AW = 10,
    parameter integer TARGET_CLASS = 1
) (
    input  wire       clk,        /* 54 MHz clk_logic */
    input  wire       reset_n,

    input  wire       sel,        /* DEVSEL && bank==2, off[3:0] only */
    input  wire [3:0] off,
    input  wire       we,
    input  wire [7:0] wdata,
    output reg  [7:0] rdata,
    output wire       data_oe,

    input  wire [8:0] scan_x,     /* 0..FB_W-1 (Config2 0..279) */
    input  wire [7:0] scan_y,     /* 0..FB_H-1 (Config2 0..191) */
    input  wire       scan_vblank,
    output reg        overlay_active,
    output reg        overlay_pixel,
    output reg  [3:0] overlay_color,

    output wire       busy,
    output reg        front_buf
);
    localparam [7:0] ID_VAL = 8'h52;
    localparam [7:0] CAPS_VAL = 8'h07;
    localparam [7:0] CAP_ABI_VAL = 8'h02;
    /* Explicit 32-bit captures keep Verilator width-clean while the
     * parameterized fields are sliced to their register widths. */
    localparam [31:0] P_TARGET_CLASS = TARGET_CLASS;
    localparam [31:0] P_RING_AW = RING_AW;
    localparam [31:0] P_FB_BPP = FB_BPP;
    localparam [31:0] P_FB_W = FB_W;
    localparam [31:0] P_FB_H = FB_H;
    localparam [31:0] P_FB_STRIDE = FB_STRIDE;
    localparam [7:0] TARGET_CLASS_V = P_TARGET_CLASS[7:0];
    localparam [7:0] RING_AW_V = P_RING_AW[7:0];
    localparam [7:0] FB_BPP_V = P_FB_BPP[7:0];
    localparam [15:0] FB_W16 = P_FB_W[15:0];
    localparam [15:0] FB_H16 = P_FB_H[15:0];
    localparam [15:0] FB_STRIDE16 = P_FB_STRIDE[15:0];
    localparam [8:0] FB_W9 = P_FB_W[8:0];
    localparam [7:0] FB_H8 = P_FB_H[7:0];
    localparam [7:0] FB_FLAGS_VAL = 8'h0F;   /* DOUBLE_BUF|X9_CTRL|STRIDE_VALID|PACKED_SUBBYTE */
    localparam [7:0] MODE_CAPS_LO_VAL = 8'h01; /* bit0 280x192x1 implemented;
                                                 * bit1 140x192x2 reserved future;
                                                 * bit2 160x120x4 reserved future */
    localparam [2:0] S_IDLE = 3'd0, S_CLEAR = 3'd1, S_LRD = 3'd2,
                     S_LWR = 3'd3;

    /* 2,048 B per BSRAM bank; Config2 4 banks/buffer x 2 buffers =
     * 16,384 B = 8 SDPB blocks; legacy 1 bank/buffer = 4,096 B = 2. */
    localparam integer FB_BUF_BYTES = FB_BANKS * 2048;
    localparam integer FB_DEPTH = 2 * FB_BUF_BYTES;
    localparam integer BUF_AW = (FB_BUF_BYTES <= 2048) ? 11 :
                                (FB_BUF_BYTES <= 4096) ? 12 :
                                (FB_BUF_BYTES <= 8192) ? 13 :
                                (FB_BUF_BYTES <= 16384) ? 14 : 15;
    localparam integer MEM_AW = BUF_AW + 1;
    localparam [31:0] FB_BUF_BYTES32 = FB_BUF_BYTES;
    localparam [MEM_AW-1:0] BUF_BASE = FB_BUF_BYTES32[MEM_AW-1:0];
    localparam [31:0] CLR_LAST32 = FB_STRIDE * FB_H - 1;
    localparam [13:0] CLR_LAST = CLR_LAST32[13:0];
    localparam integer BYTE_SHIFT = (FB_BPP == 1) ? 3 :
                                    (FB_BPP == 2) ? 2 :
                                    (FB_BPP == 4) ? 1 : 3;

    reg  [7:0] fb [0:FB_DEPTH-1];

    reg  [2:0] state;
    reg        overlay_en, swap_pending, err, vblank_q, color_on, draw_on;
    reg  [3:0] palette;
    reg  [7:0] x0, y0, x1, y1;    /* full byte kept; 9th X bit comes from CTRL[5:4] */
    reg  [4:0] cap_sel;
    reg        tgt;               /* buffer being drawn/cleared */
    reg  [13:0] clr_cnt;          /* 0..FB_STRIDE*FB_H-1 (Config2 0..6911) */
    reg  [8:0] cx, ex;            /* 9-bit X engine coords (0..279) */
    reg  [7:0] cy, ey;            /* 8-bit Y engine coords (0..191) */
    reg         sxn, syn;         /* step direction: 1 = negative */
    reg  signed [10:0] dx, dy, errv;
    reg  [7:0]  eq;
    wire [7:0]  pmask;
    reg  [7:0]  sq;
    reg  [2:0]  sbit_q;
    reg         sin_q;

    wire mapped = (off <= 4'hE);
    assign data_oe = sel && !we && mapped;
    assign busy = (state != S_IDLE);

    /* ------------------------------------------------------------------ */
    /* Bank-2 Discovery v2 indexed capability table                       */
    /* ------------------------------------------------------------------ */
    reg [7:0] cap_data;
    always @(*) begin
        case (cap_sel)
            5'h00: cap_data = CAP_ABI_VAL;
            5'h01: cap_data = TARGET_CLASS_V;
            5'h02: cap_data = FB_W16[7:0];
            5'h03: cap_data = FB_W16[15:8];
            5'h04: cap_data = FB_H16[7:0];
            5'h05: cap_data = FB_H16[15:8];
            5'h06: cap_data = {4'h0, FB_BPP_V[3:0]}; /* palette fmt 0 */
            5'h07: cap_data = 8'h01;                 /* DOUBLE_BUF */
            5'h08: cap_data = RING_AW_V;
            5'h09: cap_data = 8'h01;                 /* FEATURE_LO LINE_RASTER */
            5'h0A: cap_data = 8'h00;                 /* FEATURE_HI */
            5'h0B: cap_data = 8'h57;                 /* 'W' */
            5'h0C: cap_data = 8'h50;                 /* 'P' */
            5'h0D: cap_data = FB_FLAGS_VAL;
            5'h0E: cap_data = FB_STRIDE16[7:0];
            5'h0F: cap_data = FB_STRIDE16[15:8];
            5'h10: cap_data = MODE_CAPS_LO_VAL;
            5'h11: cap_data = 8'h00;                 /* MODE_CAPS_HI */
            default: cap_data = 8'h00;
        endcase
    end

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
                4'h9: rdata = {3'b0, cap_sel};
                4'hA: rdata = cap_data;
                4'hB: rdata = CAP_ABI_VAL;
                4'hC: rdata = TARGET_CLASS_V;
                4'hD: rdata = RING_AW_V;
                4'hE: rdata = {4'h0, FB_BPP_V[3:0]};
                default: rdata = 8'h00;
            endcase
        end
    end

    /* Zero-DSP constant stride multiplication via shifts/adds.
     * 36 = 32+4 (Config2), 16 = 16 (legacy); 72/80/288 cover the
     * planned shared-pool 2-bpp/4-bpp modes. */
    function [15:0] row_base;
        input [7:0] y;
        begin
            case (FB_STRIDE)
                16: row_base = ({8'b0, y} << 4);
                36: row_base = ({8'b0, y} << 5) + ({8'b0, y} << 2);
                72: row_base = ({8'b0, y} << 6) + ({8'b0, y} << 3);
                80: row_base = ({8'b0, y} << 6) + ({8'b0, y} << 4);
                288: row_base = ({8'b0, y} << 8) + ({8'b0, y} << 5);
                default: row_base = y * FB_STRIDE16;
            endcase
        end
    endfunction

    wire [8:0] scan_x_eff;
    wire [7:0] scan_y_eff;
    wire scan_x_valid = (scan_x < FB_W9);
    wire scan_y_valid = (scan_y < FB_H8);
    assign scan_x_eff = scan_x_valid ? scan_x : 9'd0;
    assign scan_y_eff = scan_y_valid ? scan_y : 8'd0;

    wire [15:0] eng_col = ({7'b0, cx} >> BYTE_SHIFT);
    wire [15:0] scan_col = ({7'b0, scan_x_eff} >> BYTE_SHIFT);
    /* verilator lint_off UNUSEDSIGNAL */
    wire [15:0] raddr_wide = row_base(cy) + eng_col;
    wire [15:0] scan_wide = row_base(scan_y_eff) + scan_col;
    /* verilator lint_on UNUSEDSIGNAL */
    wire [BUF_AW-1:0] raddr_byte = raddr_wide[BUF_AW-1:0];
    wire [BUF_AW-1:0] scan_byte = scan_wide[BUF_AW-1:0];

    /* BSRAM port A: engine WRITE only (CLEAR bytes, line RMW write-back).
     * BSRAM port B: READ, shared: the engine's read of the current
     * pixel's byte in S_LRD has priority; every other cycle reads the
     * scanout byte of the FRONT buffer.  Keeping port A write-only maps
     * the 16,384 x 8 Config2 array to 8 GW2AR-18 SDPB BSRAMs (legacy
     * 4,096 x 8 to 2) with 0 DSP.  Explicit bank-split physical index for
     * Config2 is {buf, bank[1:0], offset[10:0]} = 4 x 2,048 B per buffer. */
    wire buf_pa = tgt;
    wire eng_rd = (state == S_LRD);
    wire buf_pb = eng_rd ? tgt : front_buf;
    wire [BUF_AW-1:0] pa_byte = (state == S_CLEAR) ? clr_cnt[BUF_AW-1:0]
                                                   : raddr_byte;
    wire [BUF_AW-1:0] pb_byte = eng_rd ? raddr_byte : scan_byte;
    wire [MEM_AW-1:0] pa_addr = (buf_pa ? BUF_BASE : {MEM_AW{1'b0}}) +
                                {1'b0, pa_byte};
    wire [MEM_AW-1:0] pb_addr = (buf_pb ? BUF_BASE : {MEM_AW{1'b0}}) +
                                {1'b0, pb_byte};

    /* Soft reset (CTRL b7) aborts the engine this very cycle: no state
     * advance and no port-A write may land after it is taken. */
    wire soft_reset = sel && we && (off == 4'h0) && wdata[7];
    wire pa_we = !soft_reset &&
                 ((state == S_CLEAR) || (state == S_LWR));

    /* Pixel mask is width FB_BPP (1-bpp default; 2/4-bpp future modes
     * reuse the same RMW path with the wider lane mask). */
    wire [2:0] px_bit = (FB_BPP == 1) ? cx[2:0] :
                        (FB_BPP == 2) ? {cx[1:0], 1'b0} :
                        (FB_BPP == 4) ? {cx[0], 2'b00} : cx[2:0];
    assign pmask = (FB_BPP == 1) ? (8'h01 << px_bit) :
                   (FB_BPP == 2) ? (8'h03 << px_bit) :
                   (FB_BPP == 4) ? (8'h0F << px_bit) : (8'h01 << px_bit);
    wire [7:0] pa_din = (state == S_CLEAR) ? 8'h00 :
                        (draw_on ? (eq | pmask) : (eq & ~pmask));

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

    /* Scanout output stage (aligned with sq).  sbit_q/sin_q hold with
     * the stolen-cycle byte and only advance on non-engine-read cycles. */
    wire sin_valid = overlay_en && !scan_vblank &&
                     scan_x_valid && scan_y_valid;
    always @(posedge clk) begin
        if (!reset_n) begin
            sbit_q <= 3'd0;
            sin_q <= 1'b0;
            overlay_active <= 1'b0;
            overlay_pixel <= 1'b0;
            overlay_color <= 4'd0;
        end else begin
            if (!eng_rd) begin
                sbit_q <= scan_x_eff[2:0];
                sin_q <= sin_valid;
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

    /* 9-bit X endpoints: CTRL[4] = X0[8], CTRL[5] = X1[8] on DRAW_LINE.
     * Legacy callers write CTRL[5:4]=0, preserving 8-bit behavior.  Y is
     * 8-bit (0..FB_H-1).  Out-of-bounds x >= FB_W or y >= FB_H is rejected
     * with ERR and no pixel written.  Deltas use only accepted coords. */
    wire [8:0] cmd_x0 = {wdata[4], x0};
    wire [8:0] cmd_x1 = {wdata[5], x1};
    wire bad_coords = (cmd_x0 >= FB_W9) || (cmd_x1 >= FB_W9) ||
                      (y0 >= FB_H8) || (y1 >= FB_H8);
    wire signed [10:0] adx = (cmd_x1 >= cmd_x0)
                        ? $signed({2'b0, cmd_x1 - cmd_x0})
                        : $signed({2'b0, cmd_x0 - cmd_x1});
    wire signed [10:0] ady = (y1 >= y0)
                        ? $signed({3'b0, y1 - y0})
                        : $signed({3'b0, y0 - y1});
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
            cap_sel <= 5'd0;
            tgt <= 1'b1;
            clr_cnt <= 14'd0;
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
                                    clr_cnt <= 14'd0;
                                    state <= S_CLEAR;
                                    err <= 1'b0;
                                end else if (bad_coords) begin
                                    err <= 1'b1;
                                end else begin
                                    tgt <= ~front_buf;
                                    /* Latch COLOR b0 with the endpoints
                                     * (RTL-04): offset 0x8 stays writable
                                     * while BUSY. */
                                    draw_on <= color_on;
                                    cx <= cmd_x0;
                                    cy <= y0;
                                    ex <= cmd_x1;
                                    ey <= y1;
                                    dx <= adx;
                                    dy <= -ady;
                                    sxn <= (cmd_x1 < cmd_x0);
                                    syn <= (y1 < y0);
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
                    4'h9: if (wdata <= 8'h11) cap_sel <= wdata[4:0];
                    default: ;   /* CAP_DATA RO and 0xA-0xF ignored */
                endcase
            end

            /* Soft reset has priority over the engine FSM. */
            if (!soft_reset) case (state)
                S_CLEAR: begin
                    if (clr_cnt == CLR_LAST)
                        state <= S_IDLE;
                    clr_cnt <= clr_cnt + 14'd1;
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
                        if (step_x) cx <= sxn ? cx - 9'd1 : cx + 9'd1;
                        if (step_y) cy <= syn ? cy - 8'd1 : cy + 8'd1;
                        state <= S_LRD;
                    end
                end
                default: ;
            endcase
        end
    end
endmodule
`default_nettype wire

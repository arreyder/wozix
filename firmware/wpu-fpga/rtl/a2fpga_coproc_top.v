/*
 * a2fpga_coproc_top.v — unified GitHub #18 + #19 coprocessor top
 * (A2-1902, single-slot rework A2-1913).  Instantiates the passive
 * cycle-timestamped tap (a2fpga_tap_mmio, RING_AW=10 -> 4 BSRAM) and the
 * proactive streaming CRC32 + 64-byte-granularity dirty-bitmap engine
 * (a2fpga_proactive, 1 BSRAM for line_lo_mem) behind ONE shared decoder in the single
 * 54 MHz clk_logic domain.
 *
 * STRICTLY ONE SLOT, 16 BYTES.  On the Apple //e every slot owns only
 * 16 I/O bytes: `$C080 + (slot << 4)` .. `$C08F + (slot << 4)`.  For
 * SLOT=4 that is `$C0C0-$C0CF`; `$C0D0-$C0DF` is **slot 5** (the
 * physical A2Pico2 SmartPort card) and is NEVER decoded here.  The port
 * list takes `off[3:0]` only, so there is no address bit that could
 * alias into the adjacent slot.
 *
 * BANKED (VERSIONED) WINDOW.  Both engines keep their native register
 * maps, but only one map is visible at a time; the bank register is
 * written by a store to window offset 0xF (the tap's DATA writes are
 * fail-closed and 0xF is unmapped in the proactive page, so offset 0xF
 * is the one address both pages can spare):
 *
 *   bank 0 (reset default)  `$C0C0-$C0CF` = the tap's native 16-byte map
 *      0x0 CTRL  0x1 STATUS 0x2 ID     0x3 CAPS
 *      0x4 ADDR_LO 0x5 ADDR_HI 0x6 FILT 0x7 SLOT
 *      0x8 REQ_MASK 0x9 REQ_VALUE 0xA TRIG_MASK 0xB TRIG_VALUE
 *      0xC WINDOW_LO 0xD WINDOW_HI 0xE IDX 0xF DATA (read = drain)
 *   bank 1  `$C0CC-$C0CE` = the proactive indexed side-port at its
 *      native nibble offsets (the engine's register file and its C
 *      model / SDK offsets are unchanged):
 *      0xC EXT_IDX  0xD EXT_DATA  0xE EXT_STAT (read-only mirror)
 *      offsets 0x0-0xB and 0xF are unmapped and fail closed (read
 *      0x00, no response, writes ignored).
 *
 *   bank 2  `$C0C0-$C0CE` = A2-4116 rasterizer + A2-4210 Discovery v2
 *      `$C0C0 CTRL`, `$C0C1 STATUS`, `$C0C2 ID=0x52`, `$C0C3 CAPS=0x07`,
 *      `$C0C4-$C0C7 X0/Y0/X1/Y1` (CTRL[5:4] supply X0/X1 bit 8 on
 *      DRAW_LINE), `$C0C8 COLOR`, `$C0C9 CAP_SEL`, `$C0CA CAP_DATA` (RO),
 *      `$C0CB CAP_ABI=0x02`, `$C0CC TARGET_CLASS=0x01`,
 *      `$C0CD RING_AW`, `$C0CE FB_FORMAT=0x01`; 0xF is the shared bank
 *      register (unmapped in the raster page).  Default FB params are
 *      Config 2 280x192 1-bpp 36-byte stride, 4 x 2,048 B banks/buffer
 *      (8 SDPB BSRAMs double-buffered).  Bank 2 is enabled by default
 *      (`ENABLE_RASTER=1`) and can be compiled out (`ENABLE_RASTER=0`)
 *      for a 100% inert stock bypass (bank 2 writes ignored, raster not
 *      instantiated, scanout outputs tied low).  Bank switching never
 *      resets or stalls an in-progress raster line; the raster page is
 *      selected only while bank==2 so Bank 0/1 writes can never leak
 *      into it.
 *
 * Bank writes: `0x01` selects bank 1, `0x02` selects bank 2 (only when
 * `ENABLE_RASTER`), `0x00` selects bank 0, any other value leaves the
 * bank unchanged (fail closed).  The bank register is reset to 0 (tap
 * page) by reset_n.  Scanout uses the exact a2fpga_raster port contract
 * (`scan_x`, `scan_y`, `scan_vblank` -> registered `overlay_active`,
 * `overlay_pixel`, `overlay_color`) and is independent of the active
 * bank so the HDMI compositor can sample the front buffer while MB4 /
 * Bank 0 or Bank 1 traffic is in flight.
 *
 * PASSIVITY.  Every Apple //e bus pin is `input wire` only (raw
 * HIGH=READ, LOW=WRITE).  The top has no bus output driver, no DMA
 * request/acknowledge and no path that writes RAM.  `data_oe` is the
 * ONLY response strobe: it is high only for a read of a mapped offset
 * inside the active bank's page, and it is low for every write, idle
 * cycle, unmapped offset, outside-strobe cycle and any address outside
 * the single 16-byte slot window.  Both engines sample the same passive
 * pins and advance on the same `a2_sample` strobe.
 *
 * NON-DEPLOYABLE: this module is a design-under-test for RTL cosim and
 * the open-source GW2A-18C P&R probes (rtl/coproc_pnr_top.v for the
 * ENABLE_RASTER=0 tap+proactive baseline and rtl/coproc_raster_pnr_top.v
 * for the Bank-2 integrated raster profile, A2-4138).  It is not a card
 * firmware image and must never be flashed to a Slot-4 card.
 */
`default_nettype none

module a2fpga_coproc_top #(
    parameter RING_AW = 10,       /* 1024 records = 4 BSRAM blocks (8 KiB) */
    parameter [2:0] SLOT = 3'd4,  /* $C080 + (SLOT << 4) */
    parameter ENABLE_RASTER = 1,  /* 0 = hardware bypass: Bank 2 + raster fully inert */
    parameter integer FB_W = 280,
    parameter integer FB_H = 192,
    parameter integer FB_BPP = 1,
    parameter integer FB_STRIDE = 36,
    parameter integer FB_BANKS = 4
) (
    input  wire        clk,       /* 54 MHz clk_logic */
    input  wire        reset_n,

    /* Single slot window: $C080+(SLOT<<4) + off[3:0] only. */
    input  wire        sel,
    input  wire [3:0]  off,
    input  wire        we,
    input  wire [7:0]  wdata,
    output wire [7:0]  rdata,
    output wire        data_oe,   /* read response: in-window mapped reads only */

    /* Sensed //e bus pins -> BOTH engines.  INPUT ONLY. */
    input  wire [15:0] a2_addr,
    input  wire [7:0]  a2_data,
    input  wire        a2_rw,       /* raw: 1 = READ, 0 = WRITE */
    input  wire        a2_ioselect,
    input  wire        a2_devsel,
    input  wire        a2_irq,
    input  wire        a2_res,
    input  wire        a2_sample,   /* capture/snoop strobe */

    /* Tap observability (cosim + integration) */
    output wire [31:0] tap_overflow_count,
    output wire        tap_overflow_sticky,
    output wire [RING_AW:0] tap_ring_count,
    output wire [RING_AW-1:0] tap_ring_head,
    output wire [15:0] tap_window_base,

    /* Proactive observability (cosim + integration) */
    output wire [31:0] pro_crc,
    output wire [7:0]  pro_status,
    output wire [7:0]  pro_errcode,
    output wire [31:0] pro_moved,
    output wire [31:0] pro_hits,
    output wire [31:0] pro_range,
    output wire [31:0] pro_drops,
    output wire [4:0]  pro_fifo_len,

    /* Raster scanout interface (exact a2fpga_raster.v port contract,
     * widened A2-4210: 9-bit X 0..279 / 8-bit Y 0..191).  Independent of
     * the active bank; all outputs are zero when ENABLE_RASTER=0 or
     * overlay is disabled/reset. */
    input  wire [8:0]  scan_x,
    input  wire [7:0]  scan_y,
    input  wire        scan_vblank,
    output wire        overlay_active,
    output wire        overlay_pixel,
    output wire [3:0]  overlay_color,
    output wire        raster_busy,
    output wire        raster_front_buf
);

    /* ------------------------------------------------------------------ */
    /* Versioned bank register (window offset 0xF writes)                 */
    /* ------------------------------------------------------------------ */
    localparam [3:0] W_BANK = 4'hF;

    reg  [1:0] bank;              /* 0 = tap, 1 = proactive, 2 = raster */
    wire bank_wr = sel && we && (off == W_BANK);

    /* The tap wrapper keeps an asynchronous reset while the proactive
     * engine is synchronous; mixing the two on reset_n is pre-existing
     * module style, not a top-level race (each consumer owns one style). */
    /* verilator lint_off SYNCASYNCNET */
    always @(posedge clk) begin
        if (!reset_n) begin
            bank <= 2'd0;
        end else if (bank_wr) begin
            if (wdata == 8'h01) begin
                bank <= 2'd1;
            end else if (ENABLE_RASTER != 0 && wdata == 8'h02) begin
                bank <= 2'd2;
            end else if (wdata == 8'h00) begin
                bank <= 2'd0;
            end
            /* any other value: bank unchanged (fail closed) */
        end
    end
    /* verilator lint_on SYNCASYNCNET */

    /* ------------------------------------------------------------------ */
    /* Single-slot decoder: exactly one owner per offset                  */
    /* ------------------------------------------------------------------ */
    wire tap_sel = sel && (bank == 2'd0);
    /* The proactive side-port only exists at its native 0xC-0xE offsets
     * of the bank-1 page; every other bank-1 offset is unmapped and must
     * not respond. */
    wire pro_sel = sel && (bank == 2'd1) &&
                   (off >= 4'hC) && (off <= 4'hE);
    /* Bank 2 raster page: owned exclusively while bank==2 and raster
     * enabled; offset 0xF is the shared bank register (unmapped here,
     * so the raster's own data_oe/mapped decode is 0 for 0x9-0xF). */
    wire raster_sel = (ENABLE_RASTER != 0) && sel && (bank == 2'd2);

    wire        tap_rd = tap_sel && !we;
    wire        pro_rd = pro_sel && !we;
    wire [7:0]  tap_rdata;
    wire [7:0]  pro_rdata;
    wire [7:0]  raster_rdata;
    wire        raster_oe;
    wire        raster_busy_i, raster_front_buf_i;
    wire        raster_ovl_active, raster_ovl_pixel;
    wire [3:0]  raster_ovl_color;
    /* status/latch observability not needed by this top or the probe */
    /* verilator lint_off UNUSEDSIGNAL */
    wire [7:0]  pro_gen_lat, pro_id_lat;
    wire [15:0] pro_base_live, pro_len_live;
    /* verilator lint_on UNUSEDSIGNAL */

    /* Response strobe + read mux: zero on writes, idle, unmapped
     * offsets, and any access outside the card's single slot window. */
    wire        raster_rd = raster_oe;
    assign rdata   = tap_rd ? tap_rdata :
                     (pro_rd ? pro_rdata :
                      (raster_rd ? raster_rdata : 8'h00));
    assign data_oe = tap_rd || pro_rd || raster_rd;

    /* Scanout observability exposed at top level; zero in bypass. */
    assign overlay_active  = raster_ovl_active;
    assign overlay_pixel   = raster_ovl_pixel;
    assign overlay_color   = raster_ovl_color;
    assign raster_busy     = raster_busy_i;
    assign raster_front_buf = raster_front_buf_i;

    /* ------------------------------------------------------------------ */
    /* Passive tap page (bank 0, $C0C0-$C0CF native map)                  */
    /* ------------------------------------------------------------------ */
    a2fpga_tap_mmio #(.RING_AW(RING_AW), .SLOT(SLOT)) u_tap (
        .clk(clk),
        .reset_n(reset_n),
        .sel(tap_sel),
        .off(off),
        .we(we),
        .wdata(wdata),
        .rdata(tap_rdata),
        .a2_addr(a2_addr),
        .a2_data(a2_data),
        .a2_rw(a2_rw),
        .a2_ioselect(a2_ioselect),
        .a2_devsel(a2_devsel),
        .a2_irq(a2_irq),
        .a2_res(a2_res),
        .a2_sample(a2_sample),
        .overflow_count(tap_overflow_count),
        .overflow_sticky(tap_overflow_sticky),
        .ring_count(tap_ring_count),
        .ring_head(tap_ring_head),
        .window_base(tap_window_base)
    );

    /* ------------------------------------------------------------------ */
    /* Proactive side-port page (bank 1, 0x0-0x2)                         */
    /* ------------------------------------------------------------------ */
    /* The engine keeps its native EXT_IDX/EXT_DATA/EXT_STAT nibble
     * offsets (0xC/0xD/0xE); the bank-1 page exposes exactly those
     * offsets, so the engine RTL and its C model / SDK contract are
     * unchanged. */
    a2fpga_proactive u_pro (
        .clk(clk),
        .reset_n(reset_n),
        .sel(pro_sel),
        .off(off),
        .we(we),
        .wdata(wdata),
        .rdata(pro_rdata),
        .bus_we(~a2_rw),        /* LOW=WRITE on the raw pin */
        .bus_addr(a2_addr),
        .bus_wdata(a2_data),
        .snoop_adv(a2_sample),  /* one observation processed per sensed cycle */
        .crc(pro_crc),
        .status(pro_status),
        .errcode(pro_errcode),
        .moved(pro_moved),
        .hits(pro_hits),
        .range(pro_range),
        .drops(pro_drops),
        .fifo_len(pro_fifo_len),
        .gen_lat(pro_gen_lat),
        .id_lat(pro_id_lat),
        .base_live(pro_base_live),
        .len_live(pro_len_live)
    );

    /* ------------------------------------------------------------------ */
    /* Rasterizer page (bank 2, 0x0-0x8 native A2-4116 map)               */
    /* ------------------------------------------------------------------ */
    generate
        if (ENABLE_RASTER != 0) begin : g_raster
            a2fpga_raster #(
                .FB_W(FB_W),
                .FB_H(FB_H),
                .FB_BPP(FB_BPP),
                .FB_STRIDE(FB_STRIDE),
                .FB_BANKS(FB_BANKS),
                .RING_AW(RING_AW),
                .TARGET_CLASS(1)
            ) u_raster (
                .clk(clk),
                .reset_n(reset_n),
                .sel(raster_sel),
                .off(off),
                .we(we),
                .wdata(wdata),
                .rdata(raster_rdata),
                .data_oe(raster_oe),
                .scan_x(scan_x),
                .scan_y(scan_y),
                .scan_vblank(scan_vblank),
                .overlay_active(raster_ovl_active),
                .overlay_pixel(raster_ovl_pixel),
                .overlay_color(raster_ovl_color),
                .busy(raster_busy_i),
                .front_buf(raster_front_buf_i)
            );
        end else begin : g_no_raster
            assign raster_rdata = 8'h00;
            assign raster_oe = 1'b0;
            assign raster_ovl_active = 1'b0;
            assign raster_ovl_pixel = 1'b0;
            assign raster_ovl_color = 4'h0;
            assign raster_busy_i = 1'b0;
            assign raster_front_buf_i = 1'b0;
        end
    endgenerate

endmodule

`default_nettype wire

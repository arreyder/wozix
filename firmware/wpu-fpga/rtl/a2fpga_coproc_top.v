/*
 * a2fpga_coproc_top.v — unified GitHub #18 + #19 coprocessor top
 * (A2-1902).  Instantiates the passive cycle-timestamped tap
 * (a2fpga_tap_mmio, RING_AW=10 -> 4 BSRAM) and the proactive streaming
 * CRC32 + 64-byte-granularity dirty-bitmap engine (a2fpga_proactive,
 * 0 BSRAM) behind ONE shared slot-window decoder in the single 54 MHz
 * clk_logic domain.
 *
 * WINDOW / SUB-PAGE DECODER.  The card decodes 32 bytes at
 * `$C080 + (SLOT << 4)`; address bit 4 (`off[4]`) is the sub-page
 * selector and the low nibble is the engine's native register offset:
 *
 *   off[4]=0  $C0C0-$C0CF  tap sub-page: the tap's native 16-byte map
 *                          (CTRL/STATUS/ID/CAPS/ADDR/FILT/SLOT/REQ/TRIG/
 *                          WINDOW/IDX/DATA)
 *   off[4]=1  $C0D0-$C0DF  proactive sub-page: the proactive's native
 *                          side-port at off 0xC-0xE ($C0DC-$C0DE:
 *                          EXT_IDX / EXT_DATA / EXT_STAT)
 *
 * The two sub-pages never overlap and each engine keeps its documented
 * register semantics byte-for-byte; the decoder is one `off[4]` mux,
 * not a rewrite of either map.
 *
 * PASSIVITY.  Every Apple //e bus pin is `input wire` only (raw
 * HIGH=READ, LOW=WRITE).  The top has no bus output driver, no DMA
 * request/acknowledge and no path that writes RAM; its only outputs are
 * the slot-window readback and the observability wires.  Both engines
 * sample the same passive pins and advance on the same `a2_sample`
 * strobe, so neither can perturb the other or the bus.
 */
`default_nettype none

module a2fpga_coproc_top #(
    parameter RING_AW = 10,       /* 1024 records = 4 BSRAM blocks (8 KiB) */
    parameter [2:0] SLOT = 3'd4   /* $C080 + (SLOT << 4) */
) (
    input  wire        clk,       /* 54 MHz clk_logic */
    input  wire        reset_n,

    /* Shared slot window: $C080+(SLOT<<4) + sub-page bit off[4]. */
    input  wire        sel,
    input  wire [4:0]  off,
    input  wire        we,
    input  wire [7:0]  wdata,
    output wire [7:0]  rdata,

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
    output wire [4:0]  pro_fifo_len
);

    /* ------------------------------------------------------------------ */
    /* Sub-page decoder (non-overlapping by construction)                 */
    /* ------------------------------------------------------------------ */
    wire tap_sel = sel & ~off[4];
    wire pro_sel = sel &  off[4];

    wire [7:0] tap_rdata;
    wire [7:0] pro_rdata;
    assign rdata = off[4] ? pro_rdata : tap_rdata;

    /* ------------------------------------------------------------------ */
    /* Passive tap sub-page ($C0C0-$C0CF)                                 */
    /* ------------------------------------------------------------------ */
    a2fpga_tap_mmio #(.RING_AW(RING_AW), .SLOT(SLOT)) u_tap (
        .clk(clk),
        .reset_n(reset_n),
        .sel(tap_sel),
        .off(off[3:0]),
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
    /* Proactive sub-page ($C0D0-$C0DF; side-port at $C0DC-$C0DE)         */
    /* ------------------------------------------------------------------ */
    a2fpga_proactive u_pro (
        .clk(clk),
        .reset_n(reset_n),
        .sel(pro_sel),
        .off(off[3:0]),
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
        .gen_lat(),
        .id_lat(),
        .base_live(),
        .len_live()
    );

endmodule

`default_nettype wire

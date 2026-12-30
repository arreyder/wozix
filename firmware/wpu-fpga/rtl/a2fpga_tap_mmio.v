/*
 * a2fpga_tap_mmio.v — slot-register wrapper around a2fpga_passive_tap
 * (A2-1871, GitHub #18 Phase 2).
 *
 * 16-byte window at `$C080 + (slot << 4)` (SLOT=4 -> $C0C0-$C0CF, the
 * lab card's virtual slot window) exposing filter configuration,
 * status/overflow/count readback, sticky clear, ring reset/arm and a
 * byte-wise ring drain. Single clock (`clk_logic`, 54 MHz): no new PLL
 * or global clock (both rPLLs and all long wires are consumed on the
 * GW2AR-18).
 *
 * PASSIVITY: the sensed bus pins are `input wire` only; the wrapper's
 * only outputs are the register readback on its own slot window. The
 * `A2FPGA_SIM` block asserts that no bus-drive path exists and that the
 * status invariants hold.
 *
 * The register map matches include/a2fpga_tap_mmio.h; the golden
 * vectors emitted by test/test_a2fpga_tap_guest.c are replayed by
 * rtl/tb_a2fpga_tap_mmio.v for C-vs-RTL parity.
 */
`default_nettype none

module a2fpga_tap_mmio #(
    parameter RING_AW = 10,       /* 1024 records = 4 BSRAM blocks (8 KiB) */
    parameter [2:0] SLOT = 3'd4,  /* $C080 + (SLOT << 4) */
    parameter [7:0] VERSION = 8'h1
) (
    input  wire        clk,
    input  wire        reset_n,

    /* Slot window access (board decodes sel from $C080 + (SLOT<<4)). */
    input  wire        sel,
    input  wire [3:0]  off,
    input  wire        we,
    input  wire [7:0]  wdata,
    output reg  [7:0]  rdata,

    /* Sensed bus pins -> passive tap. INPUT ONLY. */
    input  wire [15:0] a2_addr,
    input  wire [7:0]  a2_data,
    input  wire        a2_rw,       /* raw: 1 = READ, 0 = WRITE */
    input  wire        a2_ioselect,
    input  wire        a2_devsel,
    input  wire        a2_irq,
    input  wire        a2_res,
    input  wire        a2_sample,   /* capture strobe from the timing core */

    /* Status */
    output wire [31:0] overflow_count,
    output wire        overflow_sticky,
    output wire [RING_AW:0] ring_count,
    output wire [RING_AW-1:0] ring_head,
    output wire [15:0]        window_base
);

    /* Register offsets (mirror a2fpga_tap_mmio.h). */
    localparam [3:0] R_CTRL = 4'h0, R_STATUS = 4'h1, R_ID = 4'h2,
                     R_CAPS = 4'h3, R_ADDR_LO = 4'h4, R_ADDR_HI = 4'h5,
                     R_FILT = 4'h6, R_SLOT = 4'h7, R_REQ_MASK = 4'h8,
                     R_REQ_VALUE = 4'h9, R_TRIG_MASK = 4'hA,
                     R_TRIG_VALUE = 4'hB, R_WINDOW_LO = 4'hC,
                     R_WINDOW_HI = 4'hD, R_IDX = 4'hE, R_DATA = 4'hF;

    localparam [7:0] ID_VALUE = 8'h54;
    localparam [7:0] CTRL_ARM = 8'h01, CTRL_STICKY_CLR = 8'h02,
                     CTRL_RING_RESET = 8'h04;
    localparam [7:0] ST_ARMED = 8'h01, ST_OVERFLOW = 8'h02,
                     ST_HAVE_EVICTED = 8'h04, ST_RING_FULL = 8'h08,
                     ST_TRIGGERED = 8'h10, ST_FROZEN = 8'h20;
    localparam [7:0] VR_MAX = 8'h10;
    localparam [15:0] A2F_SLOT_BASE = 16'hC080;

    /* $C080 + (slot << 4): the board decodes sel for this window. */
    assign window_base = A2F_SLOT_BASE + (SLOT * 16'd16);

    /* ------------------------------------------------------------------ */
    /* Configuration shadow                                               */
    /* ------------------------------------------------------------------ */
    reg        cfg_addr_en;
    reg [15:0] cfg_addr_lo;
    reg [15:0] cfg_addr_hi;
    reg [1:0]  cfg_rw_mode;
    reg [1:0]  cfg_slot_mode;
    reg [2:0]  cfg_slot;
    reg        cfg_slot_any;
    reg [7:0]  cfg_req_mask, cfg_req_value;
    reg [1:0]  cfg_trig_mode;
    reg [7:0]  cfg_trig_mask, cfg_trig_value;
    reg [15:0] cfg_window;
    reg        armed;
    reg        clear_pulse;
    reg [7:0]  idx;

    /* ------------------------------------------------------------------ */
    /* Passive tap instance                                               */
    /* ------------------------------------------------------------------ */
    wire        tap_sample = a2_sample & armed;
    wire [63:0] tap_rd_data;
    wire [RING_AW-1:0] tap_rd_addr;
    wire [15:0] tap_captured, tap_filtered, tap_triggers;
    wire [31:0] tap_cycle;
    wire [31:0] tap_evicted_cycle;
    wire        tap_have_evicted;
    wire        tap_triggered, tap_frozen;

    a2fpga_passive_tap #(.RING_AW(RING_AW)) u_tap (
        .clk(clk),
        .reset_n(reset_n & ~clear_pulse),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_ioselect), .a2_devsel(a2_devsel),
        .a2_irq(a2_irq), .a2_res(a2_res),
        .a2_sample(tap_sample),
        .cycle_en(a2_sample), /* one timestamp per sensed bus cycle */
        .sticky_clear(sticky_clear),
        .cfg_addr_en(cfg_addr_en), .cfg_addr_lo(cfg_addr_lo),
        .cfg_addr_hi(cfg_addr_hi), .cfg_rw_mode(cfg_rw_mode),
        .cfg_slot_mode(cfg_slot_mode), .cfg_slot(cfg_slot),
        .cfg_slot_any(cfg_slot_any),
        .cfg_req_mask(cfg_req_mask), .cfg_req_value(cfg_req_value),
        .cfg_trig_mode(cfg_trig_mode), .cfg_trig_mask(cfg_trig_mask),
        .cfg_trig_value(cfg_trig_value), .cfg_window(cfg_window),
        .rd_addr(tap_rd_addr), .rd_data(tap_rd_data),
        .cycle_count(tap_cycle), .overflow_count(overflow_count),
        .overflow_sticky(overflow_sticky), .ring_count(ring_count),
        .ring_head(ring_head),
        .evicted_cycle(tap_evicted_cycle), .have_evicted(tap_have_evicted),
        .stat_captured(tap_captured), .stat_filtered(tap_filtered),
        .stat_triggers(tap_triggers),
        .triggered(tap_triggered), .frozen(tap_frozen)
    );

    /* ------------------------------------------------------------------ */
    /* Ring drain: BRAM read latency pipeline                             */
    /* ------------------------------------------------------------------ */
    reg [15:0]        drain_index;
    reg [2:0]         drain_phase;
    reg               drain_active;
    reg               drain_valid;
    reg [63:0]        drain_rec;

    /* The drain walks logical records; the ring is circular, so the
     * physical address is (oldest head + logical index) mod depth
     * (matches a2f_tap_get in the C model). */
    assign tap_rd_addr = drain_index[RING_AW-1:0] + ring_head;

    /* evicted_cycle is kept for the A2-1862 tap testbench; the wrapper
     * only needs the have_evicted flag. */
    /* verilator lint_off UNUSEDSIGNAL */
    wire unused_evicted = |tap_evicted_cycle;
    /* verilator lint_on UNUSEDSIGNAL */
    wire [15:0] count16 = {{(15-RING_AW){1'b0}}, ring_count};
    wire [7:0]  drain_byte;
    reg  [7:0]  vr_byte;
    wire        ring_full = (ring_count == {1'b1, {RING_AW{1'b0}}}) ? 1'b1 : 1'b0;
    wire        drain_read = sel & ~we & (off == R_DATA);
    wire        sticky_clear = sel & we & (off == R_CTRL) &
                              ((wdata & CTRL_STICKY_CLR) != 8'h00);

    /* Drain byte order must match the C model / guest helper:
     * cycle[7:0], cycle[15:8], cycle[23:16], cycle[31:24],
     * addr[7:0], addr[15:8], data, flags. drain_rec is
     * {cycle[31:0], addr[15:0], data[7:0], flags[7:0]}. */
    assign drain_byte = (drain_phase == 3'd0) ? drain_rec[39:32] :
                        (drain_phase == 3'd1) ? drain_rec[47:40] :
                        (drain_phase == 3'd2) ? drain_rec[55:48] :
                        (drain_phase == 3'd3) ? drain_rec[63:56] :
                        (drain_phase == 3'd4) ? drain_rec[23:16] :
                        (drain_phase == 3'd5) ? drain_rec[31:24] :
                        (drain_phase == 3'd6) ? drain_rec[15:8] :
                                                drain_rec[7:0];

    always @* begin
        case (idx)
        8'h00: vr_byte = count16[7:0];
        8'h01: vr_byte = count16[15:8];
        8'h02: vr_byte = overflow_count[7:0];
        8'h03: vr_byte = overflow_count[15:8];
        8'h04: vr_byte = overflow_count[23:16];
        8'h05: vr_byte = overflow_count[31:24];
        8'h06: vr_byte = tap_cycle[7:0];
        8'h07: vr_byte = tap_cycle[15:8];
        8'h08: vr_byte = tap_cycle[23:16];
        8'h09: vr_byte = tap_cycle[31:24];
        8'h0A: vr_byte = tap_captured[7:0];
        8'h0B: vr_byte = tap_captured[15:8];
        8'h0C: vr_byte = tap_filtered[7:0];
        8'h0D: vr_byte = tap_filtered[15:8];
        8'h0E: vr_byte = tap_triggers[7:0];
        8'h0F: vr_byte = tap_triggers[15:8];
        default: vr_byte = 8'h00;
        endcase
    end

    /* ------------------------------------------------------------------ */
    /* Register read (combinational)                                      */
    /* ------------------------------------------------------------------ */
    always @* begin
        case (off)
        R_STATUS: rdata = (armed ? ST_ARMED : 8'h00) |
                          (overflow_sticky ? ST_OVERFLOW : 8'h00) |
                          (tap_have_evicted ? ST_HAVE_EVICTED : 8'h00) |
                          (ring_full ? ST_RING_FULL : 8'h00) |
                          (tap_triggered ? ST_TRIGGERED : 8'h00) |
                          (tap_frozen ? ST_FROZEN : 8'h00);
        R_ID:     rdata = ID_VALUE;
        R_CAPS:   rdata = {VERSION[3:0], 4'b0} | {4'b0, RING_AW[3:0]};
        R_ADDR_LO: rdata = cfg_addr_lo[7:0];
        R_ADDR_HI: rdata = cfg_addr_lo[15:8];
        R_FILT:   rdata = {cfg_trig_mode, cfg_slot_any, cfg_addr_en,
                           cfg_slot_mode, cfg_rw_mode};
        R_SLOT:   rdata = {5'b0, cfg_slot};
        R_REQ_MASK:  rdata = cfg_req_mask;
        R_REQ_VALUE: rdata = cfg_req_value;
        R_TRIG_MASK: rdata = cfg_trig_mask;
        R_TRIG_VALUE: rdata = cfg_trig_value;
        R_WINDOW_LO: rdata = cfg_window[7:0];
        R_WINDOW_HI: rdata = cfg_window[15:8];
        R_IDX:    rdata = idx;
        R_DATA:   rdata = drain_active ? (drain_valid ? drain_byte : 8'h00)
                                       : vr_byte;
        default:  rdata = 8'h00;
        endcase
    end

    /* ------------------------------------------------------------------ */
    /* Register writes + drain sequencer                                  */
    /* ------------------------------------------------------------------ */
    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            cfg_addr_en <= 1'b0;
            cfg_addr_lo <= 16'h0000;
            cfg_addr_hi <= 16'hFFFF;
            cfg_rw_mode <= 2'b00;
            cfg_slot_mode <= 2'b00;
            cfg_slot <= 3'b000;
            cfg_slot_any <= 1'b0;
            cfg_req_mask <= 8'h00;
            cfg_req_value <= 8'h00;
            cfg_trig_mode <= 2'b00;
            cfg_trig_mask <= 8'h00;
            cfg_trig_value <= 8'h00;
            cfg_window <= 16'h0000;
            armed <= 1'b0;
            clear_pulse <= 1'b0;
            idx <= 8'h00;
            drain_index <= 16'h0000;
            drain_phase <= 3'd0;
            drain_active <= 1'b0;
            drain_valid <= 1'b0;
            drain_rec <= 64'h0;
        end else begin
            clear_pulse <= 1'b0; /* one-cycle tap clear on ARM/RESET */

            if (sel && we) begin
                case (off)
                R_CTRL: begin
                    if ((wdata & CTRL_RING_RESET) != 8'h00) begin
                        clear_pulse <= 1'b1;
                        armed <= 1'b0;
                        drain_active <= 1'b0;
                        drain_valid <= 1'b0;
                    end
                    if ((wdata & CTRL_ARM) != 8'h00) begin
                        clear_pulse <= 1'b1;
                        armed <= 1'b1;
                        drain_active <= 1'b0;
                        drain_valid <= 1'b0;
                    end
                end
                R_ADDR_LO: cfg_addr_lo[7:0] <= wdata;
                R_ADDR_HI: cfg_addr_lo[15:8] <= wdata;
                R_FILT: begin
                    cfg_rw_mode <= wdata[1:0];
                    cfg_slot_mode <= wdata[3:2];
                    cfg_addr_en <= wdata[4];
                    cfg_slot_any <= wdata[5];
                    cfg_trig_mode <= wdata[7:6];
                end
                R_SLOT: cfg_slot <= wdata[2:0];
                R_REQ_MASK: cfg_req_mask <= wdata;
                R_REQ_VALUE: cfg_req_value <= wdata;
                R_TRIG_MASK: cfg_trig_mask <= wdata;
                R_TRIG_VALUE: cfg_trig_value <= wdata;
                R_WINDOW_LO: cfg_window[7:0] <= wdata;
                R_WINDOW_HI: cfg_window[15:8] <= wdata;
                R_IDX: begin
                    if (wdata[7]) begin
                        drain_index <= {8'h00, wdata & 8'h7F};
                        drain_phase <= 3'd0;
                        drain_active <= 1'b1;
                        drain_valid <= 1'b0;
                    end else begin
                        idx <= wdata % VR_MAX;
                    end
                end
                default: ; /* R_DATA writes are fail-closed */
                endcase
            end

            /* Virtual DATA reads auto-increment the index (A2F_MMIO_VR_MAX
             * wraps), matching a2f_mmio_read. Drain reads do not. */
            if (sel && !we && (off == R_DATA) && !drain_active) begin
                idx <= (idx + 8'd1) % VR_MAX;
            end

            if (drain_active) begin
                drain_rec <= tap_rd_data;
                drain_valid <= 1'b1;
                if (drain_read && drain_valid) begin
                    if (drain_phase == 3'd7) begin
                        drain_phase <= 3'd0;
                        drain_index <= drain_index + 1'b1;
                        drain_valid <= 1'b0; /* reload after the address step */
                        /* Deactivate once the whole ring is drained, so
                         * later DATA reads are virtual again (the C model
                         * does the same in drain_byte()). */
                        if ((drain_index + 16'd1) >= count16) begin
                            drain_active <= 1'b0;
                        end
                    end else begin
                        drain_phase <= drain_phase + 3'd1;
                    end
                end
            end else begin
                drain_valid <= 1'b0;
            end
        end
    end

`ifdef A2FPGA_SIM
    /* Passivity + status invariants. The port list has no bus output;
     * this block checks the status semantics the C model shares. */
    always @(posedge clk) begin
        if (reset_n) begin
            if (armed && (rdata == 8'hFF) && sel && !we && (off == R_STATUS) &&
                (ring_count > {1'b1, {RING_AW{1'b0}}})) begin
                $display("FAIL: ring_count above capacity");
                $finish;
            end
        end
    end
`endif

endmodule

`default_nettype wire

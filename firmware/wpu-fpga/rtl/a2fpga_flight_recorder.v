/*
 * a2fpga_flight_recorder.v — A2FPGA flight recorder / hardware profiler
 * (GitHub #51, A2-3799), layered on the GitHub #18 passive tap.
 *
 * PASSIVE-ONLY: every sensed bus signal is an `input wire` exactly like
 * a2fpga_passive_tap.v; this module has no bus output and never drives
 * A0-A15, D0-D7, R/W, IOSEL, DEVSEL, IRQ or RES. The only outputs are
 * the host ring drain port, the indexed profile-counter read port and
 * status wires for in-FPGA host logic.
 *
 * Built on #18, not a second capture engine: the ring, overflow counter,
 * filter and A2F_TRIG_PRE pre-event freeze state are a2fpga_passive_tap.
 * This layer only counts profile events from the same sensed pins:
 *
 *   - bank_changes: valid $C073 writes changing the RAMWorks bank;
 *   - unknown_bank_writes: $C073 writes with data bit 7 set;
 *   - unknown_bank_accesses: $0200-$BFFF events while bank identity is
 *     unknown (no valid $C073 write observed yet, or after an invalid one);
 *   - slot_reads/slot_writes[0..7]: slot I/O ($C080+16*n) and slot ROM
 *     ($C100+256*(n-1)) windows decoded from the sensed address;
 *   - range_hits[0..15]: every sampled bus event binned by A15..A12
 *     (4 KiB regions);
 *   - reset_events: sampled RES-flagged events. CPU RES never clears the
 *     ring or counters; only reset_n does.
 *
 * Counter read port (prof_idx -> prof_data, combinational):
 *   0..15   range_hits[0..15]
 *   16..23  slot_reads[0..7]
 *   24..31  slot_writes[0..7]
 *   32      bank_changes
 *   33      unknown_bank_writes
 *   34      unknown_bank_accesses
 *   35      reset_events
 *   36      bus_events (tap stat_seen: sampled strobes counted)
 *   37      {24'b0, bank[6:0], bank_known}
 *   other   0
 *
 * Profile counters (read port 0..36) are 16-bit and wrap modulo 2^16
 * (same width as the tap's stat_captured/stat_filtered/stat_triggers
 * status); prof_data zero-extends them. The tap lid counters
 * (overflow_count, cycle_count) remain 32-bit. There is deliberately no
 * SYNC input (visibility matrix §3.1): the hardware cannot sense an
 * opcode fetch, so the RTL reports no instruction-fetch or PC
 * attribution data. The HOST model's oracle SYNC path is HOST-only.
 *
 * `triggered`/`frozen` expose the A2F_TRIG_PRE state from the tap
 * (0 in other trigger modes). CPU RES is recorded in reset_events but
 * does not change the trigger/freeze state or retention.
 */
`default_nettype none

module a2fpga_flight_recorder #(
    parameter RING_AW = 10,
    parameter [15:0] SLOT_IO_BASE   = 16'hC080,
    parameter [15:0] SLOT_ROM_BASE  = 16'hC100
) (
    input  wire        clk,
    input  wire        reset_n,

    /* Sensed bus pins — INPUT ONLY. */
    input  wire [15:0] a2_addr,
    input  wire [7:0]  a2_data,
    input  wire        a2_rw,       /* raw slot R/W: 1 = READ, 0 = WRITE */
    input  wire        a2_ioselect,
    input  wire        a2_devsel,
    input  wire        a2_irq,
    input  wire        a2_res,
    input  wire        a2_sample,
    input  wire        cycle_en,
    input  wire        sticky_clear,

    /* Filter configuration (shared with the #18 tap). */
    input  wire        cfg_addr_en,
    input  wire [15:0] cfg_addr_lo,
    input  wire [15:0] cfg_addr_hi,
    input  wire [1:0]  cfg_rw_mode,
    input  wire [1:0]  cfg_slot_mode,
    input  wire [2:0]  cfg_slot,
    input  wire        cfg_slot_any,
    input  wire [7:0]  cfg_req_mask,
    input  wire [7:0]  cfg_req_value,
    input  wire [1:0]  cfg_trig_mode, /* 0 off, 1 only, 2 window, 3 pre */
    input  wire [7:0]  cfg_trig_mask,
    input  wire [7:0]  cfg_trig_value,
    input  wire [15:0] cfg_window,

    /* Host ring drain port (synchronous read, one-cycle latency). */
    input  wire [RING_AW-1:0] rd_addr,
    output wire [63:0]        rd_data,

    /* Indexed profile-counter read port (combinational). */
    input  wire [5:0]  prof_idx,
    output reg  [31:0] prof_data,

    /* Status. */
    output wire [31:0]        cycle_count,
    output wire [31:0]        overflow_count,
    output wire               overflow_sticky,
    output wire [RING_AW:0]   ring_count,
    output wire [RING_AW-1:0] ring_head,
    output wire               have_evicted,
    output wire [15:0]        stat_captured,
    output wire [15:0]        stat_filtered,
    output wire [15:0]        stat_triggers,
    output wire [15:0]        stat_seen,
    output wire               triggered,
    output wire               frozen
);

    wire is_write = ~a2_rw;
    /* Tap evicted_cycle is intentionally exposed on the #18 MMIO wrapper
     * only; leaving the read unused avoids a second ring_hi read port
     * (saves 2 BSRAM blocks). */
    /* verilator lint_off UNUSEDSIGNAL */
    wire [31:0] evicted_cycle_unused;
    /* verilator lint_on UNUSEDSIGNAL */

    /* ------------------------------------------------------------------ */
    /* #18 passive tap: ring + filter + A2F_TRIG_PRE freeze               */
    /* ------------------------------------------------------------------ */
    a2fpga_passive_tap #(.RING_AW(RING_AW)) u_tap (
        .clk(clk), .reset_n(reset_n),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_ioselect), .a2_devsel(a2_devsel),
        .a2_irq(a2_irq), .a2_res(a2_res),
        .a2_sample(a2_sample), .cycle_en(cycle_en),
        .sticky_clear(sticky_clear),
        .cfg_addr_en(cfg_addr_en), .cfg_addr_lo(cfg_addr_lo),
        .cfg_addr_hi(cfg_addr_hi), .cfg_rw_mode(cfg_rw_mode),
        .cfg_slot_mode(cfg_slot_mode), .cfg_slot(cfg_slot),
        .cfg_slot_any(cfg_slot_any),
        .cfg_req_mask(cfg_req_mask), .cfg_req_value(cfg_req_value),
        .cfg_trig_mode(cfg_trig_mode), .cfg_trig_mask(cfg_trig_mask),
        .cfg_trig_value(cfg_trig_value), .cfg_window(cfg_window),
        .rd_addr(rd_addr), .rd_data(rd_data),
        .cycle_count(cycle_count), .overflow_count(overflow_count),
        .overflow_sticky(overflow_sticky), .ring_count(ring_count),
        .ring_head(ring_head), .evicted_cycle(evicted_cycle_unused),
        .have_evicted(have_evicted),
        .stat_captured(stat_captured), .stat_filtered(stat_filtered),
        .stat_triggers(stat_triggers), .stat_seen(stat_seen),
        .triggered(triggered), .frozen(frozen)
    );

    /* ------------------------------------------------------------------ */
    /* Profile counters                                                    */
    /* ------------------------------------------------------------------ */
    reg [15:0] range_hits [0:15];
    reg [15:0] slot_reads [0:7];
    reg [15:0] slot_writes [0:7];
    reg [15:0] bank_changes;
    reg [15:0] unknown_bank_writes;
    reg [15:0] unknown_bank_accesses;
    reg [15:0] reset_events;
    reg [6:0]  bank;
    reg        bank_known;

    wire slot_io_hit = (a2_addr >= SLOT_IO_BASE) &&
                       (a2_addr <= (SLOT_IO_BASE + 16'h007F));
    wire slot_rom_hit = (a2_addr >= SLOT_ROM_BASE) &&
                        (a2_addr <= (SLOT_ROM_BASE + 16'h06FF));
    wire slot_hit = slot_io_hit || slot_rom_hit;
    wire [2:0] slot_idx = slot_io_hit ? a2_addr[6:4] : a2_addr[10:8];
    wire c073_write = is_write && (a2_addr == 16'hC073);
    wire bank_write_valid = c073_write && ~a2_data[7];
    wire bank_write_unknown = c073_write && a2_data[7];
    wire bank_change = bank_write_valid &&
                       (~bank_known || (bank != a2_data[6:0]));
    wire ramworks_window = (a2_addr >= 16'h0200) &&
                           (a2_addr <= 16'hBFFF);
    wire [15:0] slot_old = is_write ? slot_writes[slot_idx]
                                    : slot_reads[slot_idx];
    wire [15:0] slot_inc = slot_old + 16'h0001;

    integer i;

    always @(posedge clk) begin
        if (!reset_n) begin
            for (i = 0; i < 16; i = i + 1) begin
                range_hits[i] <= 16'h0000;
            end
            for (i = 0; i < 8; i = i + 1) begin
                slot_reads[i]  <= 16'h0000;
                slot_writes[i] <= 16'h0000;
            end
            bank_changes          <= 16'h0000;
            unknown_bank_writes   <= 16'h0000;
            unknown_bank_accesses <= 16'h0000;
            reset_events          <= 16'h0000;
            bank                  <= 7'h00;
            bank_known            <= 1'b0;
        end else if (a2_sample) begin
            range_hits[a2_addr[15:12]] <=
                range_hits[a2_addr[15:12]] + 16'h0001;
            if (a2_res) begin
                reset_events <= reset_events + 16'h0001;
            end
            if (slot_hit) begin
                if (is_write) begin
                    slot_writes[slot_idx] <= slot_inc;
                end else begin
                    slot_reads[slot_idx] <= slot_inc;
                end
            end
            if (bank_write_unknown) begin
                unknown_bank_writes <= unknown_bank_writes + 16'h0001;
                bank_known <= 1'b0;
                bank <= 7'h00;
            end else if (bank_write_valid) begin
                if (bank_change) begin
                    bank_changes <= bank_changes + 16'h0001;
                end
                bank_known <= 1'b1;
                bank <= a2_data[6:0];
            end else if (~bank_known && ramworks_window) begin
                unknown_bank_accesses <= unknown_bank_accesses +
                                         16'h0001;
            end
        end
    end

    /* Indexed counter readback (16-bit profile counters zero-extended). */
    reg [15:0] prof_word;
    always @* begin
        prof_word = 16'h0000;
        if (prof_idx < 6'd16) begin
            prof_word = range_hits[prof_idx[3:0]];
        end else if (prof_idx < 6'd24) begin
            prof_word = slot_reads[prof_idx[2:0]];
        end else if (prof_idx < 6'd32) begin
            prof_word = slot_writes[prof_idx[2:0]];
        end else begin
            case (prof_idx)
            6'd32: prof_word = bank_changes;
            6'd33: prof_word = unknown_bank_writes;
            6'd34: prof_word = unknown_bank_accesses;
            6'd35: prof_word = reset_events;
            6'd36: prof_word = stat_seen;
            6'd37: prof_word = {8'h00, bank, bank_known};
            default: prof_word = 16'h0000;
            endcase
        end
    end
    always @* prof_data = {16'h0000, prof_word};

`ifdef A2FPGA_SIM
    always @(posedge clk) begin
        if (reset_n) begin
            if (ring_count > (1 << RING_AW)) begin
                $display("FAIL: flight recorder ring_count above capacity");
                $finish;
            end
        end
    end
`endif

endmodule

`default_nettype wire

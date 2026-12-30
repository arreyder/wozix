/*
 * flight_recorder_pnr_top.v — NON-DEPLOYABLE-PROBE: place-and-route /
 * timing probe top for the A2-3799 (GitHub #51) flight recorder.
 * SYNTH/P&R PROBE ONLY — not a card top; its routed JSON/bitstream has
 * no a2n20v2 integration and must never be flashed to a Slot-4 card.
 *
 * Drives a2fpga_flight_recorder (RING_AW=10, the production default)
 * from an internal LFSR so filter, A2F_TRIG_PRE freeze, ring drain and
 * all profile counters stay live, then folds the readback/status into a
 * registered 4-bit package output. Uses rtl/flight_recorder_pnr_top.cst
 * (same A2N20v2 clk=4 / S1=88 / spare status pins as the #18 probe).
 *
 * Run:
 *   yosys -p "read_verilog rtl/a2fpga_passive_tap.v \
 *             rtl/a2fpga_flight_recorder.v rtl/flight_recorder_pnr_top.v; \
 *             hierarchy -top flight_recorder_pnr_top; \
 *             synth_gowin -family gw2a -top flight_recorder_pnr_top \
 *             -json build/synth/flight_recorder_pnr_top.json; stat"
 */
`default_nettype none

module flight_recorder_pnr_top (
    input  wire       clk,
    input  wire       reset_n,
    output reg  [3:0] status_out
);

    localparam RING_AW = 10;
    localparam [15:0] SLOT_IO_BASE = 16'hC080;
    localparam [15:0] SLOT_ROM_BASE = 16'hC100;

    reg [31:0] lfsr;

    initial lfsr = 32'hACE1_2345;

    wire [15:0] a2_addr = lfsr[31:16] ^ {lfsr[7:0], lfsr[15:8]};
    wire [7:0]  a2_data = lfsr[23:16];
    wire        a2_rw   = lfsr[24];
    wire        a2_io   = lfsr[25];
    wire        a2_dev  = lfsr[26];
    wire        a2_irq  = lfsr[27];
    wire        a2_res  = lfsr[28];
    wire        a2_smp  = lfsr[29];

    wire        cfg_addr_en   = lfsr[6];
    wire [15:0] cfg_addr_lo   = {lfsr[19:16], lfsr[23:20], lfsr[27:24], lfsr[31:28]};
    wire [15:0] cfg_addr_hi   = {lfsr[3:0], lfsr[7:4], lfsr[11:8], lfsr[15:12]};
    wire [1:0]  cfg_rw_mode   = lfsr[9:8];
    wire [1:0]  cfg_slot_mode = lfsr[11:10];
    wire [2:0]  cfg_slot      = lfsr[14:12];
    wire        cfg_slot_any  = lfsr[30];
    wire [7:0]  cfg_req_mask  = lfsr[7:0];
    wire [7:0]  cfg_req_value = lfsr[23:16];
    wire [1:0]  cfg_trig_mode = lfsr[17:16];
    wire [7:0]  cfg_trig_mask = lfsr[5:0] ^ lfsr[31:26];
    wire [7:0]  cfg_trig_value = lfsr[13:6];
    wire [15:0] cfg_window    = lfsr[15:0];

    wire [RING_AW-1:0] rd_addr = lfsr[RING_AW-1:0];
    wire [63:0] rd_data;
    wire [5:0]  prof_idx = lfsr[13:8];
    wire [31:0] prof_data;
    wire [31:0] cycle_count;
    wire [31:0] overflow_count;
    wire        overflow_sticky;
    wire [RING_AW:0] ring_count;
    wire [RING_AW-1:0] ring_head;
    wire        have_evicted;
    wire [15:0] stat_captured;
    wire [15:0] stat_filtered;
    wire [15:0] stat_triggers;
    wire [15:0] stat_seen;
    wire        triggered;
    wire        frozen;

    a2fpga_flight_recorder #(.RING_AW(RING_AW)) u_fr (
        .clk(clk), .reset_n(reset_n),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_io), .a2_devsel(a2_dev), .a2_irq(a2_irq),
        .a2_res(a2_res), .a2_sample(a2_smp),
        .cycle_en(1'b1), .sticky_clear(lfsr[5]),
        .cfg_addr_en(cfg_addr_en), .cfg_addr_lo(cfg_addr_lo),
        .cfg_addr_hi(cfg_addr_hi), .cfg_rw_mode(cfg_rw_mode),
        .cfg_slot_mode(cfg_slot_mode), .cfg_slot(cfg_slot),
        .cfg_slot_any(cfg_slot_any),
        .cfg_req_mask(cfg_req_mask), .cfg_req_value(cfg_req_value),
        .cfg_trig_mode(cfg_trig_mode), .cfg_trig_mask(cfg_trig_mask),
        .cfg_trig_value(cfg_trig_value), .cfg_window(cfg_window),
        .rd_addr(rd_addr), .rd_data(rd_data),
        .prof_idx(prof_idx), .prof_data(prof_data),
        .cycle_count(cycle_count), .overflow_count(overflow_count),
        .overflow_sticky(overflow_sticky), .ring_count(ring_count),
        .ring_head(ring_head), .have_evicted(have_evicted),
        .stat_captured(stat_captured), .stat_filtered(stat_filtered),
        .stat_triggers(stat_triggers), .stat_seen(stat_seen),
        .triggered(triggered), .frozen(frozen)
    );

    function [3:0] fold32;
        input [31:0] v;
        begin
            fold32 = v[3:0] ^ v[7:4] ^ v[11:8] ^ v[15:12] ^
                     v[19:16] ^ v[23:20] ^ v[27:24] ^ v[31:28];
        end
    endfunction

    function [3:0] fold16;
        input [15:0] v;
        begin
            fold16 = v[3:0] ^ v[7:4] ^ v[11:8] ^ v[15:12];
        end
    endfunction

    reg [3:0] fold_ring;
    reg [3:0] fold_prof;
    reg [3:0] fold_stat;

    always @(posedge clk) begin
        if (!reset_n) begin
            lfsr <= 32'hACE1_2345;
            fold_ring <= 4'h0;
            fold_prof <= 4'h0;
            fold_stat <= 4'h0;
            status_out <= 4'h0;
        end else begin
            lfsr <= {lfsr[30:0], lfsr[31] ^ lfsr[21] ^ lfsr[1]};
            fold_ring <= fold32(rd_data[31:0]) ^ fold32(rd_data[63:32]) ^
                         fold32(cycle_count) ^ fold32(overflow_count) ^
                         ring_count[3:0] ^ ring_head[3:0] ^
                         {3'b000, overflow_sticky} ^
                         {3'b000, have_evicted};
            fold_prof <= fold32(prof_data) ^ fold16(stat_captured) ^
                         fold16(stat_filtered) ^ fold16(stat_triggers) ^
                         fold16(stat_seen) ^
                         {2'b00, triggered, frozen};
            fold_stat <= fold_ring ^ fold_prof;
            status_out <= fold_stat;
        end
    end

endmodule

`default_nettype wire

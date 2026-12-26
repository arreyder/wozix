/*
 * a2fpga_passive_tap.v — passive, cycle-timestamped bus-event ring with
 * a configurable hardware filter (A2-1862, GitHub #18).
 *
 * Synthesis-oriented Verilog-2001 reference for the host model in
 * include/a2fpga_passive_tap.h / src/a2fpga_passive_tap.c. The golden
 * vectors emitted by test/test_a2fpga_passive_tap.c --emit-vectors are
 * the stimulus this testbench reuses.
 *
 * PASSIVE-ONLY INVARIANT (A2-1827 §2): every bus signal is an `input
 * wire`; the module has no bus output and no output-enable anywhere.
 * It never drives A0-A15, D0-D7, R/W, IOSEL, DEVSEL, IRQ or RES. The
 * `a2_sample` strobe and the cycle counter come from the board timing
 * core; the tap itself only observes.
 *
 * VISIBILITY (A2-1827 §3.1): the tap records only physical flags
 * (WRITE from the raw R/W pin, IOSEL/DEVSEL levels, IRQ/RES levels).
 * There is deliberately NO SYNC input: the CPU SYNC pin is not on the
 * slot connector, and an opcode fetch can only be inferred later. No
 * PC, no CPU-internal state and no emulator-oracle signal exists here.
 *
 * RING: `RING_AW`-deep 8-byte records {cycle[31:0], addr[15:0],
 * data[7:0], flags[7:0]}, intended to infer block RAM. On overflow the
 * oldest record is overwritten, the overflow counter increments and the
 * sticky bit latches; `evicted_cycle` keeps the overwritten record's
 * timestamp so the oldest survivor's delta stays exact (matching the
 * C model and a2f_capture_t).
 */
`default_nettype none

module a2fpga_passive_tap #(
    parameter RING_AW = 11, /* 2048 records; A2F_TAP_RING_RECORDS_MAX=1728 fits */
    parameter [7:0] A2F_FLAG_WRITE  = 8'h01,
    parameter [7:0] A2F_FLAG_IRQ    = 8'h04,
    parameter [7:0] A2F_FLAG_RESET  = 8'h08,
    parameter [7:0] A2F_FLAG_IOSEL  = 8'h10,
    parameter [7:0] A2F_FLAG_DEVSEL = 8'h20,
    parameter [15:0] SLOT_IO_BASE   = 16'hC080,
    parameter [15:0] SLOT_ROM_BASE  = 16'hC100
) (
    input  wire        clk,
    input  wire        reset_n,

    /* Sensed bus pins — INPUT ONLY. */
    input  wire [15:0] a2_addr,
    input  wire [7:0]  a2_data,
    input  wire        a2_rw,       /* raw slot R/W: 1 = READ, 0 = WRITE */
    input  wire        a2_ioselect, /* sensed IOSEL level */
    input  wire        a2_devsel,   /* sensed DEVSEL level for this slot */
    input  wire        a2_irq,      /* sensed IRQ level */
    input  wire        a2_res,      /* sensed RES level */
    input  wire        a2_sample,   /* capture strobe from the timing core */
    input  wire        cycle_en,    /* 1: advance the cycle counter this clock */
    input  wire        sticky_clear,/* 1: clear the overflow sticky bit */

    /* Filter configuration */
    input  wire        cfg_addr_en,
    input  wire [15:0] cfg_addr_lo,
    input  wire [15:0] cfg_addr_hi,
    input  wire [1:0]  cfg_rw_mode,   /* 0 any, 1 read-only, 2 write-only */
    input  wire [1:0]  cfg_slot_mode, /* 0 off, 1 IO, 2 ROM, 3 IO|ROM */
    input  wire [2:0]  cfg_slot,      /* 0..7 */
    input  wire        cfg_slot_any,  /* 1: any slot window */
    input  wire [7:0]  cfg_req_mask,
    input  wire [7:0]  cfg_req_value,
    input  wire [1:0]  cfg_trig_mode, /* 0 off, 1 only, 2 window, 3 pre */
    input  wire [7:0]  cfg_trig_mask,
    input  wire [7:0]  cfg_trig_value,
    input  wire [15:0] cfg_window,

    /* Host drain port (synchronous read) */
    input  wire [RING_AW-1:0] rd_addr,
    output reg  [63:0]        rd_data,

    /* Status */
    output reg  [31:0]        cycle_count,
    output reg  [31:0]        overflow_count,
    output reg                overflow_sticky,
    output reg  [RING_AW:0]   ring_count,
    output reg  [RING_AW-1:0] ring_head,
    output reg  [31:0]        evicted_cycle,
    output reg                have_evicted,
    output wire [15:0]        stat_captured,
    output wire [15:0]        stat_filtered,
    output wire [15:0]        stat_triggers,
    output wire [15:0]        stat_seen,
    /* A2F_TRIG_PRE status (0 in other trigger modes). */
    output wire               triggered,
    output wire               frozen
);

    localparam integer RING_DEPTH = (1 << RING_AW);
    localparam [RING_AW:0] RING_FULL = (1 << RING_AW);

    assign stat_captured = captured_count[15:0];
    wire [15:0] filtered_count = seen_count[15:0] - captured_count[15:0];
    assign stat_filtered = filtered_count;
    assign stat_triggers = trigger_count[15:0];
    assign stat_seen = seen_count[15:0];

    /* Inferred block RAM: the 8-byte record is split into two 32-bit
     * memories so the Gowin flow can infer BSRAM (a single 64-bit-wide
     * memory does not map to the 18 Kbit blocks). ring_lo packs
     * {addr[15:0], data[7:0], flags[7:0]}, ring_hi holds the timestamp. */
    (* ram_style = "block" *) reg [31:0] ring_lo [0:RING_DEPTH-1];
    (* ram_style = "block" *) reg [31:0] ring_hi [0:RING_DEPTH-1];

    /* ------------------------------------------------------------------ */
    /* Physical flags only: no SYNC input exists on this module.          */
    /* ------------------------------------------------------------------ */
    wire is_write = ~a2_rw;
    wire [7:0] pin_flags =
        (is_write        ? A2F_FLAG_WRITE  : 8'h00) |
        (a2_irq          ? A2F_FLAG_IRQ    : 8'h00) |
        (a2_res          ? A2F_FLAG_RESET  : 8'h00) |
        (a2_ioselect     ? A2F_FLAG_IOSEL  : 8'h00) |
        (a2_devsel       ? A2F_FLAG_DEVSEL : 8'h00);

    /* ------------------------------------------------------------------ */
    /* Filter comparators                                                 */
    /* ------------------------------------------------------------------ */
    wire addr_ok = ~cfg_addr_en ||
                   ((a2_addr >= cfg_addr_lo) && (a2_addr <= cfg_addr_hi));

    wire rw_ok = (cfg_rw_mode == 2'b00) ||
                 ((cfg_rw_mode == 2'b01) && ~is_write) ||
                 ((cfg_rw_mode == 2'b10) && is_write);

    wire [15:0] slot_io_lo  = SLOT_IO_BASE  + (cfg_slot * 16'd16);
    wire [15:0] slot_io_hi  = slot_io_lo + 16'h000F;
    wire [15:0] slot_rom_lo = SLOT_ROM_BASE + ((cfg_slot * 16'd256) - 16'd256);
    wire [15:0] slot_rom_hi = slot_rom_lo + 16'h00FF;

    wire slot_io_hit = cfg_slot_any
        ? ((a2_addr >= SLOT_IO_BASE) && (a2_addr <= SLOT_IO_BASE + 16'h007F))
        : ((a2_addr >= slot_io_lo) && (a2_addr <= slot_io_hi));
    wire slot_rom_hit = cfg_slot_any
        ? ((a2_addr >= SLOT_ROM_BASE) && (a2_addr <= SLOT_ROM_BASE + 16'h06FF))
        : ((cfg_slot != 3'd0) && (a2_addr >= slot_rom_lo) &&
           (a2_addr <= slot_rom_hi));

    wire slot_ok = (cfg_slot_mode == 2'b00) ||
                   ((cfg_slot_mode == 2'b01) && slot_io_hit) ||
                   ((cfg_slot_mode == 2'b10) && slot_rom_hit) ||
                   ((cfg_slot_mode == 2'b11) && (slot_io_hit | slot_rom_hit));

    wire flags_ok = ((pin_flags & cfg_req_mask) ==
                     (cfg_req_value & cfg_req_mask));

    wire filter_pass = addr_ok & rw_ok & slot_ok & flags_ok;

    wire trig_hit = (cfg_trig_mask != 8'h00) &&
                    ((pin_flags & cfg_trig_mask) ==
                     (cfg_trig_value & cfg_trig_mask));

    reg [31:0] seen_count;      /* armed sample strobes */
    reg [31:0] captured_count;  /* records ever written */
    reg [31:0] trigger_count;   /* filter-passing trigger matches */
    reg [15:0] window_remaining;
    reg        window_open;
    reg        pre_triggered;   /* A2F_TRIG_PRE first trigger seen */
    reg        pre_frozen;      /* A2F_TRIG_PRE post window closed */
    reg [15:0] pre_remaining;   /* A2F_TRIG_PRE post events left */

    assign triggered = pre_triggered;
    assign frozen = pre_frozen;

    /* Window mode: the trigger event itself is captured (when the window
     * is non-zero) and consumes one slot, matching the C model.
     * Pre mode: capture continuously until the first trigger, then capture
     * the trigger plus cfg_window following filter-passing events, then
     * freeze. Later samples are filtered and never overwrite the ring. */
    wire trig_pass = (cfg_trig_mode == 2'b00) ? 1'b1 :
                     (cfg_trig_mode == 2'b01) ? trig_hit :
                     (cfg_trig_mode == 2'b10)
                         ? (trig_hit ? (cfg_window != 16'h0000) : window_open)
                         : ~pre_frozen;

    always @(posedge clk) begin
        if (!reset_n) begin
            window_remaining <= 16'h0000;
            window_open      <= 1'b0;
            pre_triggered    <= 1'b0;
            pre_frozen       <= 1'b0;
            pre_remaining    <= 16'h0000;
        end else if (a2_sample && filter_pass && trig_pass) begin
            if (cfg_trig_mode == 2'b10) begin
                if (trig_hit) begin
                    window_remaining <= (cfg_window == 16'h0000)
                                           ? 16'h0000 : (cfg_window - 16'h0001);
                    window_open      <= (cfg_window != 16'h0000);
                end else if (window_open) begin
                    if (window_remaining <= 16'h0001) begin
                        window_remaining <= 16'h0000;
                        window_open      <= 1'b0;
                    end else begin
                        window_remaining <= window_remaining - 16'h0001;
                    end
                end
            end else if (cfg_trig_mode == 2'b11) begin
                if (!pre_triggered) begin
                    if (trig_hit) begin
                        pre_triggered <= 1'b1;
                        if (cfg_window == 16'h0000) begin
                            pre_remaining <= 16'h0000;
                            pre_frozen    <= 1'b1;
                        end else begin
                            pre_remaining <= cfg_window;
                        end
                    end
                end else if (!pre_frozen) begin
                    if (pre_remaining <= 16'h0001) begin
                        pre_remaining <= 16'h0000;
                        pre_frozen    <= 1'b1;
                    end else begin
                        pre_remaining <= pre_remaining - 16'h0001;
                    end
                end
            end
        end
    end

    wire capture = a2_sample && filter_pass && trig_pass;

    /* ------------------------------------------------------------------ */
    /* Timestamp + ring                                                   */
    /* ------------------------------------------------------------------ */
    wire [RING_AW-1:0] wr_idx = (ring_head + ring_count[RING_AW-1:0]);
    wire [31:0] rec_lo = {a2_addr, a2_data, pin_flags};
    wire [31:0] rec_hi = cycle_count;

    always @(posedge clk) begin
        if (!reset_n) begin
            cycle_count      <= 32'h00000000;
            overflow_count   <= 32'h00000000;
            overflow_sticky  <= 1'b0;
            ring_count       <= {RING_AW+1{1'b0}};
            ring_head        <= {RING_AW{1'b0}};
            evicted_cycle    <= 32'h00000000;
            have_evicted     <= 1'b0;
            seen_count       <= 32'h00000000;
            captured_count   <= 32'h00000000;
            trigger_count    <= 32'h00000000;
        end else begin
            if (a2_sample) begin
                seen_count <= seen_count + 32'h00000001;
            end
            if (a2_sample && filter_pass && trig_hit) begin
                trigger_count <= trigger_count + 32'h00000001;
            end
            if (cycle_en) begin
                cycle_count <= cycle_count + 32'h00000001;
            end
            if (sticky_clear) begin
                overflow_sticky <= 1'b0;
            end
            if (capture) begin
                captured_count <= captured_count + 32'h00000001;
                if (ring_count < RING_FULL) begin
                    ring_lo[wr_idx] <= rec_lo;
                    ring_hi[wr_idx] <= rec_hi;
                    ring_count      <= ring_count + 1'b1;
                end else begin
                    evicted_cycle   <= ring_hi[ring_head];
                    have_evicted    <= 1'b1;
                    ring_head       <= ring_head + 1'b1;
                    ring_lo[wr_idx] <= rec_lo;
                    ring_hi[wr_idx] <= rec_hi;
                    overflow_count  <= overflow_count + 32'h00000001;
                    overflow_sticky <= 1'b1;
                end
            end
        end
    end

    /* Synchronous host read port (registered; the wrapper's drain
     * pipeline accounts for the one-cycle BRAM latency). */
    always @(posedge clk) begin
        rd_data <= {ring_hi[rd_addr], ring_lo[rd_addr]};
    end

`ifdef A2FPGA_SIM
    /* Structural passivity assertion: this module has no bus outputs. */
    always @(posedge clk) begin
        if (reset_n) begin
            /* Overflow is monotonic; the sticky bit latches on. */
            if (overflow_sticky && (overflow_count == 32'h00000000)) begin
                $display("FAIL: overflow sticky without overflow");
                $finish;
            end
            if (ring_count > RING_FULL) begin
                $display("FAIL: ring_count above capacity");
                $finish;
            end
        end
    end
`endif

endmodule

`default_nettype wire

/*
 * coproc_pnr_top.v — NON-DEPLOYABLE-PROBE: place-and-route / timing
 * probe top for the unified tap + proactive coprocessor baseline
 * (A2-1902, single-slot rework A2-1913; GitHub #18 + #19).  A2-4138
 * pins ENABLE_RASTER=0 here so this historical 5-BSRAM baseline probe
 * stays unchanged; the Bank-2 rasterizer is measured by the separate
 * rtl/coproc_raster_pnr_top.v probe.  SYNTH/P&R PROBE ONLY — not a card top.
 * The routed JSON/bitstream must never be flashed to a Slot-4 card:
 * it has no card pin constraints and no a2n20v2 integration.
 *
 * On the real A2N20v2 the tap and proactive ports are internal nets
 * behind the a2bridge CPLD, so this probe instantiates
 * a2fpga_coproc_top with RING_AW=10 (the shipping default) and drives
 * its slot window, sensed bus pins and both engines from an internal
 * LFSR.  Only clk, reset_n and a 4-bit status fold are package pins,
 * which keeps the filter/ring/counter/drain logic AND the proactive
 * CRC/dirty/FIFO logic alive without pretending the wrapper's ~130 I/O
 * bits are real connector pins (the QN88 package cannot expose them).
 *
 * Run:
 *   yosys -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v \
 *             rtl/a2fpga_proactive.v rtl/a2fpga_coproc_top.v \
 *             rtl/coproc_pnr_top.v; hierarchy -top coproc_pnr_top; \
 *             synth_gowin -family gw2a -top coproc_pnr_top \
 *             -json build/synth/coproc_pnr_top.json; stat"
 *   nextpnr-himbaechel-gowin --device GW2A-LV18QN88C8/I7 \
 *       --vopt family=GW2A-18C --vopt cst=rtl/coproc_pnr_top.cst \
 *       --json build/synth/coproc_pnr_top.json \
 *       --write build/synth/coproc_seed1.json \
 *       --freq 54 --timing-allow-fail --seed 1 \
 *       --report build/synth/coproc_seed1-report.json
 */
`default_nettype none

module coproc_pnr_top (
    input  wire       clk,
    input  wire       reset_n,
    output reg  [3:0] status_out
);

    localparam RING_AW = 10;

    reg [31:0] lfsr;

    /* Stimulus: one bit per sensed/register input; the bank writes at
     * offset 0xF exercise both engine pages so neither decode is pruned. */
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

    a2fpga_coproc_top #(.RING_AW(RING_AW), .SLOT(3'd4), .ENABLE_RASTER(0)) u_top (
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
        .scan_x(9'd0), .scan_y(8'd0), .scan_vblank(1'b0)
    );

    /* Pipeline the engine readback before the probe's XOR fold (A2-4213).
     * Preserves 100% low-nibble observability while breaking the long
     * u_pro readback-mux -> fold_tap path; the engines' internal paths
     * remain what P&R measures. */
    reg [7:0] rdata_q;
    always @(posedge clk) begin
        rdata_q <= rdata;
    end

    /* Fold the live tap + proactive readback logic into 4 pins so nothing
     * is pruned before placement.  Two registered fold stages keep the
     * probe's own XOR tree off the critical path (the engines' internal
     * paths are what the timing gate is meant to measure). */
    reg [3:0] fold_tap, fold_pro;

    always @(posedge clk) begin
        if (!reset_n) begin
            lfsr <= 32'hACE1_2345;
            fold_tap <= 4'h0;
            fold_pro <= 4'h0;
        end else begin
            lfsr <= {lfsr[30:0], lfsr[31] ^ lfsr[21] ^ lfsr[1]};
            fold_tap <= tap_ring_count[3:0] ^ tap_ring_head[3:0] ^
                        tap_window_base[3:0] ^ rdata_q[3:0] ^
                        {3'b000, tap_overflow_sticky} ^ {3'b000, data_oe};
            fold_pro <= pro_crc[3:0] ^ pro_status[3:0] ^
                        pro_moved[3:0] ^ pro_hits[3:0] ^
                        pro_fifo_len[3:0];
        end
        status_out <= fold_tap ^ fold_pro;
    end

endmodule

`default_nettype wire

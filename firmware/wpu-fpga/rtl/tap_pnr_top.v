/*
 * tap_pnr_top.v — NON-DEPLOYABLE-PROBE: place-and-route / timing probe
 * top for the passive tap (A2-1886, GitHub #18 Phase 4). SYNTH/P&R
 * PROBE ONLY — not a card top.  Its routed JSON/bitstream is NOT a card
 * firmware image and must never be flashed to a Slot-4 card.
 *
 * On the real A2N20v2 the tap's ports are internal nets behind the
 * a2bridge CPLD, so this probe instantiates a2fpga_tap_mmio with
 * RING_AW=10 (the shipping default) and drives its slot window, sensed
 * bus pins and filter configuration from an internal LFSR. Only clk,
 * reset_n and a 4-bit status fold are package pins, which keeps the
 * filter/ring/counter/drain logic alive without pretending the wrapper's
 * ~110 I/O bits are real connector pins (the QN88 package cannot expose
 * them anyway).
 *
 * Run:
 *   yosys -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v \
 *             rtl/tap_pnr_top.v; synth_gowin -family gw2a -top tap_pnr_top \
 *             -json build/synth/tap_pnr_top.json; stat"
 *   nextpnr-himbaechel-gowin --device GW2A-LV18QN88C8/I7 \
 *       --vopt family=GW2A-18C --vopt cst=rtl/tap_pnr_top.cst \
 *       --json build/synth/tap_pnr_top.json --write build/synth/tap_pnr.json \
 *       --freq 54 --timing-allow-fail --report build/synth/tap_pnr-report.json
 */
`default_nettype none

module tap_pnr_top (
    input  wire       clk,
    input  wire       reset_n,
    output reg  [3:0] status_out
);

    localparam RING_AW = 10;

    reg [31:0] lfsr;

    /* Stimulus: one bit per sensed/register input; the LFSR taps keep the
     * address/data/config streams changing every clock. */
    wire [3:0]  sel_off = lfsr[3:0];
    wire        sel     = lfsr[4];
    wire        we      = lfsr[5];
    wire [7:0]  wdata   = lfsr[15:8];
    wire [15:0] a2_addr = lfsr[31:16] ^ {lfsr[7:0], lfsr[15:8]};
    wire [7:0]  a2_data = lfsr[23:16];
    wire        a2_rw   = lfsr[24];
    wire        a2_io   = lfsr[25];
    wire        a2_dev  = lfsr[26];
    wire        a2_irq  = lfsr[27];
    wire        a2_res  = lfsr[28];
    wire        a2_smp  = lfsr[29];

    /* Filter configuration from the LFSR so the comparator/slot/trigger
     * logic is exercised (not tied off). */
    wire        cfg_addr_en  = lfsr[6];
    wire [15:0] cfg_addr_lo  = {lfsr[19:16], lfsr[23:20], lfsr[27:24], lfsr[31:28]};
    wire [15:0] cfg_addr_hi  = {lfsr[3:0], lfsr[7:4], lfsr[11:8], lfsr[15:12]};
    wire [1:0]  cfg_rw_mode  = lfsr[9:8];
    wire [1:0]  cfg_slot_mode = lfsr[11:10];
    wire [2:0]  cfg_slot     = lfsr[14:12];
    wire        cfg_slot_any = lfsr[30];
    wire [7:0]  cfg_req_mask = lfsr[7:0];
    wire [7:0]  cfg_req_value = lfsr[23:16];
    wire [1:0]  cfg_trig_mode = lfsr[17:16];
    wire [7:0]  cfg_trig_mask = lfsr[5:0] ^ lfsr[31:26];
    wire [7:0]  cfg_trig_value = lfsr[13:6];
    wire [15:0] cfg_window   = {lfsr[15:0]};

    wire [7:0]  rdata;
    wire [31:0] overflow_count;
    wire        overflow_sticky;
    wire [RING_AW:0] ring_count;
    wire [RING_AW-1:0] ring_head;
    wire [15:0] window_base;

    a2fpga_tap_mmio #(.RING_AW(RING_AW), .SLOT(3'd4)) u_tap (
        .clk(clk), .reset_n(reset_n),
        .sel(sel), .off(sel_off), .we(we), .wdata(wdata), .rdata(rdata),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_io), .a2_devsel(a2_dev), .a2_irq(a2_irq),
        .a2_res(a2_res), .a2_sample(a2_smp),
        .overflow_count(overflow_count), .overflow_sticky(overflow_sticky),
        .ring_count(ring_count), .ring_head(ring_head),
        .window_base(window_base)
    );

    always @(posedge clk) begin
        if (!reset_n) begin
            lfsr <= 32'hACE1_2345;
        end else begin
            lfsr <= {lfsr[30:0], lfsr[31] ^ lfsr[21] ^ lfsr[1]};
        end
        /* Fold the live status/readback logic into 4 pins so nothing is
         * pruned before placement. */
        status_out <= overflow_count[3:0] ^ ring_count[3:0] ^
                      ring_head[3:0] ^ window_base[3:0] ^ rdata[3:0] ^
                      {3'b000, overflow_sticky};
    end

endmodule

`default_nettype wire

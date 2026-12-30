/*
 * proactive_pnr_top.v — NON-DEPLOYABLE-PROBE: place-and-route / timing
 * probe top for the proactive engine alone (A2-3561; GitHub #19).
 * SYNTH/P&R PROBE ONLY — not a card top.  Its routed JSON/bitstream
 * must never be flashed to a Slot-4 card: it has no card pin
 * constraints and no a2n20v2 integration.
 *
 * The standalone a2fpga_proactive top cannot be placed by
 * nextpnr-himbaechel-gowin because its wide cosim/integration port
 * list is unconstrained IO.  On the real A2N20v2 those ports are
 * internal nets behind the a2bridge CPLD, so this probe drives the
 * side-port window, the passive bus observation and snoop_adv from
 * an internal LFSR (the tap_pnr_top / coproc_pnr_top pattern).
 * Only clk, reset_n and a 4-bit status fold are package pins.
 *
 * Run:
 *   yosys -p "read_verilog rtl/a2fpga_proactive.v \
 *             rtl/proactive_pnr_top.v; hierarchy -top proactive_pnr_top; \
 *             synth_gowin -family gw2a -top proactive_pnr_top \
 *             -json build/synth/proactive_pnr_top.json; stat"
 *   nextpnr-himbaechel-gowin --device GW2A-LV18QN88C8/I7 \
 *       --vopt family=GW2A-18C --vopt cst=rtl/proactive_pnr_top.cst \
 *       --json build/synth/proactive_pnr_top.json \
 *       --freq 54 --timing-allow-fail \
 *       --report build/synth/proactive_pnr-report.json
 */
`default_nettype none

module proactive_pnr_top (
    input  wire       clk,
    input  wire       reset_n,
    output reg  [3:0] status_out
);

    reg [31:0] lfsr;

    /* Stimulus: one bit per window/observation input; the LFSR taps
     * keep the register, address and data streams changing. */
    wire        sel       = lfsr[4];
    wire [3:0]  off       = lfsr[3:0] ^ {2'b00, lfsr[9:8]};
    wire        we        = lfsr[5];
    wire [7:0]  wdata     = lfsr[15:8];
    wire        bus_we    = lfsr[24];
    wire [15:0] bus_addr  = lfsr[31:16] ^ {lfsr[7:0], lfsr[15:8]};
    wire [7:0]  bus_wdata = lfsr[23:16];
    wire        snoop_adv = lfsr[25];

    wire [7:0]  rdata;
    wire [31:0] crc, moved, hits, range, drops;
    wire [7:0]  status, errcode, gen_lat, id_lat;
    wire [4:0]  fifo_len;
    wire [15:0] base_live, len_live;

    a2fpga_proactive u_pro (
        .clk(clk), .reset_n(reset_n),
        .sel(sel), .off(off), .we(we), .wdata(wdata), .rdata(rdata),
        .bus_we(bus_we), .bus_addr(bus_addr), .bus_wdata(bus_wdata),
        .snoop_adv(snoop_adv),
        .crc(crc), .status(status), .errcode(errcode),
        .moved(moved), .hits(hits), .range(range), .drops(drops),
        .fifo_len(fifo_len), .gen_lat(gen_lat), .id_lat(id_lat),
        .base_live(base_live), .len_live(len_live)
    );

    always @(posedge clk) begin
        if (!reset_n) begin
            lfsr <= 32'hACE1_2345;
        end else begin
            lfsr <= {lfsr[30:0], lfsr[31] ^ lfsr[21] ^ lfsr[1]};
        end
        /* Fold the live result logic into 4 pins (reduction XORs so
         * every result bit is consumed) so nothing is pruned before
         * placement. */
        status_out <= {^crc ^ ^moved ^ ^hits,
                       ^range ^ ^drops ^ ^base_live,
                       ^len_live ^ ^status ^ ^errcode,
                       ^fifo_len ^ ^gen_lat ^ ^id_lat ^ ^rdata};
    end

endmodule

`default_nettype wire

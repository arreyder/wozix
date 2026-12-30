/*
 * tb_a2fpga_proactive_tput.v -- A2-1885 RTL-sim streaming throughput
 * check for rtl/a2fpga_proactive.v on a HELD-OUT bus trace.
 *
 * test/gen_proactive_vectors.c --heldout DIR generates the trace with an
 * independent LCG (seed 0x1885: 4,096 events, ~80% in-window writes each
 * followed by one drain, ~20% out-of-window, five 3-write bursts with
 * occupancy > 1) and the model's expected results.  This bench replays
 * the same records and records:
 *
 *   req           observed bus writes offered
 *   adv           snoop advance pulses (drain opportunities)
 *   cycles        clocks spent on the tape
 *   cycles/req    tape clocks per offered request
 *   stall_cycles  clocks with the snoop FIFO non-empty (queued writes)
 *   max_occ       peak FIFO occupancy
 *   drops         overflow drops (must be 0)
 *
 * Pass requires the CRC/status/counter expectations to match and
 * cycles_per_req <= 2.0 (the bus delivers at most one write per cycle and
 * the pipeline drains one per cycle, so a sustainable trace is well
 * under 2).
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_proactive_tput;
    localparam integer STIM_MAX = 65536;

    reg clk = 1'b0;
    reg reset_n = 1'b0;

    reg        sel = 1'b0;
    reg [3:0]  off = 4'h0;
    reg        we = 1'b0;
    reg [7:0]  wdata = 8'h00;
    wire [7:0] rdata;

    reg        bus_we = 1'b0;
    reg [15:0] bus_addr = 16'h0000;
    reg [7:0]  bus_wdata = 8'h00;
    reg        snoop_adv = 1'b0;

    wire [31:0]  crc;
    wire [7:0]   status;
    wire [7:0]   errcode;
    wire [31:0]  moved;
    wire [31:0]  hits;
    wire [31:0]  range;
    wire [31:0]  drops;
    wire [4:0]   fifo_len;
    wire [7:0]   gen_lat;
    wire [7:0]   id_lat;
    wire [15:0]  base_live;
    wire [15:0]  len_live;

    reg [35:0]  stim [0:STIM_MAX-1];
    /* the held-out set has exactly one case: read 1-word memories */
    reg [31:0]  m_crc [0:0];
    reg [7:0]   m_status [0:0], m_errcode [0:0], m_fifo [0:0];
    reg [7:0]   m_gen [0:0], m_id [0:0];
    reg [15:0]  m_base [0:0], m_len [0:0];
    reg [31:0]  m_moved [0:0], m_hits [0:0], m_range [0:0], m_drops [0:0];
    reg [31:0]  exp_crc;
    reg [7:0]   exp_status, exp_errcode, exp_fifo, exp_gen, exp_id;
    reg [15:0]  exp_base, exp_len;
    reg [31:0]  exp_moved, exp_hits, exp_range, exp_drops;

    integer      i = 0;
    integer      nstim = 0;
    integer      fails = 0;
    integer      reqs = 0;
    integer      advs = 0;
    integer      stall_cycles = 0;
    integer      max_occ = 0;
    integer      cyc = 0;
    integer      cyc0 = 0;
    integer      cyc_first_w = 0;
    integer      cyc_last_adv = 0;
    integer      cpr_x1000 = 0;
    integer      scpr_x1000 = 0;
    reg [35:0]   w;
    reg [3:0]    op;
    reg          eq = 1'b1;

    a2fpga_proactive dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .bus_we(bus_we), .bus_addr(bus_addr),
        .bus_wdata(bus_wdata), .snoop_adv(snoop_adv), .crc(crc),
        .status(status), .errcode(errcode), .moved(moved), .hits(hits),
        .range(range), .drops(drops), .fifo_len(fifo_len), .gen_lat(gen_lat),
        .id_lat(id_lat), .base_live(base_live), .len_live(len_live)
    );

    always #5 clk = ~clk;

    /* free-running observation: clocks, queue occupancy */
    always @(posedge clk) begin
        if (reset_n) begin
            cyc = cyc + 1;
            if (fifo_len != 5'd0) begin
                stall_cycles = stall_cycles + 1;
            end
            if (fifo_len > max_occ) begin
                max_occ = fifo_len;
            end
        end
    end

    initial begin
        $readmemh("build/proactive-vectors/heldout/stim.hex", stim);
        $readmemh("build/proactive-vectors/heldout/exp_crc.hex", m_crc);
        $readmemh("build/proactive-vectors/heldout/exp_status.hex", m_status);
        $readmemh("build/proactive-vectors/heldout/exp_errcode.hex", m_errcode);
        $readmemh("build/proactive-vectors/heldout/exp_fifo.hex", m_fifo);
        $readmemh("build/proactive-vectors/heldout/exp_gen.hex", m_gen);
        $readmemh("build/proactive-vectors/heldout/exp_id.hex", m_id);
        $readmemh("build/proactive-vectors/heldout/exp_base.hex", m_base);
        $readmemh("build/proactive-vectors/heldout/exp_len.hex", m_len);
        $readmemh("build/proactive-vectors/heldout/exp_moved.hex", m_moved);
        $readmemh("build/proactive-vectors/heldout/exp_hits.hex", m_hits);
        $readmemh("build/proactive-vectors/heldout/exp_range.hex", m_range);
        $readmemh("build/proactive-vectors/heldout/exp_drops.hex", m_drops);
        exp_crc = m_crc[0];
        exp_status = m_status[0];
        exp_errcode = m_errcode[0];
        exp_fifo = m_fifo[0];
        exp_gen = m_gen[0];
        exp_id = m_id[0];
        exp_base = m_base[0];
        exp_len = m_len[0];
        exp_moved = m_moved[0];
        exp_hits = m_hits[0];
        exp_range = m_range[0];
        exp_drops = m_drops[0];

        reset_n = 1'b0;
        @(posedge clk);
        @(posedge clk);
        reset_n = 1'b1;
        @(posedge clk);
        cyc0 = cyc;

        for (i = 0; i < STIM_MAX; i = i + 1) begin
            w = stim[i];
            op = w[35:32];
            if (op === 4'hx) begin
                $display("tput: unexpected end of stimulus at %0d", i);
                i = STIM_MAX;
            end else begin
                nstim = nstim + 1;
                @(negedge clk);
                sel = 1'b0;
                we = 1'b0;
                bus_we = 1'b0;
                snoop_adv = 1'b0;
                case (op)
                    4'd0: @(posedge clk);
                    4'd1: begin /* port write */
                        sel = 1'b1;
                        we = 1'b1;
                        off = w[19:16];
                        wdata = w[7:0];
                        @(posedge clk);
                    end
                    4'd2: begin /* observed bus write */
                        bus_we = 1'b1;
                        bus_addr = w[31:16];
                        bus_wdata = w[7:0];
                        reqs = reqs + 1;
                        if (reqs == 1) begin
                            cyc_first_w = cyc;
                        end
                        @(posedge clk);
                    end
                    4'd3: begin /* snoop advance */
                        snoop_adv = 1'b1;
                        advs = advs + 1;
                        @(posedge clk);
                        cyc_last_adv = cyc;
                    end
                    4'd4: begin /* port read compare */
                        sel = 1'b1;
                        we = 1'b0;
                        off = w[19:16];
                        #1;
                        if (rdata !== w[7:0]) begin
                            fails = fails + 1;
                            eq = 1'b0;
                            $display("tput: port read fail line %0d: got %02x want %02x", i, rdata, w[7:0]);
                        end
                        @(posedge clk);
                    end
                    4'd5: begin /* case end: expected registers */
                        if (crc !== exp_crc || status !== exp_status ||
                            errcode !== exp_errcode ||
                            {3'b000, fifo_len} !== exp_fifo ||
                            gen_lat !== exp_gen || id_lat !== exp_id ||
                            base_live !== exp_base || len_live !== exp_len ||
                            moved !== exp_moved || hits !== exp_hits ||
                            range !== exp_range || drops !== exp_drops) begin
                            fails = fails + 1;
                            eq = 1'b0;
                            $display("tput: case mismatch crc=%08x/%08x status=%02x/%02x drops=%0d/%0d", crc, exp_crc, status, exp_status, drops, exp_drops);
                        end
                        @(posedge clk);
                    end
                    4'd7: i = STIM_MAX;
                    default: begin
                        fails = fails + 1;
                        eq = 1'b0;
                        $display("tput: unknown op %0d at line %0d", op, i);
                        i = STIM_MAX;
                    end
                endcase
            end
        end

        if (reqs > 0) begin
            cpr_x1000 = ((cyc - cyc0) * 1000) / reqs;
            scpr_x1000 = ((cyc_last_adv - cyc_first_w) * 1000) / reqs;
        end
        $display("tput: req=%0d adv=%0d cycles=%0d cycles_per_req=%0d.%03d stream_cycles=%0d stream_cycles_per_req=%0d.%03d stall_cycles=%0d max_occ=%0d drops=%0d crc=%08x eq=%0d", reqs, advs, cyc - cyc0, cpr_x1000 / 1000, cpr_x1000 % 1000, cyc_last_adv - cyc_first_w, scpr_x1000 / 1000, scpr_x1000 % 1000, stall_cycles, max_occ, drops, crc, eq);
        if (fails == 0 && eq == 1'b1 && drops == 0 && scpr_x1000 <= 2000) begin
            $display("proactive-tput: PASS");
        end else begin
            $display("proactive-tput: FAIL (fails=%0d drops=%0d scpr_x1000=%0d)", fails, drops, scpr_x1000);
        end
        $finish;
    end
endmodule

`default_nettype wire

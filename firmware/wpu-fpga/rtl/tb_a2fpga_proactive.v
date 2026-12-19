/*
 * tb_a2fpga_proactive.v -- self-checking cosim testbench for
 * rtl/a2fpga_proactive.v (A2-1868, GitHub #19 Phase 2).
 *
 * Reads the golden vector set produced by test/gen_proactive_vectors.c
 * (which drives the C contract) and replays it cycle-for-cycle:
 *
 *   record [35:32]=op, [31:16]=a, [15:8]=b, [7:0]=c
 *     0 idle, 1 port write, 2 bus write, 3 snoop_adv, 4 port read
 *     (compare rdata), 5 case end (compare direct wires), 7 end
 *
 * Run by `make rtl-check` when iverilog is installed:
 *   iverilog -g2005 -DA2FPGA_SIM -o build/proactive.vvp \
 *       rtl/a2fpga_proactive.v rtl/tb_a2fpga_proactive.v
 *   vvp build/proactive.vvp
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_proactive;
    localparam integer STIM_MAX = 65536;
    localparam integer CASE_MAX = 64;

    reg clk = 1'b0;
    reg reset_n = 1'b0;

    /* card window */
    reg        sel = 1'b0;
    reg [3:0]  off = 4'h0;
    reg        we = 1'b0;
    reg [7:0]  wdata = 8'h00;
    wire [7:0] rdata;

    /* passive tap */
    reg        bus_we = 1'b0;
    reg [15:0] bus_addr = 16'h0000;
    reg [7:0]  bus_wdata = 8'h00;
    reg        snoop_adv = 1'b0;

    wire [31:0]  crc;
    wire [255:0] dirty;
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
    reg [31:0]  exp_crc [0:CASE_MAX-1];
    reg [7:0]   exp_status [0:CASE_MAX-1];
    reg [7:0]   exp_errcode [0:CASE_MAX-1];
    reg [7:0]   exp_fifo [0:CASE_MAX-1];
    reg [7:0]   exp_gen [0:CASE_MAX-1];
    reg [7:0]   exp_id [0:CASE_MAX-1];
    reg [15:0]  exp_base [0:CASE_MAX-1];
    reg [15:0]  exp_len [0:CASE_MAX-1];
    reg [31:0]  exp_moved [0:CASE_MAX-1];
    reg [31:0]  exp_hits [0:CASE_MAX-1];
    reg [31:0]  exp_range [0:CASE_MAX-1];
    reg [31:0]  exp_drops [0:CASE_MAX-1];
    reg [255:0] exp_dirty [0:CASE_MAX-1];

    integer     i = 0;
    integer     ncase = 0;
    integer     nstim = 0;
    integer     fails = 0;
    reg [35:0]  w;
    reg [3:0]   op;

    a2fpga_proactive dut (
        .clk(clk),
        .reset_n(reset_n),
        .sel(sel),
        .off(off),
        .we(we),
        .wdata(wdata),
        .rdata(rdata),
        .bus_we(bus_we),
        .bus_addr(bus_addr),
        .bus_wdata(bus_wdata),
        .snoop_adv(snoop_adv),
        .crc(crc),
        .dirty(dirty),
        .status(status),
        .errcode(errcode),
        .moved(moved),
        .hits(hits),
        .range(range),
        .drops(drops),
        .fifo_len(fifo_len),
        .gen_lat(gen_lat),
        .id_lat(id_lat),
        .base_live(base_live),
        .len_live(len_live)
    );

    always #5 clk = ~clk;

    initial begin
        $readmemh("build/proactive-vectors/a/stim.hex", stim);
        $readmemh("build/proactive-vectors/a/exp_crc.hex", exp_crc);
        $readmemh("build/proactive-vectors/a/exp_status.hex", exp_status);
        $readmemh("build/proactive-vectors/a/exp_errcode.hex", exp_errcode);
        $readmemh("build/proactive-vectors/a/exp_fifo.hex", exp_fifo);
        $readmemh("build/proactive-vectors/a/exp_gen.hex", exp_gen);
        $readmemh("build/proactive-vectors/a/exp_id.hex", exp_id);
        $readmemh("build/proactive-vectors/a/exp_base.hex", exp_base);
        $readmemh("build/proactive-vectors/a/exp_len.hex", exp_len);
        $readmemh("build/proactive-vectors/a/exp_moved.hex", exp_moved);
        $readmemh("build/proactive-vectors/a/exp_hits.hex", exp_hits);
        $readmemh("build/proactive-vectors/a/exp_range.hex", exp_range);
        $readmemh("build/proactive-vectors/a/exp_drops.hex", exp_drops);
        $readmemh("build/proactive-vectors/a/exp_dirty.hex", exp_dirty);

        /* one power-on reset, then the whole tape */
        reset_n = 1'b0;
        @(posedge clk);
        @(posedge clk);
        reset_n = 1'b1;
        @(posedge clk);

        for (i = 0; i < STIM_MAX; i = i + 1) begin
            w = stim[i];
            op = w[35:32];
            if (op === 4'hx) begin
                $display("tb: unexpected end of stimulus at line %0d", i);
                i = STIM_MAX;
            end else begin
                nstim = nstim + 1;
                /* All stimuli are driven at the negedge and held through
                 * the posedge; the DEFAULT release happens at the next
                 * negedge, never in the sampling edge's time step (an
                 * iverilog schedule race, A2-1868). */
                @(negedge clk);
                sel = 1'b0;
                we = 1'b0;
                bus_we = 1'b0;
                snoop_adv = 1'b0;

                case (op)
                    4'd0: begin /* idle */
                        @(posedge clk);
                    end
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
                        @(posedge clk);
                    end
                    4'd3: begin /* snoop advance */
                        snoop_adv = 1'b1;
                        @(posedge clk);
                    end
                    4'd4: begin /* port read compare */
                        sel = 1'b1;
                        we = 1'b0;
                        off = w[19:16];
                        #1;
                        if (rdata !== w[7:0]) begin
                            fails = fails + 1;
                            $display("port read fail case %0d line %0d: got %02x want %02x",
                                     ncase, i, rdata, w[7:0]);
                        end
                        @(posedge clk); /* auto-increment bump */
                    end
                    4'd5: begin /* case end: compare direct wires */
                        if (crc !== exp_crc[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d crc %08x != %08x", ncase, crc,
                                     exp_crc[ncase]);
                        end
                        if (dirty !== exp_dirty[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d dirty mismatch", ncase);
                        end
                        if (status !== exp_status[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d status %02x != %02x", ncase,
                                     status, exp_status[ncase]);
                        end
                        if (errcode !== exp_errcode[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d errcode %02x != %02x", ncase,
                                     errcode, exp_errcode[ncase]);
                        end
                        if ({3'b000, fifo_len} !== exp_fifo[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d fifo %0d != %02x", ncase,
                                     fifo_len, exp_fifo[ncase]);
                        end
                        if (gen_lat !== exp_gen[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d gen_lat %02x != %02x", ncase,
                                     gen_lat, exp_gen[ncase]);
                        end
                        if (id_lat !== exp_id[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d id_lat %02x != %02x", ncase,
                                     id_lat, exp_id[ncase]);
                        end
                        if (base_live !== exp_base[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d base %04x != %04x", ncase,
                                     base_live, exp_base[ncase]);
                        end
                        if (len_live !== exp_len[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d len %04x != %04x", ncase,
                                     len_live, exp_len[ncase]);
                        end
                        if (moved !== exp_moved[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d moved %08x != %08x", ncase,
                                     moved, exp_moved[ncase]);
                        end
                        if (hits !== exp_hits[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d hits %08x != %08x", ncase,
                                     hits, exp_hits[ncase]);
                        end
                        if (range !== exp_range[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d range %08x != %08x", ncase,
                                     range, exp_range[ncase]);
                        end
                        if (drops !== exp_drops[ncase]) begin
                            fails = fails + 1;
                            $display("case %0d drops %08x != %08x", ncase,
                                     drops, exp_drops[ncase]);
                        end
                        ncase = ncase + 1;
                        @(posedge clk);
                    end
                    4'd7: begin /* end of tape */
                        i = STIM_MAX;
                    end
                    default: begin
                        fails = fails + 1;
                        $display("unknown op %0d at line %0d", op, i);
                        i = STIM_MAX;
                    end
                endcase
            end
        end

        $display("proactive-rtl: %0d cases, %0d stimuli, %0d failures", ncase,
                 nstim, fails);
        if (fails == 0) begin
            $display("proactive-rtl: PASS");
        end else begin
            $display("proactive-rtl: FAIL");
        end
        $finish;
    end
endmodule

`default_nettype wire

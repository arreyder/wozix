/*
 * tb_a2fpga_tap_mmio.v — self-checking testbench for the slot-register
 * wrapper (A2-1871). Replays the golden vectors emitted by
 * test/test_a2fpga_tap_guest.c --emit-mmio-vectors:
 *
 *   W <off> <val>          register write
 *   R <off> <expected>     register read (checked)
 *   S <cycle> <addr> <data> <rw> <io> <dev> <irq> <res>
 *   D <count>              start a drain at record 0
 *   B <expected>           next drain byte (checked)
 *
 * Run:  vvp tb_a2fpga_tap_mmio.vvp +VECTORS=build/rtl-vectors/mmio.txt
 *
 * The DUT instantiates the tap with RING_AW=4 (16 records) to match the
 * C model's capacity in the vectors. Passivity is structural: every bus
 * signal is an input and the bench never drives one.
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_tap_mmio;

    reg clk = 0;
    reg reset_n = 0;

    reg        sel = 0;
    reg [3:0]  off = 0;
    reg        we = 0;
    reg [7:0]  wdata = 0;
    wire [7:0] rdata;

    reg [15:0] a2_addr = 0;
    reg [7:0]  a2_data = 0;
    reg        a2_rw = 1;
    reg        a2_ioselect = 0;
    reg        a2_devsel = 0;
    reg        a2_irq = 0;
    reg        a2_res = 0;
    reg        a2_sample = 0;

    wire [31:0] overflow_count;
    wire        overflow_sticky;
    wire [TB_RING_AW:0] ring_count;
    wire [TB_RING_AW-1:0] ring_head;

    integer failures = 0;
    integer fd;
    integer rc;
    reg [8*128-1:0] line;
    reg [8*256-1:0] vecfile;

    localparam [3:0] R_CTRL = 4'h0, R_STATUS = 4'h1, R_ID = 4'h2,
                     R_CAPS = 4'h3, R_IDX = 4'hE, R_DATA = 4'hF;

`ifdef E2E_RING_AW6
    localparam TB_RING_AW = 6;
`elsif E2E_RING_AW3
    localparam TB_RING_AW = 3;
`else
    localparam TB_RING_AW = 4;
`endif

    a2fpga_tap_mmio #(.RING_AW(TB_RING_AW), .SLOT(3'd4)) dut (
        .clk(clk), .reset_n(reset_n),
        .sel(sel), .off(off), .we(we), .wdata(wdata), .rdata(rdata),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_ioselect), .a2_devsel(a2_devsel),
        .a2_irq(a2_irq), .a2_res(a2_res), .a2_sample(a2_sample),
        .overflow_count(overflow_count), .overflow_sticky(overflow_sticky),
        .ring_count(ring_count), .ring_head(ring_head)
    );

    always #5 clk = ~clk;

    task do_write(input [3:0] o, input [7:0] v);
        begin
            @(negedge clk);
            sel = 1; off = o; we = 1; wdata = v;
            @(negedge clk);
            sel = 0; we = 0;
        end
    endtask

    /* Sample rdata while sel is asserted and before the strobe edge, so
     * reads with a side effect (virtual DATA auto-increment, drain phase)
     * return the byte that was addressed, not the post-increment one. */
    task do_read(input [3:0] o, input [7:0] expected);
        begin
            @(negedge clk);
            sel = 1; off = o; we = 0;
            #1;
            if (rdata !== expected) begin
                failures = failures + 1;
                $display("FAIL: read off=%0d got %02x want %02x", o, rdata,
                         expected);
            end
            @(posedge clk);
            @(negedge clk);
            sel = 0;
        end
    endtask

    task do_sample(input [15:0] a, input [7:0] d, input rw, input io,
                   input dev, input irq, input res);
        begin
            @(negedge clk);
            a2_addr = a; a2_data = d; a2_rw = rw; a2_ioselect = io;
            a2_devsel = dev; a2_irq = irq; a2_res = res; a2_sample = 1;
            @(negedge clk);
            a2_sample = 0;
        end
    endtask

    task do_drain;
        begin
            do_write(R_IDX, 8'h80);
            repeat (4) @(negedge clk);
        end
    endtask

    task do_bread(input [7:0] expected);
        begin
            @(negedge clk);
            sel = 1; off = R_DATA; we = 0;
            #1;
            if (rdata !== expected) begin
                failures = failures + 1;
                $display("FAIL: drain byte got %02x want %02x", rdata,
                         expected);
            end
            @(posedge clk);
            @(negedge clk);
            sel = 0;
            repeat (2) @(negedge clk);
        end
    endtask

    integer v0, v1, v2, v3, v4, v5, v6, v7;
    integer drain_n;
    integer n; /* $fgets character count */

    initial begin
        if (!$value$plusargs("VECTORS=%s", vecfile)) begin
            $display("tb_a2fpga_tap_mmio: FAIL (no +VECTORS=<file>)");
            $fatal;
        end
        fd = $fopen(vecfile, "r");
        if (fd == 0) begin
            $display("tb_a2fpga_tap_mmio: FAIL (cannot open %0s)", vecfile);
            $fatal;
        end

        repeat (4) @(negedge clk);
        reset_n = 1;
        repeat (2) @(negedge clk);

        /* $fgets right-justifies the line in the register, so the first
         * character is at byte (n-1), not at the MSB. Checking a fixed
         * MSB byte made every branch miss and the replay vacuous. */
        n = $fgets(line, fd);
        while (n != 0) begin
            if (line[8*(n-1) +: 8] == "W") begin
                rc = $sscanf(line, "W %d %d", v0, v1);
                if (rc == 2) do_write(v0[3:0], v1[7:0]);
            end else if (line[8*(n-1) +: 8] == "R") begin
                rc = $sscanf(line, "R %d %d", v0, v1);
                if (rc == 2) do_read(v0[3:0], v1[7:0]);
            end else if (line[8*(n-1) +: 8] == "S") begin
                rc = $sscanf(line, "S %d %d %d %d %d %d %d %d", v0, v1, v2,
                             v3, v4, v5, v6, v7);
                if (rc == 8) begin
                    do_sample(v1[15:0], v2[7:0], v3[0], v4[0], v5[0], v6[0],
                              v7[0]);
                end
            end else if (line[8*(n-1) +: 8] == "D") begin
                rc = $sscanf(line, "D %d", v0);
                drain_n = (rc == 1) ? v0 : 0;
                do_drain;
            end else if (line[8*(n-1) +: 8] == "B") begin
                rc = $sscanf(line, "B %d", v0);
                if (rc == 1) do_bread(v0[7:0]);
            end
            n = $fgets(line, fd);
        end
        $fclose(fd);

        if (failures == 0) begin
            $display("tb_a2fpga_tap_mmio: PASS");
        end else begin
            $display("tb_a2fpga_tap_mmio: FAIL (%0d)", failures);
            $fatal;
        end
        $finish;
    end

endmodule

`default_nettype wire

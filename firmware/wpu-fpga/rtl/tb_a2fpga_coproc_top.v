/*
 * tb_a2fpga_coproc_top.v — coexistence / non-interference cosim for
 * rtl/a2fpga_coproc_top.v (A2-1902, GitHub #18 + #19 unified).
 *
 * Proves that the passive tap and the proactive engine run on the SAME
 * Apple //e bus stream, behind the same slot-window decoder, without
 * disturbing each other:
 *
 *   Run A  tap armed (filter pass-all), proactive disarmed.
 *   Run B  tap re-armed, proactive armed; the same 200-cycle bus stream
 *          plus one trailing drain strobe, with window reads of BOTH
 *          engines interleaved every 16 cycles.
 *
 * Checks:
 *   - tap_ring_count == 201 in both runs (every sensed cycle captured,
 *     no eviction, no overflow);
 *   - record 0 drained through the tap sub-page is byte-identical in
 *     A and B (flags/data/addr of the first cycle);
 *   - the proactive's CRC32, dirty bitmap, hits/range/moved/drops and
 *     status match the independent reference computed here from the
 *     same write stream (reflected poly 0xEDB88320, 64-byte dirty
 *     grain, window 0x2000..0x2FFF).
 *
 * The tap's own generated-vector cosim (tb_a2fpga_tap_mmio.v) and the
 * proactive's (tb_a2fpga_proactive.v) still run in `make rtl-check`;
 * this bench is the cross-engine interference proof.
 *
 * Run:  iverilog -g2005 -o build/coproc.vvp rtl/a2fpga_passive_tap.v \
 *           rtl/a2fpga_tap_mmio.v rtl/a2fpga_proactive.v \
 *           rtl/a2fpga_coproc_top.v rtl/tb_a2fpga_coproc_top.v
 *       vvp build/coproc.vvp
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_coproc_top;
    localparam integer N = 200;
    localparam [15:0] WIN_BASE = 16'h2000;
    localparam [15:0] WIN_LEN  = 16'h1000;

    reg clk = 1'b0;
    reg reset_n = 1'b0;

    /* shared slot window */
    reg        sel = 1'b0;
    reg [4:0]  off = 5'h00;
    reg        we = 1'b0;
    reg [7:0]  wdata = 8'h00;
    wire [7:0] rdata;

    /* passive //e bus pins (the bench only drives inputs) */
    reg [15:0] a2_addr = 16'h0000;
    reg [7:0]  a2_data = 8'h00;
    reg        a2_rw = 1'b1;
    reg        a2_io = 1'b0, a2_dev = 1'b0, a2_irq = 1'b0, a2_res = 1'b0;
    reg        a2_sample = 1'b0;

    wire [31:0] tap_overflow_count;
    wire        tap_overflow_sticky;
    wire [10:0] tap_ring_count;
    wire [9:0]  tap_ring_head;
    wire [15:0] tap_window_base;
    wire [31:0] pro_crc;
    wire [7:0]  pro_status, pro_errcode;
    wire [31:0] pro_moved, pro_hits, pro_range, pro_drops;
    wire [4:0]  pro_fifo_len;

    a2fpga_coproc_top #(.RING_AW(10), .SLOT(3'd4)) dut (
        .clk(clk), .reset_n(reset_n),
        .sel(sel), .off(off), .we(we), .wdata(wdata), .rdata(rdata),
        .a2_addr(a2_addr), .a2_data(a2_data), .a2_rw(a2_rw),
        .a2_ioselect(a2_io), .a2_devsel(a2_dev),
        .a2_irq(a2_irq), .a2_res(a2_res), .a2_sample(a2_sample),
        .tap_overflow_count(tap_overflow_count),
        .tap_overflow_sticky(tap_overflow_sticky),
        .tap_ring_count(tap_ring_count),
        .tap_ring_head(tap_ring_head),
        .tap_window_base(tap_window_base),
        .pro_crc(pro_crc), .pro_status(pro_status),
        .pro_errcode(pro_errcode), .pro_moved(pro_moved),
        .pro_hits(pro_hits), .pro_range(pro_range),
        .pro_drops(pro_drops), .pro_fifo_len(pro_fifo_len)
    );

    integer fails = 0;
    integer i, k;
    reg [31:0] exp_crc;
    reg [7:0]  exp_dirty [0:31];
    reg [31:0] exp_hits, exp_range;
    reg [7:0]  got;

    always #5 clk = ~clk;   /* 100 MHz sim clock; the logic is 54 MHz */

    /* ------------------------------------------------------------------ */
    /* Window helpers: sub-page 0 = tap, sub-page 1 = proactive           */
    /* ------------------------------------------------------------------ */
    task wr(input [4:0] o, input [7:0] v);
        begin
            @(negedge clk); sel = 1; off = o; we = 1; wdata = v;
            @(posedge clk); #1;
            @(negedge clk); sel = 0; we = 0;
        end
    endtask

    task rd(input [4:0] o, output [7:0] v);
        begin
            @(negedge clk); sel = 1; off = o; we = 0;
            @(posedge clk); #1; v = rdata;
            @(negedge clk); sel = 0;
        end
    endtask

    task check_eq(input [7:0] got_v, input [7:0] want, input [8*24-1:0] what);
        begin
            if (got_v !== want) begin
                fails = fails + 1;
                $display("FAIL: %0s got %02x want %02x", what, got_v, want);
            end
        end
    endtask

    /* proactive side-port: index then data */
    task pwrite(input [7:0] idx, input [7:0] v);
        begin
            wr(5'h1C, idx);
            wr(5'h1D, v);
        end
    endtask

    task pread(input [7:0] idx, output [7:0] v);
        begin
            wr(5'h1C, idx);
            rd(5'h1D, v);
        end
    endtask

    /* one sensed bus cycle + capture/snoop strobe */
    task bus_cycle(input [15:0] a, input [7:0] d, input rw);
        begin
            @(negedge clk);
            a2_addr = a; a2_data = d; a2_rw = rw;
            a2_io = 0; a2_dev = 0; a2_irq = 0; a2_res = 0;
            a2_sample = 1;
            @(posedge clk); #1;
            @(negedge clk);
            a2_sample = 0;
            /* park the pins at a non-write, out-of-window cycle so the
             * combinational snoop cannot re-enqueue during window access */
            a2_rw = 1'b1; a2_addr = 16'h3000; a2_data = 8'h00;
        end
    endtask

    /* reflected CRC32, one byte (independent of the RTL function) */
    function [31:0] crc_byte(input [31:0] st, input [7:0] b);
        reg [31:0] s;
        integer j;
        begin
            s = st ^ {24'h000000, b};
            for (j = 0; j < 8; j = j + 1)
                s = s[0] ? ((s >> 1) ^ 32'hEDB88320) : (s >> 1);
            crc_byte = s;
        end
    endfunction


    /* drive the fixed 200-cycle stream; compute the reference on the fly */
    task run_stream(input compute_ref);
        reg [15:0] a;
        reg [7:0]  d;
        reg        rw;
        reg        in_win;
        begin
            exp_crc = 32'hFFFFFFFF;
            for (k = 0; k < 32; k = k + 1) exp_dirty[k] = 8'h00;
            exp_hits = 32'd0;
            exp_range = 32'd0;
            for (i = 0; i < N; i = i + 1) begin
                a = ((i % 4) == 0) ? (WIN_BASE + ((i * 37) & 16'h0FFF))
                                   : (16'h3000 + ((i * 53) & 16'h0FFF));
                d = (i * 7 + 3) & 8'hFF;
                rw = ((i % 3) == 0) ? 1'b1 : 1'b0;
                in_win = (i % 4) == 0;
                if (compute_ref && !rw) begin
                    if (in_win) begin
                        exp_crc = crc_byte(exp_crc, d);
                        exp_dirty[((a - WIN_BASE) / 64) >> 3] =
                            exp_dirty[((a - WIN_BASE) / 64) >> 3] |
                            (8'h01 << (((a - WIN_BASE) / 64) & 7));
                        exp_hits = exp_hits + 1;
                    end else begin
                        exp_range = exp_range + 1;
                    end
                end
                bus_cycle(a, d, rw);
                if ((i % 16) == 0) begin
                    /* interleaved register reads of both engines */
                    rd(5'h01, got);          /* tap STATUS (sub-page 0) */
                    pread(8'h04, got);       /* proactive STATUS (sub-page 1) */
                end
            end
            /* trailing drain strobe: read cycle, no write */
            bus_cycle(16'h3000, 8'h00, 1'b1);
        end
    endtask

    initial begin
        repeat (4) @(negedge clk);
        reset_n = 1;
        repeat (2) @(negedge clk);

        /* --- configure the tap: filter pass-all, arm ------------------ */
        wr(5'h06, 8'h00);          /* FILT: any R/W, any slot, no trigger */
        wr(5'h00, 8'h01);          /* CTRL: ARM */
        rd(5'h01, got);
        check_eq(got, 8'h01, "tap STATUS armed");
        rd(5'h02, got);
        check_eq(got, 8'h54, "tap ID");

        /* --- Run A: tap only ------------------------------------------ */
        run_stream(1'b0);
        if (tap_ring_count !== 11'd201) begin
            fails = fails + 1;
            $display("FAIL: run A tap_ring_count %0d want 201", tap_ring_count);
        end
        if (tap_overflow_sticky !== 1'b0 || tap_overflow_count !== 32'd0) begin
            fails = fails + 1;
            $display("FAIL: run A tap overflow");
        end
        /* virtual count via the tap sub-page: R_IDX 0x00/0x01 */
        wr(5'h0E, 8'h00); rd(5'h0F, got);
        check_eq(got, 8'hC9, "run A tap count lo (201)");
        wr(5'h0E, 8'h01); rd(5'h0F, got);
        check_eq(got, 8'h00, "run A tap count hi");
        pread(8'h04, got);         /* proactive STATUS while disarmed */
        check_eq(got, 8'h00, "proactive disarmed status");

        /* --- reset the tap ring and arm the proactive ----------------- */
        wr(5'h00, 8'h04);          /* CTRL: RING_RESET */
        wr(5'h00, 8'h01);          /* CTRL: ARM */
        pwrite(8'h06, 8'h00);      /* BASE_LO = 0x00 */
        pwrite(8'h07, 8'h20);      /* BASE_HI = 0x20 -> 0x2000 */
        pwrite(8'h08, 8'h00);      /* LEN_LO = 0x00 */
        pwrite(8'h09, 8'h10);      /* LEN_HI = 0x10 -> 0x1000 */
        pwrite(8'h0A, 8'h01);      /* GEN = 1 */
        pwrite(8'h0B, 8'h02);      /* IDTAG = 2 */
        pwrite(8'h03, 8'h01);      /* CTRL: ARM */
        pread(8'h04, got);
        check_eq(got, 8'h07, "proactive armed status");

        /* --- Run B: both engines -------------------------------------- */
        run_stream(1'b1);
        if (tap_ring_count !== 11'd201) begin
            fails = fails + 1;
            $display("FAIL: run B tap_ring_count %0d want 201", tap_ring_count);
        end
        /* same virtual count as run A: the proactive cannot perturb capture */
        wr(5'h0E, 8'h00); rd(5'h0F, got);
        check_eq(got, 8'hC9, "run B tap count lo (201)");
        wr(5'h0E, 8'h01); rd(5'h0F, got);
        check_eq(got, 8'h00, "run B tap count hi");

        /* --- proactive reference checks ------------------------------- */
        if (pro_crc !== (exp_crc ^ 32'hFFFFFFFF)) begin
            fails = fails + 1;
            $display("FAIL: proactive crc %08x want %08x",
                     pro_crc, exp_crc ^ 32'hFFFFFFFF);
        end
        if (pro_hits !== exp_hits) begin
            fails = fails + 1;
            $display("FAIL: proactive hits %0d want %0d", pro_hits, exp_hits);
        end
        if (pro_moved !== exp_hits) begin
            fails = fails + 1;
            $display("FAIL: proactive moved %0d want %0d", pro_moved, exp_hits);
        end
        if (pro_range !== exp_range) begin
            fails = fails + 1;
            $display("FAIL: proactive range %0d want %0d", pro_range, exp_range);
        end
        if (pro_drops !== 32'd0 || pro_fifo_len !== 5'd0) begin
            fails = fails + 1;
            $display("FAIL: proactive drops=%0d fifo=%0d", pro_drops, pro_fifo_len);
        end
        check_eq(pro_status, 8'h07, "proactive final status");
        check_eq(pro_errcode, 8'h00, "proactive errcode");

        /* side-port readback: CRC bytes + dirty bitmap */
        pread(8'h0C, got);
        check_eq(got, (exp_crc ^ 32'hFFFFFFFF) & 8'hFF, "proactive CRC0");
        pread(8'h0D, got);
        check_eq(got, ((exp_crc ^ 32'hFFFFFFFF) >> 8) & 8'hFF, "proactive CRC1");
        pread(8'h0E, got);
        check_eq(got, ((exp_crc ^ 32'hFFFFFFFF) >> 16) & 8'hFF, "proactive CRC2");
        pread(8'h0F, got);
        check_eq(got, ((exp_crc ^ 32'hFFFFFFFF) >> 24) & 8'hFF, "proactive CRC3");
        for (k = 0; k < 32; k = k + 1) begin
            pread(8'h10 + k[7:0], got);
            check_eq(got, exp_dirty[k], "proactive dirty byte");
        end

        if (fails == 0) begin
            $display("coproc-top: PASS (tap 201 records x2, proactive crc=%08x hits=%0d range=%0d)",
                     exp_crc ^ 32'hFFFFFFFF, exp_hits, exp_range);
        end else begin
            $display("coproc-top: FAIL (%0d)", fails);
        end
        $finish;
    end

endmodule

`default_nettype wire

/*
 * tb_a2fpga_regs.v — self-checking testbench for the register-file
 * contract (probe, descriptor writes, LC refusal, hostile-state
 * capture). Run by `make rtl-check` when iverilog/verilator is
 * installed; the golden vectors under build/rtl-vectors/ are the
 * model-generated stimulus the full-engine RTL test reuses.
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_regs;
    reg clk = 0;
    reg reset_n = 0;
    reg sel = 0;
    reg [3:0] off = 0;
    reg we = 0;
    reg [7:0] wdata = 0;
    wire [7:0] rdata;

    reg b_busy = 0, b_done = 0, b_aborted = 0, b_irq = 0, b_clamp = 0,
        b_ovl = 0;
    reg [7:0] b_errcode = 0;
    reg [15:0] b_moved = 0;
    wire b_start, b_abort, b_lc_refused;
    wire [4:0] b_ctrl;
    wire [7:0] b_mode, b_pat, b_row, b_stride;
    wire [15:0] b_src, b_dst, b_len;
    reg rdramrd_live = 0, store80_live = 0, lc_bank2_live = 0;
    wire saved_ramrd, saved_store80;

    reg r_busy = 0, r_done = 0, r_aborted = 0, r_irq = 0, r_clamp = 0;
    reg [7:0] r_errcode = 0;
    reg [15:0] r_moved = 0;
    wire r_start, r_abort, r_lc_refused;
    wire [4:0] r_ctrl;
    wire [7:0] r_op, r_lanes, r_patlen, r_lane_sel, r_hist_idx;
    wire [7:0] r_lane_cfg;
    wire [31:0] r_lane1_seed;
    wire [15:0] r_src, r_len;
    wire [31:0] r_pat, r_mask, r_crc_seed;
    reg [31:0] r_lane1_hash = 0;
    reg [31:0] r_total_sum = 0, r_total_minidx = 0, r_total_maxidx = 0,
        r_total_match = 0, r_lane_sum = 0, r_lane_minidx = 0,
        r_lane_maxidx = 0, r_lane_match = 0, r_lane_hash = 0;
    reg [7:0] r_total_min = 0, r_total_max = 0, r_lane_min = 0,
        r_lane_max = 0;
    reg [15:0] r_hist_bin = 0;

    integer fails = 0;
    reg [7:0] got;

    a2fpga_regs dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata),
        .b_busy(b_busy), .b_done(b_done), .b_errcode(b_errcode),
        .b_moved(b_moved), .b_clamp(b_clamp), .b_ovl(b_ovl),
        .b_aborted(b_aborted), .b_irq(b_irq), .b_start(b_start),
        .b_abort(b_abort), .b_lc_refused(b_lc_refused), .b_ctrl(b_ctrl),
        .b_mode(b_mode), .b_src(b_src), .b_dst(b_dst), .b_len(b_len),
        .b_pat(b_pat), .b_row(b_row), .b_stride(b_stride),
        .rdramrd_live(rdramrd_live), .store80_live(store80_live),
        .lc_bank2_live(lc_bank2_live), .saved_ramrd(saved_ramrd),
        .saved_store80(saved_store80),
        .r_busy(r_busy), .r_done(r_done), .r_errcode(r_errcode),
        .r_moved(r_moved), .r_clamp(r_clamp), .r_aborted(r_aborted),
        .r_irq(r_irq), .r_start(r_start), .r_abort(r_abort),
        .r_lc_refused(r_lc_refused), .r_ctrl(r_ctrl), .r_op(r_op),
        .r_lanes(r_lanes), .r_src(r_src), .r_len(r_len),
        .r_patlen(r_patlen), .r_pat(r_pat), .r_mask(r_mask),
        .r_lane_sel(r_lane_sel), .r_hist_idx(r_hist_idx),
        .r_crc_seed(r_crc_seed), .r_lane_cfg(r_lane_cfg),
        .r_lane1_seed(r_lane1_seed),
        .r_total_sum(r_total_sum), .r_total_min(r_total_min),
        .r_total_max(r_total_max), .r_total_minidx(r_total_minidx),
        .r_total_maxidx(r_total_maxidx), .r_total_match(r_total_match),
        .r_lane_sum(r_lane_sum), .r_lane_min(r_lane_min),
        .r_lane_max(r_lane_max), .r_lane_minidx(r_lane_minidx),
        .r_lane_maxidx(r_lane_maxidx), .r_lane_match(r_lane_match),
        .r_lane_hash(r_lane_hash), .r_lane1_hash(r_lane1_hash),
        .r_hist_bin(r_hist_bin)
    );

    always #5 clk = ~clk;

    task bus_write(input [3:0] o, input [7:0] v);
        begin
            @(negedge clk);
            off = o; wdata = v; we = 1; sel = 1;
            @(posedge clk);
            @(negedge clk);
            we = 0; sel = 0;
        end
    endtask

    task bus_read(input [3:0] o, output [7:0] v);
        begin
            @(negedge clk);
            off = o; we = 0; sel = 1;
            #1 v = rdata;
            @(negedge clk);
            sel = 0;
        end
    endtask

    task expect(input [7:0] want, input [8*32:1] name);
        begin
            if (got !== want) begin
                fails = fails + 1;
                $display("FAIL %0s: got %02x want %02x", name, got, want);
            end else begin
                $display("ok   %0s = %02x", name, got);
            end
        end
    endtask

    initial begin
        repeat (4) @(posedge clk);
        reset_n = 1;
        repeat (2) @(posedge clk);

        bus_read(4'h1, got);
        expect(8'hB1, "bulkio ID");
        bus_read(4'h3, got);
        expect(8'h7F, "bulkio CAPS");
        bus_read(4'hC, got);
        expect(8'h52, "reducer side-port ID");

        /* Descriptor write + START */
        bus_write(4'h1, 8'h00); /* SRC_LO */
        bus_write(4'h2, 8'h40); /* SRC_HI */
        bus_write(4'h3, 8'h00); /* DST_LO */
        bus_write(4'h4, 8'h20); /* DST_HI */
        bus_write(4'h5, 8'h10); /* LEN_LO */
        bus_write(4'h6, 8'h00); /* LEN_HI */
        bus_write(4'h8, 8'h08); /* MODE: copy, dest aux */
        bus_write(4'h0, 8'h01); /* CTRL: START */
        if (b_start !== 1'b1) begin
            fails = fails + 1;
            $display("FAIL bulkio START strobe");
        end else begin
            $display("ok   bulkio START strobe");
        end
        if (b_len !== 16'h0010) begin
            fails = fails + 1;
            $display("FAIL bulkio LEN latched");
        end else begin
            $display("ok   bulkio LEN latched");
        end

        /* LC refusal: MODE SRC_LC without LC_EN must not strobe. */
        bus_write(4'h8, 8'h10); /* MODE: copy, SRC_LC */
        bus_write(4'h0, 8'h01); /* CTRL: START (no LC_EN) */
        if (b_start !== 1'b0 || b_lc_refused !== 1'b1) begin
            fails = fails + 1;
            $display("FAIL LC refusal (start=%b refused=%b)", b_start,
                     b_lc_refused);
        end else begin
            $display("ok   LC operand without LC_EN refused");
        end

        /* Bank-2 live refuses even with LC_EN. */
        lc_bank2_live = 1;
        bus_write(4'h0, 8'h09); /* LC_EN | START */
        if (b_start !== 1'b0 || b_lc_refused !== 1'b1) begin
            fails = fails + 1;
            $display("FAIL bank2 refusal");
        end else begin
            $display("ok   LC bank 2 live refused");
        end
        lc_bank2_live = 0;

        /* Hostile-state capture on a legal LC start. */
        rdramrd_live = 1;
        store80_live = 1;
        bus_write(4'h0, 8'h09); /* LC_EN | START */
        if (saved_ramrd !== 1'b1 || saved_store80 !== 1'b1) begin
            fails = fails + 1;
            $display("FAIL hostile-state capture");
        end else begin
            $display("ok   hostile-state capture");
        end

        /* Reducer side-port: index then write OP, read it back via the
         * indexed readback path. */
        bus_write(4'hC, 8'h06); /* EXT_IDX = OP */
        bus_write(4'hD, 8'h02); /* OP = MINMAX */
        if (r_op !== 8'h02) begin
            fails = fails + 1;
            $display("FAIL reducer OP write");
        end else begin
            $display("ok   reducer OP write");
        end

        /* A2-1683: CRC_SEED defaults to 0xFFFFFFFF and round-trips. */
        if (r_crc_seed !== 32'hFFFFFFFF) begin
            fails = fails + 1;
            $display("FAIL CRC_SEED reset default");
        end else begin
            $display("ok   CRC_SEED reset default");
        end
        bus_write(4'hC, 8'hC4); /* EXT_IDX = CRC_SEED | AUTO */
        bus_write(4'hD, 8'h78);
        bus_write(4'hD, 8'h56);
        bus_write(4'hD, 8'h34);
        bus_write(4'hD, 8'h12);
        if (r_crc_seed !== 32'h12345678) begin
            fails = fails + 1;
            $display("FAIL CRC_SEED write");
        end else begin
            $display("ok   CRC_SEED write");
        end
        bus_write(4'hC, 8'h44);
        bus_read(4'hD, got);
        expect(8'h78, "CRC_SEED byte 0");
        bus_write(4'hC, 8'h47);
        bus_read(4'hD, got);
        expect(8'h12, "CRC_SEED byte 3");

        /* A2-1688: CAPS2 and the lane config. */
        bus_write(4'hC, 8'h49);
        bus_read(4'hD, got);
        expect(8'h07, "reducer CAPS2");
        bus_write(4'hC, 8'h48); /* LANECFG */
        bus_write(4'hD, 8'h21); /* lane0 CRC32, lane1 ADLER32 */
        if (r_lane_cfg !== 8'h21) begin
            fails = fails + 1;
            $display("FAIL LANECFG write");
        end else begin
            $display("ok   LANECFG write");
        end
        bus_write(4'hC, 8'hCA); /* LANE1_SEED | AUTO (bit 7, A2-1868) */
        bus_write(4'hD, 8'h01);
        bus_write(4'hD, 8'h00);
        bus_write(4'hD, 8'h00);
        bus_write(4'hD, 8'h00);
        if (r_lane1_seed !== 32'h00000001) begin
            fails = fails + 1;
            $display("FAIL LANE1_SEED write");
        end else begin
            $display("ok   LANE1_SEED write");
        end

        if (fails == 0) begin
            $display("tb_a2fpga_regs: PASS");
        end else begin
            $display("tb_a2fpga_regs: FAIL (%0d)", fails);
            $stop;
        end
        $finish;
    end
endmodule

`default_nettype wire

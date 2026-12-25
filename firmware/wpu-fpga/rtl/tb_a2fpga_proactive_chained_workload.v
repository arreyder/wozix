/*
 * tb_a2fpga_proactive_chained_workload.v -- A2-3703 RTL simulation for
 * the matched 512 B-block streaming workloads + bank/coherence stress.
 *
 * Positive (every window checkpointed against an independent oracle):
 *   16 KiB   = 32 x 512 B refills of the SAME $4000..$41FF destination
 *   64 KiB   = 128 x 512 B refills of the SAME destination
 *   16,447 B = 32 x 512 B + 63 B odd tail at the same destination
 * Each window gets a deterministic per-block pattern; CRC32, sum/xor/nl/
 * zero/hi reducers, 32-bit TOTAL, WRITTEN, EPOCH, DIRTY0 and LATCH are
 * verified after EVERY block, so the cumulative chain is bit-exact.
 *
 * Negative bank identity:
 *   - signalled BANK switch mid-block 5 and between a committed block 5
 *     and the next ARM_CONTINUE: ERR_BANK, VALID/LATCH clear, refusal
 *     while in the other bank, ERR_CONT after restoring the pinned bank,
 *     no stale/mixed digest;
 *   - unsignalled bank change cannot be observed by the 16-bit address
 *     tap; pinned explicitly as an unsupported-discipline hazard.
 *
 * Negative result coherence (64 KiB chain context, fault in block 5):
 *   hole/out-of-order, duplicate, post-commit overwrite and FIFO overflow
 *   all clear VALID/LATCH, set the sticky ERR/OVERFLOW code, refuse
 *   ARM_CONTINUE and recover cleanly on a fresh ARM.
 */
`timescale 1ns/1ps
`default_nettype none

module tb_a2fpga_proactive_chained_workload;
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
    wire [31:0] crc;
    wire [7:0]  status, errcode;
    wire [31:0] moved, hits, range, drops;
    wire [4:0]  fifo_len;
    wire [7:0]  gen_lat, id_lat;
    wire [15:0] base_live, len_live;
    wire [31:0] sum, nl_count, zero_count, hi_count, total;
    wire [7:0]  xor8;

    localparam [7:0] ST_ARMED = 8'h01;
    localparam [7:0] ST_VALID = 8'h02;
    localparam [7:0] ST_READY = 8'h04;
    localparam [7:0] ST_OVERFLOW = 8'h10;
    localparam [7:0] ST_STALE = 8'h20;
    localparam [7:0] ST_ERR   = 8'h80;
    localparam [7:0] ERR_NONE = 8'h00;
    localparam [7:0] ERR_SEQ  = 8'h04;
    localparam [7:0] ERR_OVER = 8'h05;
    localparam [7:0] ERR_BANK = 8'h06;
    localparam [7:0] ERR_FIFO = 8'h07;
    localparam [7:0] ERR_CONT = 8'h08;
    localparam [3:0] EXT_IDX  = 4'hC;
    localparam [3:0] EXT_DATA = 4'hD;
    localparam [6:0] R_CTRL   = 7'h03;
    localparam [6:0] R_ERRCODE = 7'h05;
    localparam [6:0] R_BASE_LO = 7'h06;
    localparam [6:0] R_BASE_HI = 7'h07;
    localparam [6:0] R_LEN_LO  = 7'h08;
    localparam [6:0] R_LEN_HI  = 7'h09;
    localparam [6:0] R_GEN     = 7'h0A;
    localparam [6:0] R_IDTAG   = 7'h0B;
    localparam [6:0] R_DIRTY0  = 7'h10;
    localparam [6:0] R_BANK    = 7'h47;
    localparam [6:0] R_WRITTEN0 = 7'h48;
    localparam [6:0] R_WRITTEN1 = 7'h49;
    localparam [6:0] R_LATCH   = 7'h4A;
    localparam [6:0] R_EPOCH   = 7'h4B;
    localparam [6:0] R_TOTAL0  = 7'h5D;
    localparam [6:0] R_CAPS2   = 7'h61;

    integer fails = 0;
    integer checks = 0;
    reg [7:0] b;
    reg [7:0] b2;
    reg [31:0] t32;
    reg [31:0] exp_state;
    reg [31:0] exp_sum;
    reg [7:0]  exp_xor;
    reg [31:0] exp_nl, exp_zero, exp_hi;
    integer i;
    integer blk;
    integer j;
    integer w;
    integer len;
    integer total_so_far;
    integer total_epoch = 0;
    reg [7:0] v;

    a2fpga_proactive dut (
        .clk(clk), .reset_n(reset_n), .sel(sel), .off(off), .we(we),
        .wdata(wdata), .rdata(rdata), .bus_we(bus_we), .bus_addr(bus_addr),
        .bus_wdata(bus_wdata), .snoop_adv(snoop_adv), .crc(crc),
        .status(status), .errcode(errcode), .moved(moved), .hits(hits),
        .range(range), .drops(drops), .fifo_len(fifo_len), .gen_lat(gen_lat),
        .id_lat(id_lat), .base_live(base_live), .len_live(len_live),
        .sum(sum), .xor8(xor8), .nl_count(nl_count), .zero_count(zero_count),
        .hi_count(hi_count), .total(total)
    );

    always #5 clk = ~clk;

    function [31:0] crc_step;
        input [31:0] st;
        input [7:0] vv;
        reg [31:0] s;
        integer k;
        begin
            s = st ^ {24'h0, vv};
            for (k = 0; k < 8; k = k + 1) begin
                s = s[0] ? ((s >> 1) ^ 32'hEDB88320) : (s >> 1);
            end
            crc_step = s;
        end
    endfunction

    task portw;
        input [7:0] idx;
        input [7:0] vv;
        begin
            @(negedge clk);
            sel = 1'b1; we = 1'b1; off = EXT_IDX; wdata = idx;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b1; we = 1'b1; off = EXT_DATA; wdata = vv;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b0; we = 1'b0;
        end
    endtask

    task portr;
        input [7:0] idx;
        output [7:0] vv;
        begin
            @(negedge clk);
            sel = 1'b1; we = 1'b1; off = EXT_IDX; wdata = idx;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b1; we = 1'b0; off = EXT_DATA;
            #1 vv = rdata;
            @(posedge clk);
            @(negedge clk);
            sel = 1'b0; we = 1'b0;
        end
    endtask

    task portr32;
        input [7:0] idx;
        output [31:0] vv;
        reg [7:0] t0, t1, t2, t3;
        begin
            portr(idx, t0);
            portr(idx + 8'd1, t1);
            portr(idx + 8'd2, t2);
            portr(idx + 8'd3, t3);
            vv = {t3, t2, t1, t0};
        end
    endtask

    task stage_window;
        input [15:0] base;
        input [15:0] wlen;
        begin
            portw(R_BASE_LO, base[7:0]);
            portw(R_BASE_HI, base[15:8]);
            portw(R_LEN_LO, wlen[7:0]);
            portw(R_LEN_HI, wlen[15:8]);
        end
    endtask

    task arm;
        input [15:0] base;
        input [15:0] wlen;
        input [7:0]  gen;
        input [7:0]  id;
        begin
            stage_window(base, wlen);
            portw(R_GEN, gen);
            portw(R_IDTAG, id);
            portw(R_CTRL, 8'h01);
        end
    endtask

    task send_cont;
        begin
            portw(R_CTRL, 8'h04);
        end
    endtask

    task cont;
        input [15:0] base;
        input [15:0] wlen;
        begin
            stage_window(base, wlen);
            send_cont;
        end
    endtask

    task busw;
        input [15:0] a;
        input [7:0]  d;
        begin
            @(negedge clk);
            bus_we = 1'b1; bus_addr = a; bus_wdata = d;
            @(posedge clk);
            @(negedge clk);
            bus_we = 1'b0;
        end
    endtask

    task busw_adv;
        input [15:0] a;
        input [7:0]  d;
        begin
            busw(a, d);
            @(negedge clk);
            snoop_adv = 1'b1;
            @(posedge clk);
            @(negedge clk);
            snoop_adv = 1'b0;
        end
    endtask

    task acc_oracle;
        input [7:0] vv;
        begin
            exp_state = crc_step(exp_state, vv);
            exp_sum = exp_sum + {24'd0, vv};
            exp_xor = exp_xor ^ vv;
            if (vv == 8'h0A) exp_nl = exp_nl + 32'd1;
            if (vv == 8'h00) exp_zero = exp_zero + 32'd1;
            if (vv[7]) exp_hi = exp_hi + 32'd1;
        end
    endtask

    task fail_msg;
        input [8*64-1:0] msg;
        begin
            fails = fails + 1;
            $display("chained-workload-rtl: FAIL %0s (status=%02x err=%02x)",
                     msg, status, errcode);
        end
    endtask

    task check_window;
        input [8*32-1:0] what;
        input integer want_total;
        input integer want_written;
        input integer want_epoch;
        input [7:0] want_dirty0;
        begin
            #1;
            checks = checks + 1;
            if ((status & (ST_ARMED | ST_VALID | ST_READY)) !==
                (ST_ARMED | ST_VALID | ST_READY)) begin
                fail_msg(what);
            end
            if (crc !== (exp_state ^ 32'hFFFFFFFF)) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s crc=%08x want=%08x",
                         what, crc, exp_state ^ 32'hFFFFFFFF);
            end
            if (sum !== exp_sum || xor8 !== exp_xor ||
                nl_count !== exp_nl || zero_count !== exp_zero ||
                hi_count !== exp_hi) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s reducers sum=%0d/%0d xor=%02x/%02x nl=%0d/%0d zero=%0d/%0d hi=%0d/%0d",
                         what, sum, exp_sum, xor8, exp_xor, nl_count, exp_nl,
                         zero_count, exp_zero, hi_count, exp_hi);
            end
            if (total !== want_total[31:0]) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s total=%0d want=%0d",
                         what, total, want_total);
            end
            portr32(R_TOTAL0, t32);
            if (t32 !== want_total[31:0]) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s TOTAL regs=%0d want=%0d",
                         what, t32, want_total);
            end
            portr(R_WRITTEN0, b);
            portr(R_WRITTEN1, b2);
            if ({b2, b} !== want_written[15:0]) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s WRITTEN=%0d want=%0d",
                         what, {b2, b}, want_written);
            end
            portr(R_EPOCH, b);
            if (b !== want_epoch[7:0]) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s EPOCH=%0d want=%0d",
                         what, b, want_epoch);
            end
            portr(R_DIRTY0, b);
            if (b !== want_dirty0) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s DIRTY0=%02x want=%02x",
                         what, b, want_dirty0);
            end
            portr(R_LATCH, b);
            if (b !== 8'h01) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s LATCH=%02x", what, b);
            end
        end
    endtask

    task check_imm_fault;
        input [8*32-1:0] what;
        input [7:0] want_err;
        input [7:0] want_bits;
        begin
            #1;
            checks = checks + 1;
            if ((status & ST_VALID) !== 8'h00 ||
                (status & ST_READY) !== 8'h00 ||
                (status & want_bits) === 8'h00 ||
                errcode !== want_err) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s immediate status=%02x err=%02x want_err=%02x",
                         what, status, errcode, want_err);
            end
            portr(R_LATCH, b);
            if (b !== 8'h00) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s fault LATCH=%02x",
                         what, b);
            end
        end
    endtask

    task expect_refused;
        input [8*32-1:0] what;
        input [7:0] want_err;
        begin
            send_cont;
            #1;
            checks = checks + 1;
            if ((status & ST_VALID) !== 8'h00 ||
                (status & ST_READY) !== 8'h00 ||
                (status & ST_ARMED) !== 8'h00 ||
                (status & ST_ERR) !== ST_ERR ||
                errcode !== want_err) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s cont status=%02x err=%02x want=%02x",
                         what, status, errcode, want_err);
            end
            portr(R_LATCH, b);
            if (b !== 8'h00) begin
                fails = fails + 1;
                $display("chained-workload-rtl: FAIL %0s cont LATCH=%02x",
                         what, b);
            end
        end
    endtask

    /* Run one full workload of whole 512 B windows plus optional odd tail,
     * checkpointing every window against the incremental oracle. */
    task run_workload;
        input [8*24-1:0] name;
        input integer full_blocks;
        input integer tail_len;
        integer ww;
        integer wlen;
        integer ltotal;
        integer wblk;
        integer jj;
        integer windows_count;
        reg [7:0] vv;
        begin
            exp_state = 32'hFFFFFFFF; exp_sum = 0; exp_xor = 0;
            exp_nl = 0; exp_zero = 0; exp_hi = 0;
            windows_count = full_blocks + (tail_len != 0 ? 1 : 0);
            ltotal = 0;
            for (ww = 0; ww < windows_count; ww = ww + 1) begin
                wlen = (ww < full_blocks) ? 512 : tail_len;
                wblk = ww;
                if (ww == 0) begin
                    arm(16'h4000, wlen[15:0], 8'h21, 8'hA5);
                end else begin
                    cont(16'h4000, wlen[15:0]);
                end
                total_epoch = total_epoch + 1;
                for (jj = 0; jj < wlen; jj = jj + 1) begin
                    vv = ((wblk * 11 + 3) + (jj * 37)) & 8'hFF;
                    busw_adv(16'h4000 + jj[15:0], vv);
                    acc_oracle(vv);
                end
                ltotal = ltotal + wlen;
                if (wlen == 512) begin
                    check_window(name, ltotal, wlen, total_epoch, 8'hFF);
                end else begin
                    check_window(name, ltotal, wlen, total_epoch, 8'h01);
                end
            end
            $display("chained-workload-rtl: %0s windows=%0d bytes=%0d crc=%08x total=%0d PASS",
                     name, windows_count, ltotal, crc, total);
        end
    endtask

    /* Clean prefix of 5 x 512 B blocks in a chain (blocks 0..4). */
    task clean_prefix5;
        integer bb;
        integer jj;
        reg [7:0] vv;
        begin
            exp_state = 32'hFFFFFFFF; exp_sum = 0; exp_xor = 0;
            exp_nl = 0; exp_zero = 0; exp_hi = 0;
            arm(16'h4000, 16'd512, 8'h31, 8'h5A);
            for (bb = 0; bb < 5; bb = bb + 1) begin
                if (bb != 0) begin
                    cont(16'h4000, 16'd512);
                end
                total_epoch = total_epoch + 1;
                for (jj = 0; jj < 512; jj = jj + 1) begin
                    vv = ((bb * 11 + 3) + (jj * 37)) & 8'hFF;
                    busw_adv(16'h4000 + jj[15:0], vv);
                    acc_oracle(vv);
                end
                check_window("prefix", (bb + 1) * 512, 512, total_epoch,
                             8'hFF);
            end
        end
    endtask

    task write_bytes;
        input integer from;
        input integer to;
        input integer block_idx;
        integer jj;
        reg [7:0] vv;
        begin
            for (jj = from; jj < to; jj = jj + 1) begin
                vv = ((block_idx * 11 + 3) + (jj * 37)) & 8'hFF;
                busw_adv(16'h4000 + jj[15:0], vv);
                acc_oracle(vv);
            end
        end
    endtask

    initial begin
        repeat (4) @(posedge clk);
        @(negedge clk); reset_n = 1'b1;

        portr(R_CAPS2, b);
        if (b !== 8'h01) begin
            fails = fails + 1;
            $display("chained-workload-rtl: FAIL CAPS2=%02x want 01", b);
        end

        /* Positive matched workloads */
        run_workload("chain-16k", 32, 0);
        run_workload("chain-64k", 128, 0);
        run_workload("chain-16447", 32, 63);

        /* Bank identity: mid-block 5 switch (chain context) */
        clean_prefix5();
        cont(16'h4000, 16'd512);
        total_epoch = total_epoch + 1;
        write_bytes(0, 100, 5);
        portw(R_BANK, 8'h01);
        check_imm_fault("bank-mid-block5", ERR_BANK, ST_STALE);
        write_bytes(100, 512, 5); /* ignored while invalidated */
        expect_refused("bank-mid-in-bank1", ERR_BANK);
        portw(R_BANK, 8'h00);
        expect_refused("bank-mid-restored", ERR_CONT);

        /* Bank identity: switch between committed block 5 and block 6 */
        clean_prefix5();
        portw(R_BANK, 8'h01);
        check_imm_fault("bank-between-blocks", ERR_BANK, ST_STALE);
        expect_refused("bank-between-in-bank1", ERR_BANK);
        portw(R_BANK, 8'h00);
        expect_refused("bank-between-restored", ERR_CONT);

        /* Coherence: hole inside block 5 */
        clean_prefix5();
        cont(16'h4000, 16'd512);
        total_epoch = total_epoch + 1;
        write_bytes(0, 3, 5);
        write_bytes(4, 5, 5); /* offsets 0..2 then 4: hole at 3 */
        check_imm_fault("hole", ERR_SEQ, ST_ERR);
        expect_refused("hole-cont", ERR_CONT);

        /* Coherence: duplicate write inside block 5 */
        clean_prefix5();
        cont(16'h4000, 16'd512);
        total_epoch = total_epoch + 1;
        write_bytes(0, 1, 5);
        busw_adv(16'h4000, 8'h99);
        check_imm_fault("duplicate", ERR_SEQ, ST_ERR);
        expect_refused("duplicate-cont", ERR_CONT);

        /* Coherence: post-commit overwrite after block 5 */
        clean_prefix5();
        cont(16'h4000, 16'd512);
        total_epoch = total_epoch + 1;
        write_bytes(0, 512, 5);
        busw_adv(16'h4000, 8'hEE);
        check_imm_fault("post-commit-overwrite", ERR_OVER, ST_ERR);
        expect_refused("post-commit-overwrite-cont", ERR_CONT);

        /* Coherence: FIFO overflow (no drain) inside block 5 */
        clean_prefix5();
        cont(16'h4000, 16'd512);
        total_epoch = total_epoch + 1;
        for (j = 0; j < 17; j = j + 1) begin
            v = ((5 * 11 + 3) + (j * 37)) & 8'hFF;
            busw(16'h4000 + j[15:0], v);
        end
        check_imm_fault("fifo-overflow", ERR_FIFO, ST_OVERFLOW);
        expect_refused("fifo-overflow-cont", ERR_CONT);

        /* Unsignalled bank change hazard (documented limitation):
         * the tap only sees 16-bit addresses; an Aux/RamWorks switch
         * that never writes BANK is accepted as the pinned bank. */
        exp_state = 32'hFFFFFFFF; exp_sum = 0; exp_xor = 0;
        exp_nl = 0; exp_zero = 0; exp_hi = 0;
        arm(16'h4000, 16'd4, 8'h40, 8'h00);
        total_epoch = total_epoch + 1;
        for (j = 0; j < 4; j = j + 1) begin
            v = 8'hA1 + j[7:0];
            busw_adv(16'h4000 + j[15:0], v);
            acc_oracle(v);
        end
        check_window("unsignalled-bank", 4, 4, total_epoch, 8'h01);

        /* Fresh ARM recovers cleanly after all faults. */
        exp_state = 32'hFFFFFFFF; exp_sum = 0; exp_xor = 0;
        exp_nl = 0; exp_zero = 0; exp_hi = 0;
        arm(16'h4000, 16'd64, 8'h55, 8'h00);
        total_epoch = total_epoch + 1;
        for (j = 0; j < 64; j = j + 1) begin
            v = ((9 * 11 + 3) + (j * 37)) & 8'hFF;
            busw_adv(16'h4000 + j[15:0], v);
            acc_oracle(v);
        end
        check_window("recovery", 64, 64, total_epoch, 8'h01);
        portr(R_ERRCODE, b);
        if (b !== ERR_NONE) begin
            fails = fails + 1;
            $display("chained-workload-rtl: FAIL recovery errcode=%02x", b);
        end

        if (fails == 0) begin
            $display("chained-workload-rtl: PASS (%0d window checks)", checks);
        end else begin
            $display("chained-workload-rtl: FAIL (%0d)", fails);
            $fatal(1);
        end
        $finish;
    end
endmodule
`default_nettype wire

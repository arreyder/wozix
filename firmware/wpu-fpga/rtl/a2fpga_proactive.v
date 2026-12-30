/*
 * a2fpga_proactive.v -- A2FPGA proactive bus-observed accelerator RTL
 * (GitHub #19 Phase 2, A2-1868).
 *
 * Synthesizable Verilog-2001 for the passive engine whose executable
 * contract is firmware/wpu-fpga/src/a2fpga_proactive.c: it snoops
 * observed 65C02 writes into an armed window and maintains a streaming
 * IEEE CRC32 plus a 256-bit (64 B granularity) dirty bitmap, with the
 * fail-closed GEN/IDTAG/BASE/LEN contract.
 *
 * Zero bus-mastering.  The module has no DMA request/acknowledge, no
 * softswitch outputs and no path that writes RAM: the only inputs are
 * the clock/reset, the card-window register accesses ($C0CC-$C0CF) and
 * the passive bus observation (bus_we/addr/wdata).  RAM is never
 * written; the snoop is strictly additive.
 *
 * Pacing.  The C model drains one queued observation per a2f_pro_cycle()
 * call, so the RTL exposes `snoop_adv` as the snoop pipeline's clock
 * enable: one pulse pops exactly one FIFO entry.  In a real integration
 * this is the pipeline's own advance/backpressure signal; the cosim
 * testbench pulses it exactly where the C sequence called
 * a2f_pro_cycle(), which makes the two implementations cycle-exact.
 *
 * Register semantics are those of include/a2fpga_proactive.h (indexed
 * side-port with EXT_IDX bit 7 auto-increment; sticky faults clear only
 * on ARM; counters wrap like the C uint32_t fields).
 */
`default_nettype none

module a2fpga_proactive #(
    parameter [7:0] ID   = 8'h50,
    parameter [7:0] VER  = 8'h10,
    parameter [7:0] CAPS = 8'hFF, /* CRC|DIRTY|TAGS|FIFO|SEED|SEQ|MULTIREDUCE|LINE_INDEX */
    parameter [15:0] MAX_LEN = 16'h4000,
    parameter [4:0] FIFO_DEPTH = 5'd16
) (
    input  wire         clk,
    input  wire         reset_n,

    /* slot-4 window access ($C0C0-$C0CF); only off 0x0C/0x0D/0x0E used */
    input  wire         sel,
    input  wire [3:0]   off,
    input  wire         we,
    input  wire [7:0]   wdata,
    output reg  [7:0]   rdata,

    /* passive bus observation (never drives) */
    input  wire         bus_we,
    input  wire [15:0]  bus_addr,
    input  wire [7:0]   bus_wdata,
    input  wire         snoop_adv,

    /* direct observability (cosim + integration) */
    output wire [31:0]  crc,
    output wire [7:0]   status,
    output wire [7:0]   errcode,
    output wire [31:0]  moved,
    output wire [31:0]  hits,
    output wire [31:0]  range,
    output wire [31:0]  drops,
    output wire [4:0]   fifo_len,
    output wire [7:0]   gen_lat,
    output wire [7:0]   id_lat,
    output wire [15:0]  base_live,
    output wire [15:0]  len_live,
    /* A2-3586 multi-reducer accumulators (same drain step as CRC) */
    output wire [31:0]  sum,
    output wire [7:0]   xor8,
    output wire [31:0]  nl_count,
    output wire [31:0]  zero_count,
    output wire [31:0]  hi_count,
    /* A2-3689 cumulative chain byte count (TOTAL0..3) */
    output wire [31:0]  total
);

    /* STATUS bits */
    localparam [7:0] ST_ARMED    = 8'h01;
    localparam [7:0] ST_VALID    = 8'h02;
    localparam [7:0] ST_READY    = 8'h04;
    localparam [7:0] ST_BUSY     = 8'h08;
    localparam [7:0] ST_OVERFLOW = 8'h10;
    localparam [7:0] ST_STALE    = 8'h20;
    localparam [7:0] ST_BADID    = 8'h40;
    localparam [7:0] ST_ERR      = 8'h80;

    /* ERRCODE values */
    localparam [7:0] ERR_NONE  = 8'h00;
    localparam [7:0] ERR_LEN   = 8'h01;
    localparam [7:0] ERR_RANGE = 8'h02;
    localparam [7:0] ERR_MOVED = 8'h03;
    localparam [7:0] ERR_SEQ   = 8'h04; /* A2-1911 */
    localparam [7:0] ERR_OVER  = 8'h05; /* A2-1911 */
    localparam [7:0] ERR_BANK  = 8'h06; /* A2-1911 */
    localparam [7:0] ERR_FIFO  = 8'h07; /* A2-1917 */
    localparam [7:0] ERR_CONT  = 8'h08; /* A2-3689 continuation refused */
    localparam [7:0] BANK_UNKNOWN = 8'hFF;

    /* side-port nibble offsets */
    localparam [3:0] EXT_IDX  = 4'hC;
    localparam [3:0] EXT_DATA = 4'hD;

    /* register indices */
    localparam [6:0] R_ID       = 7'h00;
    localparam [6:0] R_VER      = 7'h01;
    localparam [6:0] R_CAPS     = 7'h02;
    localparam [6:0] R_CTRL     = 7'h03;
    localparam [6:0] R_STATUS   = 7'h04;
    localparam [6:0] R_ERRCODE  = 7'h05;
    localparam [6:0] R_BASE_LO  = 7'h06;
    localparam [6:0] R_BASE_HI  = 7'h07;
    localparam [6:0] R_LEN_LO   = 7'h08;
    localparam [6:0] R_LEN_HI   = 7'h09;
    localparam [6:0] R_GEN      = 7'h0A;
    localparam [6:0] R_IDTAG    = 7'h0B;
    localparam [6:0] R_CRC0     = 7'h0C;
    localparam [6:0] R_CRC3     = 7'h0F;
    localparam [6:0] R_DIRTY0   = 7'h10;
    localparam [6:0] R_DIRTY31  = 7'h2F;
    localparam [6:0] R_MOVED0   = 7'h30;
    localparam [6:0] R_MOVED3   = 7'h33;
    localparam [6:0] R_DROPS0   = 7'h34;
    localparam [6:0] R_DROPS3   = 7'h37;
    localparam [6:0] R_RANGE0   = 7'h38;
    localparam [6:0] R_RANGE3   = 7'h3B;
    localparam [6:0] R_SEED0    = 7'h3C;
    localparam [6:0] R_SEED1    = 7'h3D;
    localparam [6:0] R_SEED2    = 7'h3E;
    localparam [6:0] R_SEED3    = 7'h3F;
    localparam [6:0] R_GEN_LAT  = 7'h40;
    localparam [6:0] R_ID_LAT   = 7'h41;
    localparam [6:0] R_FIFO     = 7'h42;
    localparam [6:0] R_HITS0    = 7'h43;
    localparam [6:0] R_HITS3    = 7'h46;
    localparam [6:0] R_BANK     = 7'h47;
    localparam [6:0] R_WRITTEN0 = 7'h48;
    localparam [6:0] R_WRITTEN1 = 7'h49;
    localparam [6:0] R_LATCH    = 7'h4A;
    localparam [6:0] R_EPOCH    = 7'h4B;
    localparam [6:0] R_SUM0     = 7'h4C;
    localparam [6:0] R_SUM3     = 7'h4F;
    localparam [6:0] R_XOR      = 7'h50;
    localparam [6:0] R_NL0      = 7'h51;
    localparam [6:0] R_NL3      = 7'h54;
    localparam [6:0] R_ZERO0    = 7'h55;
    localparam [6:0] R_ZERO3    = 7'h58;
    localparam [6:0] R_HI0      = 7'h59;
    localparam [6:0] R_HI3      = 7'h5C;
    localparam [6:0] R_TOTAL0   = 7'h5D;
    localparam [6:0] R_TOTAL1   = 7'h5E;
    localparam [6:0] R_TOTAL2   = 7'h5F;
    localparam [6:0] R_TOTAL3   = 7'h60;
    localparam [6:0] R_CAPS2    = 7'h61;
    localparam [6:0] R_LINE_CAPS = 7'h62;
    localparam [6:0] R_LINE_FLAGS = 7'h63;
    localparam [6:0] R_LINE_COUNT = 7'h64;
    localparam [6:0] R_LINE_LO0 = 7'h65;
    localparam [6:0] R_LINE_LO15 = 7'h74;
    localparam [6:0] R_LINE_HI0 = 7'h75;
    localparam [6:0] R_LINE_HI1 = 7'h76;
    localparam [7:0] LINE_CAPS = 8'h41; /* version 1, log2(cap)=4 */

    /* register file */
    reg  [7:0]  base_lo, base_hi, len_lo, len_hi;
    reg  [15:0] base_lat, len_lat; /* window latched at ARM (C p->base/len) */
    reg  [15:0] limit_lat;         /* base_lat + len_lat, latched at ARM */
    reg  [7:0]  gen_r, idtag_r, gen_lat_r, id_lat_r;
    reg  [7:0]  status_r, errcode_r;
    reg  [7:0]  reg_idx;
    reg  [31:0] seed_r, crc_state;
    reg  [7:0]  dirty_b [0:31];   /* 256-bit dirty bitmap, byte-addressable */

    /* A2-1911 sequential publication contract */
    reg  [15:0] wr_cnt_r;   /* accepted sequential bytes */
    reg  [15:0] exp_addr_r; /* next expected address (base + wr_cnt) */
    reg         latched_r;  /* 1 = the publication is complete/frozen */
    reg  [7:0]  bank_r;     /* live bank identity (BANK register) */
    reg  [7:0]  bank_lat_r; /* bank identity latched at ARM */
    reg  [7:0]  epoch_r;    /* successful ARM count (A2-1917) */

    /* snoop FIFO: {addr, data} x 16 */
    reg  [15:0] fifo_addr [0:FIFO_DEPTH-1];
    reg  [7:0]  fifo_data [0:FIFO_DEPTH-1];
    reg  [3:0]  fifo_head;
    reg  [4:0]  fifo_count;

    /* counters (wrap like the C uint32_t fields) */
    reg  [31:0] moved_r, hits_r, range_r, drops_r;
    reg  [31:0] sum_r, nl_r, zero_r, hi_r;
    reg  [7:0]  xor_r;
    reg  [31:0] total_r; /* A2-3689 cumulative chain bytes */

    /* gh#52 speculative newline-offset index.  The 16 low bytes are a
     * small synchronous-read memory kept on the block-RAM mapping hint
     * for the fit budget: synth_gowin reports one Gowin BSRAM primitive
     * (DPX9B/SDPB).  The read port is plain synchronous and the
     * write-through collision bypass is registered separately, so the
     * memory maps cleanly in both the standalone and combined tops;
     * line_lo_q is prefetched for the next reg_idx value so the
     * combinational port read shape is unchanged. */
    (* ram_style = "block" *) reg [7:0] line_lo_mem [0:15];
    reg  [7:0]  line_lo_mem_q;
    reg         line_lo_bypass;
    reg  [7:0]  line_lo_bypass_data;
    wire [7:0]  line_lo_q;
    reg  [3:0]  line_hi_start_r; /* first entry with offset >= 256 */
    reg         line_hi_seen_r;
    reg  [4:0]  line_count_r;
    reg         line_overflow_r;
    reg         line_unsupported_r;
    reg         line_complete_r;

    integer k;

    /* ------------------------------------------------------------------ */
    /* Derived views                                                      */
    /* ------------------------------------------------------------------ */

    wire [15:0] base_w = {base_hi, base_lo};
    wire [15:0] len_w  = {len_hi, len_lo};
    wire        armed  = status_r[0];
    wire        valid  = status_r[1];
    wire        bank_ok = (bank_r == bank_lat_r);
    /* Shared ARM/ARM_CONTINUE window validation: 0 ok, 1 ERR_LEN,
     * 2 ERR_RANGE.  Also shares the base+len adder with limit_lat. */
    wire [16:0] base_plus_len = {1'b0, base_w} + {1'b0, len_w};
    /* base_plus_len > 17'h0C000 is equivalent to the small slice/OR test
     * below, which keeps the window comparator off the carry-chain
     * critical path without ballooning the standalone LUT budget. */
    /* base_plus_len > 17'h0C000 is equivalent to bit16 OR (bits 15:14
     * both set with any lower bit set); the flat form cuts one comparator
     * level off the ARM window-validation path. */
    wire [1:0]  win_err =
        ((len_w == 16'd0) || (len_w > MAX_LEN)) ? 2'd1 :
        ((base_w < 16'h0200) ||
         base_plus_len[16] ||
         (base_plus_len[15] && base_plus_len[14] &&
          (|base_plus_len[13:0]))) ? 2'd2 :
        2'd0;
    /* A2-3689: only a cleanly committed, fully drained publication is a
     * continuation source; base/len staging is allowed while true and
     * GEN/IDTAG/BANK changes still fault. */
    wire        clean_latched = armed && valid && latched_r &&
                    (errcode_r == ERR_NONE) &&
                    ((status_r & (ST_OVERFLOW | ST_STALE |
                                  ST_BADID | ST_ERR)) == 8'h00) &&
                    (fifo_count == 5'd0) &&
                    (wr_cnt_r == len_lat);

    assign status  = (status_r & ~(ST_READY | ST_BUSY)) |
                     ((valid && (fifo_count == 5'd0) && latched_r)
                          ? ST_READY : 8'h00) |
                     ((valid && (fifo_count != 5'd0)) ? ST_BUSY : 8'h00);
    assign errcode = errcode_r;
    assign moved   = moved_r;
    assign hits    = hits_r;
    assign range   = range_r;
    assign drops   = drops_r;
    assign fifo_len = fifo_count;
    assign gen_lat = gen_lat_r;
    assign id_lat  = id_lat_r;
    assign base_live = base_lat;
    assign len_live  = len_lat;
    assign sum = sum_r;
    assign xor8 = xor_r;
    assign nl_count = nl_r;
    assign zero_count = zero_r;
    assign hi_count = hi_r;
    assign total = total_r;

    /* IEEE 802.3 reflected CRC32, one byte per snoop advance */
    /* verilator lint_off BLKSEQ */
    function [31:0] crc_byte;
        input [31:0] st;
        input [7:0]  b;
        reg   [31:0] s;
        integer      i;
        begin
            s = st ^ {24'h000000, b};
            for (i = 0; i < 8; i = i + 1) begin
                s = s[0] ? ((s >> 1) ^ 32'hEDB88320) : (s >> 1);
            end
            crc_byte = s;
        end
    endfunction
    /* verilator lint_on BLKSEQ */

    assign crc = crc_state ^ 32'hFFFFFFFF;
    /* The frozen snapshot IS the digest: post-commit writes are rejected
     * (crc_state cannot move) and any fault clears latched_r/VALID. */
    wire [31:0] crc_rd = crc_state ^ 32'hFFFFFFFF;

    /* ------------------------------------------------------------------ */
    /* Bus observation (combinational decisions)                          */
    /* ------------------------------------------------------------------ */

    /* A2-4213 timing: store the base-relative offset at enqueue so the
     * dequeue/line-index path no longer carries a 16-bit subtract after
     * the 16:1 fifo_addr read. base_lat is constant while the FIFO is
     * live (ARM/ARM_CONTINUE clear fifo_count/head), so the offset is
     * identical to the previous dequeue-time subtract. */
    /* A2-1902 timing: two PARALLEL 16-bit compares against the latched
     * limits instead of a chained subtract+compare.  do_arm guarantees
     * base_lat + len_lat <= 0xC000, so `addr < base+len` is exactly the
     * C model's `(addr - base) < len` for addr >= base.
     * A2-1911: only the next expected address of a bank-pinned,
     * incomplete publication may enter the queue. */
    wire in_win   = armed && valid && (bus_addr >= base_lat) &&
                    (bus_addr < limit_lat);
    wire in_window = in_win && bank_ok;
    wire expected = (bus_addr == exp_addr_r);
    wire seq_ok   = bus_we && in_window && (wr_cnt_r != len_lat) && expected;
    wire enq_ok   = seq_ok && (fifo_count != FIFO_DEPTH);
    wire drop_ev  = seq_ok && (fifo_count == FIFO_DEPTH);
    wire seq_ev   = bus_we && in_window && (wr_cnt_r != len_lat) && !expected;
    wire over_ev  = bus_we && in_window && (wr_cnt_r == len_lat);
    wire range_ev = bus_we && armed && valid && bank_ok && !in_win;
    wire deq      = snoop_adv && (fifo_count != 5'd0);
    wire [15:0] drain_off = fifo_addr[fifo_head];

    wire [3:0]  tail = fifo_head + fifo_count[3:0];
    /* A2-1902 timing: the drain-time block index is registered and the
     * dirty bit is written one cycle later, so the 16-bit subtract does
     * not sit in front of the dirty-bitmap decoder.  The C model's
     * final state is unchanged once the pipeline has drained. */
    reg         dirty_we_r;
    /* verilator lint_off UNUSEDSIGNAL */
    reg  [15:0] dirty_off_r;  /* only [13:6] index the dirty bitmap */
    /* verilator lint_on UNUSEDSIGNAL */

    /* ------------------------------------------------------------------ */
    /* Tasks: ARM and sticky faults (same as the C pro_arm/pro_sticky_fault)    */
    /* ------------------------------------------------------------------ */

    task clear_line_index;
        begin
            line_count_r <= 5'd0;
            line_hi_start_r <= 4'd0;
            line_hi_seen_r <= 1'b0;
            line_overflow_r <= 1'b0;
            line_unsupported_r <= 1'b0;
            line_complete_r <= 1'b0;
        end
    endtask

    task do_fault_stale;
        begin
            status_r  <= (status_r | ST_STALE) & ~ST_VALID;
            errcode_r <= ERR_MOVED;
            latched_r <= 1'b0;
            clear_line_index;
        end
    endtask

    task do_fault_badid;
        begin
            status_r  <= (status_r | ST_BADID) & ~ST_VALID;
            errcode_r <= ERR_MOVED;
            latched_r <= 1'b0;
            clear_line_index;
        end
    endtask

    /* A2-1911 sequence faults (sticky ST_ERR + errcode, latch dropped) */
    task do_fault_seq;
        begin
            status_r  <= (status_r | ST_ERR) & ~ST_VALID;
            errcode_r <= ERR_SEQ;
            latched_r <= 1'b0;
            clear_line_index;
        end
    endtask

    task do_fault_over;
        begin
            status_r  <= (status_r | ST_ERR) & ~ST_VALID;
            errcode_r <= ERR_OVER;
            latched_r <= 1'b0;
            clear_line_index;
        end
    endtask

    /* A bank identity change is a "the world moved" fault: the engine
     * cannot verify a RamWorks/Aux bank from a 16-bit address. */
    task do_fault_bank;
        begin
            status_r  <= (status_r | ST_STALE) & ~ST_VALID;
            errcode_r <= ERR_BANK;
            latched_r <= 1'b0;
            clear_line_index;
        end
    endtask

    task do_arm;
        begin
            clear_line_index;
            if (win_err == 2'd1) begin
                status_r  <= ST_ERR;
                errcode_r <= ERR_LEN;
                latched_r <= 1'b0;
                wr_cnt_r  <= 16'd0;
            end else if (win_err == 2'd2) begin
                status_r  <= ST_ERR;
                errcode_r <= ERR_RANGE;
                latched_r <= 1'b0;
                wr_cnt_r  <= 16'd0;
            end else if (bank_r == BANK_UNKNOWN) begin
                status_r  <= ST_ERR;
                errcode_r <= ERR_BANK;
                latched_r <= 1'b0;
                wr_cnt_r  <= 16'd0;
            end else begin
                gen_lat_r  <= gen_r;
                id_lat_r   <= idtag_r;
                bank_lat_r <= bank_r;
                base_lat   <= {base_hi, base_lo};
                len_lat    <= {len_hi, len_lo};
                limit_lat  <= base_plus_len[15:0];
                crc_state  <= seed_r;
                sum_r <= 32'd0;
                xor_r <= 8'd0;
                nl_r <= 32'd0;
                zero_r <= 32'd0;
                hi_r <= 32'd0;
                exp_addr_r <= {base_hi, base_lo};
                latched_r  <= 1'b0;
                wr_cnt_r   <= 16'd0;
                epoch_r    <= epoch_r + 8'd1;
                for (k = 0; k < 32; k = k + 1) begin
                    dirty_b[k] <= 8'h00;
                end
                fifo_head  <= 4'd0;
                fifo_count <= 5'd0;
                moved_r    <= 32'd0;
                hits_r     <= 32'd0;
                range_r    <= 32'd0;
                drops_r    <= 32'd0;
                total_r    <= 32'd0;
                status_r   <= ST_ARMED | ST_VALID;
                errcode_r  <= ERR_NONE;
                line_unsupported_r <= (len_w > 16'd512);
            end
        end
    endtask

    /* A2-3689: chained continuation.  Only a clean committed window
     * (VALID=1, LATCH=1, no fault, matching BANK/IDTAG) may continue;
     * crc_state/sum/xor/nl/zero/hi/total carry forward, per-window state
     * restarts at offset 0 and EPOCH increments. */
    /* Local fail/err temporaries use blocking assignment (Verilator
     * BLKSEQ suppressed for this task; Yosys synthesizes them as a
     * compact mux, while hoisting them to module wires bloated LUTs). */
    /* verilator lint_off BLKSEQ */
    task do_arm_continue;
        reg       fail;
        reg       fail_badid;
        reg [7:0] fail_err;
        begin
            clear_line_index;
            fail       = 1'b0;
            fail_badid = 1'b0;
            fail_err   = ERR_CONT;
            if ((bank_r != bank_lat_r) || (bank_r == BANK_UNKNOWN)) begin
                fail     = 1'b1;
                fail_err = ERR_BANK;
            end else if (idtag_r != id_lat_r) begin
                fail       = 1'b1;
                fail_badid = 1'b1;
            end else if (!clean_latched) begin
                fail = 1'b1;
            end else if (win_err == 2'd1) begin
                fail     = 1'b1;
                fail_err = ERR_LEN;
            end else if (win_err == 2'd2) begin
                fail     = 1'b1;
                fail_err = ERR_RANGE;
            end
            if (fail) begin
                status_r <= (status_r & (ST_OVERFLOW | ST_STALE |
                                         ST_BADID)) | ST_ERR |
                            (fail_badid ? ST_BADID : 8'h00);
                errcode_r <= fail_err;
                latched_r <= 1'b0;
                wr_cnt_r  <= 16'd0;
                fifo_head <= 4'd0;
                fifo_count <= 5'd0;
            end else begin
                gen_lat_r  <= gen_r;
                id_lat_r   <= idtag_r;
                bank_lat_r <= bank_r;
                base_lat   <= base_w;
                len_lat    <= len_w;
                limit_lat  <= base_plus_len[15:0];
                exp_addr_r <= base_w;
                latched_r  <= 1'b0;
                wr_cnt_r   <= 16'd0;
                epoch_r    <= epoch_r + 8'd1;
                for (k = 0; k < 32; k = k + 1) begin
                    dirty_b[k] <= 8'h00;
                end
                fifo_head  <= 4'd0;
                fifo_count <= 5'd0;
                moved_r    <= 32'd0;
                hits_r     <= 32'd0;
                range_r    <= 32'd0;
                drops_r    <= 32'd0;
                status_r   <= ST_ARMED | ST_VALID;
                errcode_r  <= ERR_NONE;
                line_unsupported_r <= (len_w > 16'd512);
            end
        end
    endtask
    /* verilator lint_on BLKSEQ */

    task do_reg_write;
        input [6:0] idx;
        input [7:0] v;
        begin
            case (idx)
                R_CTRL: begin
                    if (v[0]) begin
                        do_arm;
                    end else if (v[2]) begin
                        do_arm_continue;
                    end else if (v[1]) begin
                        status_r   <= status_r & ~ST_ARMED;
                        fifo_head  <= 4'd0;
                        fifo_count <= 5'd0;
                        clear_line_index;
                    end
                end
                R_BASE_LO: begin
                    base_lo <= v;
                    if (armed && (v != base_lo) && !clean_latched) do_fault_stale;
                end
                R_BASE_HI: begin
                    base_hi <= v;
                    if (armed && (v != base_hi) && !clean_latched) do_fault_stale;
                end
                R_LEN_LO: begin
                    len_lo <= v;
                    if (armed && (v != len_lo) && !clean_latched) do_fault_stale;
                end
                R_LEN_HI: begin
                    len_hi <= v;
                    if (armed && (v != len_hi) && !clean_latched) do_fault_stale;
                end
                R_GEN: begin
                    gen_r <= v;
                    if (armed && (v != gen_lat_r)) do_fault_stale;
                end
                R_IDTAG: begin
                    idtag_r <= v;
                    if (armed && (v != id_lat_r)) do_fault_badid;
                end
                R_BANK: begin
                    bank_r <= v;
                    if (armed && (v != bank_lat_r)) do_fault_bank;
                end
                R_SEED0: begin
                    seed_r[7:0] <= v;
                    if (armed) do_fault_stale;
                end
                R_SEED1: begin
                    seed_r[15:8] <= v;
                    if (armed) do_fault_stale;
                end
                R_SEED2: begin
                    seed_r[23:16] <= v;
                    if (armed) do_fault_stale;
                end
                R_SEED3: begin
                    seed_r[31:24] <= v;
                    if (armed) do_fault_stale;
                end
                default: begin
                    /* RO or unused: ignored */
                end
            endcase
        end
    endtask

    /* ------------------------------------------------------------------ */
    /* Sequential core                                                    */
    /* ------------------------------------------------------------------ */

    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            base_lo <= 8'h00;
            base_hi <= 8'h00;
            base_lat <= 16'h0000;
            len_lat  <= 16'h0000;
            limit_lat <= 16'h0000;
            len_lo  <= 8'h00;
            len_hi  <= 8'h00;
            gen_r   <= 8'h00;
            idtag_r <= 8'h00;
            gen_lat_r <= 8'h00;
            id_lat_r  <= 8'h00;
            bank_r    <= 8'h00;
            bank_lat_r <= 8'h00;
            wr_cnt_r  <= 16'd0;
            exp_addr_r <= 16'd0;
            latched_r <= 1'b0;
            epoch_r   <= 8'h00;
            status_r  <= 8'h00;
            errcode_r <= ERR_NONE;
            reg_idx   <= 8'h00;
            seed_r    <= 32'hFFFFFFFF;
            crc_state <= 32'hFFFFFFFF;
            for (k = 0; k < 32; k = k + 1) begin
                dirty_b[k] <= 8'h00;
            end
            fifo_head <= 4'd0;
            fifo_count <= 5'd0;
            moved_r <= 32'd0;
            sum_r <= 32'd0;
            xor_r <= 8'd0;
            nl_r <= 32'd0;
            zero_r <= 32'd0;
            hi_r <= 32'd0;
            total_r <= 32'd0;
            hits_r  <= 32'd0;
            range_r <= 32'd0;
            drops_r <= 32'd0;
            dirty_we_r <= 1'b0;
            dirty_off_r <= 16'h0000;
            line_hi_start_r <= 4'd0;
            line_hi_seen_r <= 1'b0;
            line_count_r <= 5'd0;
            line_overflow_r <= 1'b0;
            line_unsupported_r <= 1'b0;
            line_complete_r <= 1'b0;
            for (k = 0; k < FIFO_DEPTH; k = k + 1) begin
                fifo_addr[k] <= 16'h0000;
                fifo_data[k] <= 8'h00;
            end
        end else begin
            /* snoop pipeline: pop one queued observation */
            if (deq) begin
                crc_state <= crc_byte(crc_state, fifo_data[fifo_head]);
                sum_r <= sum_r + {24'd0, fifo_data[fifo_head]};
                xor_r <= xor_r ^ fifo_data[fifo_head];
                if (fifo_data[fifo_head] == 8'h0A) begin
                    nl_r <= nl_r + 32'd1;
                    if (!line_unsupported_r && !line_overflow_r) begin
                        if (line_count_r < 5'd16) begin
                            if (drain_off[8] && !line_hi_seen_r) begin
                                line_hi_start_r <= line_count_r[3:0];
                                line_hi_seen_r <= 1'b1;
                            end
                            line_count_r <= line_count_r + 5'd1;
                        end else begin
                            line_overflow_r <= 1'b1;
                        end
                    end
                end
                if (fifo_data[fifo_head] == 8'h00) zero_r <= zero_r + 32'd1;
                if (fifo_data[fifo_head][7]) hi_r <= hi_r + 32'd1;
                dirty_off_r <= drain_off;
                dirty_we_r  <= 1'b1;
                fifo_head <= fifo_head + 4'd1;
                moved_r   <= moved_r + 32'd1;
                total_r   <= total_r + 32'd1;
                /* A2-1911: the last queued byte of a complete, valid
                 * publication latches the committed digest. */
                if (valid && (wr_cnt_r == len_lat) &&
                    (fifo_count == 5'd1)) begin
                    latched_r <= 1'b1;
                    line_complete_r <= !line_unsupported_r &&
                        !line_overflow_r &&
                        !((fifo_data[fifo_head] == 8'h0A) &&
                          (line_count_r >= 5'd16));
                end
            end else begin
                dirty_we_r <= 1'b0;
            end
            /* dirty-bitmap stage 2: block index < 256 (offset < 0x4000) */
            if (dirty_we_r && (dirty_off_r[15:14] == 2'b00)) begin
                dirty_b[dirty_off_r[13:9]] <= dirty_b[dirty_off_r[13:9]] |
                                              (8'h01 << dirty_off_r[8:6]);
            end
            /* observed write: enqueue or fail closed */
            if (enq_ok) begin
                fifo_addr[tail] <= bus_addr - base_lat;
                fifo_data[tail] <= bus_wdata;
                hits_r   <= hits_r + 32'd1;
                wr_cnt_r <= wr_cnt_r + 16'd1;
                exp_addr_r <= exp_addr_r + 16'd1;
            end
            if (seq_ev) begin
                do_fault_seq;
            end
            if (over_ev) begin
                do_fault_over;
            end
            if (range_ev) begin
                range_r <= range_r + 32'd1;
            end
            if (drop_ev) begin
                drops_r  <= drops_r + 32'd1;
                status_r <= (status_r | ST_OVERFLOW) & ~ST_VALID;
                errcode_r <= ERR_FIFO;
                latched_r <= 1'b0;
                clear_line_index;
            end
            if (deq && enq_ok) begin
                fifo_count <= fifo_count;
            end else if (deq) begin
                fifo_count <= fifo_count - 5'd1;
            end else if (enq_ok) begin
                fifo_count <= fifo_count + 5'd1;
            end

            /* card-window register access */
            if (sel && (off == EXT_IDX) && we) begin
                reg_idx <= wdata;
            end else if (sel && (off == EXT_DATA)) begin
                if (we) begin
                    do_reg_write(reg_idx[6:0], wdata);
                end
                if (reg_idx[7]) begin
                    reg_idx <= {reg_idx[7], reg_idx[6:0] + 7'd1};
                end
            end
        end
    end

    /* ------------------------------------------------------------------ */
    /* Register read mux (combinational)                                  */
    /* ------------------------------------------------------------------ */

    /* Next reg_idx value: IDX write, DATA auto-increment, or hold.  Used
     * to prefetch the block-RAM entry one edge before it is read. */
    wire [6:0] reg_idx_next7 =
        (sel && (off == EXT_IDX) && we) ? wdata[6:0] :
        (sel && (off == EXT_DATA) && reg_idx[7]) ?
            (reg_idx[6:0] + 7'd1) : reg_idx[6:0];
    /* verilator lint_off UNUSEDSIGNAL */
    wire [6:0] line_lo_sel_next = reg_idx_next7 - R_LINE_LO0;
    wire [3:0] line_lo_raddr = line_lo_sel_next[3:0];
    /* verilator lint_on UNUSEDSIGNAL */
    wire [15:0] line_hi_bits;
    genvar lgi;
    /* verilator lint_off CMPCONST */
    generate
        for (lgi = 0; lgi < 16; lgi = lgi + 1) begin : g_line_hi
            localparam [3:0] GI4 = lgi;
            localparam [4:0] GI5 = lgi;
            assign line_hi_bits[lgi] = line_hi_seen_r &&
                                       (line_hi_start_r <= GI4) &&
                                       (line_count_r > GI5);
        end
    endgenerate
    /* verilator lint_on CMPCONST */
    wire line_capture = deq && (fifo_data[fifo_head] == 8'h0A) &&
                        !line_unsupported_r && !line_overflow_r &&
                        (line_count_r < 5'd16);

    /* gh#52 index low-byte store: single clock, no reset, on a Gowin
     * BSRAM primitive.  The read port is a plain registered synchronous
     * read (no soft write-through mux inside the memory process), which
     * maps cleanly in both the standalone and combined coproc tops.  A
     * registered collision/bypass path preserves the original
     * write-through result when a commit edge targets the entry being
     * prefetched, so a concurrent query never observes stale RAM
     * contents. */
    always @(posedge clk) begin
        if (line_capture) begin
            line_lo_mem[line_count_r[3:0]] <= drain_off[7:0];
        end
        line_lo_mem_q <= line_lo_mem[line_lo_raddr];
    end

    always @(posedge clk) begin
        line_lo_bypass <= line_capture &&
                          (line_lo_raddr == line_count_r[3:0]);
        line_lo_bypass_data <= drain_off[7:0];
    end

    assign line_lo_q = line_lo_bypass ? line_lo_bypass_data
                                      : line_lo_mem_q;

    always @* begin
        rdata = 8'h00;
        case (reg_idx[6:0])
            R_ID: rdata = ID;
            R_VER: rdata = VER;
            R_CAPS: rdata = CAPS;
            R_STATUS: rdata = status;
            R_ERRCODE: rdata = errcode_r;
            R_BASE_LO: rdata = base_lo;
            R_BASE_HI: rdata = base_hi;
            R_LEN_LO: rdata = len_lo;
            R_LEN_HI: rdata = len_hi;
            R_GEN: rdata = gen_r;
            R_IDTAG: rdata = idtag_r;
            R_CRC0: rdata = crc_rd[7:0];
            7'h0D: rdata = crc_rd[15:8];
            7'h0E: rdata = crc_rd[23:16];
            R_CRC3: rdata = crc_rd[31:24];
            R_DIRTY0: rdata = dirty_b[0];
            7'h11: rdata = dirty_b[1];
            7'h12: rdata = dirty_b[2];
            7'h13: rdata = dirty_b[3];
            7'h14: rdata = dirty_b[4];
            7'h15: rdata = dirty_b[5];
            7'h16: rdata = dirty_b[6];
            7'h17: rdata = dirty_b[7];
            7'h18: rdata = dirty_b[8];
            7'h19: rdata = dirty_b[9];
            7'h1A: rdata = dirty_b[10];
            7'h1B: rdata = dirty_b[11];
            7'h1C: rdata = dirty_b[12];
            7'h1D: rdata = dirty_b[13];
            7'h1E: rdata = dirty_b[14];
            7'h1F: rdata = dirty_b[15];
            7'h20: rdata = dirty_b[16];
            7'h21: rdata = dirty_b[17];
            7'h22: rdata = dirty_b[18];
            7'h23: rdata = dirty_b[19];
            7'h24: rdata = dirty_b[20];
            7'h25: rdata = dirty_b[21];
            7'h26: rdata = dirty_b[22];
            7'h27: rdata = dirty_b[23];
            7'h28: rdata = dirty_b[24];
            7'h29: rdata = dirty_b[25];
            7'h2A: rdata = dirty_b[26];
            7'h2B: rdata = dirty_b[27];
            7'h2C: rdata = dirty_b[28];
            7'h2D: rdata = dirty_b[29];
            7'h2E: rdata = dirty_b[30];
            R_DIRTY31: rdata = dirty_b[31];
            R_MOVED0: rdata = moved[7:0];
            7'h31: rdata = moved[15:8];
            7'h32: rdata = moved[23:16];
            R_MOVED3: rdata = moved[31:24];
            R_DROPS0: rdata = drops[7:0];
            7'h35: rdata = drops[15:8];
            7'h36: rdata = drops[23:16];
            R_DROPS3: rdata = drops[31:24];
            R_RANGE0: rdata = range[7:0];
            7'h39: rdata = range[15:8];
            7'h3A: rdata = range[23:16];
            R_RANGE3: rdata = range[31:24];
            R_SEED0: rdata = seed_r[7:0];
            R_SEED1: rdata = seed_r[15:8];
            R_SEED2: rdata = seed_r[23:16];
            R_SEED3: rdata = seed_r[31:24];
            R_GEN_LAT: rdata = gen_lat_r;
            R_ID_LAT: rdata = id_lat_r;
            R_FIFO: rdata = {3'b000, fifo_count};
            R_HITS0: rdata = hits[7:0];
            7'h44: rdata = hits[15:8];
            7'h45: rdata = hits[23:16];
            R_HITS3: rdata = hits[31:24];
            R_BANK: rdata = bank_r;
            R_WRITTEN0: rdata = wr_cnt_r[7:0];
            R_WRITTEN1: rdata = wr_cnt_r[15:8];
            R_LATCH: rdata = {7'b0, latched_r};
            R_EPOCH: rdata = epoch_r;
            R_SUM0: rdata = sum[7:0];
            7'h4D: rdata = sum[15:8];
            7'h4E: rdata = sum[23:16];
            R_SUM3: rdata = sum[31:24];
            R_XOR: rdata = xor_r;
            R_NL0: rdata = nl_count[7:0];
            7'h52: rdata = nl_count[15:8];
            7'h53: rdata = nl_count[23:16];
            R_NL3: rdata = nl_count[31:24];
            R_ZERO0: rdata = zero_count[7:0];
            7'h56: rdata = zero_count[15:8];
            7'h57: rdata = zero_count[23:16];
            R_ZERO3: rdata = zero_count[31:24];
            R_HI0: rdata = hi_count[7:0];
            7'h5A: rdata = hi_count[15:8];
            7'h5B: rdata = hi_count[23:16];
            R_HI3: rdata = hi_count[31:24];
            R_TOTAL0: rdata = total_r[7:0];
            R_TOTAL1: rdata = total_r[15:8];
            R_TOTAL2: rdata = total_r[23:16];
            R_TOTAL3: rdata = total_r[31:24];
            R_CAPS2: rdata = 8'h01;
            R_LINE_CAPS: rdata = LINE_CAPS;
            R_LINE_FLAGS: rdata = {5'b00000, line_complete_r,
                                         line_unsupported_r, line_overflow_r};
            R_LINE_COUNT: rdata = line_complete_r ? {3'b000, line_count_r} : 8'h00;
            R_LINE_LO0: rdata = (line_complete_r && (line_count_r > 5'd0)) ? line_lo_q : 8'h00;
            7'h66: rdata = (line_complete_r && (line_count_r > 5'd1)) ? line_lo_q : 8'h00;
            7'h67: rdata = (line_complete_r && (line_count_r > 5'd2)) ? line_lo_q : 8'h00;
            7'h68: rdata = (line_complete_r && (line_count_r > 5'd3)) ? line_lo_q : 8'h00;
            7'h69: rdata = (line_complete_r && (line_count_r > 5'd4)) ? line_lo_q : 8'h00;
            7'h6A: rdata = (line_complete_r && (line_count_r > 5'd5)) ? line_lo_q : 8'h00;
            7'h6B: rdata = (line_complete_r && (line_count_r > 5'd6)) ? line_lo_q : 8'h00;
            7'h6C: rdata = (line_complete_r && (line_count_r > 5'd7)) ? line_lo_q : 8'h00;
            7'h6D: rdata = (line_complete_r && (line_count_r > 5'd8)) ? line_lo_q : 8'h00;
            7'h6E: rdata = (line_complete_r && (line_count_r > 5'd9)) ? line_lo_q : 8'h00;
            7'h6F: rdata = (line_complete_r && (line_count_r > 5'd10)) ? line_lo_q : 8'h00;
            7'h70: rdata = (line_complete_r && (line_count_r > 5'd11)) ? line_lo_q : 8'h00;
            7'h71: rdata = (line_complete_r && (line_count_r > 5'd12)) ? line_lo_q : 8'h00;
            7'h72: rdata = (line_complete_r && (line_count_r > 5'd13)) ? line_lo_q : 8'h00;
            7'h73: rdata = (line_complete_r && (line_count_r > 5'd14)) ? line_lo_q : 8'h00;
            R_LINE_LO15: rdata = (line_complete_r && (line_count_r > 5'd15)) ? line_lo_q : 8'h00;
            R_LINE_HI0: rdata = line_complete_r ? line_hi_bits[7:0] : 8'h00;
            R_LINE_HI1: rdata = line_complete_r ? line_hi_bits[15:8] : 8'h00;
            default: rdata = 8'h00;
        endcase
    end
    /* ------------------------------------------------------------------ */
    /* Simulation-only assertions (A2FPGA_SIM)                            */
    /* ------------------------------------------------------------------ */

`ifdef A2FPGA_SIM
    always @(posedge clk) begin
        if (reset_n) begin
            if (fifo_count > FIFO_DEPTH) begin
                $display("a2fpga_proactive: FIFO overrun (%0d)", fifo_count);
                $stop;
            end
            if (enq_ok && drop_ev) begin
                $display("a2fpga_proactive: enqueue and drop simultaneously");
                $stop;
            end
            /* VALID without ARMED is legal: DISARM freezes the result. */
        end
    end
`endif

endmodule
`default_nettype wire

/*
 * a2fpga_regs.v — A2FPGA slot-4 register file & bus interface (skeleton).
 *
 * Synthesis-oriented Verilog-2001 for the $C0C0-$C0CF window that hosts
 * the A2-1652 bulk-I/O engine and, behind its reserved bytes, the
 * A2-1656 streaming-reducer side-port. This module owns the exact
 * register/decode/refusal contract; the engine datapaths hang off the
 * handshake ports below (see rtl/README.md).
 *
 * Invariants encoded here (the "machine-checked contract"):
 *   - the window is 16 bytes; every write while BUSY is ignored except
 *     CTRL.ABORT / IRQ_ACK;
 *   - START with an LC operand without LC_EN, or with a bank-2 live
 *     state, raises ERR_LC *before* the engine sees a start strobe
 *     (no partial output);
 *   - the engine-facing save registers capture RDRAMRD/RD80STORE at
 *     START so the restore path can only put back what was there;
 *   - the reducer side-port is index/auto-increment based; EXT_IDX reads
 *     the "52" signature on a card that has the reducer.
 *
 * `A2FPGA_SIM` enables the assertion block used by rtl/tb_a2fpga_regs.v.
 */
`default_nettype none

module a2fpga_regs #(
    parameter [7:0] BULK_ID = 8'hB1,
    parameter [7:0] BULK_VER = 8'h10,
    parameter [7:0] BULK_CAPS = 8'h7F,
    parameter [7:0] RDC_ID = 8'h52,
    parameter [7:0] RDC_VER = 8'h10,
    parameter [7:0] RDC_CAPS = 8'hFF,
    parameter [7:0] RDC_CAPS2 = 8'h07
) (
    input  wire        clk,
    input  wire        reset_n,
    /* slot-4 window access ($C0C0-$C0CF) */
    input  wire        sel,
    input  wire [3:0]  off,
    input  wire        we,
    input  wire [7:0]  wdata,
    output reg  [7:0]  rdata,

    /* bulkio engine handshake */
    input  wire        b_busy,
    input  wire        b_done,
    input  wire [7:0]  b_errcode,
    input  wire [15:0] b_moved,
    input  wire        b_clamp,
    input  wire        b_ovl,
    input  wire        b_aborted,
    input  wire        b_irq,
    output reg         b_start,
    output reg         b_abort,
    output reg         b_lc_refused, /* ERR_LC decided before any strobe */
    output reg  [4:0]  b_ctrl,     /* START ABORT IRQ_EN LC_EN OVL_SAFE */
    output reg  [7:0]  b_mode,
    output reg  [15:0] b_src,
    output reg  [15:0] b_dst,
    output reg  [15:0] b_len,
    output reg  [7:0]  b_pat,
    output reg  [7:0]  b_row,
    output reg  [7:0]  b_stride,

    /* softswitch state visible to the module (invariant capture) */
    input  wire        rdramrd_live,
    input  wire        store80_live,
    input  wire        lc_bank2_live,
    output reg         saved_ramrd,
    output reg         saved_store80,

    /* reducer side-port handshake */
    input  wire        r_busy,
    input  wire        r_done,
    input  wire [7:0]  r_errcode,
    input  wire [15:0] r_moved,
    input  wire        r_clamp,
    input  wire        r_aborted,
    input  wire        r_irq,
    output reg         r_start,
    output reg         r_abort,
    output reg         r_lc_refused,
    output reg  [4:0]  r_ctrl,     /* START ABORT IRQ_EN LC_EN SRC_AUX */
    output reg  [7:0]  r_op,
    output reg  [7:0]  r_lanes,
    output reg  [15:0] r_src,
    output reg  [15:0] r_len,
    output reg  [7:0]  r_patlen,
    output reg  [31:0] r_pat,
    output reg  [31:0] r_mask,
    output reg  [7:0]  r_lane_sel,
    output reg  [7:0]  r_hist_idx,
    output reg  [31:0] r_crc_seed,  /* A2-1683: CRC-32 running state */
    output reg  [7:0]  r_lane_cfg,  /* A2-1688: lane 0/1 modes */
    output reg  [31:0] r_lane1_seed,

    /* reducer readbacks (selected lane for the per-lane group) */
    input  wire [31:0] r_total_sum,
    input  wire [7:0]  r_total_min,
    input  wire [7:0]  r_total_max,
    input  wire [31:0] r_total_minidx,
    input  wire [31:0] r_total_maxidx,
    input  wire [31:0] r_total_match,
    input  wire [31:0] r_lane_sum,
    input  wire [7:0]  r_lane_min,
    input  wire [7:0]  r_lane_max,
    input  wire [31:0] r_lane_minidx,
    input  wire [31:0] r_lane_maxidx,
    input  wire [31:0] r_lane_match,
    input  wire [31:0] r_lane_hash,
    input  wire [31:0] r_lane1_hash,
    input  wire [15:0] r_hist_bin
);
    /* ---------------- bulkio register file ---------------- */
    reg [7:0] status;

    /* indexed reducer port */
    reg [7:0] ext_idx;
    reg       ext_auto;

    /* ------------------------------------------------------------ */
    /* Window decode: off 0x00-0x0B bulkio, 0x0C-0x0F reducer port   */
    /* ------------------------------------------------------------ */
    wire bulk_sel = sel && (off <= 4'hB);
    wire ext_sel  = sel && (off >= 4'hC);

    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            b_ctrl   <= 5'b0;
            b_mode   <= 8'b0;
            b_src    <= 16'b0;
            b_dst    <= 16'b0;
            b_len    <= 16'b0;
            b_pat    <= 8'b0;
            b_row    <= 8'b0;
            b_stride <= 8'b0;
            b_start  <= 1'b0;
            b_abort  <= 1'b0;
            status   <= 8'b0;
            ext_idx  <= 8'b0;
            ext_auto <= 1'b0;
            r_ctrl   <= 5'b0;
            r_op     <= 8'b0;
            r_lanes  <= 8'b0;
            r_src    <= 16'b0;
            r_len    <= 16'b0;
            r_patlen <= 8'b0;
            r_pat    <= 32'b0;
            r_mask   <= 32'hFFFFFFFF;
            r_lane_sel <= 8'b0;
            r_hist_idx <= 8'b0;
            r_crc_seed <= 32'hFFFFFFFF; /* fresh digest */
            r_lane_cfg <= 8'b0;
            r_lane1_seed <= 32'hFFFFFFFF;
            r_start  <= 1'b0;
            r_abort  <= 1'b0;
            saved_ramrd   <= 1'b0;
            saved_store80 <= 1'b0;
        end else begin
            b_start <= 1'b0; /* strobes are one cycle */
            r_start <= 1'b0;
            b_lc_refused <= 1'b0;
            r_lc_refused <= 1'b0;

            /* STATUS mirrors the engine plus latched IRQ. */
            status <= {2'b0, b_aborted, b_irq, b_ovl, b_clamp,
                       b_errcode != 8'h0, b_done, b_busy};

            if (bulk_sel && we) begin
                case (off)
                4'h0: begin /* CTRL */
                    /* while BUSY only ABORT is accepted */
                    if (!b_busy) begin
                        b_ctrl <= wdata[4:0];
                        if (wdata[0]) begin /* START */
                            /* An LC operand (MODE SRC_LC/DST_LC) without
                             * LC_EN, or with bank 2 live, is refused
                             * before the engine sees a strobe. */
                            if ((b_mode[4] || b_mode[5]) &&
                                (!wdata[3] || lc_bank2_live)) begin
                                b_ctrl <= 5'b0;
                                b_lc_refused <= 1'b1;
                            end else begin
                                saved_ramrd   <= rdramrd_live;
                                saved_store80 <= store80_live;
                                b_start <= 1'b1;
                            end
                        end
                    end else if (wdata[1]) begin
                        b_abort <= 1'b1;
                    end
                end
                4'h1: if (!b_busy) b_src[7:0]  <= wdata;
                4'h2: if (!b_busy) b_src[15:8] <= wdata;
                4'h3: if (!b_busy) b_dst[7:0]  <= wdata;
                4'h4: if (!b_busy) b_dst[15:8] <= wdata;
                4'h5: if (!b_busy) b_len[7:0]  <= wdata;
                4'h6: if (!b_busy) b_len[15:8] <= wdata;
                4'h7: if (!b_busy) b_pat <= wdata;
                4'h8: if (!b_busy) b_mode <= wdata;
                4'h9: if (!b_busy) b_row <= wdata;
                4'hA: if (!b_busy) b_stride <= wdata;
                4'hB: ; /* IRQ_ACK: handled by the engine's IRQ latch */
                default: ;
                endcase
            end else if (ext_sel && we) begin
                if (off == 4'hC) begin
                    ext_idx  <= wdata[6:0];
                    ext_auto <= wdata[7];
                end else if (off == 4'hD) begin
                    /* indexed write into the reducer descriptor */
                    if (!r_busy || ext_idx == 8'h03) begin
                        case (ext_idx)
                        8'h03: begin
                            r_ctrl <= wdata[4:0];
                            if (wdata[0]) begin
                                /* CTRL.LC_EN declares the LC operand; a
                                 * live bank 2 is refused before START. */
                                if (wdata[3] && lc_bank2_live) begin
                                    r_ctrl <= 5'b0;
                                    r_lc_refused <= 1'b1;
                                end else begin
                                    saved_ramrd <= rdramrd_live;
                                    saved_store80 <= store80_live;
                                    r_start <= 1'b1;
                                end
                            end
                        end
                        8'h06: r_op     <= wdata;
                        8'h07: r_lanes  <= wdata;
                        8'h08: r_src[7:0]  <= wdata;
                        8'h09: r_src[15:8] <= wdata;
                        8'h0A: r_len[7:0]  <= wdata;
                        8'h0B: r_len[15:8] <= wdata;
                        8'h0C: r_patlen <= wdata;
                        8'h0D: r_pat[7:0]   <= wdata;
                        8'h0E: r_pat[15:8]  <= wdata;
                        8'h0F: r_pat[23:16] <= wdata;
                        8'h10: r_pat[31:24] <= wdata;
                        8'h11: r_mask[7:0]   <= wdata;
                        8'h12: r_mask[15:8]  <= wdata;
                        8'h13: r_mask[23:16] <= wdata;
                        8'h14: r_mask[31:24] <= wdata;
                        8'h15: r_lane_sel <= wdata[1:0];
                        8'h18: r_hist_idx <= wdata;
                        8'h44: r_crc_seed[7:0]   <= wdata;
                        8'h45: r_crc_seed[15:8]  <= wdata;
                        8'h46: r_crc_seed[23:16] <= wdata;
                        8'h47: r_crc_seed[31:24] <= wdata;
                        8'h48: r_lane_cfg <= wdata;
                        8'h4A: r_lane1_seed[7:0]   <= wdata;
                        8'h4B: r_lane1_seed[15:8]  <= wdata;
                        8'h4C: r_lane1_seed[23:16] <= wdata;
                        8'h4D: r_lane1_seed[31:24] <= wdata;
                        default: ;
                        endcase
                    end
                    if (ext_auto) ext_idx <= ext_idx + 8'd1;
                end
            end
        end
    end

    /* ---------------- read muxes ---------------- */
    reg [7:0] bulk_rdata;
    always @(*) begin
        case (off)
        4'h0: bulk_rdata = {2'b0, b_aborted, b_irq, b_ovl, b_clamp,
                            b_errcode != 8'h0, b_done, b_busy};
        4'h1: bulk_rdata = BULK_ID;
        4'h2: bulk_rdata = BULK_VER;
        4'h3: bulk_rdata = BULK_CAPS;
        4'h4: bulk_rdata = b_moved[7:0];
        4'h5: bulk_rdata = b_moved[15:8];
        4'h6: bulk_rdata = b_errcode;
        4'h8: bulk_rdata = b_mode;
        4'h9: bulk_rdata = b_row;
        4'hA: bulk_rdata = b_stride;
        default: bulk_rdata = 8'h00;
        endcase
    end

    wire [7:0] ridx = ext_idx;
    reg [7:0] ext_rdata;
    always @(*) begin
        case (ridx)
        8'h00: ext_rdata = RDC_ID;
        8'h01: ext_rdata = RDC_VER;
        8'h02: ext_rdata = RDC_CAPS;
        8'h49: ext_rdata = RDC_CAPS2;
        8'h04: ext_rdata = {2'b0, r_aborted, r_irq, 1'b0, r_clamp,
                            r_errcode != 8'h0, r_done, r_busy};
        8'h05: ext_rdata = r_errcode;
        8'h08: ext_rdata = r_src[7:0];
        8'h09: ext_rdata = r_src[15:8];
        8'h0A: ext_rdata = r_len[7:0];
        8'h0B: ext_rdata = r_len[15:8];
        8'h16: ext_rdata = r_moved[7:0];
        8'h17: ext_rdata = r_moved[15:8];
        /* 0x44..0x47: CRC_SEED (RW, little-endian) */
        8'h44, 8'h45, 8'h46, 8'h47: ext_rdata = r_crc_seed >> (8*(ridx-8'h44));
        8'h4A, 8'h4B, 8'h4C, 8'h4D: ext_rdata = r_lane1_seed >> (8*(ridx-8'h4A));
        8'h4E, 8'h4F, 8'h50, 8'h51: ext_rdata = r_lane1_hash >> (8*(ridx-8'h4E));
        8'h19: ext_rdata = r_hist_bin[7:0];
        8'h1A: ext_rdata = r_hist_bin[15:8];
        /* 32-bit readbacks, little-endian over consecutive indices */
        8'h1B, 8'h1C, 8'h1D, 8'h1E: ext_rdata = r_lane_sum >> (8*(ridx-8'h1B));
        8'h1F: ext_rdata = r_lane_min;
        8'h20: ext_rdata = r_lane_max;
        8'h21, 8'h22, 8'h23, 8'h24: ext_rdata = r_lane_minidx >> (8*(ridx-8'h21));
        8'h25, 8'h26, 8'h27, 8'h28: ext_rdata = r_lane_maxidx >> (8*(ridx-8'h25));
        8'h29, 8'h2A, 8'h2B, 8'h2C: ext_rdata = r_lane_match >> (8*(ridx-8'h29));
        8'h2D, 8'h2E, 8'h2F, 8'h30: ext_rdata = r_lane_hash >> (8*(ridx-8'h2D));
        8'h31, 8'h32, 8'h33, 8'h34: ext_rdata = r_total_sum >> (8*(ridx-8'h31));
        8'h35: ext_rdata = r_total_min;
        8'h36: ext_rdata = r_total_max;
        8'h37, 8'h38, 8'h39, 8'h3A: ext_rdata = r_total_minidx >> (8*(ridx-8'h37));
        8'h3B, 8'h3C, 8'h3D, 8'h3E: ext_rdata = r_total_maxidx >> (8*(ridx-8'h3B));
        8'h3F, 8'h40, 8'h41, 8'h42: ext_rdata = r_total_match >> (8*(ridx-8'h3F));
        default: ext_rdata = 8'h00;
        endcase
    end

    always @(*) begin
        if (sel && !we) begin
            if (off <= 4'hB) begin
                rdata = bulk_rdata;
            end else if (off == 4'hC) begin
                rdata = RDC_ID; /* EXT_IDX signature */
            end else if (off == 4'hD) begin
                rdata = ext_rdata;
            end else if (off == 4'hE) begin
                rdata = {2'b0, r_aborted, r_irq, 1'b0, r_clamp,
                         r_errcode != 8'h0, r_done, r_busy};
            end else begin
                rdata = 8'h00;
            end
        end else begin
            rdata = 8'h00;
        end
    end

`ifdef A2FPGA_SIM
    /* Hostile-state invariant: when the engine reports done, the restore
     * targets must equal the values captured at START. The testbench
     * mirrors the engine's restore onto these inputs. */
    reg rdramrd_restored, store80_restored;
    always @(posedge clk) begin
        if (b_done && rdramrd_restored !== saved_ramrd) begin
            $display("FAIL: RDRAMRD restored %b, saved %b", rdramrd_restored,
                     saved_ramrd);
            $stop;
        end
        if (b_done && store80_restored !== saved_store80) begin
            $display("FAIL: 80STORE restored %b, saved %b", store80_restored,
                     saved_store80);
            $stop;
        end
    end
`endif

endmodule

`default_nettype wire

/*
 * tb_a2n20v2_coproc_shim.sv — A2-4182 stub-interface timing simulation for
 * a2n20v2_coproc_shim.sv (Verilator --binary --timing).
 *
 * Proves the 65C02 Apple //e late-phase sampling contract:
 *  - Slot-4 register writes latch at phi0_negedge (valid late-phase data),
 *    never at phi0_posedge (stale Phase-1 data).
 *  - Slot-4 read responses launch at phi0_posedge and hold through phi0.
 *  - Passive bus snoop (.a2_sample) strobes only at phi0_negedge: a
 *    posedge-only cycle captures nothing; a negedge sample captures the
 *    valid address/data record.
 *  - a2fpga_hdmi_overlay ENABLE_RASTER=0 is a 0-cycle combinational bypass.
 *
 * NON-DEPLOYABLE-PROBE (host simulation only; never synthesized/flashed).
 */
`default_nettype none

module tb_a2n20v2_coproc_shim;
    reg clk = 1'b0;
    /* verilator lint_off BLKSEQ */
    always #9 clk = ~clk;   /* 54 MHz clk_logic_w (nominal period 18.5 ns) */
    /* verilator lint_on BLKSEQ */

    reg reset_n = 1'b0;

    a2bus_if a2bus_if();
    slot_if  slot_if();

    reg  [9:0] hdmi_x = 10'd0;
    reg  [9:0] hdmi_y = 10'd0;
    reg        video_active_i = 1'b1;
    reg  [7:0] video_r_i = 8'h12;
    reg  [7:0] video_g_i = 8'h34;
    reg  [7:0] video_b_i = 8'h56;

    wire       video_active_o;
    wire [7:0] video_r_o;
    wire [7:0] video_g_o;
    wire [7:0] video_b_o;
    wire [7:0] rdata_o;
    wire       rd_en_o;
    reg        mb_irq_n_i = 1'b1;
    wire       mb_irq_n_o;

    a2n20v2_coproc_shim #(
        .RING_AW(9),
        .ENABLE_RASTER(1),
        .SRC_W(128),
        .SRC_H(120)
    ) dut (
        .clk_logic_w(clk),
        .reset_n(reset_n),
        .a2bus_if(a2bus_if),
        .slot_if(slot_if),
        .hdmi_x(hdmi_x),
        .hdmi_y(hdmi_y),
        .video_active_i(video_active_i),
        .video_r_i(video_r_i),
        .video_g_i(video_g_i),
        .video_b_i(video_b_i),
        .video_active_o(video_active_o),
        .video_r_o(video_r_o),
        .video_g_o(video_g_o),
        .video_b_o(video_b_o),
        .rdata_o(rdata_o),
        .rd_en_o(rd_en_o),
        .mb_irq_n_i(mb_irq_n_i),
        .mb_irq_n_o(mb_irq_n_o)
    );

    /* Compile-time bypass overlay: must be a 0-cycle combinational path. */
    reg        byp_active_i = 1'b1;
    reg  [7:0] byp_r_i = 8'h5A;
    reg  [7:0] byp_g_i = 8'hA5;
    reg  [7:0] byp_b_i = 8'h3C;
    wire       byp_active_o;
    wire [7:0] byp_r_o;
    wire [7:0] byp_g_o;
    wire [7:0] byp_b_o;

    a2fpga_hdmi_overlay #(
        .ENABLE_RASTER(0),
        .SRC_W(128),
        .SRC_H(120)
    ) u_bypass (
        .clk(clk),
        .hdmi_x(hdmi_x),
        .hdmi_y(hdmi_y),
        .scan_x(),
        .scan_y(),
        .scan_vblank(),
        .raster_active(1'b1),
        .raster_pixel(1'b1),
        .raster_color(4'hF),
        .video_active_i(byp_active_i),
        .video_r_i(byp_r_i),
        .video_g_i(byp_g_i),
        .video_b_i(byp_b_i),
        .video_active_o(byp_active_o),
        .video_r_o(byp_r_o),
        .video_g_o(byp_g_o),
        .video_b_o(byp_b_o)
    );

    integer fails = 0;

    task automatic check(input logic cond, input string msg);
        begin
            if (!cond) begin
                fails = fails + 1;
                $display("FAIL: %0s", msg);
            end
        end
    endtask

    task automatic bus_idle;
        begin
            a2bus_if.system_reset_n = 1'b1;
            a2bus_if.phi0 = 1'b0;
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.phi0_negedge = 1'b0;
            a2bus_if.rw_n = 1'b1;
            a2bus_if.addr = 16'h0000;
            a2bus_if.data = 8'h00;
            slot_if.slot = 3'd4;
            slot_if.card_id = 8'd2;
            slot_if.config_select_n = 1'b1;
            slot_if.dev_select_n = 1'b1;
        end
    endtask

    task automatic bus_select(input [15:0] a, input logic read_n);
        begin
            slot_if.slot = 3'd4;
            slot_if.card_id = 8'd2;
            slot_if.config_select_n = 1'b1;
            slot_if.dev_select_n = 1'b0;
            a2bus_if.addr = a;
            a2bus_if.rw_n = read_n;
        end
    endtask

    /* Write: stale data at phi0_posedge; valid data + strobe at phi0_negedge. */
    task automatic bus_write(input [15:0] a, input [7:0] stale_d,
                             input [7:0] valid_d);
        begin
            @(negedge clk);
            bus_select(a, 1'b0);
            a2bus_if.phi0 = 1'b0;
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.phi0_negedge = 1'b0;
            a2bus_if.data = stale_d;
            @(negedge clk);
            a2bus_if.phi0 = 1'b1;
            a2bus_if.phi0_posedge = 1'b1;   /* Phase-1 stale data edge */
            a2bus_if.data = stale_d;
            @(negedge clk);
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.data = valid_d;        /* late-phase stable data */
            a2bus_if.phi0_negedge = 1'b1;   /* late-phase write strobe */
            @(negedge clk);
            a2bus_if.phi0_negedge = 1'b0;
            bus_idle();
            @(negedge clk);
        end
    endtask

    /* Read: launch response at phi0_posedge, sample while phi0 is high. */
    task automatic bus_read(input [15:0] a, output [7:0] d, output logic oe);
        begin
            @(negedge clk);
            bus_select(a, 1'b1);
            a2bus_if.phi0 = 1'b0;
            a2bus_if.phi0_posedge = 1'b0;
            a2bus_if.phi0_negedge = 1'b0;
            @(negedge clk);
            a2bus_if.phi0 = 1'b1;
            a2bus_if.phi0_posedge = 1'b1;
            @(negedge clk);
            a2bus_if.phi0_posedge = 1'b0;
            d = rdata_o;
            oe = rd_en_o;
            @(negedge clk);
            bus_idle();
            @(negedge clk);
        end
    endtask

    task automatic tap_count(input [7:0] expect_count, input string what);
        reg [7:0] d;
        logic oe;
        begin
            /* bank 0 */
            bus_write(16'hC0CF, 8'h02, 8'h00);
            /* IDX = 0 (count low virtual byte) */
            bus_write(16'hC0CE, 8'hFF, 8'h00);
            bus_read(16'hC0CF, d, oe);
            check(oe === 1'b1, {what, ": tap count read must answer"});
            check(d === expect_count,
                  {what, ": tap count mismatch"});
        end
    endtask

    reg [7:0] d;
    logic oe;
    reg [7:0] drain_bytes [0:7];
    integer i;

    initial begin
        bus_idle();
        reset_n = 1'b0;
        repeat (3) @(posedge clk);
        reset_n = 1'b1;
        repeat (3) @(posedge clk);
        @(negedge clk);
        check(video_active_o === video_active_i &&
              video_r_o === video_r_i && video_g_o === video_g_i &&
              video_b_o === video_b_i,
              "shim base video passthrough with runtime overlay disabled");

        /* ---- 0-cycle combinational bypass (checked before clocks advance) */
        #1;
        check(byp_active_o === byp_active_i &&
              byp_r_o === byp_r_i && byp_g_o === byp_g_i &&
              byp_b_o === byp_b_i,
              "bypass overlay must be combinational");
        byp_r_i = 8'hC3;
        byp_g_i = 8'h3E;
        byp_b_i = 8'h71;
        byp_active_i = 1'b0;
        #1;
        check(byp_active_o === 1'b0 &&
              byp_r_o === 8'hC3 && byp_g_o === 8'h3E &&
              byp_b_o === 8'h71,
              "bypass overlay must follow inputs with zero clock latency");
        byp_active_i = 1'b1;
        byp_r_i = 8'h5A; byp_g_i = 8'hA5; byp_b_i = 8'h3C;

        /* ---- read/write Phase-1 vs late-phase timing via bank select ---- */
        /* Write bank=2 with stale=0 at posedge, valid=2 at negedge.  A shim
         * sampling writes on phi0_posedge would latch bank=0 (tap ID 0x54). */
        bus_write(16'hC0CF, 8'h00, 8'h02);
        bus_read(16'hC0C2, d, oe);
        check(oe === 1'b1, "bank2 ID read must answer");
        check(d === 8'h52, "bank2 write must use phi0_negedge data (ID 0x52)");

        /* Write bank=0 back using the same late-phase contract. */
        bus_write(16'hC0CF, 8'h02, 8'h00);
        bus_read(16'hC0C2, d, oe);
        check(oe === 1'b1 && d === 8'h54, "bank0 selection via negedge write");

        /* ---- tap ARM via Slot-4 MMIO + passive snoop strobe contract ---- */
        /* Filter to non-IOSEL cycles so the tap's own Slot-4 setup/write
         * cycles ($C0C0-$C0CF have IOSEL=1) never enter the ring while the
         * raw 0x2000 bus snoop passes. */
        bus_write(16'hC0C8, 8'h00, 8'h10); /* REQ_MASK = IOSEL */
        bus_write(16'hC0C9, 8'h00, 8'h00); /* REQ_VALUE = 0 (non-IOSEL) */
        bus_write(16'hC0C0, 8'h00, 8'h01); /* CTRL = ARM (bank 0) */
        repeat (4) @(posedge clk);
        bus_read(16'hC0C1, d, oe);
        check(oe === 1'b1 && d[0] === 1'b1, "tap must be armed");
        tap_count(8'h00, "after ARM clear");

        /* Posedge-only bus snoop (no phi0_negedge strobe): tap must NOT
         * capture.  Old shim used a2_sample=phi0_posedge and would capture. */
        @(negedge clk);
        slot_if.slot = 3'd4;
        slot_if.card_id = 8'd2;
        slot_if.config_select_n = 1'b1;
        slot_if.dev_select_n = 1'b1; /* raw bus snoop, no card sel */
        a2bus_if.addr = 16'h2000;
        a2bus_if.rw_n = 1'b0;
        a2bus_if.data = 8'hA5;
        a2bus_if.phi0 = 1'b1;
        a2bus_if.phi0_posedge = 1'b1;
        a2bus_if.phi0_negedge = 1'b0;
        @(negedge clk);
        a2bus_if.phi0_posedge = 1'b0;
        a2bus_if.phi0 = 1'b0;
        repeat (2) @(negedge clk);
        bus_idle();
        tap_count(8'h00, "posedge-only snoop");

        /* Negedge-only snoop: tap captures exactly one record. */
        @(negedge clk);
        slot_if.slot = 3'd4;
        slot_if.card_id = 8'd2;
        slot_if.config_select_n = 1'b1;
        slot_if.dev_select_n = 1'b1;
        a2bus_if.addr = 16'h2000;
        a2bus_if.rw_n = 1'b0;
        a2bus_if.data = 8'hA5;
        a2bus_if.phi0 = 1'b1;
        a2bus_if.phi0_posedge = 1'b0;
        a2bus_if.phi0_negedge = 1'b1;
        @(negedge clk);
        a2bus_if.phi0_negedge = 1'b0;
        a2bus_if.phi0 = 1'b0;
        repeat (2) @(negedge clk);
        bus_idle();
        tap_count(8'h01, "negedge snoop count");

        /* Drain the single captured record: data byte is phase 6 (0xA5). */
        bus_write(16'hC0CE, 8'h00, 8'h80); /* start drain at logical 0 */
        repeat (2) @(posedge clk);
        for (i = 0; i < 8; i = i + 1) begin
            bus_read(16'hC0CF, drain_bytes[i], oe);
            check(oe === 1'b1, "tap drain read must answer");
        end
        check(drain_bytes[6] === 8'hA5,
              "negedge snoop must capture late-phase data byte 0xA5");

        /* IRQ pass-through must be unmodified. */
        mb_irq_n_i = 1'b0;
        #1;
        check(mb_irq_n_o === 1'b0, "mb_irq_n pass-through low");
        mb_irq_n_i = 1'b1;
        #1;
        check(mb_irq_n_o === 1'b1, "mb_irq_n pass-through high");

        if (fails == 0) begin
            $display("TB_COPROC_SHIM PASS (phi0_negedge writes/snoop, phi0_posedge read launch, 0-cycle bypass)");
        end else begin
            $display("TB_COPROC_SHIM FAIL fails=%0d", fails);
            $fatal(1, "TB_COPROC_SHIM failed");
        end
        $finish;
    end
endmodule

`default_nettype wire

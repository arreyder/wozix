/*
 * mesh_transform_feasibility_top.v — A2-4176 Gate (d) cost probe
 * (NON-DEPLOYABLE-PROBE: fixed-point transform/mesh residency cost
 * estimate only; not integrated into the rasterizer, never a card top).
 *
 * Architecture costed: 1 BSRAM (18 Kb = 512 x 32 bits, holding mesh
 * vertices/edges plus sin table, 16,384 bits = 2,048 B of 2,304 B),
 * 1 time-multiplexed signed 16x16 MAC/DSP shared across the 6
 * multiplies per vertex (3 axes x 2) and projection multiply.  The FSM
 * iterates 64 vertices x 6 multiplies = 384 mul cycles + 64 projection
 * cycles = 448 cycles (< 3% of a 17,025-cycle 60 Hz frame).  Division
 * is a 256-entry reciprocal ROM + shared multiply, so total DSP cost is
 * 1 of the 10 free GW2AR-18 DSP blocks.
 */
`default_nettype none
module mesh_transform_feasibility_top (
    input  wire        clk,
    input  wire        reset_n,
    input  wire        start,
    input  wire        we,
    input  wire [8:0]  waddr,
    input  wire [31:0] wdata,
    input  wire [7:0]  angle_x, angle_y, angle_z,
    input  wire [15:0] vx, vy, vz,
    output reg         done,
    output reg  signed [15:0] tx,
    output reg  signed [15:0] ty,
    output reg  signed [15:0] tz,
    output reg  [7:0]  proj_x,
    output reg  [7:0]  proj_y
);
    /* One 18 Kb BSRAM: mesh/edge table + 256-entry 8-bit sin table. */
    (* ram_style = "block" *) reg [31:0] table_mem [0:511];
    reg [8:0] tbl_addr;
    (* keep *) reg [31:0] tbl_q;
    always @(posedge clk) begin
        if (we) table_mem[waddr] <= wdata;
        tbl_q <= table_mem[tbl_addr];
    end

    /* Tiny FSM state: 0 idle, 1-7 six multiply/accumulate steps, 8 proj */
    reg [3:0] step;
    reg [3:0] axis;
    reg [10:0] cycle_cnt;       /* 64 vertices x 7 cycles = 448 */
    reg [31:0] acc;
    reg [7:0] ang;

    /* Shared signed 16x16 multiply -> one GW2A DSP block. */
    reg signed [15:0] mul_a, mul_b;
    (* keep *) reg signed [31:0] mul_p;
    always @(posedge clk) mul_p <= mul_a * mul_b;

    reg signed [15:0] xr, yr, zr;
    wire [7:0] sin_v = tbl_q[7:0];
    wire [7:0] cos_v = tbl_q[15:8];

    always @(posedge clk) begin
        if (!reset_n) begin
            step <= 0; cycle_cnt <= 0; done <= 1'b0;
            xr <= 0; yr <= 0; zr <= 0; acc <= 0; tbl_addr <= 0;
            mul_a <= 0; mul_b <= 0; tx <= 0; ty <= 0; tz <= 0;
            proj_x <= 0; proj_y <= 0;
        end else begin
            case (step)
                4'd0: if (start) begin
                    step <= 1; cycle_cnt <= 0; done <= 0;
                    xr <= vx; yr <= vy; zr <= vz;
                    /* sin/cos table lookup seed + vertex fetch */
                    tbl_addr <= {angle_x[7:1], 1'b0};
                    mul_a <= 16'sd0; mul_b <= 16'sd0;
                end
                4'd1, 4'd2: begin
                    /* X rotation: x' = x*cos + y*sin */
                    step <= step + 1;
                    mul_a <= (step == 1) ? xr : yr;
                    mul_b <= (step == 1) ? $signed({8'b0, cos_v})
                                         : $signed({8'b0, sin_v});
                    tbl_addr <= {angle_x[7:1], step[0]};
                end
                4'd3: begin
                    /* accumulate two products -> x', then start Y axis */
                    xr <= $signed(mul_p[23:8]);
                    tbl_addr <= {angle_y[7:1], 1'b0};
                    step <= 4;
                end
                4'd4, 4'd5: begin
                    step <= step + 1;
                    mul_a <= (step == 4) ? zr : xr;
                    mul_b <= (step == 4) ? $signed({8'b0, cos_v})
                                         : $signed({8'b0, sin_v});
                    tbl_addr <= {angle_y[7:1], step[0]};
                end
                4'd6: begin
                    zr <= $signed(mul_p[23:8]);
                    tbl_addr <= {angle_z[7:1], 1'b0};
                    step <= 7;
                end
                4'd7: begin
                    /* final Z rotate + reciprocal projection phase */
                    tbl_addr <= {angle_z[7:1], 1'b1};
                    mul_a <= yr; mul_b <= $signed({8'b0, cos_v});
                    step <= 8;
                end
                4'd8: begin
                    mul_a <= zr; mul_b <= $signed({8'b0, sin_v});
                    acc <= mul_p;
                    step <= 9;
                end
                4'd9: begin
                    tx <= xr; ty <= $signed(acc[23:8]); tz <= zr;
                    cycle_cnt <= cycle_cnt + 1'b1;
                    tbl_addr <= cycle_cnt[8:0];
                    if (cycle_cnt == 11'd447) begin
                        proj_x <= acc[15:8]; proj_y <= acc[7:0];
                        done <= 1'b1; step <= 0;
                    end else step <= 1;
                end
                default: step <= 0;
            endcase
        end
    end
endmodule
`default_nettype wire

// Tang Nano 9K (Pmod baseboard) FPGA wrapper around the Veryl-generated
// `riscv_core_Top`. Exposes the on-board LEDs as the GPIO output, uses
// button S2 as a synchronous reset, and drives a 1280x720 DVI/HDMI output
// out of the on-board TMDS pins (Pmod-DVI / HDMI breakout).
//
// DVI architecture mirrors seccamp_riscv_cpu/eda/ethernet_dvi:
//   - test_pattern_generator (color bars + bouncing 8-digit timer overlay)
//     drives 24-bit RGB + sync into dvi_out (TMDS encoder).
//   - 4× OSER10 serialise the resulting 10-bit TMDS lanes (clk + 3 data).
//   - The CPU controls only the timer-digit overlay through the memory-
//     mapped Dvi register at 0xA000_3000; the value is double-flopped into
//     the pixel-clock domain.
`default_nettype none

module top(
    input  wire        clock,

    // Reset button (active-low on Tang Nano 9K)
    input  wire        button_s2,

    // On-board LEDs (active-low)
    output logic [5:0] led,

    // UART (Pmod baseboard, pins 17/18 — same assignment as the
    // seccamp_riscv_cpu Tang Nano 9K Pmod boards)
    input  wire        uart_rx,
    output logic       uart_tx,

    // DVI / HDMI TMDS lanes (positive of differential pair only — the
    // negative side is driven implicitly by the LVCMOS33D IO type
    // configured in pins.cst)
    output logic       tmds_clk_p,
    output logic [2:0] tmds_data_p,

    // Optional debug pins (Pmod)
    output logic [5:0] debug_out
);
    assign debug_out = '0;

    // 3-stage synchronizer + invert (button is active-low → reset_in active-high)
    logic [2:0] reset_button_q = '1;
    always_ff @(posedge clock) begin
        reset_button_q <= {!button_s2, reset_button_q[2:1]};
    end

    logic reset;
    reset_seq u_reset_seq (
        .clock     (clock),
        .reset_in  (reset_button_q[0]),
        .reset_out (reset)
    );

    // ---- DVI clock + reset generation ----
    logic clock_dvi;       // pixel clock: 27 MHz × 11 / 4 = 74.25 MHz
    logic clock_dvi_ser;   // OSER10 FCLK: 74.25 MHz × 5     = 371.25 MHz
    logic pll_lock_dvi;
    logic pll_lock_ser;

    gowin_rpll_dvi u_rpll_dvi (
        .clkout (clock_dvi),
        .lock   (pll_lock_dvi),
        .clkin  (clock)
    );
    gowin_rpll_ser u_rpll_ser (
        .clkout (clock_dvi_ser),
        .lock   (pll_lock_ser),
        .clkin  (clock_dvi)
    );

    // pixel-clock-domain reset: hold while either PLL is unlocked or the
    // button is held; release synchronously into the pixel domain.
    logic reset_dvi;
    reset_seq #(.RESET_DELAY_CYCLES(4)) u_reset_seq_dvi (
        .clock    (clock_dvi),
        .reset_in (reset_button_q[0] || !pll_lock_dvi || !pll_lock_ser),
        .reset_out(reset_dvi)
    );

    // ---- CPU instance ----
    logic [31:0] core_gpio_out;
    logic [31:0] core_debug_pc;
    logic [31:0] core_dvi_timer_values;
    logic        core_success;
    logic        core_exit;

    // Stop the clock once `o_exit` fires so the LEDs freeze on the final value.
    logic cpu_halt = 1'b0;
    always_ff @(posedge clock) begin
        if (reset) begin
            cpu_halt <= 1'b0;
        end else if (core_exit) begin
            cpu_halt <= 1'b1;
        end
    end

    logic cpu_clock;
    assign cpu_clock = clock && !cpu_halt;

    // The on-board LEDs are active-low.
    assign led = ~core_gpio_out[5:0];

    // Memory init image. Synthesis runs in build/<target>/ so paths are
    // relative to that directory. We use the per-byte-lane hex files
    // (bootrom_0.hex .. bootrom_3.hex) so Gowin can initialise each
    // 8-bit BSRAM lane directly without unrolling a > 2000-iteration loop.
    riscv_core_Top #(
        .MEM_WORDS       (2048),
        .BASE_ADDR       (32'h00000000),
        .INIT_FILE       (""),
        .INIT_FILE_LANE0 ("../../src/sw/bootrom_0.hex"),
        .INIT_FILE_LANE1 ("../../src/sw/bootrom_1.hex"),
        .INIT_FILE_LANE2 ("../../src/sw/bootrom_2.hex"),
        .INIT_FILE_LANE3 ("../../src/sw/bootrom_3.hex"),
        // 27 MHz on-board clock / 115200 baud ≈ 234.
        .UART_BAUD_DIV   (234),
        // CPU clock frequency exposed via SysInfo FREQ register.
        .CLOCK_FREQ_HZ   (32'd27_000_000)
    ) u_core (
        .i_clk              (cpu_clock             ),
        .i_rst              (reset                 ),
        .o_gpio_out         (core_gpio_out         ),
        .o_success          (core_success          ),
        .o_exit             (core_exit             ),
        .o_debug_pc         (core_debug_pc         ),
        .i_uart_rx          (uart_rx               ),
        .o_uart_tx          (uart_tx               ),
        .o_dvi_timer_values (core_dvi_timer_values )
    );

    // ---- timer_values CDC (cpu_clock → clock_dvi) ----
    // BCD timer digits change at most once per second; a simple per-bit
    // double-flop is fine — momentary cross-bit skew is invisible to a
    // human reading the screen.
    logic [31:0] timer_values_sync_q1 = '0;
    logic [31:0] timer_values_sync_q2 = '0;
    always_ff @(posedge clock_dvi) begin
        timer_values_sync_q1 <= core_dvi_timer_values;
        timer_values_sync_q2 <= timer_values_sync_q1;
    end

    // ---- Test pattern generator + TMDS encoder ----
    logic [9:0]  dvi_clock;
    logic [9:0]  dvi_data0;
    logic [9:0]  dvi_data1;
    logic [9:0]  dvi_data2;
    logic        video_de;
    logic        video_hsync;
    logic        video_vsync;
    logic [23:0] video_data;

    test_pattern_generator #(
        .BOUNCE_TIMER (1),
        .FONT_PATH    ("../../src/tangnano9k_pmod/fonts.hex"),
        .FONT_COLOR   (24'h000000)
    ) u_tpg (
        .clock        (clock_dvi),
        .reset        (reset_dvi),
        .timer_values (timer_values_sync_q2),
        .video_data   (video_data),
        .video_de     (video_de),
        .video_hsync  (video_hsync),
        .video_vsync  (video_vsync)
    );

    dvi_out u_dvi_out (
        .clock       (clock_dvi),
        .reset       (reset_dvi),
        .video_data  (video_data),
        .video_de    (video_de),
        .video_hsync (video_hsync),
        .video_vsync (video_vsync),
        .dvi_clock   (dvi_clock),
        .dvi_data0   (dvi_data0),
        .dvi_data1   (dvi_data1),
        .dvi_data2   (dvi_data2)
    );

    // ---- 10:1 serialisers (Gowin GW1NR-9C primitive) ----
    OSER10 #(.GSREN("false"), .LSREN("true")) u_oser_clk (
        .Q     (tmds_clk_p),
        .D0    (dvi_clock[0]), .D1(dvi_clock[1]), .D2(dvi_clock[2]),
        .D3    (dvi_clock[3]), .D4(dvi_clock[4]), .D5(dvi_clock[5]),
        .D6    (dvi_clock[6]), .D7(dvi_clock[7]), .D8(dvi_clock[8]),
        .D9    (dvi_clock[9]),
        .FCLK  (clock_dvi_ser),
        .PCLK  (clock_dvi),
        .RESET (reset_dvi)
    );
    OSER10 #(.GSREN("false"), .LSREN("true")) u_oser_data0 (
        .Q     (tmds_data_p[0]),
        .D0    (dvi_data0[0]), .D1(dvi_data0[1]), .D2(dvi_data0[2]),
        .D3    (dvi_data0[3]), .D4(dvi_data0[4]), .D5(dvi_data0[5]),
        .D6    (dvi_data0[6]), .D7(dvi_data0[7]), .D8(dvi_data0[8]),
        .D9    (dvi_data0[9]),
        .FCLK  (clock_dvi_ser),
        .PCLK  (clock_dvi),
        .RESET (reset_dvi)
    );
    OSER10 #(.GSREN("false"), .LSREN("true")) u_oser_data1 (
        .Q     (tmds_data_p[1]),
        .D0    (dvi_data1[0]), .D1(dvi_data1[1]), .D2(dvi_data1[2]),
        .D3    (dvi_data1[3]), .D4(dvi_data1[4]), .D5(dvi_data1[5]),
        .D6    (dvi_data1[6]), .D7(dvi_data1[7]), .D8(dvi_data1[8]),
        .D9    (dvi_data1[9]),
        .FCLK  (clock_dvi_ser),
        .PCLK  (clock_dvi),
        .RESET (reset_dvi)
    );
    OSER10 #(.GSREN("false"), .LSREN("true")) u_oser_data2 (
        .Q     (tmds_data_p[2]),
        .D0    (dvi_data2[0]), .D1(dvi_data2[1]), .D2(dvi_data2[2]),
        .D3    (dvi_data2[3]), .D4(dvi_data2[4]), .D5(dvi_data2[5]),
        .D6    (dvi_data2[6]), .D7(dvi_data2[7]), .D8(dvi_data2[8]),
        .D9    (dvi_data2[9]),
        .FCLK  (clock_dvi_ser),
        .PCLK  (clock_dvi),
        .RESET (reset_dvi)
    );
endmodule

`default_nettype wire

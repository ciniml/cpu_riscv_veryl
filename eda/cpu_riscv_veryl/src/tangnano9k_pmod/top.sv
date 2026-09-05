// Tang Nano 9K (Pmod baseboard) FPGA wrapper around the Veryl-generated
// `riscv_core_Top`. Exposes the on-board LEDs as the GPIO output, uses
// button S2 as a synchronous reset, and drives a 1280x720 DVI/HDMI output
// out of the on-board TMDS pins (Pmod-DVI / HDMI breakout).
//
// DVI architecture:
//   - text_console_renderer owns a dual-clock dual-port char RAM (CPU
//     writes from the system clock, the renderer reads at pixel clock)
//     plus an 8x8 ASCII font ROM. It produces 24-bit RGB + sync.
//   - dvi_out (Veryl) TMDS-encodes that into 4 × 10-bit lanes.
//   - 4 × OSER10 (Gowin primitive) serialise to the TMDS pins.
//   - The CPU writes character bytes to 0xA000_4000 + (row<<6) + col;
//     the char-RAM dual-clock BSRAM handles the CPU↔pixel clock CDC.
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

    // 8 push switches on the Pmod baseboard. Same pin assignment as
    // seccamp_riscv_cpu/eda/ethernet_dvi (LVCMOS15, pins 79..86; raw
    // levels are surfaced to software — typically active-low when
    // pressed, with the board's pull-ups holding the line high).
    input  wire  [7:0] switch_in,

    // DVI / HDMI TMDS lanes (positive of differential pair only — the
    // negative side is driven implicitly by the LVCMOS33D IO type
    // configured in pins.cst)
    output logic       tmds_clk_p,
    output logic [2:0] tmds_data_p,

    // HUB75 LED matrix panel (Pmod PORT0 + PORT1, same pinout as
    // fpga_samples/eda/ethernet_video/.../tangnano9k_pmod). The Veryl
    // Hub75 module drives a single 1-bit r/g/b set; we mirror it onto
    // both panel halves (`[0]` and `[1]`) so a Pmod baseboard with two
    // chained 1/16-scan halves shows the same image. If only a
    // 1/32-scan single-half panel is connected, only `[0]` matters.
    output logic       hub75io_clk,
    output logic [1:0] hub75io_r,
    output logic [1:0] hub75io_g,
    output logic [1:0] hub75io_b,
    output logic       hub75io_row_a,
    output logic       hub75io_row_b,
    output logic       hub75io_row_c,
    output logic       hub75io_row_d,
    output logic       hub75io_row_e,
    output logic       hub75io_lat,
    output logic       hub75io_oe
);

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
    logic        core_text_char_we;
    logic [11:0] core_text_char_addr;
    logic [7:0]  core_text_char_data;
    logic        core_success;
    logic        core_exit;
    // HUB75 panel signals from the Veryl Top (single-set 1-bit r/g/b).
    logic        core_hub75_row_a;
    logic        core_hub75_row_b;
    logic        core_hub75_row_c;
    logic        core_hub75_row_d;
    logic        core_hub75_row_e;
    logic        core_hub75_r0;   // upper-half lane (R1)
    logic        core_hub75_g0;
    logic        core_hub75_b0;
    logic        core_hub75_r1;   // lower-half lane (R2)
    logic        core_hub75_g1;
    logic        core_hub75_b1;
    logic        core_hub75_oe;
    logic        core_hub75_lat;
    logic        core_hub75_clk;

    // ---- switch_in 2-stage synchroniser (async pad → cpu_clock) ----
    // Switches are mechanical and asynchronous to cpu_clock; double-flop
    // each bit before exposing it to the CPU. Software reads the live
    // value through GPIO IN at 0xA000_0004.
    logic [7:0] switch_sync_q1 = '0;
    logic [7:0] switch_sync_q2 = '0;
    always_ff @(posedge clock) begin
        switch_sync_q1 <= switch_in;
        switch_sync_q2 <= switch_sync_q1;
    end
    wire [31:0] core_gpio_in = {24'd0, switch_sync_q2};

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
        .CLOCK_FREQ_HZ   (32'd27_000_000),
        // No room for the multiplier/divider and AMO logic on the GW1NR-9C
        // alongside the DVI console and HUB75 controller.
        .ENABLE_M        (1'b0),
        .ENABLE_A        (1'b0),
        .ENABLE_S        (1'b0),
        .ENABLE_PLIC     (1'b0),
        .ENABLE_CACHE    (1'b0)
    ) u_core (
        .i_clk            (cpu_clock          ),
        .i_rst            (reset              ),
        .o_gpio_out       (core_gpio_out      ),
        .o_success        (core_success       ),
        .o_exit           (core_exit          ),
        .o_debug_pc       (core_debug_pc      ),
        .i_uart_rx        (uart_rx            ),
        .o_uart_tx        (uart_tx            ),
        .i_gpio_in        (core_gpio_in       ),
        .o_text_char_we   (core_text_char_we  ),
        .o_text_char_addr (core_text_char_addr),
        .o_text_char_data (core_text_char_data),
        .o_hub75_row_a    (core_hub75_row_a   ),
        .o_hub75_row_b    (core_hub75_row_b   ),
        .o_hub75_row_c    (core_hub75_row_c   ),
        .o_hub75_row_d    (core_hub75_row_d   ),
        .o_hub75_row_e    (core_hub75_row_e   ),
        .o_hub75_r0       (core_hub75_r0      ),
        .o_hub75_g0       (core_hub75_g0      ),
        .o_hub75_b0       (core_hub75_b0      ),
        .o_hub75_r1       (core_hub75_r1      ),
        .o_hub75_g1       (core_hub75_g1      ),
        .o_hub75_b1       (core_hub75_b1      ),
        .o_hub75_oe       (core_hub75_oe      ),
        .o_hub75_lat      (core_hub75_lat     ),
        .o_hub75_clk      (core_hub75_clk     ),
        // SPI master unused on this board
        .o_spi_sclk       (                   ),
        .o_spi_mosi       (                   ),
        .o_spi_cs_n       (                   ),
        .i_spi_miso       (1'b1               )
    );

    // ---- HUB75 panel pin assignments ----
    // hub75io_r[0] = upper-half lane (R1), hub75io_r[1] = lower-half (R2)
    // so the chained 64x32 + 64x32 = 64x64 panel pair shows independent
    // content on its top and bottom halves.
    assign hub75io_clk   = core_hub75_clk;
    assign hub75io_lat   = core_hub75_lat;
    assign hub75io_oe    = core_hub75_oe;
    assign hub75io_row_a = core_hub75_row_a;
    assign hub75io_row_b = core_hub75_row_b;
    assign hub75io_row_c = core_hub75_row_c;
    assign hub75io_row_d = core_hub75_row_d;
    assign hub75io_row_e = core_hub75_row_e;
    assign hub75io_r     = {core_hub75_r1, core_hub75_r0};
    assign hub75io_g     = {core_hub75_g1, core_hub75_g0};
    assign hub75io_b     = {core_hub75_b1, core_hub75_b0};

    // ---- Text console renderer + TMDS encoder ----
    logic [9:0]  dvi_clock;
    logic [9:0]  dvi_data0;
    logic [9:0]  dvi_data1;
    logic [9:0]  dvi_data2;
    logic        video_de;
    logic        video_hsync;
    logic        video_vsync;
    logic [23:0] video_data;

    riscv_core_TextConsoleRenderer #(
        .FONT_PATH ("../../src/tangnano9k_pmod/fonts_ascii.hex")
    ) u_console (
        .cpu_clk     (cpu_clock          ),
        .cpu_rst     (reset              ),
        .char_we     (core_text_char_we  ),
        .char_addr   (core_text_char_addr),
        .char_data   (core_text_char_data),
        .pix_clk     (clock_dvi          ),
        .pix_rst     (reset_dvi          ),
        .video_data  (video_data         ),
        .video_de    (video_de           ),
        .video_hsync (video_hsync        ),
        .video_vsync (video_vsync        )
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

// Tang Primer 20K (dock) FPGA wrapper around the Veryl-generated
// `riscv_core_TopDdr3` + `riscv_core_Ddr3PhyGw2a`.
//
// Clocks:
//   clock      27 MHz on-board oscillator -> CPU clock (BusIf side)
//   fclk       rPLL: 27 MHz x 11 = 297 MHz (DDR3 CK = 148.5 MHz, one slot
//              per fclk edge)
//   pclk       CLKDIV /4 = 74.25 MHz: Ddr3Ctrl memory domain, OSER8/IDES8
//              PCLK. Ddr3Ctrl's PCLK_PS parameter (13468) matches this.
// Resets:
//   CPU side from the reset button through reset_seq; the DDR3 side is
//   additionally held until the PLL locks and is synchronised to pclk.
//
// The bootrom (8 KiB BSRAM at 0) is the same UART loader as the Tang
// Nano 9K project; user programs go to 0x0010 and can use the DDR3 at
// 0x8000_0000 (see src/sw/user_ddr3.c for the memory test / read
// calibration sweep).
`default_nettype none

module top (
    input  wire        clock,      // 27 MHz
    input  wire        button_rst, // active-low push button (T10)

    output logic [5:0] led,        // active-low
    input  wire        uart_rx,
    output logic       uart_tx,

    // microSD slot (dock), SPI mode: CLK / CMD=MOSI / DAT0=MISO / DAT3=CS#
    output logic       sd_sclk,
    output logic       sd_mosi,
    input  wire        sd_miso,
    output logic       sd_cs_n,

    // DDR3 (SOM)
    output logic        ddr_ck,     // SSTL15D pair, P side
    output logic        ddr_cke,
    output logic        ddr_odt,
    output logic        ddr_reset_n,
    output logic        ddr_cs_n,
    output logic        ddr_ras_n,
    output logic        ddr_cas_n,
    output logic        ddr_we_n,
    output logic [2:0]  ddr_ba,
    output logic [13:0] ddr_a,
    output logic [1:0]  ddr_dm,
    inout  wire  [15:0] ddr_dq,
    inout  wire  [1:0]  ddr_dqs     // SSTL15D pairs, P side
);
    // ---- CPU-side reset ----
    logic [2:0] reset_button_q = '1;
    always_ff @(posedge clock) begin
        reset_button_q <= {!button_rst, reset_button_q[2:1]};
    end
    logic reset;
    reset_seq u_reset_seq (
        .clock    (clock),
        .reset_in (reset_button_q[0]),
        .reset_out(reset)
    );

    // ---- DDR3 clocks: rPLL 297 MHz + CLKDIV /4 ----
    logic fclk, pclk, pll_lock;
    rPLL #(
        .FCLKIN          ("27"),
        .DYN_IDIV_SEL    ("false"),
        .IDIV_SEL        (0),        // /1
        .DYN_FBDIV_SEL   ("false"),
        .FBDIV_SEL       (10),       // x11
        .DYN_ODIV_SEL    ("false"),
        .ODIV_SEL        (2),        // VCO 594 MHz
        .PSDA_SEL        ("0000"),
        .DYN_DA_EN       ("false"),
        .DUTYDA_SEL      ("1000"),
        .CLKOUT_FT_DIR   (1'b1),
        .CLKOUTP_FT_DIR  (1'b1),
        .CLKOUT_DLY_STEP (0),
        .CLKOUTP_DLY_STEP(0),
        .CLKFB_SEL       ("internal"),
        .CLKOUT_BYPASS   ("false"),
        .CLKOUTP_BYPASS  ("false"),
        .CLKOUTD_BYPASS  ("false"),
        .DYN_SDIV_SEL    (2),
        .CLKOUTD_SRC     ("CLKOUT"),
        .CLKOUTD3_SRC    ("CLKOUT"),
        .DEVICE          ("GW2A-18C")
    ) u_rpll (
        .CLKOUT  (fclk),
        .LOCK    (pll_lock),
        .CLKOUTP (),
        .CLKOUTD (),
        .CLKOUTD3(),
        .RESET   (1'b0),
        .RESET_P (1'b0),
        .CLKIN   (clock),
        .CLKFB   (1'b0),
        .FBDSEL  (6'b0),
        .IDSEL   (6'b0),
        .ODSEL   (6'b0),
        .PSDA    (4'b0),
        .DUTYDA  (4'b0),
        .FDLY    (4'b0)
    );

    CLKDIV #(
        .DIV_MODE("4"),
        .GSREN   ("false")
    ) u_clkdiv (
        .CLKOUT(pclk),
        .HCLKIN(fclk),
        .RESETN(pll_lock),
        .CALIB (1'b0)
    );

    // ---- DDR3-side reset (pclk domain) ----
    logic [2:0] rst_mem_q = '1;
    always_ff @(posedge pclk) begin
        rst_mem_q <= {(reset || !pll_lock), rst_mem_q[2:1]};
    end
    logic reset_mem;
    reset_seq #(.RESET_DELAY_CYCLES(32)) u_reset_seq_mem (
        .clock    (pclk),
        .reset_in (rst_mem_q[0]),
        .reset_out(reset_mem)
    );

    // ---- system ----
    logic [31:0] gpio_out;
    logic [31:0] debug_pc;

    logic         phy_reset_n, phy_cke, phy_odt, phy_cs_n, phy_ras_n, phy_cas_n, phy_we_n;
    logic [2:0]   phy_ba;
    logic [13:0]  phy_a;
    logic [127:0] phy_dq_out, phy_dq_in;
    logic [3:0]   phy_dq_oe, phy_dqs_oe;
    logic [15:0]  phy_dm_out, phy_dqs_out, phy_dqs_in;
    logic         ddr3_init_done;

    riscv_core_TopDdr3 #(
        .MEM_WORDS      (2048),
        .BASE_ADDR      (32'h0000_0000),
        .START_ADDR     (32'h0000_0000),
        .INIT_FILE      (""),
        .INIT_FILE_LANE0("../../src/sw/bootrom_ddr3_0.hex"),
        .INIT_FILE_LANE1("../../src/sw/bootrom_ddr3_1.hex"),
        .INIT_FILE_LANE2("../../src/sw/bootrom_ddr3_2.hex"),
        .INIT_FILE_LANE3("../../src/sw/bootrom_ddr3_3.hex"),
        .UART_BAUD_DIV  (234),       // 27 MHz / 115200
        .CLOCK_FREQ_HZ  (32'd27_000_000),
        .ENABLE_M       (1),
        .ENABLE_A       (1),
        .ENABLE_S       (1),
        .ENABLE_PLIC    (1),
        // I-cache next-line prefetch stays off on the Primer 20K: with it the
        // design (67% logic / 85% CLS) fails routing (PR0004); without it the
        // cached configuration routes at 60% / 82%.
        .ICACHE_PREFETCH(0),
        .ICACHE_BYTES   (8192),
        .DCACHE_BYTES   (4096),
        .DDR3_PCLK_PS   (13468),     // 74.25 MHz
        // Read capture fallback (used only if the auto-calibration fails):
        // measured on the board 2026-09-06, auto-cal RD_LAT 12 / RD_SEL 44,
        // sweep RD_SEL 44..45 (doc/ddr3_controller.md).
        .DDR3_RD_SEL    (44),
        .DDR3_RD_LAT    (12)
    ) u_top (
        .i_clk           (clock),
        .i_rst           (reset),
        .i_clk_mem       (pclk),
        .i_rst_mem       (reset_mem),
        .o_gpio_out      (gpio_out),
        .o_success       (),
        .o_exit          (),
        .o_debug_pc      (debug_pc),
        .i_uart_rx       (uart_rx),
        .o_uart_tx       (uart_tx),
        .i_gpio_in       (32'b0),
        .o_ddr3_reset_n  (phy_reset_n),
        .o_ddr3_cke      (phy_cke),
        .o_ddr3_odt      (phy_odt),
        .o_ddr3_cs_n     (phy_cs_n),
        .o_ddr3_ras_n    (phy_ras_n),
        .o_ddr3_cas_n    (phy_cas_n),
        .o_ddr3_we_n     (phy_we_n),
        .o_ddr3_ba       (phy_ba),
        .o_ddr3_a        (phy_a),
        .o_ddr3_dq_out   (phy_dq_out),
        .o_ddr3_dq_oe    (phy_dq_oe),
        .o_ddr3_dm_out   (phy_dm_out),
        .o_ddr3_dqs_out  (phy_dqs_out),
        .o_ddr3_dqs_oe   (phy_dqs_oe),
        .i_ddr3_dq_in    (phy_dq_in),
        .i_ddr3_dqs_in   (phy_dqs_in),
        .o_ddr3_init_done(ddr3_init_done),
        // SPI master (microSD): pin mapping TODO once the board is in hand;
        // tied off for now (the SD loader is verified in simulation).
        .o_spi_sclk      (sd_sclk),
        .o_spi_mosi      (sd_mosi),
        .o_spi_cs_n      (sd_cs_n),
        .i_spi_miso      (sd_miso)
    );

    riscv_core_Ddr3PhyGw2a u_phy (
        .i_pclk       (pclk),
        .i_fclk       (fclk),
        .i_rst        (reset_mem),
        .i_reset_n    (phy_reset_n),
        .i_cke        (phy_cke),
        .i_odt        (phy_odt),
        .i_cs_n       (phy_cs_n),
        .i_ras_n      (phy_ras_n),
        .i_cas_n      (phy_cas_n),
        .i_we_n       (phy_we_n),
        .i_ba         (phy_ba),
        .i_a          (phy_a),
        .i_dq_out     (phy_dq_out),
        .i_dq_oe      (phy_dq_oe),
        .i_dm_out     (phy_dm_out),
        .i_dqs_out    (phy_dqs_out),
        .i_dqs_oe     (phy_dqs_oe),
        .o_dq_in      (phy_dq_in),
        .o_dqs_in     (phy_dqs_in),
        .o_ddr_ck     (ddr_ck),
        .o_ddr_cke    (ddr_cke),
        .o_ddr_odt    (ddr_odt),
        .o_ddr_reset_n(ddr_reset_n),
        .o_ddr_cs_n   (ddr_cs_n),
        .o_ddr_ras_n  (ddr_ras_n),
        .o_ddr_cas_n  (ddr_cas_n),
        .o_ddr_we_n   (ddr_we_n),
        .o_ddr_ba     (ddr_ba),
        .o_ddr_a      (ddr_a),
        .o_ddr_dm     (ddr_dm),
        .io_ddr_dq    (ddr_dq),
        .io_ddr_dqs   (ddr_dqs)
    );

    // LEDs: GPIO[4:0] from software, LED5 = DDR3 init done (all active-low).
    assign led = ~{ddr3_init_done, gpio_out[4:0]};
endmodule

`default_nettype wire

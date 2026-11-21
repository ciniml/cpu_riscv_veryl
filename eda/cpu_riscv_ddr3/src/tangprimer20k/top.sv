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
//   tclk_ser   rPLL: 27 MHz x 55/4 = 371.25 MHz, CPU trace serializer (FCLK)
//              (TRACE_RATE=1G: x 37/2 = 499.5 MHz)
//   tclk_par   CLKDIV /5 = 74.25 MHz (1G: 99.9 MHz): trace link clock (OSER10 PCLK)
//
// CPU trace (doc/cpu_trace.md): Core's retire records go out as an 8b10b
// stream at 742.5 Mbps (TRACE_RATE=1G: 999 Mbps) on Dock pmod1 pins 2/8 (ExtEasyCDR lane L1, IOR17 pair)
// to a Tang Primer 25K running EasyCDR. Phase 1 uses the generic easycdr_trace
// change-record core (64-bit records {insn, pc}, signal map cpu_trace_p1.map).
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

    // CPU trace out: Dock pmod1 pins 2/8 = ExtEasyCDR lane L1 (R11 = IOR17[A]
    // = L1_P, T12 = IOR17[B] = L1_N), emulated LVDS (LVPECL33E)
    output wire        trace_p,
    output wire        trace_n,

    // microSD slot (SOM), native SD 4-bit mode:
    //   CLK N10, CMD R14, DAT0 M8, DAT1 M7, DAT2 M10, DAT3 N11, CD D15.
    // CMD and DAT are bidirectional (IOBUFs below).
    output logic       sd_clk,
    inout  wire        sd_cmd,
    inout  wire [3:0]  sd_dat,
    input  wire        sd_cd,
    // Ethernet PHY, RMII (Dock RJ45). rmii_txclk is the PHY's 50 MHz reference.
    input  wire        rmii_txclk,
    input  wire  [1:0] rmii_rxd,
    input  wire        rmii_crs_dv,
    output logic [1:0] rmii_txd,
    output logic       rmii_txen,
    inout  wire        rmii_mdio,
    output logic       rmii_mdc,
    output logic       rmii_rstn,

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
    // ---- CPU clock ----
    // Default: the 27 MHz oscillator directly. CPU_SLOW (make CPU_SLOW=1,
    // diagnostic): rPLL 27 x 3/4 = 20.25 MHz (VCO 648 MHz) for timing margin.
    logic cpu_clk;
`ifdef CPU_SLOW
    localparam int CPU_HZ = 20_250_000;
    rPLL #(
        .FCLKIN          ("27"),
        .DYN_IDIV_SEL    ("false"),
        .IDIV_SEL        (3),        // /4
        .DYN_FBDIV_SEL   ("false"),
        .FBDIV_SEL       (2),        // x3 -> 20.25 MHz
        .DYN_ODIV_SEL    ("false"),
        .ODIV_SEL        (32),       // VCO 648 MHz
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
    ) u_cpu_pll (
        .CLKOUT  (cpu_clk),
        .LOCK    (),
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
`else
    localparam int CPU_HZ = 27_000_000;
    assign cpu_clk = clock;
`endif

    // ---- CPU-side reset ----
    logic [2:0] reset_button_q = '1;
    always_ff @(posedge cpu_clk) begin
        reset_button_q <= {!button_rst, reset_button_q[2:1]};
    end
    logic reset;
    reset_seq u_reset_seq (
        .clock    (cpu_clk),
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
    riscv_core_riscv_pkg::TraceRetire cpu_trace;

    logic         phy_reset_n, phy_cke, phy_odt, phy_cs_n, phy_ras_n, phy_cas_n, phy_we_n;
    logic [2:0]   phy_ba;
    logic [13:0]  phy_a;
    logic [127:0] phy_dq_out, phy_dq_in;
    logic [3:0]   phy_dq_oe, phy_dqs_oe;
    logic [15:0]  phy_dm_out, phy_dqs_out, phy_dqs_in;
    logic         phy_dly_sdtap, phy_dly_value, phy_dly_setn;

    // native-SD CMD/DAT tri-state control (IOBUFs below u_top)
    logic       sd_cmd_o, sd_cmd_oe, sd_cmd_i;
    logic [3:0] sd_dat_o, sd_dat_i;
    logic       sd_dat_oe;
    logic         ddr3_init_done;

    // Ethernet MDIO tri-state (driven only while the MAC asserts oe).
    logic eth_mdio_o, eth_mdio_oe, eth_mdio_i;

    riscv_core_TopDdr3 #(
        .MEM_WORDS      (2048),
        .BASE_ADDR      (32'h0000_0000),
        .START_ADDR     (32'h0000_0000),
        .INIT_FILE      (""),
        .INIT_FILE_LANE0("../../src/sw/bootrom_ddr3_0.hex"),
        .INIT_FILE_LANE1("../../src/sw/bootrom_ddr3_1.hex"),
        .INIT_FILE_LANE2("../../src/sw/bootrom_ddr3_2.hex"),
        .INIT_FILE_LANE3("../../src/sw/bootrom_ddr3_3.hex"),
        .UART_BAUD_DIV  ((CPU_HZ + 57600) / 115200),   // 234 at 27 MHz, 176 at 20.25 MHz
        .CLOCK_FREQ_HZ  (CPU_HZ),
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
        .DDR3_RD_LAT    (12),
        // Periodic read re-calibration (drift follow). Safe here: the
        // scratch line at DDR3 128 MiB is outside Linux's 64 MiB memory
        // node, so no DT reservation is needed. ~0.5 s cadence.
`ifdef DDR3_NO_RECAL
        .DDR3_RECAL_ENABLE(0)
`else
        .DDR3_RECAL_ENABLE(1)
`endif
    ) u_top (
        .i_clk           (cpu_clk),
        .i_rst           (reset),
        .i_clk_mem       (pclk),
        .i_rst_mem       (reset_mem),
        .o_gpio_out      (gpio_out),
        .o_success       (),
        .o_exit          (),
        .o_debug_pc      (debug_pc),
        .o_trace         (cpu_trace),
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
        .o_ddr3_dly_sdtap(phy_dly_sdtap),
        .o_ddr3_dly_value(phy_dly_value),
        .o_ddr3_dly_setn (phy_dly_setn),
        .o_ddr3_init_done(ddr3_init_done),
        // Legacy SPI master: unused on this board (native SD is wired
        // below); leave the outputs dangling and tie the input high.
        .o_spi_sclk      (),
        .o_spi_mosi      (),
        .o_spi_cs_n      (),
        .i_spi_miso      (1'b1),
        // Native-SD 4-bit host: CLK direct, CMD/DAT through IOBUFs.
        .o_sd_clk        (sd_clk),
        .o_sd_cmd        (sd_cmd_o),
        .o_sd_cmd_oe     (sd_cmd_oe),
        .i_sd_cmd        (sd_cmd_i),
        .o_sd_dat        (sd_dat_o),
        .o_sd_dat_oe     (sd_dat_oe),
        .i_sd_dat        (sd_dat_i),
        .i_sd_cd         (sd_cd),
        .i_eth_clk       (rmii_txclk),
        .o_eth_txd       (rmii_txd),
        .o_eth_txen      (rmii_txen),
        .i_eth_rxd       (rmii_rxd),
        .i_eth_crs_dv    (rmii_crs_dv),
        .o_eth_mdc       (rmii_mdc),
        .o_eth_mdio_out  (eth_mdio_o),
        .o_eth_mdio_oe   (eth_mdio_oe),
        .i_eth_mdio_in   (eth_mdio_i),
        .o_eth_rst_n     (rmii_rstn)
    );

    IOBUF u_eth_mdio (.O(eth_mdio_i), .IO(rmii_mdio), .I(eth_mdio_o), .OEN(!eth_mdio_oe));

    // microSD CMD / DAT tri-state buffers (Gowin IOBUF: OEN=0 drives).
    IOBUF u_sd_cmd (.O(sd_cmd_i), .IO(sd_cmd), .I(sd_cmd_o), .OEN(!sd_cmd_oe));
    genvar gi;
    generate
        for (gi = 0; gi < 4; gi = gi + 1) begin : g_sd_dat
            IOBUF u_sd_dat (.O(sd_dat_i[gi]), .IO(sd_dat[gi]), .I(sd_dat_o[gi]), .OEN(!sd_dat_oe));
        end
    endgenerate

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
        .i_dly_sdtap  (phy_dly_sdtap),
        .i_dly_value  (phy_dly_value),
        .i_dly_setn   (phy_dly_setn),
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
`ifndef TRACE_NONE
    // ---- CPU trace transmitter ----
    // Default: RVT v1 stream (CpuTraceTx). CPU_TRACE_P1 (make CPU_TRACE_P1=1):
    // phase-1 easycdr_trace change records, readable by the existing 25K
    // easycdr_trace capture / web UI without changes.
    logic tclk_ser, tclk_par, tpll_lock;
    rPLL #(
        .FCLKIN          ("27"),
        .DYN_IDIV_SEL    ("false"),
`ifdef TRACE_RATE_1G
        .IDIV_SEL        (1),        // /2
        .DYN_FBDIV_SEL   ("false"),
        .FBDIV_SEL       (36),       // x37 -> 499.5 MHz
        .DYN_ODIV_SEL    ("false"),
        .ODIV_SEL        (2),        // VCO 999 MHz
`else
        // 742.5 Mbps (default): at 999 Mbps a saturated link shows ~1e-5
        // symbol errors even from a quiet design and far more next to the
        // CPU + DDR3; 742.5 Mbps measured error-free (doc/cpu_trace.md)
        .IDIV_SEL        (3),        // /4
        .DYN_FBDIV_SEL   ("false"),
        .FBDIV_SEL       (54),       // x55 -> 371.25 MHz
        .DYN_ODIV_SEL    ("false"),
        .ODIV_SEL        (2),        // VCO 742.5 MHz
`endif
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
    ) u_trace_pll (
        .CLKOUT  (tclk_ser),
        .LOCK    (tpll_lock),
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
        .DIV_MODE("5"),
        .GSREN   ("false")
    ) u_trace_clkdiv (
        .CLKOUT(tclk_par),
        .HCLKIN(tclk_ser),
        .RESETN(tpll_lock),
        .CALIB (1'b0)
    );

    logic [9:0] trace_symbol;
`ifdef CPU_TRACE_P1
    // Hold the last retire record; the change-record core emits one record
    // per new value (consecutive identical records, e.g. `j .`, collapse).
    // A trap is pc | 1 with the cause in the instruction field.
    logic [63:0] trace_sig;
    always_ff @(posedge cpu_clk) begin
        if (reset)
            trace_sig <= '0;
        else if (cpu_trace.valid)
            trace_sig <= {cpu_trace.insn, cpu_trace.pc};
        else if (cpu_trace.trap)
            trace_sig <= {26'b0, cpu_trace.cause, cpu_trace.pc | 32'd1};
    end

    trace_easycdr_trace_tx #(
        .WIDTH       (64),
        .TS_BITS     (24),           // 27 MHz CPU cycles
        .FIFO_AW     (9),            // 512 records (BSRAM) to absorb retire bursts
        .FIFO_RAM    ("block"),
        .SYNC_STAGES (0),            // trace_sig is synchronous to the CPU clock
        .HAS_PERIODIC(0),
        .HAS_TRIGGER (0),
        .CFG_HASH    (32'h514818d5)  // cpu_trace_p1.map (fpga_samples host/tracemap.py)
    ) u_trace_tx (
        .sclk         (cpu_clk),
        .srstn        (!reset),
        .sig          (trace_sig),
        .clk          (tclk_par),
        .rstn         (tpll_lock),
        .i_enable     (1'b1),
        .i_ignore_mask(64'b0),
        .i_desc_req   (1'b0),
        .i_periodic_en(1'b0),
        .i_change_dis (1'b0),
        .i_tick_dis   (1'b0),
        .i_period     (24'd0),
        .i_arm        (1'b0),
        .i_trig_mask  (64'b0),
        .i_trig_value (64'b0),
        .i_post       (16'd0),
        .i_map_req    (1'b0),
        .i_map_len    (8'd0),
        .o_map_addr   (),
        .i_map_data   (8'd0),
        .o_symbol     (trace_symbol),
        .o_overflow   (),
        .o_armed      (),
        .o_triggered  (),
        .o_done       ()
    );
`else
    // RVT v1 (doc/cpu_trace.md). Instruction words on; records that do not
    // fit the 512-entry FIFO are dropped and the stream re-synchronises.
    // TRACE_SYNC_LOG2 (default 12) can be lowered for short raw captures.
    // TRACE_PIPE (make TRACE_PIPE=1): pipeline trace, STALL packets between
    // the retires (doc/pipeline_trace.md). Needs a receiver that knows them.
`ifndef TRACE_SYNC_LOG2
`define TRACE_SYNC_LOG2 12
`endif
`ifdef TRACE_PIPE
    localparam bit TRACE_PIPE_EN = 1'b1;
`else
    localparam bit TRACE_PIPE_EN = 1'b0;
`endif
    riscv_core_CpuTraceTx #(
        .FIFO_AW         (9),
        .FIFO_RAM        ("block"),
        .SYNC_PERIOD_LOG2(`TRACE_SYNC_LOG2),
        .TIME_PERIOD_LOG2(16),         // ~1.6 ms at 40 MHz
        .PIPE            (TRACE_PIPE_EN)
    ) u_trace_tx (
        .i_clk      (cpu_clk),
        .i_rst      (reset),
        .i_trace    (cpu_trace),
        .i_en       (1'b1),
        .i_word     (1'b1),
        .o_drop     (),
        .i_link_clk (tclk_par),
        .i_link_rstn(tpll_lock),
        .o_symbol   (trace_symbol)
    );
`endif

    // TRACE_MUTE (diagnostic build): the serializer input is gated by GPIO
    // bit 31 (0 after reset = muted, output pins static) so the transmitter
    // logic stays in the design but the pins do not toggle.
    logic [9:0] trace_d;
`ifdef TRACE_MUTE
    assign trace_d = gpio_out[31] ? trace_symbol : 10'b0;
`else
    assign trace_d = trace_symbol;
`endif
    logic trace_ser;
    OSER10 #(
        .GSREN("false"),
        .LSREN("true")
    ) u_trace_oser (
        .Q    (trace_ser),
        .D0   (trace_d[0]),
        .D1   (trace_d[1]),
        .D2   (trace_d[2]),
        .D3   (trace_d[3]),
        .D4   (trace_d[4]),
        .D5   (trace_d[5]),
        .D6   (trace_d[6]),
        .D7   (trace_d[7]),
        .D8   (trace_d[8]),
        .D9   (trace_d[9]),
        .PCLK (tclk_par),
        .FCLK (tclk_ser),
        .RESET(!tpll_lock)
    );
`else
    // TRACE_NONE (diagnostic build): no trace PLL / transmitter / serializer
    logic trace_ser;
    assign trace_ser = 1'b0;
`endif
    // R11 (A pad, where the tools put trace_p) is PMOD pin 2 = L1_P: no inversion.
    ELVDS_OBUF u_trace_obuf (
        .I (trace_ser),
        .O (trace_p),
        .OB(trace_n)
    );

    assign led = ~{ddr3_init_done, gpio_out[4:0]};
endmodule

`default_nettype wire

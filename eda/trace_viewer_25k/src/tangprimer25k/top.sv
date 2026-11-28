// CPU trace viewer on the Tang Primer 25K (doc/cpu_trace.md phase 4).
//
//   pmod2 (G11/G10): ExtEasyCDR receiver lane L0 <- Primer 20K RVT trace
//                    (742.5 Mbps 8b10b; EasyCDR IP, 370.83 MHz x 4 phases)
//   pmod0           : Sipeed Pmod DVI, 1280 x 720 (74.17 MHz pixel clock,
//                    OSER10 at 370.83 MHz, emulated LVDS outputs)
//   NO_DVI (with USB_HS, make USB=1 DVI=0): no video output, same pins as USB=1 (PINS=swap: EasyCDR pmod2, USB pmod0)
//                    and the Pmod USB HS Single goes to pmod0 (bank 1 HCLK)
//   USB_HS build    : ExtEasyCDR on pmod0 (bank 1 HCLK: 4 phases), Pmod USB HS
//                    Single on pmod2 and the DVI on pmod1 (bank 6/7 HCLK group:
//                    960 MHz IDES16/OSER16 + 370.83 MHz OSER10). Sharing the
//                    EasyCDR's group with the DVI (same net) does not place.
//   UART (C3 / B3)  : 115200 bps console of the viewer CPU
//   H11 button      : pipeline view toggle (firmware, GPIO_IN[0]); hold 2 s to reset
// riscv_core_TopViewer (Veryl): Core + 32 KiB BSRAM (firmware
// eda/trace_viewer_25k/sw) + TextConsoleHd + RvtView.
// Clocks: pll_rx_371m_4ph EasyCDR 4 x 370.83 MHz (-> pclk_rx 92.71), pll_dvi_371m DVI 370.83 MHz
//   (CLKDIV /5 -> clk_pix 74.17), CPU 40 MHz from pll_usb clkout2
//   USB   pll_usb 60 MHz -> pll_hs960 960 MHz -> CLKDIV /8 os_pclk 120 -> /2 register clk60 60
//         (a second CLKDIV for clk60 starts at a random phase on every load; 50 -> 960 MHz in one
//         PLL needs PFD 10 MHz, below the PLLA range of 19..87.5 MHz)
module top (
    input  wire       clk_in,       // 50 MHz
    input  wire       reset_in_pin, // push button, active high
    input  wire       i_serial_p,
    input  wire       i_serial_n,
`ifndef NO_DVI
    output wire       tmds_clk_p,
    output wire       tmds_clk_n,
    output wire [2:0] tmds_data_p,
    output wire [2:0] tmds_data_n,
`endif
    output wire       uart_txd,
    input  wire       uart_rxd,
    output wire       led_lock,     // link aligned
    output wire       led_sync,     // heartbeat from the firmware
    output wire       led_err
`ifdef USB_HS
    ,
    inout  wire       usb_dp,       // dx pair (LVCMOS33D bidirectional, P side; N follows)
    inout  wire       usb_dn,
    input  wire       usb_cmp_dp,   // D+ comparator (LVDS25 input, N = VREF)
    input  wire       usb_cmp_dp_n,
    inout  wire       usb_term_dp,
    inout  wire       usb_term_dn,
    output wire       usb_pullup,
    input  wire       vbus_det
`endif
);
    // H11: a short press goes to the firmware (GPIO_IN[0]: pipeline view toggle), holding it
    // for 2 s resets
    reg [1:0]  btn_sync = 2'b00;
    reg [26:0] btn_cnt = 27'd0;
    reg        btn_long = 1'b0;
    always @(posedge clk_in) begin
        btn_sync <= {btn_sync[0], reset_in_pin};
        if (!btn_sync[1]) begin
            btn_cnt  <= 27'd0;
            btn_long <= 1'b0;
        end else if (btn_cnt != 27'd100_000_000) btn_cnt <= btn_cnt + 27'd1;
        else btn_long <= 1'b1;
    end
`ifdef NO_RESET_BTN
    wire reset_in = 1'b0;         // (debug: button ignored)
`else
    wire reset_in = btn_long;
`endif
    // ---- EasyCDR PLL (4 phases) ----
    // (one PLL for the EasyCDR phases + DVI + CPU (/28) was tried: on some loads none of its clocks
    // worked - DVI garbled, CPU stopped, no trace - so they stay on separate PLLs)
    wire pll_rx_lock;
    wire rxclk_500m_0 /* synthesis syn_keep=1 */;
    wire rxclk_500m_90, rxclk_500m_180, rxclk_500m_270;
    pll_rx_371m_4ph u_pll_rx(
        .lock(pll_rx_lock), .clkout0(rxclk_500m_0), .clkout1(rxclk_500m_90),
        .clkout2(rxclk_500m_180), .clkout3(rxclk_500m_270), .clkin(clk_in));

    // ---- CPU clock / reset ----
    // 40 MHz from pll_usb clkout2 in every build (the viewer at 50 MHz from clk_in closed with
    // ~0 ns of slack); the USB build also uses pll_usb's 60 MHz output (below)
    wire clk, cpu_pll_lock;
`ifndef USB_HS
    pll_usb u_pll_cpu(.lock(cpu_pll_lock), .clkout0(), .clkout1(), .clkout2(clk), .clkout3(),
                      .clkin(clk_in), .psdir(1'b0), .pspulse(1'b0));
`endif
    wire rst;
    reset_seq #(.RESET_DELAY_CYCLES(16)) u_rst_cpu (.reset_in(reset_in || !cpu_pll_lock), .clock(clk), .reset_out(rst));

    // ---- EasyCDR receiver ----
    wire       pclk_rx, rx_reset, rx_data_en, rx_align, rx_decerr;
    wire [9:0] rx_data;
    EasyCDR_Top u_EasyCDR_Top(
        .rxp_i(i_serial_p), .rxn_i(i_serial_n), .rstn_i(~reset_in),
        .pll_clkin_i(clk_in), .pll_clkout0_i(rxclk_500m_0), .pll_clkout1_i(rxclk_500m_90),
        .pll_clkout2_i(rxclk_500m_180), .pll_clkout3_i(rxclk_500m_270), .pll_lock_i(pll_rx_lock),
        .share_clk0_o(), .share_clk1_o(), .share_clk2_o(), .share_clk3_o(),
        .share_clk4_o(pclk_rx), .share_reset_o(rx_reset),
        .align_flag_o(rx_align), .error_o(rx_decerr), .dout_o(rx_data), .dout_en_o(rx_data_en));
    wire rx_word_en = rx_data_en && rx_align;

    // ---- DVI clocks: 370.83 MHz serial, /5 pixel ----
    wire pll_dvi_lock, clk_ser, clk_pix;
    pll_dvi_371m u_pll_dvi(.lock(pll_dvi_lock), .clkout0(clk_ser), .clkin(clk_in));
    CLKDIV u_clkdiv_pix(.HCLKIN(clk_ser), .RESETN(pll_dvi_lock), .CALIB(1'b0), .CLKOUT(clk_pix));
    defparam u_clkdiv_pix.DIV_MODE = "5";
    wire rst_pix;
    reset_seq #(.RESET_DELAY_CYCLES(8)) u_rst_pix (.reset_in(reset_in || !pll_dvi_lock), .clock(clk_pix), .reset_out(rst_pix));

    // ---- USB EP1 byte stream <-> viewer CPU (UsbPipe at 0xA000_3000) ----
    wire       pipe_clk, pipe_rst, pipe_cfg;
    wire       pipe_tx_valid, pipe_tx_ready, pipe_rx_valid, pipe_rx_ready;
    wire [31:0] debug_pc;
    wire [7:0] pipe_tx_data, pipe_rx_data;
`ifndef USB_HS
    assign pipe_clk = clk;
    assign pipe_rst = rst;
    assign pipe_cfg = 1'b0;
    assign pipe_tx_ready = 1'b0;
    assign pipe_rx_valid = 1'b0;
    assign pipe_rx_data  = 8'd0;
`endif

    // ---- viewer SoC ----
    reg [1:0] btn_cpu = 2'b00;
    always @(posedge clk) btn_cpu <= {btn_cpu[0], btn_sync[1]};
    wire [31:0] gpio_out;
    wire [23:0] video_data;
    wire        video_de, video_hs, video_vs;
    riscv_core_TopViewer #(
        .INIT_FILE_LANE0("../../sw/viewer_0.hex"),
        .INIT_FILE_LANE1("../../sw/viewer_1.hex"),
        .INIT_FILE_LANE2("../../sw/viewer_2.hex"),
        .INIT_FILE_LANE3("../../sw/viewer_3.hex"),
        .FONT_PATH("../../src/font8x16.hex"),
        .UART_BAUD_DIV(347),
        .CLOCK_FREQ_HZ(32'd40_000_000)
    ) u_viewer (
        .i_clk(clk), .i_rst(rst),
        .o_gpio_out(gpio_out), .i_gpio_in({31'd0, btn_cpu[1]}),
        .i_uart_rx(uart_rxd), .o_uart_tx(uart_txd), .o_debug_pc(debug_pc),
        .i_pix_clk(clk_pix), .i_pix_rst(rst_pix),
        .o_video_data(video_data), .o_video_de(video_de), .o_video_hsync(video_hs), .o_video_vsync(video_vs),
        .i_rx_clk(pclk_rx), .i_rx_rst(rx_reset),
        .i_rx_valid(rx_word_en), .i_rx_word(rx_data[8:0]), .i_rx_err(rx_decerr), .i_rx_align(rx_align),
        .i_usb_clk(pipe_clk), .i_usb_rst(pipe_rst), .i_usb_configured(pipe_cfg),
        .o_usb_tx_valid(pipe_tx_valid), .o_usb_tx_data(pipe_tx_data), .i_usb_tx_ready(pipe_tx_ready),
        .i_usb_rx_valid(pipe_rx_valid), .i_usb_rx_data(pipe_rx_data), .o_usb_rx_ready(pipe_rx_ready));

`ifndef NO_DVI
    // ---- TMDS ----
    wire [9:0] dvi_clock, dvi_data0, dvi_data1, dvi_data2;
    dvi_out u_dvi_out(
        .clock(clk_pix), .reset(rst_pix),
        .video_data(video_data), .video_de(video_de), .video_hsync(video_hs), .video_vsync(video_vs),
        .dvi_clock(dvi_clock), .dvi_data0(dvi_data0), .dvi_data1(dvi_data1), .dvi_data2(dvi_data2));
    wire [3:0] ser;
    wire [9:0] lanes [4];
    assign lanes[0] = dvi_data0;
    assign lanes[1] = dvi_data1;
    assign lanes[2] = dvi_data2;
    assign lanes[3] = dvi_clock;
    genvar gi;
    generate
`ifdef USB_HS
        // USB_HS: the clock lane's pins (pmod1 4/10 = L5/K5) sit in bank 1 with the EasyCDR's
        // HCLK; send the pixel clock through an ODDR (no FCLK) instead of an OSER10
        ODDR u_oddr_ck(.Q0(ser[3]), .Q1(), .D0(1'b1), .D1(1'b0), .TX(1'b0), .CLK(clk_pix));
        for (gi = 0; gi < 3; gi = gi + 1) begin : g_ser
`else
        for (gi = 0; gi < 4; gi = gi + 1) begin : g_ser
`endif
            OSER10 u_oser(
                .Q(ser[gi]),
                .D0(lanes[gi][0]), .D1(lanes[gi][1]), .D2(lanes[gi][2]), .D3(lanes[gi][3]), .D4(lanes[gi][4]),
                .D5(lanes[gi][5]), .D6(lanes[gi][6]), .D7(lanes[gi][7]), .D8(lanes[gi][8]), .D9(lanes[gi][9]),
                .PCLK(clk_pix), .FCLK(clk_ser), .RESET(rst_pix));
        end
    endgenerate
    ELVDS_OBUF u_obuf_d0 (.I(ser[0]), .O(tmds_data_p[0]), .OB(tmds_data_n[0]));
    ELVDS_OBUF u_obuf_d1 (.I(ser[1]), .O(tmds_data_p[1]), .OB(tmds_data_n[1]));
    ELVDS_OBUF u_obuf_d2 (.I(ser[2]), .O(tmds_data_p[2]), .OB(tmds_data_n[2]));
    ELVDS_OBUF u_obuf_ck (.I(ser[3]), .O(tmds_clk_p),     .OB(tmds_clk_n));
`endif

`ifdef USB_HS
    // ---- USB 2.0 HS device (Pmod USB HS Single, eda/pmod_usb_hs) ----
    // 50 MHz -> pll_usb 60 MHz -> pll_hs960 960 MHz -> PHY: CLKDIV /8 pclk 120, pclk / 2 (register) clk60 60
    wire usb_pll_lock, usb_60m, os_lock;
    assign cpu_pll_lock = usb_pll_lock;
    wire os_f960 /* synthesis syn_keep=1 */;
    pll_usb u_pll_usb(.lock(usb_pll_lock), .clkout0(), .clkout1(usb_60m), .clkout2(clk), .clkout3(),
                      .clkin(clk_in), .psdir(1'b0), .pspulse(1'b0));
    pll_hs960 u_pll_os(.lock(os_lock), .clkout0(os_f960), .clkout1(), .clkin(usb_60m));
    wire clk60 /* synthesis syn_keep=1 */;
    wire os_pclk /* synthesis syn_keep=1 */;
    wire rst60_phy;
    reg  [3:0] usb_rst_sr = 4'hf;
    always @(posedge clk60) usb_rst_sr <= {usb_rst_sr[2:0], ~usb_pll_lock | ~os_lock | rst60_phy};
    wire usb_rst = usb_rst_sr[3];

    wire [7:0] utmi_data_out, utmi_data_in;
    wire       utmi_txvalid, utmi_txready, utmi_rxactive, utmi_rxvalid, utmi_rxerror, utmi_termselect;
    wire [1:0] utmi_linestate, utmi_opmode, utmi_xcvrselect;
    wire       usb_hs, usb_configured;
    // vendor status (request 0x01): 'VW' = viewer + {hs, configured}; after vendor OUT 0x02 with
    // wValue 1: the CPU's PC (debug, sampled across clock domains), 2: EP1 OUT bytes / pipe pops
    wire [15:0] usb_vreg;
    reg  [15:0] dbg_rx_bytes = 16'd0;
    reg  [15:0] dbg_tx_bytes = 16'd0;
    always @(posedge clk60) if (pipe_rx_valid && pipe_rx_ready) dbg_rx_bytes <= dbg_rx_bytes + 16'd1;
    always @(posedge clk60) if (pipe_tx_valid && pipe_tx_ready) dbg_tx_bytes <= dbg_tx_bytes + 16'd1;
    // 3: {pipe TX valid, pipe TX ready (UsbDevice has room), configured, EP1 IN bytes taken}
    // 4: trace link {rx_align, rx_decerr, PLL-A lock, PLL-A up, 12'd0, received words (pclk_rx)}
    reg  [15:0] dbg_rx_words = 16'd0;
    always @(posedge pclk_rx) if (rx_word_en) dbg_rx_words <= dbg_rx_words + 16'd1;
    wire [31:0] usb_vstat = usb_vreg[2:0] == 3'd1 ? debug_pc :
                            usb_vreg[2:0] == 3'd2 ? {16'd0, dbg_rx_bytes} :
                            usb_vreg[2:0] == 3'd3 ? {pipe_tx_valid, pipe_tx_ready, usb_configured, 13'd0, dbg_tx_bytes} :
                            usb_vreg[2:0] == 3'd4 ? {rx_align, rx_decerr, pll_rx_lock, pll_dvi_lock, 12'd0, dbg_rx_words} :
                                                    {8'h56, 8'h57, 14'd0, usb_hs, usb_configured};
    `ifdef USB_FS_ONLY
    localparam bit USB_HS_CAPABLE = 1'b0;   // make USB=1 USB_FS=1: full speed only (bring-up step 2 of eda/pmod_usb_hs SINGLE_PMOD.md)
`else
    localparam bit USB_HS_CAPABLE = 1'b1;
`endif
    UsbDevice #(.HS_CAPABLE(USB_HS_CAPABLE), .CLK_PER_US(60), .BULK_FIFO_DEPTH(1024), .EP1_STREAM(1), .STREAM_FLUSH_US(1000)) u_usb_dev (
        .i_clk(clk60), .i_rst(usb_rst),
        .o_utmi_data_out(utmi_data_out), .o_utmi_txvalid(utmi_txvalid), .i_utmi_txready(utmi_txready),
        .i_utmi_data_in(utmi_data_in), .i_utmi_rxactive(utmi_rxactive), .i_utmi_rxvalid(utmi_rxvalid),
        .i_utmi_rxerror(utmi_rxerror), .i_utmi_linestate(utmi_linestate),
        .o_utmi_opmode(utmi_opmode), .o_utmi_xcvrselect(utmi_xcvrselect), .o_utmi_termselect(utmi_termselect),
        .o_high_speed(usb_hs), .o_configured(usb_configured), .o_suspended(), .o_reset(),
        .o_address(), .o_frame(), .o_sof(),
        .o_vendor_reg(usb_vreg), .i_vendor_status(usb_vstat),
        // EP1 byte stream: OUT -> UsbPipe RX, UsbPipe TX -> IN (snapshots, U2)
        .o_rx_valid(pipe_rx_valid), .o_rx_data(pipe_rx_data), .i_rx_ready(pipe_rx_ready),
        .i_tx_valid(pipe_tx_valid), .i_tx_data(pipe_tx_data), .o_tx_ready(pipe_tx_ready));
    assign pipe_clk = clk60;
    assign pipe_rst = usb_rst;
    assign pipe_cfg = usb_configured;
    wire phy_pullup;
    usb_phy_gowin_sl #(.CMP1(1), .CLK60_FAB(1), .HS_EN(USB_HS_CAPABLE)) u_usb_phy(
        .clk_ref_i(clk_in), .rstn_ref_i(~reset_in), .pll_lock_i(os_lock & usb_pll_lock),
        .fclk_i(os_f960), .fclk480_i(1'b0), .pclk_o(os_pclk), .clk60_o(clk60), .rst60_o(rst60_phy), .rst_i(usb_rst),
        .i_scan_freeze(1'b0), .i_scan_ofs(1'b0), .i_scan_class(2'd0), .i_hist_run(1'b0), .o_hist(),
        .o_samples(), .o_cmp_dbg(), .o_tx_oe(), .o_mon_line(),
        .utmi_data_out_i(utmi_data_out), .utmi_txvalid_i(utmi_txvalid), .utmi_txready_o(utmi_txready),
        .utmi_data_in_o(utmi_data_in), .utmi_rxactive_o(utmi_rxactive), .utmi_rxvalid_o(utmi_rxvalid),
        .utmi_rxerror_o(utmi_rxerror), .utmi_linestate_o(utmi_linestate),
        .utmi_opmode_i(utmi_opmode), .utmi_xcvrselect_i(utmi_xcvrselect), .utmi_termselect_i(utmi_termselect),
        .usb_dxp_io(usb_dp), .usb_dxn_io(usb_dn),
        .usb_rxdp_p_i(usb_cmp_dp), .usb_rxdp_n_i(usb_cmp_dp_n),
        .usb_rxdn_p_i(1'b0), .usb_rxdn_n_i(1'b1),
        .usb_pullup_en_o(phy_pullup), .usb_term_dp_o(usb_term_dp), .usb_term_dn_o(usb_term_dn),
        .usb_term_dp_i(usb_term_dp), .usb_term_dn_i(usb_term_dn));
    assign usb_pullup = phy_pullup & ~usb_rst;
`endif

    // ---- LEDs (active low on the dock) ----
    assign led_lock = ~rx_align;
    assign led_sync = ~gpio_out[0];
`ifdef USB_HS
    assign led_err  = ~usb_configured;          // USB_HS: lit when enumerated
`else
    assign led_err  = ~rx_decerr;
`endif
endmodule

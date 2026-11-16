// CPU trace viewer on the Tang Primer 25K (doc/cpu_trace.md phase 4).
//
//   pmod2 (G11/G10): ExtEasyCDR receiver lane L0 <- Primer 20K RVT trace
//                    (742.5 Mbps 8b10b; EasyCDR IP, 370.83 MHz x 4 phases)
//   pmod0           : Sipeed Pmod DVI, 1280 x 720 (74.17 MHz pixel clock,
//                    OSER10 at 370.83 MHz, emulated LVDS outputs)
//   UART (C3 / B3)  : 115200 bps console of the viewer CPU
//   H11 button      : reset
// riscv_core_TopViewer (Veryl): Core + 32 KiB BSRAM (firmware
// eda/trace_viewer_25k/sw) + TextConsoleHd + RvtView, CPU at 50 MHz.
module top (
    input  wire       clk_in,       // 50 MHz
    input  wire       reset_in,     // push button, active high
    input  wire       i_serial_p,
    input  wire       i_serial_n,
    output wire       tmds_clk_p,
    output wire       tmds_clk_n,
    output wire [2:0] tmds_data_p,
    output wire [2:0] tmds_data_n,
    output wire       uart_txd,
    input  wire       uart_rxd,
    output wire       led_lock,     // link aligned
    output wire       led_sync,     // heartbeat from the firmware
    output wire       led_err
);
    // ---- CPU clock / reset ----
    wire clk = clk_in;
    wire rst;
    reset_seq #(.RESET_DELAY_CYCLES(16)) u_rst_cpu (.reset_in(reset_in), .clock(clk), .reset_out(rst));

    // ---- EasyCDR receiver ----
    wire pll_rx_lock;
    wire rxclk_500m_0 /* synthesis syn_keep=1 */;
    wire rxclk_500m_90, rxclk_500m_180, rxclk_500m_270;
    pll_rx_371m_4ph u_pll_rx(
        .lock(pll_rx_lock), .clkout0(rxclk_500m_0), .clkout1(rxclk_500m_90),
        .clkout2(rxclk_500m_180), .clkout3(rxclk_500m_270), .clkin(clk_in));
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

    // ---- viewer SoC ----
    wire [31:0] gpio_out;
    wire [23:0] video_data;
    wire        video_de, video_hs, video_vs;
    riscv_core_TopViewer #(
        .INIT_FILE_LANE0("../../sw/viewer_0.hex"),
        .INIT_FILE_LANE1("../../sw/viewer_1.hex"),
        .INIT_FILE_LANE2("../../sw/viewer_2.hex"),
        .INIT_FILE_LANE3("../../sw/viewer_3.hex"),
        .FONT_PATH("../../src/font8x16.hex"),
        .UART_BAUD_DIV(434),
        .CLOCK_FREQ_HZ(32'd50_000_000)
    ) u_viewer (
        .i_clk(clk), .i_rst(rst),
        .o_gpio_out(gpio_out), .i_gpio_in(32'd0),
        .i_uart_rx(uart_rxd), .o_uart_tx(uart_txd), .o_debug_pc(),
        .i_pix_clk(clk_pix), .i_pix_rst(rst_pix),
        .o_video_data(video_data), .o_video_de(video_de), .o_video_hsync(video_hs), .o_video_vsync(video_vs),
        .i_rx_clk(pclk_rx), .i_rx_rst(rx_reset),
        .i_rx_valid(rx_word_en), .i_rx_word(rx_data[8:0]), .i_rx_err(rx_decerr), .i_rx_align(rx_align));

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
        for (gi = 0; gi < 4; gi = gi + 1) begin : g_ser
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

    // ---- LEDs (active low on the dock) ----
    assign led_lock = ~rx_align;
    assign led_sync = ~gpio_out[0];
    assign led_err  = ~rx_decerr;
endmodule

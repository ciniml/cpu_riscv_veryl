// Trace viewer (Tang Primer 25K) timing constraints.
create_clock -name clk_in -period 20 -waveform {0 10} [get_ports {clk_in}]
// CPU: PLL-A clkout5 = 1112.5 MHz / 28 = 39.73 MHz
create_clock -name clk_cpu -period 25.169 -waveform {0 12.584} [get_nets {clk}]
// EasyCDR receiver: 370.83 MHz x 4 phases, pclk_rx = 92.71 MHz (clk_in x 89/48)
create_clock -name rxclk_500m_0   -period 2.6966 -waveform {0 1.3483} [get_nets {rxclk_500m_0}]
create_clock -name rxclk_500m_90  -period 2.6966 -waveform {0 1.3462} [get_nets {rxclk_500m_90}]
create_clock -name rxclk_500m_180 -period 2.6966 -waveform {0 1.3462} [get_nets {rxclk_500m_180}]
create_clock -name rxclk_500m_270 -period 2.6966 -waveform {0 1.3462} [get_nets {rxclk_500m_270}]
create_generated_clock -name pclk_rx -source [get_ports {clk_in}] -master_clock clk_in -divide_by 48 -multiply_by 89 [get_nets {pclk_rx}]
// DVI: 370.83 MHz serial (PLL-A clkout4), 74.17 MHz pixel
create_clock -name clk_ser -period 2.6966 -waveform {0 1.3483} [get_nets {clk_ser}]
create_clock -name clk_pix -period 13.483 -waveform {0 6.7415} [get_nets {clk_pix}]
// USB: pll_usb 60 MHz -> pll_hs960 960 MHz -> CLKDIV /8: os_pclk 120 MHz; pclk / 2 in a register: clk60 60 MHz
create_clock -name usb_60m -period 16.6667 -waveform {0 8.3333} [get_nets {usb_60m}]
create_clock -name os_f960 -period 1.0417 -waveform {0 0.5208} [get_nets {os_f960}]
create_clock -name os_pclk -period 8.3333 -waveform {0 4.1667} [get_nets {u_usb_phy/pclk}]
// clk60 = pclk / 2 from a register in the PHY. Gowin's STA starts a generated clock at the net
// (the register's clock-to-out and global insertion, d = 2..7 ns, are not included); the PHY's
// crossings are arranged to work for any such d (see usb_phy_gowin_sl.v, CLK60_FAB)
create_generated_clock -name clk60 -source [get_nets {u_usb_phy/pclk}] -master_clock os_pclk -divide_by 2 [get_nets {clk60}]
set_false_path -from [get_clocks {os_pclk}] -to [get_clocks {os_f960}]
// OSER10 RESET (asynchronous, from the pixel-clock reset synchroniser): no recovery check against FCLK
set_false_path -from [get_clocks {clk_pix}] -to [get_clocks {clk_ser}]
// (after all clocks are defined) all crossings between these domains go through synchronisers
// or dual-clock block RAM (RvtView / rvt_stats / TextConsoleHd / UsbPipe)
set_clock_groups -asynchronous -group [get_clocks {clk_in}] -group [get_clocks {clk_cpu}] -group [get_clocks {pclk_rx rxclk_500m_0 rxclk_500m_90 rxclk_500m_180 rxclk_500m_270}] -group [get_clocks {clk_pix clk_ser}] -group [get_clocks {usb_60m os_f960 os_pclk clk60}]

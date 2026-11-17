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
// all crossings between these domains go through synchronisers or
// dual-clock block RAM (RvtView / rvt_stats / TextConsoleHd)
set_clock_groups -asynchronous -group [get_clocks {clk_in}] -group [get_clocks {clk_cpu}] -group [get_clocks {pclk_rx rxclk_500m_0 rxclk_500m_90 rxclk_500m_180 rxclk_500m_270}] -group [get_clocks {clk_pix clk_ser}]
// OSER10 RESET (asynchronous, from the pixel-clock reset synchroniser): no recovery check against FCLK
set_false_path -from [get_clocks {clk_pix}] -to [get_clocks {clk_ser}]

// Tang Primer 20K timing constraints (cpu_riscv_ddr3)
create_clock -name clock -period 37.037 -waveform {0 18.518} [get_ports {clock}]
// rPLL output: 27 MHz x 11 = 297 MHz (OSER8/IDES8 FCLK, DDR3 CK = 148.5 MHz)
create_clock -name fclk -period 3.367 -waveform {0 1.683} [get_nets {fclk}]
// CLKDIV /4: 74.25 MHz memory-side logic clock
create_clock -name pclk -period 13.468 -waveform {0 6.734} [get_nets {pclk}]
// CPU and DDR3 domains are decoupled inside Ddr3Ctrl (toggle synchronisers)
// Ethernet PHY reference clock (RMII, 50 MHz from the PHY); crossings into the
// CPU domain are gray-code / toggle synchronisers inside EthMac
create_clock -name rmii_txclk -period 20.000 -waveform {0 10.000} [get_ports {rmii_txclk}]
// CPU trace: rPLL 27 x 55/4 = 371.25 MHz serializer + CLKDIV /5 = 74.25 MHz link
// clock (TRACE_RATE=1G: project.tcl rewrites these to 2.002 / 10.010 ns); the
// trace core crosses from the CPU clock with an async FIFO
create_clock -name tclk_ser -period 2.694 -waveform {0 1.347} [get_nets {tclk_ser}]
create_clock -name tclk_par -period 13.468 -waveform {0 6.734} [get_nets {tclk_par}]
set_clock_groups -asynchronous -group [get_clocks {clock}] -group [get_clocks {fclk pclk}] -group [get_clocks {rmii_txclk}] -group [get_clocks {tclk_ser tclk_par}]
report_timing -setup -max_paths 25 -max_common_paths 1
report_timing -hold  -max_paths 25 -max_common_paths 1

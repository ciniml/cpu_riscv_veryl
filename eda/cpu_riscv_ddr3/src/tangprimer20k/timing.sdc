// Tang Primer 20K timing constraints (cpu_riscv_ddr3)
create_clock -name clock -period 37.037 -waveform {0 18.518} [get_ports {clock}]
// DIAGNOSTIC: CPU domain divided to 13.5 MHz (74.074 ns)
create_clock -name cpu_clk -period 74.074 -waveform {0 37.037} [get_nets {cpu_clk}]
// rPLL output: 27 MHz x 11 = 297 MHz (OSER8/IDES8 FCLK, DDR3 CK = 148.5 MHz)
create_clock -name fclk -period 3.367 -waveform {0 1.683} [get_nets {fclk}]
// CLKDIV /4: 74.25 MHz memory-side logic clock
create_clock -name pclk -period 13.468 -waveform {0 6.734} [get_nets {pclk}]
// CPU and DDR3 domains are decoupled inside Ddr3Ctrl (toggle synchronisers)
set_clock_groups -asynchronous -group [get_clocks {clock cpu_clk}] -group [get_clocks {fclk pclk}]
report_timing -setup -max_paths 25 -max_common_paths 1
report_timing -hold  -max_paths 25 -max_common_paths 1

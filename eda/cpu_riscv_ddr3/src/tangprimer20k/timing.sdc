// Tang Primer 20K timing constraints (cpu_riscv_ddr3)
create_clock -name clock -period 37.037 -waveform {0 18.518} [get_ports {clock}]
// rPLL output: 27 MHz x 9 = 243 MHz (OSER8/IDES8 FCLK, DDR3 CK = 121.5 MHz)
create_clock -name fclk -period 4.115 -waveform {0 2.058} [get_nets {fclk}]
// CLKDIV /4: 60.75 MHz memory-side logic clock
create_clock -name pclk -period 16.461 -waveform {0 8.230} [get_nets {pclk}]
// CPU and DDR3 domains are decoupled inside Ddr3Ctrl (toggle synchronisers)
set_clock_groups -asynchronous -group [get_clocks {clock}] -group [get_clocks {fclk pclk}]
report_timing -setup -max_paths 25 -max_common_paths 1
report_timing -hold  -max_paths 25 -max_common_paths 1

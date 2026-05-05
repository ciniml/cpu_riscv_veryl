// Tang Nano 9K timing constraints
// 27 MHz on-board clock = 37.037 ns period
create_clock -name clock -period 37.037 -waveform {0 18.518} [get_ports {clock}]
// cpu_clock is gated by cpu_halt — slightly relaxed period for the gating logic
create_clock -name cpu_clock -period 39.682 -waveform {0 19.841} [get_nets {cpu_clock}]

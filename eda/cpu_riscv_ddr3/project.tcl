set SRC_DIR       [lindex $argv 0]
set RTL_DIR       [lindex $argv 1]
set TARGET        [lindex $argv 2]
set DEVICE_FAMILY [lindex $argv 3]
set DEVICE_PART   [lindex $argv 4]
set PROJECT_NAME  [lindex $argv 5]

set_option -output_base_name ${PROJECT_NAME}
set_device -name $DEVICE_FAMILY $DEVICE_PART

set_option -verilog_std sysv2017
set_option -vhdl_std vhd2008
set_option -print_all_synthesis_warning 1
# T10 (reset button), A13 / C13 (LEDs) are dual-purpose SSPI / READY / DONE pins.
set_option -use_sspi_as_gpio 1
set_option -use_ready_as_gpio 1
set_option -use_done_as_gpio 1

# Veryl-generated SystemVerilog (submodules first, then the top).
add_file -type verilog [file normalize ${RTL_DIR}/riscv_pkg.sv]
add_file -type verilog [file normalize ${RTL_DIR}/bus_if.sv]
add_file -type verilog [file normalize ${RTL_DIR}/line_bus_if.sv]
add_file -type verilog [file normalize ${RTL_DIR}/memory.sv]
add_file -type verilog [file normalize ${RTL_DIR}/gpio.sv]
add_file -type verilog [file normalize ${RTL_DIR}/uart_tx.sv]
add_file -type verilog [file normalize ${RTL_DIR}/uart_rx.sv]
add_file -type verilog [file normalize ${RTL_DIR}/uart.sv]
add_file -type verilog [file normalize ${RTL_DIR}/sys_info.sv]
add_file -type verilog [file normalize ${RTL_DIR}/clint.sv]
add_file -type verilog [file normalize ${RTL_DIR}/plic.sv]
add_file -type verilog [file normalize ${RTL_DIR}/crc32.sv]
add_file -type verilog [file normalize ${RTL_DIR}/pkt_fifo.sv]
add_file -type verilog [file normalize ${RTL_DIR}/eth_mac.sv]
add_file -type verilog [file normalize ${RTL_DIR}/spi_master.sv]
add_file -type verilog [file normalize ${RTL_DIR}/sd_host_ctrl.sv]
add_file -type verilog [file normalize ${RTL_DIR}/dmem_decoder.sv]
add_file -type verilog [file normalize ${RTL_DIR}/c_decoder.sv]
add_file -type verilog [file normalize ${RTL_DIR}/fetch_unit.sv]
add_file -type verilog [file normalize ${RTL_DIR}/mmu.sv]
add_file -type verilog [file normalize ${RTL_DIR}/csr_unit.sv]
add_file -type verilog [file normalize ${RTL_DIR}/core.sv]
add_file -type verilog [file normalize ${RTL_DIR}/bus_range_split.sv]
add_file -type verilog [file normalize ${RTL_DIR}/bus_stub.sv]
add_file -type verilog [file normalize ${RTL_DIR}/icache.sv]
add_file -type verilog [file normalize ${RTL_DIR}/dcache.sv]
add_file -type verilog [file normalize ${RTL_DIR}/line_arbiter.sv]
add_file -type verilog [file normalize ${RTL_DIR}/ddr3_ctrl.sv]
add_file -type verilog [file normalize ${RTL_DIR}/ddr3_phy_gw2a.sv]
add_file -type verilog [file normalize ${RTL_DIR}/top_ddr3.sv]

# Board wrapper
add_file -type verilog [file normalize ${SRC_DIR}/top.sv]
add_file -type verilog [file normalize ${SRC_DIR}/reset_seq.sv]

add_file -type cst [file normalize ${SRC_DIR}/pins.cst]
add_file -type sdc [file normalize ${SRC_DIR}/timing.sdc]

set_option -top_module top
set_option -route_option 1

run all

# Trace viewer (Tang Primer 25K): gw_sh project.tcl SRC_DIR RTL_DIR TARGET FAMILY PART NAME
set SRC_DIR       [lindex $argv 0]
set RTL_DIR       [lindex $argv 1]
set TARGET        [lindex $argv 2]
set DEVICE_FAMILY [lindex $argv 3]
set DEVICE_PART   [lindex $argv 4]
set PROJECT_NAME  [lindex $argv 5]

set_option -output_base_name ${PROJECT_NAME}
set_device -name $DEVICE_FAMILY $DEVICE_PART
set_option -verilog_std sysv2017
set_option -print_all_synthesis_warning 1
set_option -use_cpu_as_gpio 1
set_option -use_i2c_as_gpio 1
set_option -top_module top
set_option -place_option 1
set_option -route_option 2

# Veryl-generated SystemVerilog
foreach f {riscv_pkg bus_if viewer_ram gpio uart_tx uart_rx uart sys_info clint dmem_decoder c_decoder
           fetch_unit mmu csr_unit core text_console_hd rvt_view top_viewer} {
    add_file -type verilog [file normalize ${RTL_DIR}/${f}.sv]
}
set DEP_DIR [file normalize ${RTL_DIR}/../dependencies]
foreach f {rvt_decoder rvt_hist rvt_stats} {
    add_file -type verilog [file normalize ${DEP_DIR}/trace/${f}.sv]
}
add_file -type verilog [file normalize ${RTL_DIR}/../external/dvi_out/dvi_out.sv]

# EasyCDR receiver IP (742.5 Mbps variant) and PLLs
set IP_DIR ${SRC_DIR}/easycdr_1912_742m5
set_option -include_path [file normalize ${IP_DIR}]
add_file -type verilog [file normalize ${IP_DIR}/EasyCDR_Top.v]
add_file -type verilog [file normalize ${IP_DIR}/EasyCDR.v]
add_file -type verilog [file normalize ${SRC_DIR}/pll_rx_371m_4ph.v]
add_file -type verilog [file normalize ${SRC_DIR}/pll_dvi_371m.v]

add_file -type verilog [file normalize ${SRC_DIR}/reset_seq.sv]
add_file -type verilog [file normalize ${SRC_DIR}/top.sv]
add_file -type cst [file normalize ${SRC_DIR}/pins.cst]
add_file -type sdc [file normalize ${SRC_DIR}/timing.sdc]

run all

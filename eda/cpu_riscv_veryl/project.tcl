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
if {${TARGET} == "comprocboard_9k"} {
    set_option -use_sspi_as_gpio 1
}

# Veryl-generated SystemVerilog. The build orders submodules first then Top.
add_file -type verilog [file normalize ${RTL_DIR}/riscv_pkg.sv]
add_file -type verilog [file normalize ${RTL_DIR}/memory.sv]
add_file -type verilog [file normalize ${RTL_DIR}/gpio.sv]
add_file -type verilog [file normalize ${RTL_DIR}/uart_tx.sv]
add_file -type verilog [file normalize ${RTL_DIR}/uart_rx.sv]
add_file -type verilog [file normalize ${RTL_DIR}/uart.sv]
add_file -type verilog [file normalize ${RTL_DIR}/sys_info.sv]
add_file -type verilog [file normalize ${RTL_DIR}/dmem_decoder.sv]
add_file -type verilog [file normalize ${RTL_DIR}/core.sv]
add_file -type verilog [file normalize ${RTL_DIR}/top.sv]
# (sim_top.sv is excluded — it instantiates the simulation behavioural top
#  rather than the synthesizable one with a real GPIO.)

# Board-specific FPGA wrapper + reset sequencer
add_file -type verilog [file normalize ${SRC_DIR}/top.sv]
add_file -type verilog [file normalize ${SRC_DIR}/reset_seq.sv]

add_file -type cst [file normalize ${SRC_DIR}/pins.cst]
add_file -type sdc [file normalize ${SRC_DIR}/timing.sdc]

set_option -top_module top

run all

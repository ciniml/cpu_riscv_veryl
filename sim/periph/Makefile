# Spike-driven system simulation (doc/spike_periph_sim.md): Spike runs the
# CPU + DRAM, Verilator runs SimPeriph (UART/CLINT/PLIC/EthMac/...) plus the
# RMII host and MDIO PHY models. Needs SPIKE (local.mk) as sim/linux does.
#
#   make                          build obj_dir/Vtb_periph
#   make linux BR_OUT=...         OpenSBI + Linux to the shell (input_linux.txt)
#   make linux-eth BR_OUT=...     + Ethernet driver: ping the host model
ROOT     := $(abspath ../..)
VERILATOR ?= verilator
-include $(ROOT)/local.mk
-include $(ROOT)/eda/local.mk
FILELIST := $(ROOT)/riscv_core.f
SRCS := $(shell grep -v 'tb_\|sim_top\|riscv_test_harness\|bus_wait_inserter\|ddr3_phy_gw2a\|gowin_sim_models' $(FILELIST))
SPIKE      ?= spike
SPIKE_ROOT := $(abspath $(dir $(SPIKE))..)
SPIKE_INC  := $(SPIKE_ROOT)/include
SPIKE_LIB  := $(SPIKE_ROOT)/lib
CFLAGS  := -std=c++17 -O2 -I$(SPIKE_INC) -I$(SPIKE_INC)/riscv -I$(SPIKE_INC)/softfloat -I$(SPIKE_INC)/fesvr
LDFLAGS := -L$(SPIKE_LIB) -lriscv -lsoftfloat -ldisasm -lfesvr -Wl,-rpath,$(SPIKE_LIB)
VFLAGS := --cc --exe --build -j 8 -O2 --top-module tb_periph --Mdir obj_dir \
          -Wno-MULTITOP -Wno-PINMISSING -Wno-UNSIGNED -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-UNUSEDSIGNAL
SIM := obj_dir/Vtb_periph
BR_OUT ?= $(HOME)/work/rv32linux_sf
DTB_ADDR := 83f80000
LINUX := $(ROOT)/sim/linux

all: $(SIM)

$(SIM): tb_periph.sv main.cpp $(SRCS) $(ROOT)/sim/eth/rmii_host_model.sv
	$(VERILATOR) $(VFLAGS) -CFLAGS "$(CFLAGS)" -LDFLAGS "$(LDFLAGS)" $(SRCS) $(ROOT)/sim/eth/rmii_host_model.sv tb_periph.sv main.cpp

$(LINUX)/riscv-veryl.dtb: $(LINUX)/riscv-veryl.dts
	$(MAKE) -C $(LINUX) riscv-veryl.dtb

RUN := ./$(SIM) +load=$(BR_OUT)/images/fw_payload.bin@80000000 +load=$(LINUX)/riscv-veryl.dtb@$(DTB_ADDR) +pc=80000000 +a1=$(DTB_ADDR)

linux: $(SIM) $(LINUX)/riscv-veryl.dtb
	$(RUN) +quiet_cycles=200000000 +input=$(LINUX)/input_linux.txt +input_after="login: " +input_prompt="# " +input_gap=20000

linux-eth: $(SIM) $(LINUX)/riscv-veryl.dtb
	$(RUN) +quiet_cycles=300000000 +input=$(LINUX)/input_eth.txt +input_after="login: " +input_prompt="# " +input_gap=20000 +stop=ETH_TEST_DONE

clean:
	rm -rf obj_dir
.PHONY: all linux linux-eth clean

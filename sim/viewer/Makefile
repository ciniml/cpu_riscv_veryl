# Trace viewer simulation (doc/cpu_trace.md phase 4): TopViewer + firmware +
# RVT stimulus -> PPM frames.
#   make            build obj_dir/Vtb_viewer (needs `veryl build` and the firmware)
#   make run        run 4 frames -> out/frame_NN.ppm (+ .png if python3 has zlib)
ROOT := $(abspath ../..)
VERILATOR ?= verilator
-include $(ROOT)/local.mk
FILELIST := $(ROOT)/riscv_core.f
SRCS := $(shell grep -v 'tb_\|sim_top\|riscv_test_harness\|bus_wait_inserter\|ddr3_phy_gw2a\|gowin_sim_models' $(FILELIST))
FW   := $(ROOT)/eda/trace_viewer_25k/sw/viewer_0.hex
SIM  := obj_dir/Vtb_viewer
VFLAGS := --binary --timing -j 8 -O2 --Mdir obj_dir \
          -Wno-fatal -Wno-PINMISSING -Wno-UNSIGNED -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC \
          -Wno-DECLFILENAME -Wno-TIMESCALEMOD -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -Wno-MULTIDRIVEN \
          --top-module tb_viewer
FRAMES ?= 4

all: $(SIM)

$(SIM): tb_viewer.sv $(SRCS)
	$(VERILATOR) $(VFLAGS) $(SRCS) tb_viewer.sv

$(FW):
	$(MAKE) -C $(ROOT)/eda/trace_viewer_25k/sw

run: $(SIM) $(FW)
	mkdir -p out
	$(SIM) +ppm=out/frame_ +frames=$(FRAMES)
	python3 ppm2png.py out/frame_*.ppm

.PHONY: all run

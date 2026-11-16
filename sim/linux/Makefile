# Standalone Verilator build of the Linux simulation harness.
#
#   make            build obj_dir/Vtb_linux from ../../target/*.sv (run
#                   `veryl build` at the repo root first)
#   make nommu      boot the mini-rv32ima nommu image (DDR3=1: on TopDdr3
#                   with the DDR3 model, see doc/ddr3_controller.md) (needs image_*.hex,
#                   dtb_*.hex, boot_*.hex in this directory — see README)
#   make sdimage    build sd.img (OpenSBI fw_payload + DTB) for the Primer
#                   20K SD-boot bootrom (BR_OUT=<buildroot out>)
#   make sdcard SDDEV=/dev/sdX   build sd.img and dd it to a microSD
#   make clean
ROOT     := $(abspath ../..)
VERILATOR ?= verilator
-include $(ROOT)/local.mk
-include $(ROOT)/eda/local.mk
FILELIST := $(ROOT)/riscv_core.f

# Only the synthesizable modules: drop the testbenches / harnesses
# emitted alongside them.
SRCS := $(shell grep -v 'tb_\|sim_top\|riscv_test_harness\|bus_wait_inserter\|ddr3_phy_gw2a\|gowin_sim_models' $(FILELIST))

# DDR3=1: build the TopDdr3 + ddr3_model configuration (obj_dir_ddr3).
DDR3 ?= 0
ifeq ($(DDR3),1)
OBJ_DIR    := obj_dir_ddr3
DDR3_FLAGS := +define+DDR3 $(ROOT)/sim/ddr3/ddr3_model.sv $(ROOT)/sim/sd/sd_spi_model.sv $(ROOT)/sim/eth/rmii_host_model.sv
else
OBJ_DIR    := obj_dir
DDR3_FLAGS :=
endif
# HWCFG=1 (with DDR3=1): the Primer 20K wrapper's TopDdr3 configuration
# (I-cache prefetch off, periodic DDR3 re-calibration on), own obj dir.
HWCFG ?= 0
ifeq ($(HWCFG),1)
OBJ_DIR    := $(OBJ_DIR)_hw
DDR3_FLAGS += -GICACHE_PREFETCH=0 -GDDR3_RECAL=1
endif

VFLAGS := --binary --timing -j 8 -O2 --Mdir $(OBJ_DIR) \
          -Wno-fatal -Wno-PINMISSING -Wno-UNSIGNED -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC \
          -Wno-DECLFILENAME -Wno-TIMESCALEMOD -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM \
          --top-module tb_linux

# Spike lock-step (cosim.cpp): the installed riscv-isa-sim tree is derived
# from SPIKE (= .../bin/spike) in local.mk. Run with +cosim.
SPIKE      ?= spike
SPIKE_ROOT := $(abspath $(dir $(SPIKE))..)
SPIKE_INC  := $(SPIKE_ROOT)/include
SPIKE_LIB  := $(SPIKE_ROOT)/lib
COSIM_CFLAGS  := -std=c++17 -O2 -I$(SPIKE_INC) -I$(SPIKE_INC)/riscv -I$(SPIKE_INC)/softfloat -I$(SPIKE_INC)/fesvr
COSIM_LDFLAGS := -L$(SPIKE_LIB) -lriscv -lsoftfloat -ldisasm -lfesvr -Wl,-rpath,$(SPIKE_LIB)

SIM := $(OBJ_DIR)/Vtb_linux

all: $(SIM)

$(SIM): tb_linux.sv cosim.cpp $(SRCS) $(ROOT)/sim/ddr3/ddr3_model.sv $(ROOT)/sim/sd/sd_spi_model.sv $(ROOT)/sim/eth/rmii_host_model.sv
	$(VERILATOR) $(VFLAGS) -CFLAGS "$(COSIM_CFLAGS)" -LDFLAGS "$(COSIM_LDFLAGS)" $(DDR3_FLAGS) $(SRCS) tb_linux.sv cosim.cpp

# ---- nommu / M-mode Linux: mini-rv32ima's prebuilt rv32ima image ----
# Download the image, build our DTB and the reset stub, split everything
# into lane hex files, then run.
RV      ?= $(HOME)/riscv64-unknown-elf-gcc/bin/riscv64-unknown-elf-
NOMMU_URL := https://github.com/cnlohr/mini-rv32ima-images/raw/master/images/Image.ProfileTest-linux-5.18.0-rv32nommu.zip
DTB_ADDR  := 0x83f80000
BOOT_ADDR := 0x83f00000

Image.ProfileTest:
	wget -q -O nommu.zip $(NOMMU_URL) && unzip -o -q nommu.zip && rm -f nommu.zip

%.dtb: %.dts
	dtc -I dts -O dtb -o $@ $<

boot_nommu.bin: boot_nommu.S
	$(RV)gcc -march=rv32i -mabi=ilp32 -nostdlib -nostartfiles -Wl,-Ttext=$(BOOT_ADDR) $< -o boot_nommu.elf
	$(RV)objcopy -O binary boot_nommu.elf $@ && rm -f boot_nommu.elf

image_0.hex: Image.ProfileTest
	python3 $(ROOT)/tools/bin2lanehex.py $< image
dtb_0.hex: riscv-veryl-nommu.dtb
	python3 $(ROOT)/tools/bin2lanehex.py $< dtb
boot_0.hex: boot_nommu.bin
	python3 $(ROOT)/tools/bin2lanehex.py $< boot

nommu-prep: image_0.hex dtb_0.hex boot_0.hex

# COSIM=1 adds +cosim (Spike lock-step) to the run targets.
COSIM ?= 0
COSIM_ARGS := $(if $(filter 1,$(COSIM)),+cosim,)

nommu: $(SIM) nommu-prep
	./$(SIM) +image=image +dtb=dtb +boot=boot +max_cycles=800000000 +quiet_cycles=250000000 $(COSIM_ARGS)

# ---- S-mode Linux under OpenSBI (buildroot output, see doc) ----
# BR_OUT: buildroot output dir holding images/fw_payload.bin (OpenSBI
# with the kernel + initramfs as payload). The reset stub passes our DTB
# in a1 to OpenSBI at 0x8000_0000.
BR_OUT ?= $(HOME)/work/rv32linux

sbi_0.hex: $(BR_OUT)/images/fw_payload.bin
	python3 $(ROOT)/tools/bin2lanehex.py $< sbi
sdtb_0.hex: riscv-veryl.dtb
	python3 $(ROOT)/tools/bin2lanehex.py $< sdtb

linux-prep: sbi_0.hex sdtb_0.hex boot_0.hex

linux: $(SIM) linux-prep
	./$(SIM) +image=sbi +dtb=sdtb +boot=boot +max_cycles=4000000000 +quiet_cycles=400000000 $(COSIM_ARGS)

# Linux + the Ethernet driver against the testbench host (DDR3=1 only):
# logs in, brings eth0 up and pings 10.0.0.1 (input_eth.txt); the host
# model prints its ARP/ICMP replies.
linux-eth: $(SIM) linux-prep
	./$(SIM) +image=sbi +dtb=sdtb +boot=boot +max_cycles=6000000000 +quiet_cycles=600000000 \
	    +input=input_eth.txt +input_after="login: " +input_prompt="# " +input_gap=200000 $(COSIM_ARGS)

# ---- bootable microSD image for the Tang Primer 20K SD-boot bootrom ----
# Packs the same OpenSBI fw_payload + DTB the linux sim uses into an image
# the DDR3 bootrom (eda/cpu_riscv_ddr3/src/sw/bootrom_ddr3.c) streams into
# DDR3: fw_payload at 0x8000_0000 (= entry), DTB at DTB_ADDR (= a1). See
# doc/sd_boot.md.
#
#   make sdimage                     -> sd.img (dd it yourself), and
#   make sdcard SDDEV=/dev/sdX       -> build + write to the card
# BR_OUT points at the buildroot output holding images/fw_payload.bin.
MKSDIMAGE := $(ROOT)/tools/mksdimage.py
DDR3_BASE := 0x80000000

sd.img: $(BR_OUT)/images/fw_payload.bin riscv-veryl.dtb
	python3 $(MKSDIMAGE) -o $@ \
	    --entry $(DDR3_BASE) --a1 $(DTB_ADDR) \
	    --seg $(DDR3_BASE):$(BR_OUT)/images/fw_payload.bin \
	    --seg $(DTB_ADDR):riscv-veryl.dtb

sdimage: sd.img

# Write sd.img to a microSD. SDDEV must name the card device (see lsblk),
# e.g. make sdcard SDDEV=/dev/sdb. This overwrites the whole device.
sdcard: sd.img
	@test -n "$(SDDEV)" || { echo "set SDDEV=/dev/sdX (your microSD; check lsblk). Aborting."; exit 1; }
	@echo "About to overwrite $(SDDEV) with sd.img ($$(stat -c%s sd.img) bytes)."
	sudo dd if=sd.img of=$(SDDEV) bs=1M conv=fsync status=progress

clean:
	rm -rf obj_dir obj_dir_ddr3 *.hex *.dtb *.bin *.elf Image.ProfileTest nommu.zip sd.img

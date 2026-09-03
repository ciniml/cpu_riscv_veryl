# Standalone Verilator build of the Linux simulation harness.
#
#   make            build obj_dir/Vtb_linux from ../../target/*.sv (run
#                   `veryl build` at the repo root first)
#   make nommu      boot the mini-rv32ima nommu image (needs image_*.hex,
#                   dtb_*.hex, boot_*.hex in this directory — see README)
#   make clean
ROOT     := $(abspath ../..)
VERILATOR ?= verilator
FILELIST := $(ROOT)/riscv_core.f

# Only the synthesizable modules: drop the testbenches / harnesses
# emitted alongside them.
SRCS := $(shell grep -v 'tb_\|sim_top\|riscv_test_harness\|bus_wait_inserter' $(FILELIST))

VFLAGS := --binary --timing -j 8 -O2 \
          -Wno-fatal -Wno-PINMISSING -Wno-UNSIGNED -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC \
          -Wno-DECLFILENAME -Wno-TIMESCALEMOD -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM \
          --top-module tb_linux

all: obj_dir/Vtb_linux

obj_dir/Vtb_linux: tb_linux.sv $(SRCS)
	$(VERILATOR) $(VFLAGS) $(SRCS) tb_linux.sv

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

nommu: obj_dir/Vtb_linux nommu-prep
	./obj_dir/Vtb_linux +image=image +dtb=dtb +boot=boot +max_cycles=400000000 +quiet_cycles=20000000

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

linux: obj_dir/Vtb_linux linux-prep
	./obj_dir/Vtb_linux +image=sbi +dtb=sdtb +boot=boot +max_cycles=3000000000 +quiet_cycles=50000000

clean:
	rm -rf obj_dir *.hex *.dtb *.bin *.elf Image.ProfileTest nommu.zip

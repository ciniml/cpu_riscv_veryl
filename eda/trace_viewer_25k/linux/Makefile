# Linux-side helpers for the trace viewer demo (run on the Tang Primer 20K):
#   make            build mark (static rv32, no libc)
#   make push       install mark + demo.sh in the 20K's /tmp over its console and start the demo
#   make overlay    overlay/ for buildroot (BR2_ROOTFS_OVERLAY): /usr/bin/mark, /usr/bin/trace-demo,
#                   /etc/init.d/S99tracedemo (the demo starts at boot); rebuild buildroot + sd.img
-include ../../../local.mk
RISCV  ?= $(HOME)/riscv64-unknown-elf-gcc
PREFIX ?= $(RISCV)/bin/riscv64-unknown-elf-
PORT   ?= /dev/ttyUSB1

all: mark

mark: mark.S
	$(PREFIX)gcc -march=rv32ima -mabi=ilp32 -nostdlib -static -Wl,--no-relax -Wl,-Ttext=0x10000 -Wl,-z,noexecstack -o $@ $<
	$(PREFIX)strip $@

push: mark
	python3 push20k.py --port $(PORT) --start

overlay: mark demo.sh S99tracedemo
	rm -rf overlay
	install -D -m 755 mark overlay/usr/bin/mark
	install -D -m 755 demo.sh overlay/usr/bin/trace-demo
	install -D -m 755 S99tracedemo overlay/etc/init.d/S99tracedemo

clean:
	rm -rf mark overlay
.PHONY: all push overlay clean

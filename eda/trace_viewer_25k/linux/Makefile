# Linux-side helpers for the trace viewer demo (run on the Tang Primer 20K):
#   make            build mark (static rv32, no libc)
#   make push       install mark + demo.sh in the 20K's /tmp over its console and start the demo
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

clean:
	rm -f mark
.PHONY: all push clean

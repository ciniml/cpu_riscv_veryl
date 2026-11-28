# Trace viewer firmware: viewer.hex (one 32-bit word per line) and
# viewer_0..3.hex (byte lanes, LSB first) for TopViewer's Memory
# (INIT_FILE_LANE0..3), padded to the 16 KiB BSRAM.
-include ../../../local.mk
RISCV  ?= $(HOME)/riscv64-unknown-elf-gcc
PREFIX ?= $(RISCV)/bin/riscv64-unknown-elf-
CC      := $(PREFIX)gcc
OBJCOPY := $(PREFIX)objcopy
OBJDUMP := $(PREFIX)objdump
CFLAGS  := -march=rv32imc -mabi=ilp32 -Os -msave-restore -ffunction-sections -fdata-sections -Wl,--gc-sections -g -ffreestanding -fno-builtin -nostdlib -Wall -Wextra -Wno-unused-parameter
WORDS   := 4096
SRCS    := start.S viewer.c disasm.c

all: viewer_0.hex viewer.dump

viewer.elf: $(SRCS) hw.h disasm.h link.ld Makefile
	$(CC) $(CFLAGS) -T link.ld -o $@ $(SRCS) -lgcc
	@$(PREFIX)size $@

viewer.bin: viewer.elf
	$(OBJCOPY) -O binary $< $@

viewer.hex: viewer.bin
	python3 ../tools/bin2hex.py $< $@ $(WORDS)

viewer_0.hex: viewer.hex
	for i in 0 1 2 3; do awk -v s=$$((7-2*i)) '{print substr($$1,s,2)}' $< > viewer_$$i.hex; done

viewer.dump: viewer.elf
	$(OBJDUMP) -d $< > $@

.PHONY: all

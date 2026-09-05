# User programs for the Tang Primer 20K DDR3 board, linked with the
# shared user.ld / uart16550.h from the Tang Nano 9K project.
-include ../../../../local.mk

RISCV  ?= $(HOME)/riscv64-unknown-elf-gcc
PREFIX ?= $(RISCV)/bin/riscv64-unknown-elf-
CC      := $(PREFIX)gcc
OBJDUMP := $(PREFIX)objdump
OBJCOPY := $(PREFIX)objcopy

SHARED  := ../../../cpu_riscv_veryl/src/sw
CFLAGS  := -mabi=ilp32 -march=rv32imc -nostdlib -Os -g -I$(SHARED)
LDFLAGS := -Wl,-T$(SHARED)/user.ld -nostartfiles

all: user_ddr3.bin user_ddr3.dump

%.o: %.c
	$(CC) -c -o $@ $(CFLAGS) $<
%.elf: %.o $(SHARED)/user.ld
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
%.bin: %.elf
	$(OBJCOPY) -O binary $< $@
%.dump: %.elf
	$(OBJDUMP) -dSC $< > $@

clean:
	rm -f *.o *.elf *.bin *.dump

.PHONY: all clean bootrom user_programs

# Per-machine overrides (project-root local.mk). See local.mk.example.
# This Makefile is at eda/cpu_riscv_veryl/src/sw/, so the project root
# is four levels up.
-include ../../../../local.mk

# Use the same toolchain as the riscv-tests build path.
RISCV  ?= $(HOME)/riscv64-unknown-elf-gcc
PREFIX ?= $(RISCV)/bin/riscv64-unknown-elf-

CC      := $(PREFIX)gcc
OBJDUMP := $(PREFIX)objdump
OBJCOPY := $(PREFIX)objcopy

CFLAGS  := -mabi=ilp32 -march=rv32ic -nostdlib -Os -g
LDFLAGS := -Wl,-Tlink.ld -nostartfiles

OBJS := bootrom.o

LANE_HEXES := bootrom_0.hex bootrom_1.hex bootrom_2.hex bootrom_3.hex

# User programs — built against user.ld so they link at 0x1000 and
# emit a raw .bin uploadable through the bootrom's UART loader.
USER_PROGRAMS := user_blink user_console user_reversi dhrystone life user_mandelbrot user_hub75 user_hub75_face user_breakout

# Default target builds everything (bootrom artifacts + every user prog).
# Synthesis uses the narrower `bootrom` target so a broken user program
# doesn't break the FPGA build.
all: bootrom user_programs

bootrom: bootrom.hex $(LANE_HEXES) bootrom.dump

user_programs: $(addsuffix .bin,$(USER_PROGRAMS)) $(addsuffix .dump,$(USER_PROGRAMS))

bootrom.elf: $(OBJS) link.ld
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS)

%.o: %.c
	$(CC) -c -o $@ $(CFLAGS) $<

bootrom.bin: bootrom.elf
	$(OBJCOPY) -O binary --pad-to 0x2000 --gap-fill 0 $< $@

# 32-bit-word hex compatible with $readmemh. One word per line.
bootrom.hex: bootrom.bin
	od -An -tx4 -w4 -v $< | sed 's/^ *//' > $@

# Per-byte-lane hex files for Gowin BSRAM init.
# Each lane file holds one byte per line of the 32-bit word, little-endian:
#   bootrom_0.hex = LSB (bits  7:0)
#   bootrom_3.hex = MSB (bits 31:24)
bootrom_0.hex: bootrom.hex
	awk '{print substr($$1,7,2)}' $< > $@
bootrom_1.hex: bootrom.hex
	awk '{print substr($$1,5,2)}' $< > $@
bootrom_2.hex: bootrom.hex
	awk '{print substr($$1,3,2)}' $< > $@
bootrom_3.hex: bootrom.hex
	awk '{print substr($$1,1,2)}' $< > $@

bootrom.dump: bootrom.elf
	$(OBJDUMP) -dSC $< > $@

# ---------------------------------------------------------------------------
# User programs (linked at 0x1000 via user.ld, raw .bin for UART upload)
# ---------------------------------------------------------------------------
USER_LDFLAGS := -Wl,-Tuser.ld -nostartfiles

%.user.o: %.c
	$(CC) -c -o $@ $(CFLAGS) $<

%.elf: %.user.o user.ld
	$(CC) $(CFLAGS) $(USER_LDFLAGS) -o $@ $<

%.bin: %.elf
	$(OBJCOPY) -O binary $< $@

%.dump: %.elf
	$(OBJDUMP) -dSC $< > $@

clean:
	-$(RM) *.o *.elf *.bin *.hex *.dump

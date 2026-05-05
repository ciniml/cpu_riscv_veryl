.PHONY: all clean

# Use the same toolchain as the riscv-tests build path.
RISCV  ?= $(HOME)/riscv64-unknown-elf-gcc
PREFIX ?= $(RISCV)/bin/riscv64-unknown-elf-

CC      := $(PREFIX)gcc
OBJDUMP := $(PREFIX)objdump
OBJCOPY := $(PREFIX)objcopy

CFLAGS  := -mabi=ilp32 -march=rv32i -nostdlib -Os -g
LDFLAGS := -Wl,-Tlink.ld -nostartfiles

OBJS := bootrom.o

LANE_HEXES := bootrom_0.hex bootrom_1.hex bootrom_2.hex bootrom_3.hex

all: bootrom.hex $(LANE_HEXES) bootrom.dump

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

clean:
	-$(RM) *.o *.elf *.bin *.hex *.dump

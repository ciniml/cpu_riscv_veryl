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

# The SD-boot bootrom links at 0x1000 via the shared bootrom link.ld
# (not user.ld) and is split into 4 byte-lane hex files for BSRAM init.
BOOT_LDFLAGS := -Wl,-T$(SHARED)/link.ld -nostartfiles
BOOT_LANES   := bootrom_ddr3_0.hex bootrom_ddr3_1.hex bootrom_ddr3_2.hex bootrom_ddr3_3.hex

all: user_ddr3.bin user_ddr3.dump perf.bin perf.dump bootrom

bootrom: $(BOOT_LANES) bootrom_ddr3.dump

%.o: %.c
	$(CC) -c -o $@ $(CFLAGS) $<
%.elf: %.o $(SHARED)/user.ld
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
%.bin: %.elf
	$(OBJCOPY) -O binary $< $@
%.dump: %.elf
	$(OBJDUMP) -dSC $< > $@

# --- SD-boot bootrom (linked at 0x1000, padded to the 8 KiB BSRAM) ---
bootrom_ddr3.elf: bootrom_ddr3.o $(SHARED)/link.ld
	$(CC) $(CFLAGS) $(BOOT_LDFLAGS) -o $@ $<
bootrom_ddr3.bin: bootrom_ddr3.elf
	$(OBJCOPY) -O binary --pad-to 0x2000 --gap-fill 0 $< $@
bootrom_ddr3.hex: bootrom_ddr3.bin
	od -An -tx4 -w4 -v $< | sed 's/^ *//' > $@
bootrom_ddr3_0.hex: bootrom_ddr3.hex
	awk '{print substr($$1,7,2)}' $< > $@
bootrom_ddr3_1.hex: bootrom_ddr3.hex
	awk '{print substr($$1,5,2)}' $< > $@
bootrom_ddr3_2.hex: bootrom_ddr3.hex
	awk '{print substr($$1,3,2)}' $< > $@
bootrom_ddr3_3.hex: bootrom_ddr3.hex
	awk '{print substr($$1,1,2)}' $< > $@

clean:
	rm -f *.o *.elf *.bin *.dump *.hex

.PHONY: all bootrom clean

# Simulation variant (short loops) as a $readmemh word-hex image at 0.
user_ddr3_sim.hex: user_ddr3.c $(SHARED)/user.ld
	$(CC) $(CFLAGS) -DSIM_SMALL $(LDFLAGS) -o user_ddr3_sim.elf user_ddr3.c
	$(OBJCOPY) -O binary user_ddr3_sim.elf user_ddr3_sim.bin
	od -An -tx4 -w4 -v user_ddr3_sim.bin | sed 's/^ *//' > $@

minrepro.bin minrepro.dump: minrepro.c $(SHARED)/user.ld
	$(CC) $(CFLAGS) $(LDFLAGS) -o minrepro.elf minrepro.c
	$(OBJCOPY) -O binary minrepro.elf minrepro.bin
	$(OBJDUMP) -dSC minrepro.elf > minrepro.dump

stripped.bin stripped.dump: stripped.c $(SHARED)/user.ld
	$(CC) $(CFLAGS) $(LDFLAGS) -o stripped.elf stripped.c
	$(OBJCOPY) -O binary stripped.elf stripped.bin
	$(OBJDUMP) -dSC stripped.elf > stripped.dump

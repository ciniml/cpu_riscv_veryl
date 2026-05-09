PROJECT_NAME := cpu_riscv_veryl

TARGET     ?= tangnano9k_pmod
ROOT_DIR   ?= $(abspath ../..)
TARGET_DIR := $(abspath src/$(TARGET))
RTL_DIR    := $(abspath ../../target)

# Per-machine overrides (project-root local.mk). See local.mk.example.
-include $(ROOT_DIR)/local.mk

VERYL      ?= $(HOME)/.cargo/bin/veryl

BOOTROM_DIR := src/sw
BOOTROM_HEX := $(BOOTROM_DIR)/bootrom.hex \
               $(BOOTROM_DIR)/bootrom_0.hex \
               $(BOOTROM_DIR)/bootrom_1.hex \
               $(BOOTROM_DIR)/bootrom_2.hex \
               $(BOOTROM_DIR)/bootrom_3.hex

VERYL_SRCS := $(shell find $(ROOT_DIR)/src -name '*.veryl' -not -name 'tb_*.veryl')

# Veryl build outputs every module to target/*.sv. We rely on Top.sv being
# present after `veryl build`.
VERYL_OUTPUT := $(RTL_DIR)/top.sv

SRCS := $(wildcard $(TARGET_DIR)/*.cst) \
        $(wildcard $(TARGET_DIR)/*.sdc) \
        $(wildcard $(TARGET_DIR)/*.sv)  \
        $(VERYL_OUTPUT)                 \
        project.tcl                     \
        $(BOOTROM_HEX)

include ../build_gowin.mk

$(VERYL_OUTPUT): $(VERYL_SRCS)
	cd $(ROOT_DIR) && $(VERYL) build

# Bootrom hex (single-image + 4 lane files) must exist before synthesis:
# Memory.veryl reads them via $readmemh during BSRAM initialisation.
# Use the narrow `bootrom` sub-target so a broken user program doesn't
# stop the FPGA build (user programs are built explicitly via `make
# user_<name>` below).
$(BOOTROM_HEX) &: $(BOOTROM_DIR)/bootrom.c $(BOOTROM_DIR)/link.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) bootrom

# ---------------------------------------------------------------------------
# User programs — built against src/sw/user.ld so they link at 0x1000 and
# emit a raw .bin uploadable through the bootrom's UART loader. To upload,
# pass PORT=/dev/ttyXXX (default /dev/ttyUSB1 — typically the second FTDI
# interface on the Tang Nano 9K).
# ---------------------------------------------------------------------------
.PHONY: user_blink user_blink-load user_console user_console-load user_reversi user_reversi-load dhrystone dhrystone-load life life-load user_mandelbrot user_mandelbrot-load

PORT      ?= /dev/ttyUSB1
UART_LOAD ?= ./tools/uart_load.py

user_blink: $(BOOTROM_DIR)/user_blink.bin

$(BOOTROM_DIR)/user_blink.bin: $(BOOTROM_DIR)/user_blink.c $(BOOTROM_DIR)/user.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) user_blink.bin

# Send the built image to the running FPGA via the UART bootloader.
# Pass `V=1` for verbose diagnostic output (every received chunk).
V ?=
user_blink-load: user_blink
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) $(BOOTROM_DIR)/user_blink.bin

# DVI text console demo — paints a banner, prints the ASCII chart, and
# animates a counter on the 40x22 char RAM at 0xA000_4000.
user_console: $(BOOTROM_DIR)/user_console.bin

$(BOOTROM_DIR)/user_console.bin: $(BOOTROM_DIR)/user_console.c $(BOOTROM_DIR)/user.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) user_console.bin

user_console-load: user_console
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) $(BOOTROM_DIR)/user_console.bin

# Reversi board demo — renders an 8x8 board on the DVI text console
# with switch-controlled cursor / piece placement.
user_reversi: $(BOOTROM_DIR)/user_reversi.bin

$(BOOTROM_DIR)/user_reversi.bin: $(BOOTROM_DIR)/user_reversi.c $(BOOTROM_DIR)/user.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) user_reversi.bin

user_reversi-load: user_reversi
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) $(BOOTROM_DIR)/user_reversi.bin

# Dhrystone 2.1 benchmark — runs Number_Of_Runs iterations, then prints
# total cycles, cycles/run, Dhrystones/sec, DMIPS and DMIPS/MHz to both
# UART and the 40x22 DVI text console.
dhrystone: $(BOOTROM_DIR)/dhrystone.bin

$(BOOTROM_DIR)/dhrystone.bin: $(BOOTROM_DIR)/dhrystone.c $(BOOTROM_DIR)/user.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) dhrystone.bin

dhrystone-load: dhrystone
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) $(BOOTROM_DIR)/dhrystone.bin

# Conway's Game of Life on the 40x20 toroidal grid (top/bottom rows are
# title + status). SW0..SW3 control pause / step / random / preset.
life: $(BOOTROM_DIR)/life.bin

$(BOOTROM_DIR)/life.bin: $(BOOTROM_DIR)/life.c $(BOOTROM_DIR)/user.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) life.bin

life-load: life
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) $(BOOTROM_DIR)/life.bin

# Mandelbrot set viewer — Q5.27 fixed-point math, escape colored on the
# 40x21 grid (top row is status). SW0/SW1 zoom, SW2-SW5 pan, SW6 reset,
# SW7 cycles max-iter (32 / 64 / 128).
user_mandelbrot: $(BOOTROM_DIR)/user_mandelbrot.bin

$(BOOTROM_DIR)/user_mandelbrot.bin: $(BOOTROM_DIR)/user_mandelbrot.c $(BOOTROM_DIR)/user.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) user_mandelbrot.bin

user_mandelbrot-load: user_mandelbrot
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) $(BOOTROM_DIR)/user_mandelbrot.bin

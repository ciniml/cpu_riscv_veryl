PROJECT_NAME := cpu_riscv_ddr3

TARGET     ?= tangprimer20k
ROOT_DIR   ?= $(abspath ../..)
TARGET_DIR := $(abspath src/$(TARGET))
RTL_DIR    := $(abspath ../../target)

-include $(ROOT_DIR)/local.mk

VERYL ?= $(HOME)/.cargo/bin/veryl

# The bootrom (UART loader) is shared with the Tang Nano 9K project.
BOOTROM_DIR := ../cpu_riscv_veryl/src/sw
BOOTROM_HEX := $(BOOTROM_DIR)/bootrom_0.hex $(BOOTROM_DIR)/bootrom_1.hex \
               $(BOOTROM_DIR)/bootrom_2.hex $(BOOTROM_DIR)/bootrom_3.hex

VERYL_SRCS   := $(shell find $(ROOT_DIR)/src -name '*.veryl' -not -name 'tb_*.veryl')
VERYL_OUTPUT := $(wildcard $(RTL_DIR)/*.sv)

SRCS := $(wildcard $(TARGET_DIR)/*.cst) \
        $(wildcard $(TARGET_DIR)/*.sdc) \
        $(wildcard $(TARGET_DIR)/*.sv)  \
        $(VERYL_OUTPUT)                 \
        project.tcl                     \
        $(BOOTROM_HEX)

include ../build_gowin.mk

$(VERYL_OUTPUT): $(VERYL_SRCS)
	cd $(ROOT_DIR) && $(VERYL) build

$(BOOTROM_HEX) &:
	$(MAKE) -C $(BOOTROM_DIR) bootrom

# ---- user programs (UART upload through the bootrom) ----
PORT      ?= /dev/ttyUSB1
UART_LOAD ?= ../cpu_riscv_veryl/tools/uart_load.py
V ?=

.PHONY: user_ddr3 user_ddr3-load
user_ddr3: src/sw/user_ddr3.bin

src/sw/user_ddr3.bin: src/sw/user_ddr3.c src/sw/Makefile
	$(MAKE) -C src/sw user_ddr3.bin

user_ddr3-load: user_ddr3
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/user_ddr3.bin

PROJECT_NAME := cpu_riscv_ddr3

TARGET     ?= tangprimer20k
ROOT_DIR   ?= $(abspath ../..)
TARGET_DIR := $(abspath src/$(TARGET))
RTL_DIR    := $(abspath ../../target)

-include $(ROOT_DIR)/local.mk

VERYL ?= $(HOME)/.cargo/bin/veryl

# SD-boot bootrom (DDR3-specific, built here). uart16550.h / sdcard.h /
# link.ld are shared with the Tang Nano 9K project.
SHARED_SW   := ../cpu_riscv_veryl/src/sw
BOOTROM_DIR := src/sw
BOOTROM_HEX := $(BOOTROM_DIR)/bootrom_ddr3_0.hex $(BOOTROM_DIR)/bootrom_ddr3_1.hex \
               $(BOOTROM_DIR)/bootrom_ddr3_2.hex $(BOOTROM_DIR)/bootrom_ddr3_3.hex

VERYL_SRCS   := $(shell find $(ROOT_DIR)/src -name '*.veryl' -not -name 'tb_*.veryl')
# A single stamp represents "veryl build is up to date". Depending on the
# generated *.sv directly would be a multi-target rule sharing one recipe,
# which makes `make` run `veryl build` once per out-of-date .sv file.
VERYL_STAMP  := $(RTL_DIR)/.veryl_build.stamp

SRCS := $(wildcard $(TARGET_DIR)/*.cst) \
        $(wildcard $(TARGET_DIR)/*.sdc) \
        $(wildcard $(TARGET_DIR)/*.sv)  \
        $(VERYL_STAMP)                  \
        project.tcl                     \
        $(BOOTROM_HEX)

# CPU trace options (doc/cpu_trace.md), passed to project.tcl via the environment
export CPU_TRACE_P1
export TRACE_SYNC_LOG2
export TRACE_RATE
export TRACE_MUTE
export TRACE_PIPE
export TRACE_NONE
export CPU_SLOW
# RECAL=0: periodic DDR3 read re-calibration off (diagnostic)
export RECAL

include ../build_gowin.mk

$(VERYL_STAMP): $(VERYL_SRCS)
	cd $(ROOT_DIR) && $(VERYL) build
	@touch $@

$(BOOTROM_HEX) &: $(BOOTROM_DIR)/bootrom_ddr3.c $(BOOTROM_DIR)/ddr3_dlycal.h $(SHARED_SW)/sdcard.h \
                  $(SHARED_SW)/uart16550.h $(SHARED_SW)/link.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR) bootrom

# ---- user programs (UART upload through the bootrom) ----
PORT      ?= /dev/ttyUSB1
UART_LOAD ?= ../cpu_riscv_veryl/tools/uart_load.py
V ?=

.PHONY: user_mmutest user_mmutest-load user_flushtest user_flushtest-load
user_mmutest: src/sw/user_mmutest.bin
src/sw/user_mmutest.bin: src/sw/user_mmutest.c src/sw/Makefile
	$(MAKE) -C src/sw user_mmutest.bin
user_mmutest-load: user_mmutest
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/user_mmutest.bin
user_flushtest: src/sw/user_flushtest.bin
src/sw/user_flushtest.bin: src/sw/user_flushtest.c src/sw/Makefile
	$(MAKE) -C src/sw user_flushtest.bin
user_flushtest-load: user_flushtest
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/user_flushtest.bin

.PHONY: user_ddr3 user_ddr3-load perf perf-load user_ethecho user_ethecho-load user_ethload user_ethload-load user_ethlb user_ethlb-load
user_ddr3: src/sw/user_ddr3.bin

src/sw/user_ddr3.bin: src/sw/user_ddr3.c src/sw/Makefile
	$(MAKE) -C src/sw user_ddr3.bin

user_ddr3-load: user_ddr3
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/user_ddr3.bin

# Ethernet echo test program (doc/ethernet.md); host side: tools/ethtest.py
user_ethecho: src/sw/user_ethecho.bin
src/sw/user_ethecho.bin: src/sw/user_ethecho.c $(SHARED_SW)/eth.h src/sw/Makefile
	$(MAKE) -C src/sw user_ethecho.bin
user_ethecho-load: user_ethecho
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/user_ethecho.bin
# Raw-Ethernet boot-image loader (doc/ethernet.md); host side: tools/ethload.py
user_ethload: src/sw/user_ethload.bin
src/sw/user_ethload.bin: src/sw/user_ethload.c $(SHARED_SW)/eth.h src/sw/Makefile
	$(MAKE) -C src/sw user_ethload.bin
user_ethload-load: user_ethload
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/user_ethload.bin
# PHY-loopback self-test of the MAC (no host needed; doc/ethernet.md)
user_ethlb: src/sw/user_ethlb.bin
src/sw/user_ethlb.bin: src/sw/user_ethlb.c $(SHARED_SW)/eth.h src/sw/Makefile
	$(MAKE) -C src/sw user_ethlb.bin
user_ethlb-load: user_ethlb
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/user_ethlb.bin




perf: src/sw/perf.bin

src/sw/perf.bin: src/sw/perf.c src/sw/Makefile
	$(MAKE) -C src/sw perf.bin

perf-load: perf
	$(UART_LOAD) $(if $(V),-v ,)$(PORT) src/sw/perf.bin

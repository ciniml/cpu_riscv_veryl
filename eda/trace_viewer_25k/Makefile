# CPU trace viewer on the Tang Primer 25K (doc/cpu_trace.md phase 4).
#   make          firmware + veryl build + bitstream (build/tangprimer25k)
#   make run      write the bitstream to SRAM (openFPGALoader --board tangprimer25k)
PROJECT_NAME := trace_viewer

TARGET     ?= tangprimer25k
ROOT_DIR   ?= $(abspath ../..)
TARGET_DIR := $(abspath src/$(TARGET))
RTL_DIR    := $(abspath ../../target)

-include $(ROOT_DIR)/local.mk

VERYL ?= $(HOME)/.cargo/bin/veryl

FW_HEX      := sw/viewer_0.hex
VERYL_SRCS  := $(shell find $(ROOT_DIR)/src $(ROOT_DIR)/external/trace -name '*.veryl' -not -name 'tb_*.veryl')
VERYL_STAMP := $(RTL_DIR)/.veryl_build.stamp

SRCS := $(wildcard $(TARGET_DIR)/*.cst) $(wildcard $(TARGET_DIR)/*.sdc) $(wildcard $(TARGET_DIR)/*.sv) \
        $(wildcard $(TARGET_DIR)/*.v) $(wildcard src/usb/*) src/font8x16.hex $(VERYL_STAMP) project.tcl $(FW_HEX)

# USB=1: Pmod USB HS Single on pmod0 + DVI on pmod1 (same build directory: copy the .fs)
export USB
export DVI
export PLACE
export PINS
export USB_FS
export ROUTE
export NO_RESET_BTN
# fail the build (bitstream moved to .fs.timing_fail) when setup slack is negative
TIMING_CHECK ?= 1

include ../build_gowin.mk

$(VERYL_STAMP): $(VERYL_SRCS)
	cd $(ROOT_DIR) && $(VERYL) build
	@touch $@

$(FW_HEX): $(wildcard sw/*.c) $(wildcard sw/*.h) sw/start.S sw/link.ld sw/Makefile
	$(MAKE) -C sw

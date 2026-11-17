.PHONY: all clean rebuild synthesis run deploy

# This file is included from a project directory under eda/.
# All paths are interpreted relative to that project directory.

TARGET     ?= tangnano9k_pmod
BUILD_DIR  := build/$(TARGET)
BITSTREAM  := $(BUILD_DIR)/impl/pnr/$(PROJECT_NAME).fs
SRC_DIR    := $(abspath src/$(TARGET))
# Veryl-generated SystemVerilog (output of `veryl build`)
RTL_DIR    := $(abspath ../../target)

# Optional per-machine overrides. The canonical location is the
# project-root `local.mk` (see local.mk.example); the legacy
# `eda/local.mk` is still honoured for backwards compatibility with
# existing setups.
-include ../local.mk
-include ../../local.mk

GW_SH ?= $(shell which gw_sh)

include ../targets/$(TARGET)/target.mk

DEVICE             ?= $(DEVICE_FAMILY)
PROGRAMMER_CLI_DIR ?= $(dir $(shell which programmer_cli))
PROGRAMMER_CABLE   ?=
USE_OPENFPGA_LOADER ?= 1
OPENFPGA_LOADER    ?= $(shell which openFPGALoader)
PROJECT_ADDITIONAL_ARGS  ?=
PROJECT_ADDITIONAL_CLEAN ?=

all: synthesis

# Force a clean re-build: remove the target's build dir and re-synthesize.
rebuild: clean
	$(MAKE) synthesis

# gw_sh 1.9.11.03_edu links Qt and, even in CLI mode with the offscreen
# platform, still tries to initialise GLX when DISPLAY / WAYLAND_DISPLAY
# are set (crashing with "Could not initialize GLX / Aborted"). Unset both
# and force the offscreen platform so the tool runs anywhere (headless or
# inside an X/Wayland session).
$(BITSTREAM): $(SRCS)
	mkdir -p build/$(TARGET) && cd build/$(TARGET) && \
	  env -u DISPLAY -u WAYLAND_DISPLAY QT_QPA_PLATFORM=offscreen $(GW_SH) ../../project.tcl $(SRC_DIR) $(RTL_DIR) $(TARGET) $(DEVICE_FAMILY) $(DEVICE_PART) $(PROJECT_NAME) $(PROJECT_ADDITIONAL_ARGS)
ifeq ($(TIMING_CHECK),1)
	@# a bitstream with negative setup slack is moved aside (ALLOW_TIMING_FAIL=1 keeps it)
	python3 $(abspath ../../tools/gowin_timing.py) $(BUILD_DIR)/impl/pnr/$(PROJECT_NAME)_tr_content.html || \
	  { [ "$(ALLOW_TIMING_FAIL)" = 1 ] && echo "ALLOW_TIMING_FAIL=1: keeping $(BITSTREAM)" || \
	    { mv -f $(BITSTREAM) $(BITSTREAM).timing_fail; exit 1; }; }
endif

synthesis: $(BITSTREAM)

scan-cables:
	cd $(PROGRAMMER_CLI_DIR); ./programmer_cli --scan-cables

scan:
	cd $(PROGRAMMER_CLI_DIR); ./programmer_cli --scan

run: $(BITSTREAM)
ifeq ($(USE_OPENFPGA_LOADER),0)
	if lsmod | grep ftdi_sio; then sudo modprobe -r ftdi_sio; fi
	cd $(PROGRAMMER_CLI_DIR); ./programmer_cli $(PROGRAMMER_CABLE) --device $(DEVICE) --run 2 --fsFile $(abspath $(BITSTREAM))
else
	$(OPENFPGA_LOADER) $(OPENFPGA_LOADER_TARGET) --write-sram $(abspath $(BITSTREAM))
endif

deploy: $(BITSTREAM)
ifeq ($(USE_OPENFPGA_LOADER),0)
	if lsmod | grep ftdi_sio; then sudo modprobe -r ftdi_sio; fi
	cd $(PROGRAMMER_CLI_DIR); ./programmer_cli $(PROGRAMMER_CABLE) --device $(DEVICE) --run 6 --fsFile $(abspath $(BITSTREAM))
else
	$(OPENFPGA_LOADER) $(OPENFPGA_LOADER_TARGET) --write-flash $(abspath $(BITSTREAM))
endif

clean:
	-$(RM) -r build/$(TARGET)
ifneq ($(PROJECT_ADDITIONAL_CLEAN),)
	-$(RM) $(PROJECT_ADDITIONAL_CLEAN)
endif

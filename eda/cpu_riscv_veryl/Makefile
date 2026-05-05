PROJECT_NAME := cpu_riscv_veryl

TARGET     ?= tangnano9k_pmod
ROOT_DIR   ?= $(abspath ../..)
TARGET_DIR := $(abspath src/$(TARGET))
RTL_DIR    := $(abspath ../../target)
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

# Re-generate Veryl output whenever any *.veryl source changes. After
# generation, post-process the SV to add Gowin synthesis attributes that
# Veryl can't emit directly (e.g. forcing the regfile to flip-flops).
$(VERYL_OUTPUT): $(VERYL_SRCS)
	cd $(ROOT_DIR) && $(VERYL) build
	@# Force the regfile to be implemented as flip-flops, not RAM. The
	@# clear-all-on-reset pattern combined with two async read ports causes
	@# GowinSynthesis 1.9.11.03_edu to crash during inference otherwise.
	sed -i 's@^\(    \)\(logic \[32-1:0\] regfile \[32\];\)@\1\2 /*synthesis syn_ramstyle="registers"*/@' "$(RTL_DIR)/core.sv"
	@grep -q 'syn_ramstyle.*regfile\|regfile.*syn_ramstyle' "$(RTL_DIR)/core.sv" || \
	    (echo "ERROR: failed to inject syn_ramstyle attribute on regfile" && exit 1)

# Bootrom hex (single-image + 4 lane files) must exist before synthesis:
# Memory.veryl reads them via $readmemh during BSRAM initialisation.
$(BOOTROM_HEX) &: $(BOOTROM_DIR)/bootrom.c $(BOOTROM_DIR)/link.ld $(BOOTROM_DIR)/Makefile
	$(MAKE) -C $(BOOTROM_DIR)

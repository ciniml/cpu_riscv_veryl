# Per-machine overrides. See local.mk.example for the supported keys.
# The file is gitignored — it's safe to keep absolute paths to your
# local toolchain there. (`-include` silently ignores it if missing,
# so anything left unset falls back to the defaults below.)
-include local.mk

VERYL ?= $(HOME)/.cargo/bin/veryl

RISCV_TESTS_HEX_DIR := test/data/riscv-tests
TB_RISCV_ISA       := src/tb_riscv_isa.veryl

.PHONY: all fmt check build test verify clean test-bootloader \
        riscv-tests-build riscv-tests-gen riscv-tests-test riscv-tests-one \
        riscv-tests-clean kanata

# Extra args for `veryl test`. Useful for `-t <name>` (filter), `--verbose`,
# `--trace`, etc. Example:
#   make test-bootloader VERYL_TEST_ARGS="-t test_bootloader --verbose"
VERYL_TEST_ARGS ?=

all: build

fmt:
	$(VERYL) fmt

check:
	$(VERYL) check

build: check
	$(VERYL) build

test: build
	$(VERYL) test $(VERYL_TEST_ARGS)

# Stage the bootrom hex (built under eda/cpu_riscv_veryl/src/sw/) into
# test/data/ so the full-system bootloader sim can find them, then run
# the simulation. Pass extra `veryl test` args via VERYL_TEST_ARGS, e.g.
#   make test-bootloader VERYL_TEST_ARGS="--verbose"
test-bootloader:
	$(MAKE) -C eda/cpu_riscv_veryl/src/sw bootrom.hex bootrom_0.hex bootrom_1.hex bootrom_2.hex bootrom_3.hex
	cp eda/cpu_riscv_veryl/src/sw/bootrom_0.hex test/data/
	cp eda/cpu_riscv_veryl/src/sw/bootrom_1.hex test/data/
	cp eda/cpu_riscv_veryl/src/sw/bootrom_2.hex test/data/
	cp eda/cpu_riscv_veryl/src/sw/bootrom_3.hex test/data/
	$(VERYL) test -t test_bootloader $(VERYL_TEST_ARGS)

# Quick post-edit sanity check: run check + build + the simulation suite
# (including the bootloader full-system test, which loads the actual
# bootrom into memory and reproduces the FPGA-side LOAD/READY/OK flow).
# The 4 rv32mi-p-{illegal,ma_fetch,mcsr,sbreak} tests are temporarily
# excluded via tools/build_riscv_tests.sh's SKIP_RV32MI list because they
# require unimplemented M-mode trap features. With those out, the suite
# should be a clean N passed / 0 failed.
verify:
	$(VERYL) check
	$(MAKE) -C eda/cpu_riscv_veryl/src/sw bootrom.hex bootrom_0.hex bootrom_1.hex bootrom_2.hex bootrom_3.hex
	cp eda/cpu_riscv_veryl/src/sw/bootrom_0.hex test/data/
	cp eda/cpu_riscv_veryl/src/sw/bootrom_1.hex test/data/
	cp eda/cpu_riscv_veryl/src/sw/bootrom_2.hex test/data/
	cp eda/cpu_riscv_veryl/src/sw/bootrom_3.hex test/data/
	$(VERYL) build
	$(VERYL) test

# Build riscv-tests rv32ui-p-* programs into hex files.
riscv-tests-build:
	./tools/build_riscv_tests.sh

# Regenerate the per-test Veryl wrappers and Veryl.toml include_files
# from the current set of hex files.
riscv-tests-gen:
	./tools/gen_tb_riscv_isa.py

# Full pipeline: build hex, regenerate wrappers, run veryl test.
riscv-tests-test: riscv-tests-build riscv-tests-gen
	$(VERYL) test

# Run a single (or filtered) riscv-tests case. Example: make riscv-tests-one TEST=lui
# TEST is a substring matched against each hex filename
# (e.g. TEST=lui matches rv32ui-p-lui; TEST=p_b matches all branch tests).
# After running, regenerate the full set with `make riscv-tests-gen`.
riscv-tests-one:
	@if [ -z "$(TEST)" ]; then \
	    echo "Usage: make riscv-tests-one TEST=<substring>  (e.g. TEST=lui)"; \
	    exit 1; \
	fi
	./tools/gen_tb_riscv_isa.py --only "$(TEST)"
	$(VERYL) test

# Run a single test with Kanata pipeline trace enabled.
# Usage: make kanata TEST=add KANATA_LOG=$(pwd)/kanata.log
KANATA_LOG ?= $(CURDIR)/kanata.log
kanata:
	@if [ -z "$(TEST)" ]; then \
	    echo "Usage: make kanata TEST=<substring> [KANATA_LOG=path]"; \
	    exit 1; \
	fi
	./tools/run_kanata.sh "$(TEST)" "$(KANATA_LOG)"

riscv-tests-clean:
	rm -rf $(RISCV_TESTS_HEX_DIR) $(TB_RISCV_ISA)

# ---------------------------------------------------------------------------
# ISS co-simulation (doc/iss_cosim.md): run a riscv-tests program on Spike
# and on the RTL, then diff the commit traces.
#   make cosim TEST=rv32mi-p-scall    # one test (riscv-tests basename)
#   make cosim-all                    # every ELF in test/data/riscv-tests/
# Needs `make riscv-tests-build` first (keeps the ELFs) and Spike at
# $(SPIKE) (default ~/opt/spike/bin/spike, override in local.mk).
# ---------------------------------------------------------------------------
.PHONY: cosim cosim-all
cosim:
	@if [ -z "$(TEST)" ]; then echo "Usage: make cosim TEST=<riscv-tests name>"; exit 1; fi
	./tools/run_cosim.sh "$(TEST)"

cosim-all:
	./tools/run_cosim_all.sh

clean: riscv-tests-clean
	rm -rf target/ .build/ riscv_core.f Veryl.lock dependencies/

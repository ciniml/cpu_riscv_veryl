VERYL := $(HOME)/.cargo/bin/veryl

RISCV_TESTS_HEX_DIR := test/data/riscv-tests
TB_RISCV_ISA       := src/tb_riscv_isa.veryl

.PHONY: all fmt check build test verify clean \
        riscv-tests-build riscv-tests-gen riscv-tests-test riscv-tests-one \
        riscv-tests-clean kanata

all: build

fmt:
	$(VERYL) fmt

check:
	$(VERYL) check

build: check
	$(VERYL) build

test: build
	$(VERYL) test

# Quick post-edit sanity check: run check + build + the simulation suite.
# The 4 rv32mi-p-{illegal,ma_fetch,mcsr,sbreak} tests are temporarily
# excluded via tools/build_riscv_tests.sh's SKIP_RV32MI list because they
# require unimplemented M-mode trap features. With those out, the suite
# should be a clean 44 passed / 0 failed.
verify:
	$(VERYL) check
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

clean: riscv-tests-clean
	rm -rf target/ .build/ riscv_core.f Veryl.lock dependencies/

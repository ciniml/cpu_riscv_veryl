VERYL := $(HOME)/.cargo/bin/veryl

RISCV_TESTS_HEX_DIR := test/data/riscv-tests
TB_RISCV_ISA       := src/tb_riscv_isa.veryl

.PHONY: all fmt check build test clean \
        riscv-tests-build riscv-tests-gen riscv-tests-test riscv-tests-clean

all: build

fmt:
	$(VERYL) fmt

check:
	$(VERYL) check

build: check
	$(VERYL) build

test: build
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

riscv-tests-clean:
	rm -rf $(RISCV_TESTS_HEX_DIR) $(TB_RISCV_ISA)

clean: riscv-tests-clean
	rm -rf target/ .build/ riscv_core.f Veryl.lock dependencies/

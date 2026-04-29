VERYL := $(HOME)/.cargo/bin/veryl

.PHONY: all fmt check build test clean

all: build

fmt:
	$(VERYL) fmt

check:
	$(VERYL) check

build: check
	$(VERYL) build

test: build
	$(VERYL) test

clean:
	rm -rf target/ .build/ riscv_core.f Veryl.lock dependencies/

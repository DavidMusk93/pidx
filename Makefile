CC      ?= gcc
CFLAGS  ?= -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
           -Wall -Wextra -Wshadow -Wpedantic -Werror -fPIC
INC     := -Iinclude -Isrc
SRCS    := src/common.c src/pidx.c src/pgraph.c
OBJS    := $(subst src/,build/,$(SRCS:.c=.o))

ZIG     ?= zig
FILCC   ?= filcc

.PHONY: all test test-filc bench release clean

all: build/libpidx.a build/libpgraph.a build/libpidx.so build/pidx-dst

build:
	@mkdir -p build

build/%.o: src/%.c include/pidx.h include/pgraph.h src/common.h | build
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

build/libpidx.a: build/common.o build/pidx.o
	ar rcs $@ $^

build/libpgraph.a: build/common.o build/pgraph.o
	ar rcs $@ $^

build/libpidx.so: build/common.o build/pidx.o build/pgraph.o
	$(CC) -shared $^ -lm -o $@

build/pidx-dst: tests/dst.c build/libpidx.a build/libpgraph.a
	$(CC) $(CFLAGS) $(INC) tests/dst.c build/libpidx.a build/libpgraph.a -lm -o $@

test: build/pidx-dst
	./build/pidx-dst 1
	./build/pidx-dst 42
	./build/pidx-dst 1592594996
	./build/pidx-dst 18446744073709551615

# Correctness under the Fil-C compiler (capability-checked memory):
# the same deterministic suite must pass; violations panic instead of
# silently corrupting. FILCC defaults to `filcc` on PATH (see
# docs/benchmark.md for the flowkit-provisioned path on this host).
test-filc:
	@mkdir -p build-filc
	$(FILCC) -O1 -std=c11 $(INC) $(SRCS) tests/dst.c -lm -o build-filc/pidx-dst
	./build-filc/pidx-dst 1
	./build-filc/pidx-dst 42

bench: build/pidx-bench
	@mkdir -p docs/reports
	./build/pidx-bench docs/reports/benchmark-receipt.json

build/pidx-bench: bench/bench.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) -DPIDX_GIT_REV=\"$(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)\" bench/bench.c build/libpidx.a -lm -o $@

# Release bundle (fidx-style): header + static/shared libs built with
# Zig's bundled Clang/LLVM (zig cc), no host toolchain required.
release:
	@mkdir -p build dist/pidx-v0.2.0-linux-x86_64/include dist/pidx-v0.2.0-linux-x86_64/lib
	$(ZIG) cc -O3 -std=c11 -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
		-fPIC $(INC) -c src/common.c -o build/common.zig.o
	$(ZIG) cc -O3 -std=c11 -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
		-fPIC $(INC) -c src/pidx.c -o build/pidx.zig.o
	$(ZIG) cc -O3 -std=c11 -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
		-fPIC $(INC) -c src/pgraph.c -o build/pgraph.zig.o
	ar rcs dist/pidx-v0.2.0-linux-x86_64/lib/libpidx.a build/common.zig.o build/pidx.zig.o
	ar rcs dist/pidx-v0.2.0-linux-x86_64/lib/libpgraph.a build/common.zig.o build/pgraph.zig.o
	$(ZIG) cc -shared build/common.zig.o build/pidx.zig.o build/pgraph.zig.o -o dist/pidx-v0.2.0-linux-x86_64/lib/libpidx.so
	cp include/pidx.h include/pgraph.h dist/pidx-v0.2.0-linux-x86_64/include/
	cp src/common.c src/pidx.c src/pgraph.c dist/pidx-v0.2.0-linux-x86_64/ 2>/dev/null || true
	tar -czf dist/pidx-v0.2.0-linux-x86_64.tar.gz -C dist pidx-v0.2.0-linux-x86_64
	@echo "release: dist/pidx-v0.2.0-linux-x86_64.tar.gz"

clean:
	rm -rf build build-filc dist

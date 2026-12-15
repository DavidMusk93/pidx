CC      ?= gcc
CFLAGS  ?= -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
           -Wall -Wextra -Wshadow -Wpedantic -Werror -fPIC -g
INC     := -Iinclude -Isrc
SRCS    := src/common.c src/pidx.c src/pgraph.c
OBJS    := $(subst src/,build/,$(SRCS:.c=.o))

ZIG     ?= zig
FILCC   ?= filcc

.PHONY: all test test-filc test-cli bench compare release clean lint-public hooks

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

build/pidx-cli: tools/pidx.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) tools/pidx.c build/libpidx.a -lm -pthread -o $@

test-cli: build/pidx-cli
	@rm -rf .tmp/cli-test && mkdir -p .tmp/cli-test/docs
	@printf 'alpha beta gamma\nalpha beta\n' > .tmp/cli-test/docs/a.txt
	@printf 'compute_magic(value) engine run\n' > .tmp/cli-test/docs/b.rs
	@printf 'beta alpha beta\n' > .tmp/cli-test/docs/c.txt
	./build/pidx-cli init .tmp/cli-test/coll
	./build/pidx-cli add .tmp/cli-test/coll .tmp/cli-test/docs/a.txt .tmp/cli-test/docs/b.rs
	./build/pidx-cli add .tmp/cli-test/coll .tmp/cli-test/docs/c.txt
	./build/pidx-cli verify .tmp/cli-test/coll
	./build/pidx-cli query .tmp/cli-test/coll phrase 5 "alpha beta" | grep -q "docs/a.txt" || { echo "FAIL phrase"; exit 1; }
	./build/pidx-cli query .tmp/cli-test/coll exact 5 "compute_magic" | grep -q "docs/b.rs" || { echo "FAIL exact"; exit 1; }
	./build/pidx-cli delete .tmp/cli-test/coll 0
	./build/pidx-cli query .tmp/cli-test/coll phrase 5 "alpha beta" | grep -q "docs/a.txt" && { echo "FAIL delete not applied"; exit 1; } || true
	./build/pidx-cli stats .tmp/cli-test/coll | grep -q "deleted 1" || { echo "FAIL stats"; exit 1; }
	./build/pidx-cli add .tmp/cli-test/coll .tmp/cli-test/docs/a.txt
	./build/pidx-cli query .tmp/cli-test/coll phrase 5 "alpha beta" | grep -q "docs/a.txt" || { echo "FAIL re-add after delete"; exit 1; }
	@echo "cli ok"

test: build/pidx-dst
	@python3 scripts/check-public-tree.py
	./build/pidx-dst 1
	./build/pidx-dst 42
	./build/pidx-dst 1592594996
	./build/pidx-dst 18446744073709551615

# Correctness under the Fil-C compiler (capability-checked memory):
# the same deterministic suite must pass; violations panic instead of
# silently corrupting. FILCC defaults to `filcc` on PATH (see
# docs/benchmark.md for the flowkit-provisioned path on this host).
# Same deterministic suite under AddressSanitizer + UBSan, with leak checking:
# the gate that catches what a functional test cannot (use-after-free, OOB on a
# damaged mapping, leaks on error paths).
test-asan:
	@mkdir -p build-asan
	$(CC) -O1 -g -std=c11 -pthread -D_POSIX_C_SOURCE=200809L \
	  -D_FILE_OFFSET_BITS=64 -fsanitize=address,undefined \
	  -fno-omit-frame-pointer $(INC) $(SRCS) tests/dst.c -lm -o build-asan/pidx-dst
	ASAN_OPTIONS=detect_leaks=1 ./build-asan/pidx-dst 1
	ASAN_OPTIONS=detect_leaks=1 ./build-asan/pidx-dst 42

test-filc:
	@mkdir -p build-filc
	$(FILCC) -O1 -std=c11 $(INC) $(SRCS) tests/dst.c -lm -o build-filc/pidx-dst
	./build-filc/pidx-dst 1
	./build-filc/pidx-dst 42

build/pidx-compare: bench/compare/pidx_compare.c bench/prof/sampler.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) -Ibench/prof -rdynamic -DPIDX_GIT_REV=\"$(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)\" bench/compare/pidx_compare.c bench/prof/sampler.c build/libpidx.a -lm -pthread -ldl -o $@

compare: build/pidx-compare
	python3 bench/compare/run_compare.py

# Pruning headroom probe (harness): how many intersection docs a sound
# per-document block bound could skip, before any block-max WAND is written.
build/pidx-wand-probe: bench/compare/wand_probe.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) bench/compare/wand_probe.c build/libpidx.a -lm -o $@

wand-probe: build/pidx-wand-probe

# Build-only footprint probe: streams the corpus so the number is the
# builder's own peak RSS, not the harness's retained corpus.
build/pidx-build-only: bench/compare/build_only.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) bench/compare/build_only.c build/libpidx.a -lm -o $@

build-mem: build/pidx-build-only

# Information-theoretic cost model of a built index (what the file spends vs
# the data's own entropy).
build/pidx-cost-model: bench/compare/cost_model.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) bench/compare/cost_model.c build/libpidx.a -lm -o $@

cost-model: build/pidx-cost-model

# Exception-coding headroom on the two POST entry streams, with a byte model
# that mirrors pack_for and self-checks against the bytes actually consumed
# (non-zero exit if the model drifts). A saving below 20 % means the current
# per-block width choice already fits the data.
build/pidx-for-headroom: bench/compare/for_headroom.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) bench/compare/for_headroom.c build/libpidx.a -lm -o $@

for-headroom: build/pidx-for-headroom

# LEB128 codec microbenchmark over the value distribution a posting stream
# produces (tiny gaps/tfs dominate, a few large deltas).
build/pidx-varint-bench: bench/compare/varint_bench.c build/common.o
	$(CC) $(CFLAGS) $(INC) bench/compare/varint_bench.c build/common.o -lm -o $@

varint-bench: build/pidx-varint-bench

# Which FOR bit widths the encoder actually picks (i.e. which decoder
# specialisations a corpus hits).
build/pidx-for-widths: bench/compare/for_widths.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) bench/compare/for_widths.c build/libpidx.a -lm -o $@

for-widths: build/pidx-for-widths

# Elias-Fano docid directory priced against the shipped gap streams, pointers
# for block random access included.
build/pidx-ef-headroom: bench/compare/ef_headroom.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) bench/compare/ef_headroom.c build/libpidx.a -lm -o $@

ef-headroom: build/pidx-ef-headroom

# Frontend (tools/explorer): fixture index + the values the JS must reproduce.
build/pidx-fixture: tools/explorer/fixture.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) tools/explorer/fixture.c build/libpidx.a -lm -o $@

fe-fixture: build/pidx-fixture
	@mkdir -p .tmp/fe
	./build/pidx-fixture .tmp/fe/fixture.pidx .tmp/fe/fixture.json

fe-test: fe-fixture
	node tools/explorer/test_parser.mjs .tmp/fe/fixture.pidx .tmp/fe/fixture.json

# Sample index shipped next to the explorer so the public page demos itself.
fe-demo: build/pidx-fixture
	@mkdir -p .tmp/fe
	./build/pidx-fixture tools/explorer/demo.pidx .tmp/fe/demo.json

# Deploy the explorer behind its systemd unit (served under /pidx).
FE_ROOT ?= /srv/pidx-explorer
FE_PORT ?= 8785
fe-deploy: fe-demo
	@mkdir -p $(FE_ROOT)
	cp -r tools/explorer/index.html tools/explorer/styles.css \
	      tools/explorer/js tools/explorer/serve.py tools/explorer/demo.pidx \
	      $(FE_ROOT)/
	systemctl restart pidx-explorer.service
	@sleep 0.3
	curl -fsS -o /dev/null -w 'fe: HTTP %{http_code} on /pidx/\n' \
	      http://127.0.0.1:$(FE_PORT)/pidx/

# Public-tree privacy gate: tracked files must not carry personal or
# deployment identifiers (hostnames, personal domains, private paths/IPs,
# real emails). Receipts must record generic values (benchmark-host).
lint-public:
	@python3 scripts/check-public-tree.py

hooks:
	git config core.hooksPath .githooks
	@echo "hooks installed: .githooks/pre-commit runs lint-public"

# Markdown layout gate (flowkit md-lint): tables and declared ASCII graphs in
# hand-written docs. Generated receipts and auto-bench reports are excluded --
# they are rendered by their tools and would be overwritten.
MD_LINT ?= md-lint
DOCTOOL_DOCS = README.md docs/benchmark.md docs/comparison-tantivy.md \
	docs/cost-model.md docs/format.md docs/graph.md \
	docs/plans/roadmap-industry.md docs/reports/perf-profile.md \
	feedback/README.md feedback/0001-format-explorer-fe.md \
	feedback/0002-real-corpus-query-gate.md \
	feedback/0003-fe-service-and-tunnel.md
lint-docs:
	@command -v $(MD_LINT) >/dev/null 2>&1 || { \
	  echo "md-lint not found: build flowkit's src/md_lint or set MD_LINT=<path>"; \
	  exit 2; }
	$(MD_LINT) check $(DOCTOOL_DOCS)
	$(MD_LINT) format $(DOCTOOL_DOCS) --check

bench: build/pidx-bench
	@mkdir -p docs/reports
	./build/pidx-bench docs/reports/benchmark-receipt.json

build/pidx-bench: bench/bench.c build/libpidx.a
	$(CC) $(CFLAGS) $(INC) -DPIDX_GIT_REV=\"$(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)\" bench/bench.c build/libpidx.a -lm -o $@

# Release bundle (fidx-style): header + static/shared libs built with
# Zig's bundled Clang/LLVM (zig cc), no host toolchain required.
# -ffile-prefix-map keeps absolute build-dir paths out of shipped binaries
# (__FILE__/debug info must not embed the operator's workdir layout).
release:
	@mkdir -p build dist/pidx-v0.43.0-linux-x86_64/include dist/pidx-v0.43.0-linux-x86_64/lib
	$(ZIG) cc -O3 -std=c11 -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -ffile-prefix-map=$(CURDIR)=. \
		-fPIC $(INC) -c src/common.c -o build/common.zig.o
	$(ZIG) cc -O3 -std=c11 -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -ffile-prefix-map=$(CURDIR)=. \
		-fPIC $(INC) -c src/pidx.c -o build/pidx.zig.o
	$(ZIG) cc -O3 -std=c11 -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -ffile-prefix-map=$(CURDIR)=. \
		-fPIC $(INC) -c src/pgraph.c -o build/pgraph.zig.o
	ar rcs dist/pidx-v0.43.0-linux-x86_64/lib/libpidx.a build/common.zig.o build/pidx.zig.o
	ar rcs dist/pidx-v0.43.0-linux-x86_64/lib/libpgraph.a build/common.zig.o build/pgraph.zig.o
	$(ZIG) cc -shared build/common.zig.o build/pidx.zig.o build/pgraph.zig.o -o dist/pidx-v0.43.0-linux-x86_64/lib/libpidx.so
	@mkdir -p dist/pidx-v0.43.0-linux-x86_64/bin
	$(ZIG) cc -O3 -std=c11 -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -ffile-prefix-map=$(CURDIR)=. $(INC) tools/pidx.c build/common.zig.o build/pidx.zig.o -lm -o dist/pidx-v0.43.0-linux-x86_64/bin/pidx
	cp include/pidx.h include/pgraph.h dist/pidx-v0.43.0-linux-x86_64/include/
	cp src/common.c src/pidx.c src/pgraph.c dist/pidx-v0.43.0-linux-x86_64/ 2>/dev/null || true
	tar -czf dist/pidx-v0.43.0-linux-x86_64.tar.gz -C dist pidx-v0.43.0-linux-x86_64
	@echo "release: dist/pidx-v0.43.0-linux-x86_64.tar.gz"

clean:
	rm -rf build build-filc build-asan dist

# SPDX-License-Identifier: MIT
# Written with assistance from Claude (Anthropic); reviewed by the author.

CC       ?= cc
CFLAGS   ?= -g -O2 -Wall -Wextra
CPPFLAGS += -Iinclude -D_POSIX_C_SOURCE=200809L -MMD -MP
LDLIBS   += -lm

STD   := -std=c11
BUILD := build
BIN   := gulfofmexico
SRCS  := $(wildcard src/*.c)
OBJS  := $(SRCS:src/%.c=$(BUILD)/%.o)

.PHONY: all debug test test-gc test-rx test-fuzz test-editor lint format unicode-data clean

all: $(BIN)

$(BIN): $(OBJS)
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD):
	mkdir -p $(BUILD)

# Build with the address and undefined-behaviour sanitizers, in a separate
# directory so that the normal build is left alone.
debug:
	$(MAKE) BUILD=build-debug BIN=gulfofmexico-debug \
	        CFLAGS='-g -O0 -Wall -Wextra -fsanitize=address,undefined \
	                -fno-sanitize-recover=all' \
	        LDFLAGS='-fsanitize=address,undefined' gulfofmexico-debug

test: $(BIN)
	BIN=./$(BIN) sh tests/run_tests.sh

# Runs the tests under the sanitizers with a garbage collection before every statement.
test-gc: debug
	GOM_TEST_OPTS=--gc-stress BIN=./gulfofmexico-debug sh tests/run_tests.sh

# Feeds the interpreter random and damaged programs, under the sanitizers (see tests/fuzz_programs.py).
FUZZ_SEEDS ?= 1 2
test-fuzz: debug
	for seed in $(FUZZ_SEEDS); do python3 tests/fuzz_programs.py $$seed 300 ./gulfofmexico-debug || exit 1; done

# Compares the regular expression engine with Python's re module on random patterns.
RX_SEEDS ?= 1 2 3
$(BUILD)/rx-driver: tests/rx_driver.c src/rx.c src/util.c src/unicode.c src/unicode_data.c | $(BUILD)
	$(CC) $(STD) $(CPPFLAGS) -DMAX_STEPS=200000L $(CFLAGS) $^ -o $@

test-rx: $(BUILD)/rx-driver
	for seed in $(RX_SEEDS); do python3 tests/rx_fuzz.py $$seed 300 $(BUILD)/rx-driver || exit 1; done
	python3 tests/rx_unicode_audit.py 1 1000 $(BUILD)/rx-driver

# Checks the highlighting grammar with the libraries VS Code uses (needs Node.js and npm).
test-editor:
	cd editor/vscode-gom/test && npm install --no-audit --no-fund && npm test

# Rebuilds src/unicode_data.c (needs Python and `pip install regex`).
unicode-data:
	python3 tools/gen_unicode_data.py > src/unicode_data.c.new && mv src/unicode_data.c.new src/unicode_data.c

# Static analysis and a strict-warnings build (needs cppcheck and clang).
lint:
	cppcheck -D__GNUC__ --enable=warning,style,performance,portability --inconclusive \
	         --std=c11 -Iinclude --suppress=missingIncludeSystem --inline-suppr --quiet -isrc/unicode_data.c src
	for f in src/*.c; do \
	    clang -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude -Wall -Wextra -Wpedantic -Wshadow \
	          -Wconversion -Wno-sign-conversion -fsyntax-only $$f || exit 1; \
	done

format:
	clang-format -i $(filter-out src/unicode_data.c,$(wildcard src/*.c)) include/*.h tests/*.c

clean:
	rm -rf build build-debug gulfofmexico gulfofmexico-debug

-include $(OBJS:.o=.d)

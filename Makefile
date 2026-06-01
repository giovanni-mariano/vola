# SPDX-FileCopyrightText: 2026 Giovanni MARIANO
#
# SPDX-License-Identifier: MPL-2.0

CC       = gcc
CFLAGS   = -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2 -g
CFLAGS  += -Iinclude -Isrc
LDFLAGS  = -ldl -lm
USE_OPENMP ?= 0

ifeq ($(USE_OPENMP),1)
CFLAGS  += -fopenmp -DVOLA_USE_OPENMP
LDFLAGS += -fopenmp
endif

BUILD    = build
LIB_SRCS = src/vola.c src/vola_jit.c
LIB_OBJS = $(patsubst src/%.c,$(BUILD)/%.o,$(LIB_SRCS))

LIB      = $(BUILD)/libvola.a
CLI_VOLA = $(BUILD)/vola

.PHONY: all clean test test_omp examples embed bench csg plasma allocator error_handling config host_object multistate bindings

all: $(CLI_VOLA)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c src/vola_internal.h include/vola.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(LIB): $(LIB_OBJS)
	ar rcs $@ $^

$(CLI_VOLA): cli/main.c $(LIB) | $(BUILD)
	$(CC) $(CFLAGS) -DVOLA_CLI_NAME=\"vola\" -o $@ $< -L$(BUILD) -lvola $(LDFLAGS)

test: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/test_runner tests/test_all.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/test_runner
	@rm -f $(BUILD)/test_runner

test_omp: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -fopenmp -D_TEST_OPENMP -o $(BUILD)/test_omp tests/test_all.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/test_omp
	@rm -f $(BUILD)/test_omp

examples: $(CLI_VOLA)
	@echo "--- hello.vola ---" && $(CLI_VOLA) examples/hello.vola
	@echo "--- fibonacci.vola ---" && $(CLI_VOLA) examples/fibonacci.vola
	@echo "--- gaussian_jit.vola ---" && $(CLI_VOLA) examples/gaussian_jit.vola

embed: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -fopenmp -o $(BUILD)/embed examples/embed/main.c -L$(BUILD) -lvola $(LDFLAGS)
	@echo "=== Running embedded example ==="
	@$(BUILD)/embed examples/embed/source.vola

bench: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -fopenmp -o $(BUILD)/bench examples/embed/bench.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/bench

csg: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/csg examples/embed/csg.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/csg examples/embed/csg.vola

plasma: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -fopenmp -o $(BUILD)/plasma examples/embed/plasma_host.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/plasma

allocator: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/allocator examples/embed/allocator.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/allocator examples/embed/allocator.vola

error_handling: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/error_handling examples/embed/error_handling.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/error_handling

config: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/config examples/embed/config.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/config examples/embed/config.vola

host_object: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/host_object examples/embed/host_object.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/host_object examples/embed/host_object.vola

multistate: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/multistate examples/embed/multistate.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/multistate

bindings: $(LIB) | $(BUILD)
	@$(CC) $(CFLAGS) -Wno-pedantic -o $(BUILD)/bindings examples/embed/bindings.c -L$(BUILD) -lvola $(LDFLAGS)
	@$(BUILD)/bindings examples/embed/bindings.vola

clean:
	rm -rf $(BUILD) .vola_cache/ examples/embed/.vola_cache

# SPDX-License-Identifier: MIT
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
INC      = -I.
BUILD   ?= build

WIRE_SRCS = edio_wire.c
LIB_SRCS  = $(WIRE_SRCS) edlink_proto.c osc.c discovery.c http_ui.c
HEADERS   = edio_wire.h edlink_proto.h osc.h discovery.h http_ui.h

BIN      := $(BUILD)/medpro_bridge
TEST_BIN := $(BUILD)/test_medpro_bridge

.PHONY: all test clean

all: $(BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(BIN): $(LIB_SRCS) main.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) $(INC) $(LIB_SRCS) main.c -o $@

$(TEST_BIN): test_bridge.c $(LIB_SRCS) $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) $(INC) test_bridge.c $(LIB_SRCS) -o $@

test: $(BIN) $(TEST_BIN)
	./$(TEST_BIN)
	bash ./test_smoke.sh

clean:
	rm -rf $(BUILD)

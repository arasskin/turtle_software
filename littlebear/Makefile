CC = cc
CFLAGS = -std=c99 -pedantic-errors -Wall -Wextra $(NIX_CFLAGS_COMPILE)
BUILD ?= build
CPPFLAGS += -I. -Itests
LDFLAGS ?=
ASAN_OPTIONS ?= quarantine_size_mb=16:thread_local_quarantine_size_kb=64
SANITIZERS = -fsanitize=address,undefined -fno-omit-frame-pointer
# Compiler-generated dependencies rebuild only affected targets, including shared headers.
DEPFLAGS = -MMD -MP
TEST_NAMES := member_storage_test member_index_test size_class_test wide_tree_test hash_table_test storage_test reconciliation_test index_sync_test
TESTS := $(addprefix $(BUILD)/tests/,$(TEST_NAMES)) $(BUILD)/tests/c99_test $(BUILD)/tests/connections_test $(BUILD)/tests/delivery_test $(BUILD)/tests/batch_write_test $(BUILD)/tests/websocket_test
SANITIZER_TESTS := $(addprefix $(BUILD)/sanitize/,$(TEST_NAMES)) $(BUILD)/sanitize/c99_test $(BUILD)/sanitize/connections_test $(BUILD)/sanitize/delivery_test $(BUILD)/sanitize/batch_write_test $(BUILD)/sanitize/websocket_test

.PHONY: all server debug test sanitize architecture clean
all: server
server: $(BUILD)/server
$(BUILD)/server: server.c Makefile
	@mkdir -p $(@D) $(BUILD)/deps
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MF $(BUILD)/deps/$(@F).d -O3 -DNDEBUG -o $@ $< $(LDFLAGS) -luring -lsodium

debug: $(BUILD)/server-debug
$(BUILD)/server-debug: server.c Makefile
	@mkdir -p $(@D) $(BUILD)/deps
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MF $(BUILD)/deps/$(@F).d -O1 -g $(SANITIZERS) -o $@ $< $(LDFLAGS) -luring -lsodium

$(BUILD)/tests/connections_test $(BUILD)/tests/delivery_test $(BUILD)/sanitize/connections_test $(BUILD)/sanitize/delivery_test: TEST_LIBS = -lsodium
ifeq ($(shell uname -s),Darwin)
$(BUILD)/tests/% $(BUILD)/sanitize/%: CPPFLAGS += -D_DARWIN_C_SOURCE=
endif
$(BUILD)/tests/%: tests/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MF $@.c.d -O2 -g -o $@ $< $(LDFLAGS) $(TEST_LIBS)
$(BUILD)/sanitize/%: tests/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MF $@.c.d -O1 -g $(SANITIZERS) -o $@ $< $(LDFLAGS) $(TEST_LIBS)
ifeq ($(shell uname -s),Linux)
$(BUILD)/tests/storage_test $(BUILD)/sanitize/storage_test: TEST_LIBS = -luring
endif

architecture:
	python3 ../scripts/check_littlebear_dependencies.py

test: architecture $(TESTS)
	@set -e; for test in $(TESTS); do "$$test"; done
sanitize: architecture $(SANITIZER_TESTS)
	@set -e; for test in $(SANITIZER_TESTS); do ASAN_OPTIONS="$(ASAN_OPTIONS)" UBSAN_OPTIONS=halt_on_error=1 "$$test"; done

clean:
	rm -rf $(BUILD)
# Keep server depfiles separate from pre-flattening build metadata, whose
# removed src/server.c prerequisite would otherwise block incremental builds.
-include $(wildcard $(BUILD)/deps/server.d $(BUILD)/deps/server-debug.d $(BUILD)/tests/*.c.d $(BUILD)/sanitize/*.c.d)

# LBS8/9 and LBR4 use composite IDs. Keep a distinct binary and depfile.
.PHONY: server-members
server-members: $(BUILD)/server-members
$(BUILD)/server-members: server.c Makefile
	@mkdir -p $(@D) $(BUILD)/deps
	$(CC) $(CPPFLAGS) $(CFLAGS) -DLB_MEMBER_IDS $(DEPFLAGS) -MF $(BUILD)/deps/$(@F).d -O3 -DNDEBUG -o $@ $< $(LDFLAGS) -luring -lsodium
-include $(BUILD)/deps/server-members.d

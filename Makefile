CXX      ?= g++
CXXFLAGS := -std=c++17 -Wall -Wextra -Wpedantic -O2 -pthread -Isrc -MMD -MP
LDFLAGS  := -pthread

BUILD := build

PROTOCOL_SRC := $(wildcard src/protocol/*.cpp)
CLIENT_SRC   := $(wildcard src/client/*.cpp)
SERVER_SRC   := $(filter-out src/server/main.cpp,$(wildcard src/server/*.cpp))
LIB_OBJ      := $(patsubst src/%.cpp,$(BUILD)/%.o,$(PROTOCOL_SRC) $(CLIENT_SRC) $(SERVER_SRC))

SERVER_BIN := $(BUILD)/bin/server
CHAT_BIN   := $(BUILD)/bin/chat
WORKLOAD_BIN := $(BUILD)/bin/workload
FAULT_BIN    := $(BUILD)/bin/fault

TESTS := record_test shard_test config_test client_test handler_test server_test raft_messages_test raft_log_test raft_rules_test raft_election_test raft_replication_test \
         state_machine_test dedup_test read_test op_log_test workload_test \
         fault_messages_test fault_test
TEST_BIN := $(addprefix $(BUILD)/tests/,$(TESTS))

.PHONY: all test clean

all: $(SERVER_BIN) $(CHAT_BIN) $(WORKLOAD_BIN) $(FAULT_BIN)

$(SERVER_BIN): src/server/main.cpp $(LIB_OBJ)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $< $(LIB_OBJ) $(LDFLAGS) -o $@

$(CHAT_BIN): src/tools/chat.cpp $(LIB_OBJ)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $< $(LIB_OBJ) $(LDFLAGS) -o $@

$(WORKLOAD_BIN): src/tools/workload.cpp $(LIB_OBJ)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $< $(LIB_OBJ) $(LDFLAGS) -o $@

$(FAULT_BIN): src/tools/fault.cpp $(LIB_OBJ)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $< $(LIB_OBJ) $(LDFLAGS) -o $@

test: $(TEST_BIN)
	@for t in $(TEST_BIN); do echo "== $$t"; $$t 2>/dev/null || exit 1; done
	@echo "== scripts/analyze_test.py"; python3 -B scripts/analyze_test.py

# Starts real server processes.
$(BUILD)/tests/raft_election_test $(BUILD)/tests/raft_replication_test $(BUILD)/tests/dedup_test \
    $(BUILD)/tests/read_test: $(SERVER_BIN)
$(BUILD)/tests/workload_test: $(SERVER_BIN) $(WORKLOAD_BIN)
$(BUILD)/tests/fault_test: $(SERVER_BIN) $(FAULT_BIN)

$(BUILD)/tests/%: tests/%.cpp $(LIB_OBJ)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $< $(LIB_OBJ) $(LDFLAGS) -o $@

$(BUILD)/%.o: src/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)

-include $(LIB_OBJ:.o=.d) $(SERVER_BIN).d $(CHAT_BIN).d $(WORKLOAD_BIN).d $(FAULT_BIN).d

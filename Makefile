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

.PHONY: all clean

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

$(BUILD)/%.o: src/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)

-include $(LIB_OBJ:.o=.d) $(SERVER_BIN).d $(CHAT_BIN).d $(WORKLOAD_BIN).d $(FAULT_BIN).d

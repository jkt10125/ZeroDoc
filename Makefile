CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2
CXXFLAGS += -MMD -MP
INCLUDES  = -I src
LIBS      = -lpthread

BIN          ?= /tmp
HIREDIS_DIR  ?= /tmp/redis-7.2.0/deps/hiredis

BENCH  = $(BIN)/bench_custom $(BIN)/bench_std $(BIN)/bench_zerodb_server
SERVER = $(BIN)/zerodb_server $(BIN)/zerodb_server_std
CLI    = $(BIN)/zerodb_cli_custom $(BIN)/zerodb_cli_std
TESTS  = $(BIN)/test_comprehensive $(BIN)/test_comprehensive_std $(BIN)/test_server

all: bench server cli

bench: $(BENCH)
	@echo "Built: $(BENCH)"

server: $(SERVER)
	@echo "Built: $(SERVER)"

cli: $(CLI)
	@echo "Built: $(CLI)"

test: $(TESTS)
	@echo "Built: $(TESTS)"

$(BIN)/bench_custom: tests/benchmark.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS)

$(BIN)/bench_std: tests/benchmark.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS) -DUSE_STD

$(BIN)/bench_zerodb_server: tests/benchmark.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS) -DZERODB_SERVER_BENCH

$(BIN)/bench_redis: tests/benchmark.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -I$(HIREDIS_DIR) $< -o $@ $(LIBS) -DREDIS_BENCH -L$(HIREDIS_DIR) -lhiredis

$(BIN)/zerodb_server: src/zerodb/server/zerodb_server.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS)

$(BIN)/zerodb_server_std: src/zerodb/server/zerodb_server.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS) -DUSE_STD

$(BIN)/zerodb_cli_custom: src/zerodb/cli/zerodb_cli_custom.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS)

$(BIN)/zerodb_cli_std: src/zerodb/cli/zerodb_cli_std.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS)

$(BIN)/test_comprehensive: tests/test_comprehensive.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS)

$(BIN)/test_comprehensive_std: tests/test_comprehensive.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS) -DUSE_STD

$(BIN)/test_server: tests/test_server.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@ $(LIBS)

DEPS = $(BENCH:%=%.d) $(SERVER:%=%.d) $(CLI:%=%.d) $(TESTS:%=%.d) $(BIN)/bench_redis.d
-include $(DEPS)

.PHONY: all bench server cli test clean

clean:
	rm -f $(BENCH) $(SERVER) $(CLI) $(TESTS) $(BIN)/bench_redis $(DEPS)

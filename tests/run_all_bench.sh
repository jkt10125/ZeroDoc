#!/bin/bash
set -e

REDIS_PORT=6379
if [ -z "${REJSON:-}" ]; then
    if [ -f /tmp/RedisJSON/target/release/rejson.so ]; then
        REJSON=/tmp/RedisJSON/target/release/rejson.so
    else
        REJSON=/tmp/RedisJSON/target/release/librejson.dylib
    fi
fi

RESULTS_CUSTOM="/tmp/bench_result_custom.txt"
RESULTS_STD="/tmp/bench_result_std.txt"
RESULTS_ZDB="/tmp/bench_result_zdb.txt"
RESULTS_REDIS="/tmp/bench_result_redis.txt"

p50() { grep "$2" "$1" 2>/dev/null | grep "p50=" | sed -E 's/.*p50=[[:space:]]*([0-9.]+).*/\1/' | head -1; }
p99() { grep "$2" "$1" 2>/dev/null | grep "p99=" | sed -E 's/.*p99=[[:space:]]*([0-9.]+).*/\1/' | head -1; }

echo ">>> Building benchmarks..."
g++ -std=c++17 -O2 -I src -o /tmp/bench_custom tests/benchmark.cpp -lpthread
echo "  built /tmp/bench_custom"
g++ -std=c++17 -O2 -I src -o /tmp/bench_std tests/benchmark.cpp -lpthread -DUSE_STD
echo "  built /tmp/bench_std"
g++ -std=c++17 -O2 -I src -o /tmp/zerodb_server src/zerodb/server/zerodb_server.cpp -lpthread
echo "  built /tmp/zerodb_server"
g++ -std=c++17 -O2 -I src -o /tmp/bench_zerodb_server tests/benchmark.cpp -lpthread -DZERODB_SERVER_BENCH
echo "  built /tmp/bench_zerodb_server"
echo ""

echo ">>> CUSTOM..."
/tmp/bench_custom 2>&1 | tee "$RESULTS_CUSTOM"
echo ""
echo ">>> STD..."
/tmp/bench_std 2>&1 | tee "$RESULTS_STD"
echo ""
echo ">>> ZeroDB Server..."
/tmp/zerodb_server 6380 > /tmp/zerodb_bench.log 2>&1 &
ZDB_PID=$!
sleep 0.5

if kill -0 $ZDB_PID 2>/dev/null; then
    /tmp/bench_zerodb_server 2>&1 | tee "$RESULTS_ZDB"
    kill -9 $ZDB_PID 2>/dev/null
    wait $ZDB_PID 2>/dev/null || true
else
    echo "!!! ZeroDB server failed to start (log: /tmp/zerodb_bench.log) - skipping"
    echo "ZeroDB Server benchmark: SKIPPED (server failed to start)" | tee "$RESULTS_ZDB"
fi
echo ""
echo ">>> RedisJSON..."

if ! command -v redis-server >/dev/null 2>&1; then
    echo "!!! redis-server not found on PATH - skipping Redis benchmark"
    echo "Redis benchmark: SKIPPED (redis-server not found)" | tee "$RESULTS_REDIS"
elif [ ! -f "$REJSON" ]; then
    echo "!!! RedisJSON module not found at $REJSON - skipping Redis benchmark"
    echo "Redis benchmark: SKIPPED (rejson.so not found)" | tee "$RESULTS_REDIS"
else
    if [ -f /tmp/redis-7.2.0/deps/hiredis/hiredis.h ]; then
        g++ -std=c++17 -O2 -I src -I/tmp/redis-7.2.0/deps/hiredis -o /tmp/bench_redis tests/benchmark.cpp -lpthread -DREDIS_BENCH -L/tmp/redis-7.2.0/deps/hiredis -lhiredis
        echo "  built /tmp/bench_redis"
    else
        echo "!!! hiredis not found (/tmp/redis-7.2.0/deps/hiredis) - skipping Redis benchmark"
        echo "Redis benchmark: SKIPPED (hiredis not found)" | tee "$RESULTS_REDIS"
    fi

    if [ -f "$REJSON" ] && [ -f /tmp/redis-7.2.0/deps/hiredis/hiredis.h ]; then
        redis-cli -p $REDIS_PORT SHUTDOWN NOSAVE 2>/dev/null || true
        sleep 1
        export LC_ALL=C
        nohup redis-server --port $REDIS_PORT --loadmodule "$REJSON" --save "" --appendonly no > /tmp/redis_bench.log 2>&1 &
        REDIS_PID=$!
        disown
        sleep 2

        if kill -0 $REDIS_PID 2>/dev/null; then
            /tmp/bench_redis 2>&1 | tee "$RESULTS_REDIS"
            redis-cli -p $REDIS_PORT SHUTDOWN NOSAVE 2>/dev/null || true
        else
            echo "!!! Redis failed to start (log: /tmp/redis_bench.log) - skipping Redis benchmark"
            echo "Redis benchmark: SKIPPED (server failed to start)" | tee "$RESULTS_REDIS"
        fi
    fi
fi
echo ""

echo "=========================================="
echo "  Results Comparison"
echo "=========================================="
echo "Metric                | CUSTOM     | STD        | ZDB Server | RedisJSON"
echo "----------------------|------------|------------|------------|--------------"

# Read P50: shallow int
c=$(p50 "$RESULTS_CUSTOM" "shallow int")
s=$(p50 "$RESULTS_STD" "shallow int")
z=$(p50 "$RESULTS_ZDB" "shallow int")
r=$(p50 "$RESULTS_REDIS" "shallow int")
printf "Read P50 (shallow)    | %-10s | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${z:-N/A}" "${r:-N/A}"

# Read P99: shallow int
c=$(p99 "$RESULTS_CUSTOM" "shallow int")
s=$(p99 "$RESULTS_STD" "shallow int")
z=$(p99 "$RESULTS_ZDB" "shallow int")
r=$(p99 "$RESULTS_REDIS" "shallow int")
printf "Read P99 (shallow)    | %-10s | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${z:-N/A}" "${r:-N/A}"

# Write P50: shallow (no journal)
c=$(grep "shallow set" -A4 "$RESULTS_CUSTOM" | grep "p50=" | head -1 | sed -E 's/.*p50=[[:space:]]*([0-9.]+).*/\1/')
s=$(grep "shallow set" -A4 "$RESULTS_STD" | grep "p50=" | head -1 | sed -E 's/.*p50=[[:space:]]*([0-9.]+).*/\1/')
z=$(p50 "$RESULTS_ZDB" "root document")
r=$(p50 "$RESULTS_REDIS" "root document")
printf "Write P50 (shallow)   | %-10s | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${z:-N/A}" "${r:-N/A}"

# Write P99: shallow (no journal)
c=$(grep "shallow set" -A4 "$RESULTS_CUSTOM" | grep "p99=" | head -1 | sed -E 's/.*p99=[[:space:]]*([0-9.]+).*/\1/')
s=$(grep "shallow set" -A4 "$RESULTS_STD" | grep "p99=" | head -1 | sed -E 's/.*p99=[[:space:]]*([0-9.]+).*/\1/')
z=$(p99 "$RESULTS_ZDB" "root document")
r=$(p99 "$RESULTS_REDIS" "root document")
printf "Write P99 (shallow)   | %-10s | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${z:-N/A}" "${r:-N/A}"

# Deep path read P50
c=$(p50 "$RESULTS_CUSTOM" "deep path")
s=$(p50 "$RESULTS_STD" "deep path")
z=$(p50 "$RESULTS_ZDB" "deep path")
r=$(p50 "$RESULTS_REDIS" "deep path")
printf "Read P50 (deep path) | %-10s | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${z:-N/A}" "${r:-N/A}"

# Stress avg
c=$(grep "Stress" -A2 "$RESULTS_CUSTOM" | grep "avg" | sed -E 's/.*[[:space:]]([0-9.]+)[[:space:]]*ns avg.*/\1/' | head -1)
s=$(grep "Stress" -A2 "$RESULTS_STD" | grep "avg" | sed -E 's/.*[[:space:]]([0-9.]+)[[:space:]]*ns avg.*/\1/' | head -1)
z=$(grep "Stress" -A2 "$RESULTS_ZDB" | grep "avg" | sed -E 's/.*[[:space:]]([0-9.]+)[[:space:]]*ns avg.*/\1/' | head -1)
# No stress test for Redis
printf "Stress avg           | %-10s | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${z:-N/A}" "N/A"

echo ""
echo "All times in nanoseconds. ZDB Server and RedisJSON include network RTT."

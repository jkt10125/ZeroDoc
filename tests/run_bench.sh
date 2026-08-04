#!/bin/bash
set -e

REDIS_PORT=6379
REDIS_BIN="/tmp/redis-7.2.0/src"

# Copy results here
RESULTS_CUSTOM="/tmp/bench_result_custom.txt"
RESULTS_STD="/tmp/bench_result_std.txt"
RESULTS_REDIS="/tmp/bench_result_redis.txt"

p50() { grep "$2" "$1" 2>/dev/null | grep "p50=" | sed -E 's/.*p50=[[:space:]]*([0-9.]+).*/\1/' | head -1; }
p99() { grep "$2" "$1" 2>/dev/null | grep "p99=" | sed -E 's/.*p99=[[:space:]]*([0-9.]+).*/\1/' | head -1; }

echo "=========================================="
echo "  ZeroDB Benchmark Suite"
echo "=========================================="
echo ""

echo ">>> Building benchmarks..."
g++ -std=c++17 -O2 -I src -o /tmp/bench_custom tests/benchmark.cpp -lpthread
echo "  built /tmp/bench_custom"
g++ -std=c++17 -O2 -I src -o /tmp/bench_std tests/benchmark.cpp -lpthread -DUSE_STD
echo "  built /tmp/bench_std"

if [ -f /tmp/redis-7.2.0/deps/hiredis/hiredis.h ]; then
    g++ -std=c++17 -O2 -I src -I/tmp/redis-7.2.0/deps/hiredis -o /tmp/bench_redis tests/benchmark.cpp -lpthread -DREDIS_BENCH -L/tmp/redis-7.2.0/deps/hiredis -lhiredis
    echo "  built /tmp/bench_redis"
else
    echo "!!! hiredis not found (/tmp/redis-7.2.0/deps/hiredis) - Redis benchmark will be skipped"
fi
echo ""

# ─── 1. Custom variant ───
echo ">>> Running CUSTOM variant benchmark..."
/tmp/bench_custom 2>&1 | tee "$RESULTS_CUSTOM"
echo ""

# ─── 2. Std variant ───
echo ">>> Running STD variant benchmark..."
/tmp/bench_std 2>&1 | tee "$RESULTS_STD"
echo ""

# ─── 3. Redis variant ───
REJSON=""
for p in /tmp/RedisJSON/target/release/rejson.so /tmp/RedisJSON/target/release/librejson.dylib; do
    if [ -f "$p" ]; then REJSON="$p"; break; fi
done

if [ ! -f /tmp/bench_redis ]; then
    echo "!!! bench_redis not built (hiredis missing) - skipping Redis benchmark"
    echo "Redis benchmark: SKIPPED (hiredis not found)" | tee "$RESULTS_REDIS"
elif [ -z "$REJSON" ]; then
    echo "!!! RedisJSON module not found - skipping Redis benchmark"
    echo "Redis benchmark: SKIPPED (RedisJSON module not found)" | tee "$RESULTS_REDIS"
else
    echo ">>> Setting up Redis server (with RedisJSON)..."
    $REDIS_BIN/redis-cli -p $REDIS_PORT SHUTDOWN NOSAVE 2>/dev/null || true
    sleep 1
    export LC_ALL=C
    nohup $REDIS_BIN/redis-server --port $REDIS_PORT --loadmodule "$REJSON" --save "" --appendonly no > /tmp/redis_bench.log 2>&1 &
    REDIS_PID=$!
    disown
    sleep 2

    if kill -0 $REDIS_PID 2>/dev/null; then
        echo ">>> Running Redis benchmark..."
        /tmp/bench_redis 2>&1 | tee "$RESULTS_REDIS"
        $REDIS_BIN/redis-cli -p $REDIS_PORT SHUTDOWN NOSAVE 2>/dev/null || true
    else
        echo "!!! Redis failed to start (log: /tmp/redis_bench.log) - skipping Redis benchmark"
        echo "Redis benchmark: SKIPPED (server failed to start)" | tee "$RESULTS_REDIS"
    fi
fi

echo ""
echo "=========================================="
echo "  Summary Comparison"
echo "=========================================="
echo ""

echo "Metric                          | CUSTOM      | STD         | RedisJSON   | Target"
echo "--------------------------------|-------------|-------------|-------------|----------------"

# Parse throughput (MEDIUM payload)
custom_parse=$(grep "MEDIUM" "$RESULTS_CUSTOM" 2>/dev/null | grep "MB/s" | awk '{print $(NF-1)}')
std_parse=$(grep "MEDIUM" "$RESULTS_STD" 2>/dev/null | grep "MB/s" | awk '{print $(NF-1)}')
printf "Parse Throughput (MEDIUM)       | %-11s| %-11s| %-11s| > 1200 MB/s\n" "${custom_parse:-N/A}" "${std_parse:-N/A}" "N/A"

# Read P50 (shallow int)
printf "Read P50 (shallow int)          | %-10s ns| %-10s ns| %-10s ns| < 250 ns\n" \
    "$(p50 "$RESULTS_CUSTOM" "shallow int")" "$(p50 "$RESULTS_STD" "shallow int")" "$(p50 "$RESULTS_REDIS" "shallow int")"

# Read P99 (shallow int)
printf "Read P99 (shallow int)          | %-10s ns| %-10s ns| %-10s ns| < 500 ns\n" \
    "$(p99 "$RESULTS_CUSTOM" "shallow int")" "$(p99 "$RESULTS_STD" "shallow int")" "$(p99 "$RESULTS_REDIS" "shallow int")"

# Write P99 (shallow set, no journal)
printf "Write P99 (shallow, no journal)     | %-10s ns| %-10s ns| %-10s ns| < 1200 ns\n" \
    "$(grep "shallow set" -A4 "$RESULTS_CUSTOM" 2>/dev/null | grep "p99=" | head -1 | sed -E 's/.*p99=[[:space:]]*([0-9.]+).*/\1/')" \
    "$(grep "shallow set" -A4 "$RESULTS_STD" 2>/dev/null | grep "p99=" | head -1 | sed -E 's/.*p99=[[:space:]]*([0-9.]+).*/\1/')" \
    "$(p99 "$RESULTS_REDIS" "root document")"

# Deep path read
printf "Read P50 (deep path, 21 levels) | %-10s ns| %-10s ns| %-10s ns| N/A\n" \
    "$(p50 "$RESULTS_CUSTOM" "deep path")" "$(p50 "$RESULTS_STD" "deep path")" "$(p50 "$RESULTS_REDIS" "deep path")"

# Stress (average)
printf "Stress avg (5 thr, mixed)       | %-10s ns| %-10s ns| %-10s| N/A\n" \
    "$(grep "Stress" -A2 "$RESULTS_CUSTOM" 2>/dev/null | grep "avg" | sed -E 's/.*[[:space:]]([0-9.]+)[[:space:]]*ns avg.*/\1/' | head -1)" \
    "$(grep "Stress" -A2 "$RESULTS_STD" 2>/dev/null | grep "avg" | sed -E 's/.*[[:space:]]([0-9.]+)[[:space:]]*ns avg.*/\1/' | head -1)" \
    "N/A"

echo ""
echo "=========================================="
echo "  Notes"
echo "=========================================="
echo "- This script builds its own binaries (-I src) and manages the Redis lifecycle."
echo "- RedisJSON is loaded from $REJSON on the redis-server."
echo "- Target values from Design.txt are shown as reference."
echo "- All timings in nanoseconds. Lower is better."
echo "- Benchmarks run with -O2 on $(uname -m)."
echo "=========================================="

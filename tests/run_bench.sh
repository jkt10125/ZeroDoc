#!/bin/bash
set -e

REDIS_PORT=6379
REDIS_BIN="/tmp/redis-7.2.0/src"

# Copy results here
RESULTS_CUSTOM="/tmp/bench_result_custom.txt"
RESULTS_STD="/tmp/bench_result_std.txt"
RESULTS_REDIS="/tmp/bench_result_redis.txt"

echo "=========================================="
echo "  ZeroJSONDB Benchmark Suite"
echo "=========================================="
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
echo ">>> Setting up Redis server..."
# Kill any existing redis on our port
$REDIS_BIN/redis-cli -p $REDIS_PORT SHUTDOWN NOSAVE 2>/dev/null || true
sleep 1
export LC_ALL=C
nohup $REDIS_BIN/redis-server --port $REDIS_PORT --save "" --appendonly no > /tmp/redis_bench.log 2>&1 &
REDIS_PID=$!
disown
sleep 2

if kill -0 $REDIS_PID 2>/dev/null; then
    echo ">>> Running Redis benchmark..."
    /tmp/bench_redis 2>&1 | tee "$RESULTS_REDIS"
    $REDIS_BIN/redis-cli -p $REDIS_PORT SHUTDOWN NOSAVE 2>/dev/null || true
else
    echo "!!! Redis failed to start - skipping Redis benchmark"
    echo "Redis benchmark: SKIPPED (server not available)" | tee "$RESULTS_REDIS"
fi

echo ""
echo "=========================================="
echo "  Summary Comparison"
echo "=========================================="
echo ""

# Parse results and produce comparison
compare() {
    local label="$1"
    local file="$2"
    local pattern="$3"
    local val=$(grep "$pattern" "$file" 2>/dev/null | awk '{for(i=1;i<=NF;i++) if($i ~ /^[0-9]+\.[0-9]/) {print $i; break}}')
    echo "$val"
}

echo "Metric                          | CUSTOM      | STD         | RedisJSON   | Target"
echo "--------------------------------|-------------|-------------|-------------|----------------"

# Parse throughput (MEDIUM payload)
custom_parse=$(grep "MEDIUM" "$RESULTS_CUSTOM" 2>/dev/null | grep "MB/s" | awk '{print $NF}')
std_parse=$(grep "MEDIUM" "$RESULTS_STD" 2>/dev/null | grep "MB/s" | awk '{print $NF}')
printf "Parse Throughput (MEDIUM)       | %-11s| %-11s| %-11s| > 1200 MB/s\n" "${custom_parse:-N/A}" "${std_parse:-N/A}" "N/A"

# Read P50 (shallow int)
for variant in custom std; do
    eval "file=\$RESULTS_$(echo $variant | tr 'a-z' 'A-Z')"
    r=$(grep "shallow int" "$file" 2>/dev/null | grep "p50=" | sed 's/.*p50= *//' | sed 's/\..*//')
    eval "${variant}_read_p50=$r"
done
printf "Read P50 (shallow int)          | %-11s| %-11s| %-11s| < 250 ns\n" "${custom_read_p50:-N/A} ns" "${std_read_p50:-N/A} ns" "N/A"

# Read P99 (shallow int)
for variant in custom std; do
    eval "file=\$RESULTS_$(echo $variant | tr 'a-z' 'A-Z')"
    r=$(grep "shallow int" "$file" 2>/dev/null | grep "p99=" | sed 's/.*p99= *//' | sed 's/\..*//')
    eval "${variant}_read_p99=$r"
done
printf "Read P99 (shallow int)          | %-11s| %-11s| %-11s| < 500 ns\n" "${custom_read_p99:-N/A} ns" "${std_read_p99:-N/A} ns" "N/A"

# Write P99 (shallow set, no WAL)
for variant in custom std; do
    eval "file=\$RESULTS_$(echo $variant | tr 'a-z' 'A-Z')"
    r=$(grep "shallow set" "$file" 2>/dev/null | grep "p99=" | sed 's/.*p99= *//' | sed 's/\..*//')
    eval "${variant}_write_p99=$r"
done
printf "Write P99 (shallow, no WAL)     | %-11s| %-11s| %-11s| < 1200 ns\n" "${custom_write_p99:-N/A} ns" "${std_write_p99:-N/A} ns" "N/A"

# Deep path read
for variant in custom std; do
    eval "file=\$RESULTS_$(echo $variant | tr 'a-z' 'A-Z')"
    r=$(grep "deep path" "$file" 2>/dev/null | grep "p50=" | sed 's/.*p50= *//' | sed 's/\..*//')
    eval "${variant}_deep_p50=$r"
done
printf "Read P50 (deep path, 21 levels) | %-11s| %-11s| %-11s| N/A\n" "${custom_deep_p50:-N/A} ns" "${std_deep_p50:-N/A} ns" "N/A"

# Stress (average)
for variant in custom std; do
    eval "file=\$RESULTS_$(echo $variant | tr 'a-z' 'A-Z')"
    r=$(grep "Stress" -A2 "$file" 2>/dev/null | grep "avg" | sed 's/.*avg  *//' | sed 's/ ns.*//')
    eval "${variant}_stress_avg=$r"
done
printf "Stress avg (5 thr, mixed)       | %-11s| %-11s| %-11s| N/A\n" "${custom_stress_avg:-N/A} ns" "${std_stress_avg:-N/A} ns" "N/A"

echo ""
echo "=========================================="
echo "  Notes"
echo "=========================================="
echo "- RedisJSON requires the rejson.so module to be loaded on the server."
echo "  Target values from Design.txt are shown as reference."
echo "- All timings in nanoseconds. Lower is better."
echo "- Benchmarks run with -O2 on $(uname -m)."
echo "=========================================="

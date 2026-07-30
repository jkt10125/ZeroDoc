#!/bin/bash
set -e
RESULTS_CUSTOM="/tmp/bench_result_custom.txt"
RESULTS_STD="/tmp/bench_result_std.txt"
RESULTS_REDIS="/tmp/bench_result_redis.txt"

echo ">>> CUSTOM..."
/tmp/bench_custom 2>&1 | tee "$RESULTS_CUSTOM"
echo ""
echo ">>> STD..."
/tmp/bench_std 2>&1 | tee "$RESULTS_STD"
echo ""
echo ">>> RedisJSON..."
/tmp/bench_redis 2>&1 | tee "$RESULTS_REDIS"
echo ""

echo "=========================================="
echo "  Results Comparison"
echo "=========================================="
echo "Metric                | CUSTOM     | STD        | RedisJSON"
echo "----------------------|------------|------------|--------------"

# Read P50: shallow int
c=$(grep "shallow int" "$RESULTS_CUSTOM" | grep -oP 'p50=\s*\K[\d.]+' | head -1)
s=$(grep "shallow int" "$RESULTS_STD" | grep -oP 'p50=\s*\K[\d.]+' | head -1)
r=$(grep "shallow int" "$RESULTS_REDIS" | grep -oP 'p50=\s*\K[\d.]+' | head -1)
printf "Read P50 (shallow)    | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${r:-N/A}"

# Read P99: shallow int
c=$(grep "shallow int" "$RESULTS_CUSTOM" | grep -oP 'p99=\s*\K[\d.]+' | head -1)
s=$(grep "shallow int" "$RESULTS_STD" | grep -oP 'p99=\s*\K[\d.]+' | head -1)
r=$(grep "shallow int" "$RESULTS_REDIS" | grep -oP 'p99=\s*\K[\d.]+' | head -1)
printf "Read P99 (shallow)    | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${r:-N/A}"

# Write P50: shallow (no WAL)
c=$(grep "shallow set" -A4 "$RESULTS_CUSTOM" | grep "p50=" | head -1 | grep -oP 'p50=\s*\K[\d.]+')
s=$(grep "shallow set" -A4 "$RESULTS_STD" | grep "p50=" | head -1 | grep -oP 'p50=\s*\K[\d.]+')
r=$(grep "root document" "$RESULTS_REDIS" | grep -oP 'p50=\s*\K[\d.]+' | head -1)
printf "Write P50 (shallow)   | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${r:-N/A}"

# Write P99: shallow (no WAL)
c=$(grep "shallow set" -A4 "$RESULTS_CUSTOM" | grep "p99=" | head -1 | grep -oP 'p99=\s*\K[\d.]+')
s=$(grep "shallow set" -A4 "$RESULTS_STD" | grep "p99=" | head -1 | grep -oP 'p99=\s*\K[\d.]+')
r=$(grep "root document" "$RESULTS_REDIS" | grep -oP 'p99=\s*\K[\d.]+' | head -1)
printf "Write P99 (shallow)   | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${r:-N/A}"

# Deep path read P50
c=$(grep "deep path" "$RESULTS_CUSTOM" | grep -oP 'p50=\s*\K[\d.]+' | head -1)
s=$(grep "deep path" "$RESULTS_STD" | grep -oP 'p50=\s*\K[\d.]+' | head -1)
r=$(grep "deep path" "$RESULTS_REDIS" | grep -oP 'p50=\s*\K[\d.]+' | head -1)
printf "Read P50 (deep path) | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "${r:-N/A}"

# Stress avg
c=$(grep "Stress" -A2 "$RESULTS_CUSTOM" | grep "avg" | grep -oP '\K[\d.]+(?=\s*ns)')
s=$(grep "Stress" -A2 "$RESULTS_STD" | grep "avg" | grep -oP '\K[\d.]+(?=\s*ns)')
# No stress test for Redis
printf "Stress avg           | %-10s | %-10s | %-12s\n" "${c:-N/A}" "${s:-N/A}" "N/A"

echo ""
echo "All times in nanoseconds. RedisJSON includes network RTT."

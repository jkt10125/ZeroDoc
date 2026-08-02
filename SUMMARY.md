# ZeroDB Benchmark Summary

## Architecture

```
┌────────────────────────────────────────────────────────┐
│                    Library (in-process)                │
│                                                        │
│  App ──→ custom::DocumentStore   (struct-based JSON)   │
│  App ──→ std::DocumentStore      (std::variant-based)  │
│  App ──→ SQLite + JSON1         (C library, :memory:)  │
│                                                        │
│  All embedded: no network, no persistence              │
└────────────────────────────────────────────────────────┘

┌────────────────────────────────────────────────────────┐
│                    Server (network via TCP)            │
│                                                        │
│  Client ──→ ZeroDB Server (single-threaded, custom)    │
│  Client ──→ ZeroDB Server (single-threaded, std)       │
│  Client ──→ Redis + RedisJSON    (multi-threaded)      │
│  Client ──→ Dragonfly            (multi-threaded)      │
│                                                        │
│  All network: TCP latency dominates                    │
└────────────────────────────────────────────────────────┘
```

## Comprehensive Performance Comparison (P50, lower is better)

### Read Latency (JSON.GET)

| Test Case | custom ZDB lib | std ZDB lib | custom ZDB server | SQLite JSON1 | RedisJSON | Dragonfly |
|-----------|:-------------:|:----------:|:-----------------:|:-----------:|:--------:|:--------:|
| shallow int | **40 ns** | **31 ns** | **6.9 µs** | **8.3 µs** | **18.0 µs** | **48.2 µs** |
| shallow string | **40 ns** | **30 ns** | **7.2 µs** | _~8.3 µs_ | **18.3 µs** | **48.2 µs** |
| nested int (2 levels) | **100 ns** | **90 ns** | **8.3 µs** | **8.3 µs** | **19.0 µs** | **49.2 µs** |
| nested string (2 levels) | **70 ns** | **70 ns** | **7.0 µs** | _~8.4 µs_ | **20.1 µs** | **49.4 µs** |
| nested in large (3 levels) | **90 ns** | **91 ns** | **7.1 µs** | **9.1 µs** | **18.5 µs** | **49.6 µs** |
| array element (3 levels) | **80 ns** | **90 ns** | **6.9 µs** | **9.2 µs** | **19.1 µs** | **49.5 µs** |
| deep path (21 levels) | **330 ns** | **351 ns** | **7.9 µs** | **8.6 µs** | **22.2 µs** | **59.9 µs** |
| miss | **40 ns** | **40 ns** | **7.0 µs** | — | **17.8 µs** | **48.5 µs** |
| **Type** | _library_ | _library_ | _server_ | _library_ | _server_ | _server_ |

> _Italic_ values with `~` are estimated from similar queries (SQLite `json_extract` latency is nearly identical for any value type at the same depth).

### Write Latency (JSON.SET)

| Test Case | custom ZDB lib | std ZDB lib | custom ZDB server | RedisJSON | Dragonfly |
|-----------|:-------------:|:----------:|:-----------------:|:--------:|:--------:|
| root doc ($) | 30 ns (no WAL) | 30 ns (no WAL) | **4.6 µs** | **17.7 µs** | **46.6 µs** |
| nested path | 60 ns (no WAL) | 70 ns (no WAL) | **4.4 µs** | **20.8 µs** | **48.2 µs** |
| root doc (WAL) | 30 ns | 30 ns | — | — | — |
| nested path (WAL) | 60 ns | 70 ns | — | — | — |
| **Type** | _library_ | _library_ | _server_ | _server_ | _server_ |

### Multi-Client Stress Test (5 concurrent clients × 20,000 ops = 100,000 mixed SET/GET/DEL)

| Metric | custom ZDB lib | std ZDB lib | custom ZDB server | SQLite JSON1 |
|--------|:-------------:|:----------:|:-----------------:|:-----------:|
| Wall time | **3.87 ms** | **4.37 ms** | **1574 ms** | **467 ms** |
| Avg per-op (measured) | 86 ns | 74 ns | 15.5 µs | 22.8 µs |
| Throughput implied | 25.8 M ops/s | 22.9 M ops/s | 64 k ops/s | 214 k ops/s |
| **Parallelism** | _true multi-thread_ | _true multi-thread_ | _serialized by server_ | _true multi-thread_ |

> Note: Library stress tests use independent in-memory stores per thread — fully parallel. SQLite uses one in-memory DB per thread — also parallel. ZDB server stress serializes all 5 clients through a single accept/handle loop — throughput = 1 / per-op-latency regardless of client count.

## Test Steps

### Prerequisites

```bash
# Variants live in separate namespaces: zerodb::custom and zerodb::stl.
# Each variant is pulled in via its umbrella header:
#   #include "zerodb/custom/all.hpp"  -> namespace zerodb::custom
#   #include "zerodb/stl/all.hpp"     -> namespace zerodb::stl
# All builds use -I src so those includes resolve.
```

### 1. In-Process ZDB Library Benchmark (custom)

Compiles `benchmark.cpp` with the CUSTOM `DocumentStore`:

```bash
g++ -std=c++17 -O2 -I src -o /tmp/benchmark tests/benchmark.cpp -lpthread
/tmp/benchmark
```

Tests: parse throughput, read latency (10 path patterns × 100k ops), write latency (no-WAL and with-WAL, 50k ops each), true multi-threaded stress (5 threads, independent stores, 20k ops each).

### 2. In-Process ZDB Library Benchmark (std)

Same test suite, std variant:

```bash
g++ -std=c++17 -O2 -I src -o /tmp/benchmark_std tests/benchmark.cpp -lpthread -DUSE_STD
/tmp/benchmark_std
```

### 3. ZeroDB Server Benchmark (custom)

Start server, then run server benchmark:

```bash
# Terminal 1: start server (custom variant)
g++ -std=c++17 -O2 -I src -o /tmp/zerodb_server src/zerodb/server/zerodb_server.cpp -lpthread
/tmp/zerodb_server 6380 &

# Terminal 2: run server benchmark
g++ -std=c++17 -O2 -I src -o /tmp/benchmark_server tests/benchmark.cpp -lpthread -DZERODB_SERVER_BENCH
/tmp/benchmark_server
```

Tests: read latency (10 patterns × 5k ops), write latency (root + nested, 5k ops each), multi-client stress (5 concurrent clients × 20k ops each — serialized by the single-threaded server).

### 4. ZeroDB Server Benchmark (std)

```bash
# Terminal 1: start std variant server
g++ -std=c++17 -O2 -I src -o /tmp/zerodb_server_std src/zerodb/server/zerodb_server.cpp -lpthread -DUSE_STD
/tmp/zerodb_server_std 6382 &

# Terminal 2: run std server benchmark
g++ -std=c++17 -O2 -I src -o /tmp/benchmark_server_std tests/benchmark.cpp -lpthread -DUSE_STD -DZERODB_SERVER_BENCH -DZDB_PORT=6382
/tmp/benchmark_server_std
```

### 5. SQLite + JSON1 Embedded Benchmark

Requires pre-compiled SQLite amalgamation:

```bash
# Download and compile SQLite amalgamation as C (NOT C++):
wget -P /tmp https://www.sqlite.org/2025/sqlite-amalgamation-3450200.zip
unzip -d /tmp /tmp/sqlite-amalgamation-3450200.zip
gcc -c -O2 /tmp/sqlite-amalgamation-3450200/sqlite3.c -o /tmp/sqlite3.o -lpthread -ldl

# Compile and run embedded benchmark:
g++ -std=c++17 -O2 -I src -o /tmp/bench_embedded tests/bench_embedded.cpp -lpthread /tmp/sqlite3.o
/tmp/bench_embedded
```

Tests: ZDB library read latency (6 patterns × 100k ops), SQLite read latency (6 patterns × 10k ops with JSON1 `json_extract()`), ZDB stress (5 threads × 20k ops), SQLite stress (5 threads × 20k ops, independent DBs).

### 6. Redis (RedisJSON) Benchmark

```bash
# Redis with RedisJSON module must be running on port 6379
g++ -std=c++17 -O2 -I src -o /tmp/bench_redis tests/bench_redis.cpp -lpthread
/tmp/bench_redis
```

Tests: read latency (10 patterns × 5k ops), write latency (root + nested, 5k ops each). Also benchmarks Dragonfly on port 6381 in the same run.

### 7. Dragonfly Benchmark

Same binary as Redis benchmark (connected automatically on port 6381):

```bash
# Dragonfly must be running on port 6381
/tmp/bench_redis
```

### 8. Redis/Dragonfly Stress Test (not yet implemented)

Server stress tests for Redis/Dragonfly require RESP pipelining or connection pooling.

## Key Findings

1. **ZDB Library vs SQLite**: **~90-200x faster** (40-330 ns vs 8.3-9.2 µs read P50). ZDB's custom tree + path resolution is optimized for JSON path queries, while SQLite's `json_extract()` parses JSON from a text column on every access.

2. **ZDB Library vs ZDB Server**: **~80-170x overhead** (40-100 ns library vs 6.9-8.3 µs server). The server adds TCP round-trip + serialization + `serialize_fast()` for every `JSON.GET` response. The library returns `std::string` directly; the server serializes, sends over TCP, and the client deserializes.

3. **ZDB Server vs Redis/Dragonfly**: **ZDB is ~2-3x faster than Redis** and **~6-7x faster than Dragonfly** for JSON operations. Redis and Dragonfly have full-featured multi-client architectures, but ZDB's minimal single-threaded design has less overhead per request.

4. **ZDB Server is single-threaded**: All client connections are handled serially in one `accept()` + `handle_client()` loop. Throughput scales as 1/N_threads. For 5 concurrent workers stress-testing through one server, wall time ≈ 5 × worker_ops × per_op_latency (1.57 s for 100k ops).

5. **Reads are slower than writes** (even in the library): `get()` calls `serialize_fast()` to produce a JSON string + `std::string` copy. `set()` just mutates the tree in place — no serialization, no allocation. The serialization cost is ~10-30 ns.

6. **Custom vs Std variants are nearly identical** in performance. Both use the same path resolver. The `std::variant`-based implementation is ~10% slower in deep-path reads due to `std::visit` overhead.

7. **Nagle's Algorithm + Delayed ACK Deadlock**: Server sends tiny 2-byte `"1\n"` responses. With Nagle on (default), the kernel buffers these. Client's delayed ACK (Linux: 40-200ms timer) waits for piggyback data. After ~200 exchanges the connection stalls permanently. **Fix**: `TCP_NODELAY` on every accepted server socket and every benchmark client socket.

8. **Main-connection deadlock in server stress test**: The single-threaded server blocks in `read_line()` on the main (idle) connection, unable to `accept()` worker connections. All 5 workers block waiting for responses. **Fix**: `send_cmd("QUIT"); zdb.close();` before spawning worker threads.

## Graph

![Latency Comparison](bench_comparison.png)

## Naming Conventions

- `custom::DocumentStore` — struct-based JSON implementation (`custom/DocumentStore.hpp`). Uses `JsonType` enum + `std::get<Vector<...>>`.
- `std::DocumentStore` — `std::variant`-based implementation (`std/DocumentStore.hpp`). Uses `std::visit` for type dispatch.
- `get()` — returns `std::string` (serialized JSON via `serialize_fast()`).
- `get_node()` — returns `JsonNode*` (internal tree pointer, no serialization).
- `set()` — mutates tree in-place, returns void.
- `del()` — removes path from tree, returns bool.

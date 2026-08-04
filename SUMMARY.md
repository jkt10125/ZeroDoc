# ZeroDB Benchmark Summary

## Architecture

```
┌────────────────────────────────────────────────────────┐
│                    Library (in-process)                │
│                                                        │
│  App ──→ zerodb::custom::DocumentStore  (SSO/arena)    │
│  App ──→ zerodb::stl::DocumentStore     (std::string)  │
│                                                        │
│  Both share one core (src/zerodb/core/) — variants     │
│  differ only in String/Vector; no network, no default  │
│  persistence                                            │
└────────────────────────────────────────────────────────┘

┌────────────────────────────────────────────────────────┐
│                    Server (network via TCP)            │
│                                                        │
│  Client ──→ ZeroDB Server (event loop, single-threaded cmds)│
│             Journal opt-in: zerodb_server <port> <data_dir>  │
│  Client ──→ Redis + RedisJSON    (multi-threaded)      │
│                                                        │
│  All network: TCP latency dominates                    │
└────────────────────────────────────────────────────────┘
```

- Core + containers live under `src/zerodb/{core,custom,stl}/`. Each variant is
  pulled in via its umbrella header:
  `#include "zerodb/custom/all.hpp"` or `#include "zerodb/stl/all.hpp"`, then
  `using namespace zerodb::custom` / `zerodb::stl`.
- Both variants can coexist in one translation unit (single shared core wrapped
  in per-variant namespaces by `all.hpp`).
- Build everything with `-I src`; a Makefile at the repo root scripts all
  targets (`make all`, `make test`, `make bench_redis`, `make clean`).

## Comprehensive Performance Comparison (P50, lower is better)

> Latest run via `tests/run_all_bench.sh` (macOS arm64, `-O2`). Library numbers
> are in-process; server and RedisJSON include network RTT. SQLite/Dragonfly are
> from the initial run and are no longer in the active suite.

### Read Latency (JSON.GET)

| Test Case | custom ZDB lib | std ZDB lib | custom ZDB server | SQLite JSON1* | RedisJSON | Dragonfly* |
|-----------|:-------------:|:----------:|:-----------------:|:-----------:|:--------:|:--------:|
| shallow int | **13 ns** | **15.6 ns** | **2.1 µs** | 8.3 µs | **17.4 µs** | 48.2 µs |
| shallow string | **13 ns** | **13.1 ns** | **1.7 µs** | ~8.3 µs | **17.4 µs** | 48.2 µs |
| nested int (2 levels) | **65 ns** | **70 ns** | **1.5 µs** | 8.3 µs | **17.4 µs** | 49.2 µs |
| nested string (2 levels) | **52 ns** | **55 ns** | **1.4 µs** | ~8.4 µs | **17.2 µs** | 49.4 µs |
| nested in large (3 levels) | **65 ns** | **70 ns** | **1.5 µs** | 9.1 µs | **17.3 µs** | 49.6 µs |
| array element (3 levels) | **57 ns** | **55 ns** | **1.5 µs** | 9.2 µs | **17.3 µs** | 49.5 µs |
| deep path (21 levels) | **295 ns** | **307 ns** | **1.3 µs** | 8.6 µs | **23.8 µs** | 59.9 µs |
| miss | **18 ns** | **18 ns** | **1.5 µs** | — | **17.2 µs** | 48.5 µs |
| **Type** | _library_ | _library_ | _server_ | _library_ | _server_ | _server_ |

> *SQLite and Dragonfly columns are from the initial benchmark run and were not
> re-measured (SQLite requires an external amalgamation; Dragonfly was removed
> from `tests/bench_redis.cpp`).

### Write Latency (JSON.SET)

| Test Case | custom ZDB lib | std ZDB lib | custom ZDB server | RedisJSON |
|-----------|:-------------:|:----------:|:-----------------:|:--------:|
| root doc ($) | 18 ns (no journal) | 18 ns (no journal) | **1.4 µs** | **15.0 µs** |
| nested path | 39 ns (no journal) | 47 ns (no journal) | **1.5 µs** | **19.1 µs** |
| root doc (journal) | 18 ns | 18 ns | — | — |
| nested path (journal) | 41 ns | 50 ns | — | — |
| **Type** | _library_ | _library_ | _server_ | _server_ |

> Library journal rows exercise the in-process `JournalWriter`; the server journal
> (`zerodb_server <port> <data_dir>`) is not benchmarked.

### Multi-Client Stress Test (5 concurrent clients × 20,000 ops = 100,000 mixed SET/GET/DEL)

| Metric | custom ZDB lib | std ZDB lib | custom ZDB server | RedisJSON | SQLite JSON1* |
|--------|:-------------:|:----------:|:-----------------:|:--------:|:-----------:|
| Wall time | **11.4 ms** | **11.6 ms** | **434 ms** | **503 ms** | 467 ms |
| Avg per-op (measured) | 34 ns | 35 ns | 20.0 µs | 24.7 µs | 22.8 µs |
| Throughput implied | 8.8 M ops/s | 8.6 M ops/s | 230 k ops/s | 199 k ops/s | 214 k ops/s |
| **Parallelism** | _true multi-thread_ | _true multi-thread_ | _serialized by server_ | _multi-threaded_ | _true multi-thread_ |

> Library stress tests use independent in-memory stores per thread — fully
> parallel. ZeroDB server is event-driven (non-blocking sockets + `poll()`);
> command execution still serializes one at a time, so throughput =
> 1 / per-op-latency regardless of client count. RedisJSON stress (5 threads)
> runs against the Redis server. *SQLite figure is from the initial run.

## Test Steps

### Quick Start

```bash
make all      # build all benchmark + server + CLI binaries into /tmp
make test     # build test binaries into /tmp
make clean    # remove them

# Full 4-backend benchmark (builds, runs CUSTOM/STD/ZeroDB Server/RedisJSON):
bash tests/run_all_bench.sh

# Redis-focused suite (manages its own Redis server with RedisJSON):
bash tests/run_bench.sh
```

### 1. In-Process ZDB Library Benchmark (custom)

Compiles `benchmark.cpp` with the custom variant:

```bash
g++ -std=c++17 -O2 -I src -o /tmp/bench_custom tests/benchmark.cpp -lpthread
/tmp/bench_custom
```

Tests: parse throughput, read latency (10 path patterns × 100k ops), write
latency (no-journal and with-journal, 50k ops each), true multi-threaded stress
(5 threads, independent stores, 20k ops each).

### 2. In-Process ZDB Library Benchmark (std)

Same test suite, std variant:

```bash
g++ -std=c++17 -O2 -I src -o /tmp/bench_std tests/benchmark.cpp -lpthread -DUSE_STD
/tmp/bench_std
```

### 3. ZeroDB Server Benchmark

Start server, then run the server benchmark:

```bash
# Terminal 1: start server (custom variant; add a journal path to enable persistence)
g++ -std=c++17 -O2 -I src -o /tmp/zerodb_server src/zerodb/server/zerodb_server.cpp -lpthread
/tmp/zerodb_server 6380 &

# Terminal 2: run server benchmark
g++ -std=c++17 -O2 -I src -o /tmp/bench_zerodb_server tests/benchmark.cpp -lpthread -DZERODB_SERVER_BENCH
/tmp/bench_zerodb_server
```

Tests: read latency (10 patterns × 5k ops), write latency (root + nested, 5k
ops each), multi-client stress (5 concurrent clients × 20k ops each — serialized
by the single-threaded server).

### 4. ZeroDB Server Benchmark (std)

```bash
# Terminal 1: start std variant server
g++ -std=c++17 -O2 -I src -o /tmp/zerodb_server_std src/zerodb/server/zerodb_server.cpp -lpthread -DUSE_STD
/tmp/zerodb_server_std 6382 &

# Terminal 2: run std server benchmark
g++ -std=c++17 -O2 -I src -o /tmp/bench_zerodb_server_std tests/benchmark.cpp -lpthread -DUSE_STD -DZERODB_SERVER_BENCH -DZDB_PORT=6382
/tmp/bench_zerodb_server_std
```

### 5. Server Persistence Journal (opt-in)

```bash
/tmp/zerodb_server 6380 /tmp/zerodb_data &   # data dir: snapshot + journal archive
# talk to it with any TCP client (plain-text line protocol).
# QUIT makes the server close the connection so any nc variant exits cleanly:
{ printf 'JSON.SET k $ {"a":1}\nQUIT\n'; sleep 0.2; } | nc 127.0.0.1 6380
# kill -9 and restart with the same data dir → state replayed from snapshot + log
{ printf 'JSON.GET k\nQUIT\n'; sleep 0.2; } | nc 127.0.0.1 6380
```

The data dir holds the latest snapshot (`store.snap`), the active log
(`store.log`), and sealed/archived segments (`store.log.<seq>`). Checkpoints
(snapshot + log rotation) run after `ZERODB_SNAP_OPS` mutations (default
100,000) or `ZERODB_SNAP_MS` ms of unsnapshotted mutations (default 30,000),
and can be forced on demand with the `SNAPSHOT` command.

### 6. SQLite + JSON1 Embedded Benchmark (optional, not in active suite)

Requires pre-compiled SQLite amalgamation:

```bash
wget -P /tmp https://www.sqlite.org/2025/sqlite-amalgamation-3450200.zip
unzip -d /tmp /tmp/sqlite-amalgamation-3450200.zip
gcc -c -O2 /tmp/sqlite-amalgamation-3450200/sqlite3.c -o /tmp/sqlite3.o -lpthread -ldl
g++ -std=c++17 -O2 -I src -o /tmp/bench_embedded tests/bench_embedded.cpp -lpthread /tmp/sqlite3.o
/tmp/bench_embedded
```

### 7. Redis (RedisJSON) Benchmark

```bash
# Redis with RedisJSON module must be running on port 6379
g++ -std=c++17 -O2 -I src -I/tmp/redis-7.2.0/deps/hiredis -o /tmp/bench_redis tests/benchmark.cpp \
    -lpthread -DREDIS_BENCH -L/tmp/redis-7.2.0/deps/hiredis -lhiredis
/tmp/bench_redis
```

Tests: read latency (10 patterns × 5k ops), write latency (root + nested, 5k
ops each), multi-threaded stress (5 threads × 20k ops).

## Key Findings

1. **ZDB Library vs RedisJSON**: **~1,300x faster** (13 ns vs 17.4 µs read P50).
   The library runs in-process with direct pointer-based JSON access; RedisJSON
   pays a network + protocol round trip on every op.

2. **ZDB Library vs ZDB Server**: **~115x overhead** (13 ns library vs ~1.5 µs
   server). The server adds TCP round-trip + serialization for every `JSON.GET`
   response.

3. **ZDB Server vs RedisJSON**: **~12x faster reads** (1.5 µs vs 17.4 µs) and
   **~10x faster writes** (1.4 µs vs 15.0 µs). ZeroDB's minimal event-driven
   design has far less per-request overhead.

4. **ZDB Server is single-threaded but event-driven**: non-blocking sockets +
   a `poll()` loop (like Redis's epoll approach, minus the syscall scaling).
   Command execution still serializes one at a time, so throughput scales as
   1/per-op-latency regardless of client count — but idle/slow clients no
   longer stall others (no head-of-line blocking).

5. **Reads are slower than writes** (even in the library): `get()` calls
   `serialize_fast()` to produce a JSON string + `std::string` copy; `set()`
   just mutates the tree in place.

6. **Custom vs Std variants are nearly identical**. Both share the same core;
   only `String`/`Vector` differ (SSO + arena vs `std::string`/`std::vector`).
   Std is ~5-15% slower on some deep-path reads.

7. **Persistence is opt-in (the journal)**: CLI via `JOURNAL.START`, server via a second
   CLI argument (`zerodb_server <port> <data_dir>`). Recovery replays the
   snapshot (if any) plus the active log tail, auto-creating missing root
   documents for nested SETs. Checkpoints periodically snapshot the store and
   seal/rotate the log so replay stays bounded. It is a **write-behind journal
   (`fflush`-only), not strict write-ahead**: the async flush (10 ms cadence)
   trades a ~10 ms crash-loss window (acked-but-unflushed writes) for zero
   write-path cost.

8. **Nagle's Algorithm + Delayed ACK Deadlock**: Server sends tiny 2-byte
   `"1\n"` responses. With Nagle on (default), the kernel buffers these while the
   client's delayed ACK timer waits — after ~200 exchanges the connection stalls
   permanently. **Fix**: `TCP_NODELAY` on every accepted server socket and every
   benchmark client socket.

9. **Main-connection deadlock (historical)**: under the old blocking
   `accept → handle_client` server, an idle main connection starved the accept
   loop. **Fix** was `send_cmd("QUIT"); zdb.close();` before spawning workers —
   now obsolete with the `poll()` event loop (idle connections can't block
   others).

## Graph

![Latency Comparison](bench_comparison.png)

## Naming Conventions

- `zerodb::custom` — low-allocation variant (`src/zerodb/custom/`): SSO `String<>`,
  power-of-2 `Vector<>`, thread-local arena `Allocator<N>`.
- `zerodb::stl` — STL-backed variant (`src/zerodb/stl/`): `std::string`,
  `std::vector` wrappers.
- `src/zerodb/core/` — the single shared copy of `JsonFwd`, `JsonNode`,
  `JsonParser`, `JsonSerialize`, `DocumentStore`, `JournalRingBuffer`, `JournalWriter`;
  namespace-agnostic, wrapped into each variant by `all.hpp` via
  `ZERODB_CORE_BEGIN`/`ZERODB_CORE_END`.
- `get()` — returns `std::string` (serialized JSON via `serialize_fast()`).
- `get_node()` — returns `JsonNode*` (internal tree pointer, no serialization).
- `set()` — mutates tree in-place, returns void.
- `del()` — removes path from tree, returns bool.

# ZeroDB — Design Document

## Overview

ZeroDB is an ultra-low-latency in-memory JSON document store for
embedded/latency-sensitive environments.  It provides a Redis-style key–document
interface with JSONPath-like nested property access — all in header-only C++17
with zero external dependencies.

Persistence (write-ahead log) is available as an **opt-in** feature in the CLI
tools but is **not active** in the library or server by default.

---

## Twin-Variant Architecture

Every component exists in **two side-by-side variants**:

| Variant  | Directory | Backing types        |
|----------|-----------|----------------------|
| Custom   | `custom/` | `String<>` (SSO), `Vector<>` (power-of-2 growth) |
| Standard | `std/`    | `std::string`, `std::vector`                     |

Both variants expose **identical interfaces**. The parser, document store, WAL
ring buffer, and WAL writer algorithms are byte-for-byte the same — they differ
only in which `String`/`Vector` template (and allocator) instantiates them.

This lets you:
- Use the **custom** variant when you need deterministic allocation, SSO
  locality, or cannot depend on the STL (bare-metal, kernel, embedded).
- Use the **std** variant when you want battle-tested containers and the
  standard allocator.

Switching between them is a `#include` path change.

---

## Layer Stack

```
┌─────────────────────────────────────────────┐
│        CLI / Server / Benchmark              │  Consumers (choose variant via -I)
├─────────────────────────────────────────────┤
│         DocumentStore                        │  Key→doc index (Vector<Entry>),
│                                              │  dot-path CRUD, single-threaded
├────────────────────────────┬────────────────┤
│        JsonParser          │  JsonNode      │  Recursive-descent parser + AST
├────────────────────────────┴────────────────┤
│   String / Vector / Allocator               │  Container layer (custom or std)
├─────────────────────────────────────────────┤
│  ┌─ WalWriter ──┐  (opt-in, CLI only)       │
│  │  Background   │  Lock-free SPSC ring     │
│  │  flush thread │  buffer + binary log     │
│  └───────────────┘                           │
└─────────────────────────────────────────────┘
```

> WAL is instantiated only when the CLI runs `WAL.START`. The server and
> benchmarks never create a `WalWriter` — they are purely in-memory.

---

## Component Details

### 1. Containers (`custom/String.hpp`, `custom/Vector.hpp`)

**`String<Allocator>`** — SSO-optimised string.

- 16-byte small-string buffer (`SSO_CAP = 16`); strings ≤15 chars (plus NUL)
  live entirely on the stack, no heap allocation.
- On heap growth, capacity rounds up to the next power of 2 via
  `__builtin_clzll` (single cycle on modern x86).
- `push_back` uses a branchless capacity check: the expansion path merges the
  SSO→heap transition and heap→heap growth into one code path.

**`Vector<T, Allocator>`** — dynamic array.

- Capacity is always a power of 2 (`bit_ceil`).
- Trivially-copyable types use `memcpy`/`memmove`; non-trivial types use
  placement-new + move semantics.
- `steal()` transfers ownership without copying (used for move semantics).

### 2. Allocator (`custom/Allocator.hpp`)

A **thread-local arena** with boundary-tag coalescing:

- A single `thread_local uint8_t[]` buffer of size `AllocSize + 2 * sizeof(BlockHeader)`.
- Each block has start/end headers tagged with a magic (`0xCAFEBABE` free,
  `0xDEADBEEF` allocated).
- `deallocate` coalesces adjacent free blocks into one larger free block (both
  forward and backward).
- Returns `nullptr` on OOM — no exceptions.
- The global `DefaultAllocator` (in `Default.hpp`) simply wraps
  `::operator new`/`::operator delete`.

### 3. JSON Type System (`custom/JsonNode.hpp`)

```cpp
struct alignas(64) JsonNode {
    JsonType type;  // Null | Bool | Number | String | Array | Object
    std::variant<std::monostate, bool, double, int64_t,
                 String<>, Vector<JsonNode*>, Vector<JsonProperty>> data;
};
```

- Numbers are stored as `int64_t` (when no fractional/exponent part) or `double`
  — preventing floating-point precision loss for whole numbers.
- `alignas(64)` places each node on a cache line, preventing adjacent nodes
  from sharing a line during sequential path traversal.
- `JsonProperty` holds a `String<> key` + `JsonNode *value` pointer.

### 4. JSON Parser (`custom/JsonParser.hpp`)

Single-pass recursive-descent parser with no dynamic allocation beyond the AST:

- **Strings**: Handles all standard escape sequences (`\"`, `\\`, `\/`, `\b`,
  `\f`, `\n`, `\r`, `\t`) and `\uXXXX` Unicode escapes (encoded as UTF-8).
- **Numbers**: Distinguishes integral vs. floating-point at parse time by
  checking for `.`, `e`, `E`.  Uses `std::from_chars` for fast, locale-independent
  conversion.
- **Validation**: Rejects trailing content, unclosed strings/objects/arrays,
  invalid escapes, malformed numbers, and unexpected characters.
- **Allocation**: Each node is allocated via `Alloc::allocate<JsonNode>(1)` and
  placement-new, so the allocator strategy is parameterisable.

### 5. Document Store (`custom/DocumentStore.hpp`)

```
struct Entry { String<> key; JsonNode *root; };
Vector<Entry> m_index;   // Linear-scan key→document index
```

Internal data structures:

```
Top-level document index:     Vector<Entry>        — linear scan O(n)
JSON Object properties:       Vector<JsonProperty> — linear scan O(n)
JSON Array elements:          Vector<JsonNode*>    — indexed O(1)
```

No hash maps anywhere. Object property lookups walk a `Vector<JsonProperty>`
comparing keys with `memcmp`. This is fast for small objects (typical in
embedded use) but O(n) in the number of properties.

```
set_doc(key, node)     — Insert/replace an entire document
get_doc(key) → node    — Retrieve a document root
del_doc(key)           — Remove a document and its subtree
set(key, path, value)  — Navigate dot-path and place value (auto-create intermediate objects)
get(key, path) → str   — Navigate dot-path and return serialized JSON (or "null")
del(key, path) → bool  — Navigate dot-path and delete property
```

- `get()` returns `std::string` (serialized via `serialize_fast()`);
  `get_node()` returns `JsonNode*` (no serialization).
- Dot-path resolution splits on `.`, walks into existing objects, and
  auto-creates empty objects for missing intermediate segments on `set`.
- `set(key, "", value)` with an empty path replaces the entire document root.
- `get(key, nullptr)` or `get(key, "")` returns the document root directly.

**Thread safety**: `DocumentStore` has **no locks, no atomics, no thread-safe
guards**. Concurrent `set`/`get`/`del` from multiple threads on the same store
is a data race. Multi-threaded stress tests work because each thread uses its
**own** `DocumentStore` instance.

### 6. WAL Ring Buffer (`custom/WalRingBuffer.hpp`) — Opt-in, not active by default

Lock-free single-producer single-consumer ring buffer, inspired by DPDK's
rte_ring:

- **Capacity** must be a power of 2 (default 4096).
- Each slot carries a **sequence number** initialised to its index `i`.
- **Producer** (the CLI / application thread):
  ```
  tail = m_tail
  slot = buffer[tail & mask]
  if slot.seq != tail → FULL (CAS failed / consumer too slow)
  slot.entry = move(data)
  slot.seq = tail + 1
  m_tail = tail + 1
  ```
- **Consumer** (the WAL flush thread):
  ```
  head = m_head
  slot = buffer[head & mask]
  if slot.seq != head + 1 → EMPTY
  entry = move(slot.entry)
  slot.seq = head + capacity  (marks slot for reuse after a full wrap)
  m_head = head + 1
  ```
- Because slots are initialised with `seq = i`, the first `capacity` pushes
  always succeed (the consumer starts at head=0, producer at tail=0, and slot
  `i` expects seq `i`).

### 7. WAL Writer (`custom/WalWriter.hpp`) — Opt-in, CLI only

Background thread that drains the ring buffer and writes entries to a binary
file, plus a static `recover()` function for crash recovery.

Only the CLI tools (`zerodb_cli_custom.cpp`, `zerodb_cli_std.cpp`)
instantiate a `WalWriter` when the user runs `WAL.START`. The server
(`zerodb_server.cpp`) supports WAL via an optional second CLI argument
(`zerodb_server <port> <wal_path>`); without it the server and all
benchmarks use `DocumentStore` directly with **no WAL**.

**Binary format** (`flush_all`):

```
[magic: u32 = 0x5A455230][version: u16 = 1]
  ┌─ [op: u8][key_len: u16][key: bytes][path_len: u16][path: bytes][value_len: u32][value: bytes]
  └─ repeated for each entry
```

- The magic/version header is written once when `m_file_size == 0`.
- The flush thread polls every 10 ms (configurable) and writes all available
  entries in one batch with `fwrite` + `fflush`.

**Recovery** (`recover`):
1. Open file, read magic + version.
2. Loop: read `op` byte, lengths, string data.
3. If `op == SET`: parse the value JSON and call `store.set()` or
   `store.set_doc()` (depending on whether path is empty).
4. If `op == DEL`: call `store.del()`.
5. On any read failure (truncated/corrupt), stop replay — partial recovery is
   accepted.

---

## Key Design Decisions

| Decision | Rationale |
|----------|-----------|
| Header-only | Zero build configuration; drop into any C++17 project. |
| Two variants | Compare custom and STL backends without changing algorithms. |
| Linear doc index (`Vector<Entry>`) | Simplicity; documents are ≤100 in typical embedded use. |
| Linear object properties (`Vector<JsonProperty>`) | Faster than hash table for small objects (no hashing cost). |
| Recursive-descent parser | O(n) time, no lookahead buffer, simple to prove correct. |
| `int64_t` + `double` for numbers | Preserves integer precision; avoids `float` surprises. |
| Lock-free ring buffer (WAL) | No mutex contention between application and WAL threads. |
| WAL opt-in | Server and library users don't pay for persistence they don't need. |
| No thread safety in `DocumentStore` | Simplicity; callers provide their own serialization if needed. |
| `get()` returns `std::string` | Caller gets an owned copy; no lifetime management of internal tree. |
| `TCP_NODELAY` on all server sockets | Prevents Nagle+DelayedACK deadlock on tiny `"1\n"` responses. |
| No exceptions | Suitable for `-fno-exceptions` environments. |
| No RTTI | Smaller binary, faster variant access (`std::holds_alternative` not used). |

---

## Server Architecture

`zerodb_server.cpp` is a **single-threaded** TCP server:

```
loop:
    client_fd = accept(server_fd)      // blocks until a client connects
    handle_client(client_fd)            // blocks until client sends QUIT
```

- One `accept()` + `handle_client()` loop — no threading, no connection pool.
- All 5 clients in the stress test are **serialized** through this single loop.
- Throughput is bound by per-op latency regardless of client count
  (≈ 64 k ops/s at ~15.5 µs per op).

### Nagle's Algorithm + Delayed ACK Deadlock

The server sends tiny `"1\n"` (2-byte) responses for JSON.GET results that
serialize to `"1"`. With Nagle's algorithm enabled (TCP default), the kernel
buffers these small writes waiting for more data or an ACK. Meanwhile, the
client's delayed ACK timer (Linux: 40-200 ms) waits for piggyback data on a
response. After ~200 request/response exchanges, the connection stalls
permanently — the server won't send because Nagle waits for an ACK, and the
client won't ACK because delayed ACK waits for a response.

**Fix**: `setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one))` on:
- Every accepted server socket (`src/zerodb_server.cpp:197-198`)
- Every benchmark client socket (`tests/benchmark.cpp:315-316`)

### Main-Connection Deadlock

The single-threaded server blocks in `read_line()` on the main connection
(idle during stress test setup), preventing `accept()` from servicing worker
connections. All 5 workers block waiting for responses.

**Fix**: `send_cmd("QUIT"); zdb.close();` on the main connection before
spawning worker threads.

---

## Performance Characteristics (P50, single run)

| Backend | Read | Write | Stress (5×20k) |
|---------|------|-------|-----------------|
| ZDB Library (custom) | 40-330 ns | 30-60 ns | 3.87 ms wall |
| ZDB Library (std) | 31-351 ns | 30-70 ns | 4.37 ms wall |
| ZDB Server (custom) | 6.9-8.3 µs | 4.4-4.6 µs | 1574 ms wall |
| SQLite JSON1 | 8.3-9.2 µs | N/A | 467 ms wall |
| RedisJSON | 18.0-22.2 µs | 17.7-20.8 µs | N/A |
| Dragonfly | 48.2-59.9 µs | 46.6-48.2 µs | N/A |

- Reads are slower than writes because `get()` serializes via `serialize_fast()`.
- The server adds ~150x overhead over the library (TCP + serialize over wire).
- All backends tested **without persistence** (pure in-memory).

---

## Build & Run

```bash
# Unit tests (custom)
g++ -std=c++17 -O2 -I. tests/test_comprehensive.cpp -o /tmp/test_custom && /tmp/test_custom

# Unit tests (std)
g++ -std=c++17 -O2 -I. -DUSE_STD tests/test_comprehensive.cpp -o /tmp/test_std && /tmp/test_std

# CLI (custom)
g++ -std=c++17 -O2 -I. -Icustom src/zerodb/cli/zerodb_cli_custom.cpp -o /tmp/zerodb_cli_custom
/tmp/zerodb_cli_custom

# CLI (std)
g++ -std=c++17 -O2 -I. -Istd src/zerodb/cli/zerodb_cli_std.cpp -lpthread -DUSE_STD -o /tmp/zerodb_cli_std
/tmp/zerodb_cli_std

# Server (custom)
g++ -std=c++17 -O2 -I. -Icustom src/zerodb_server.cpp -lpthread -o /tmp/zerodb_server
/tmp/zerodb_server 6380

# Server (std)
g++ -std=c++17 -O2 -I. -Istd src/zerodb_server.cpp -lpthread -DUSE_STD -o /tmp/zerodb_server_std
/tmp/zerodb_server_std 6382
```

### CLI Commands & Usage

```
JSON.SET   doc key.path "value"   — Set a value at a dot-path
JSON.GET   doc key.path           — Get a value at a dot-path
JSON.DEL   doc key.path           — Delete a property at a dot-path
JSON.TYPE  doc key.path           — Return the JSON type of a value
WAL.START  /path/to/wal.bin       — Start WAL background flush (opt-in)
WAL.STOP                          — Stop WAL flush
HELP                              — Print command summary
QUIT                              — Exit
```

**Examples:**

```
> JSON.SET users $ {"alice":30,"bob":25}
OK

> JSON.SET users $.charlie 35       # auto-create: users.charlie = 35
OK

> JSON.GET users $.alice
30

> JSON.GET users $.bob
25

> JSON.GET users $                  # entire document
{"alice":30,"bob":25,"charlie":35}

> JSON.TYPE users $.alice
number

> JSON.DEL users $.bob              # delete bob
OK

> JSON.GET users $
{"alice":30,"charlie":35}
```

**Path syntax:**

| Pattern | Meaning |
|---------|---------|
| `$` | Root of the document |
| `$.name` or `name` | Property `name` |
| `$.users.0` or `users.0` | First element of array `users` |
| `$.users[0].name` | Property `name` of first user |
| `$` prefix can be omitted | `JSON.GET users $.alice` ≡ `JSON.GET users alice` |

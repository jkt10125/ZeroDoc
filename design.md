# ZeroDB — Design Document

## Overview

ZeroDB is an ultra-low-latency in-memory JSON document store for
embedded/latency-sensitive environments.  It provides a Redis-style key–document
interface with JSONPath-like nested property access — all in header-only C++17
with zero external dependencies.

Persistence is **opt-in** and implemented as an *append-only journal* (named
`Journal*` in the code and CLI): the CLI starts it with `JOURNAL.START`, and the
server enables it via a second CLI argument (`zerodb_server <port> <data_dir>`).
The library itself is always in-memory.

---

## Twin-Variant Architecture

All core logic lives in **one shared copy** under `src/zerodb/core/` and is
instantiated in **two side-by-side variants** via namespaces:

| Variant  | Namespace        | Container headers                                          |
|----------|------------------|------------------------------------------------------------|
| Custom   | `zerodb::custom` | `src/zerodb/custom/` — SSO `String<>`, power-of-2 `Vector<>`, arena `Allocator` |
| Standard | `zerodb::stl`    | `src/zerodb/stl/`    — `std::string`, `std::vector`        |

The core headers (`JsonFwd`, `JsonNode`, `JsonParser`, `JsonSerialize`,
`DocumentStore`, `JournalRingBuffer`, `JournalWriter`) are namespace-agnostic and carry
**no include guards**. Each variant's umbrella header (`all.hpp`) defines
`ZERODB_CORE_BEGIN` / `ZERODB_CORE_END` to open the variant namespace around the
core files:

```cpp
// src/zerodb/stl/all.hpp  (abridged)
#include "Default.hpp"          // containers first (inside namespace zerodb::stl)
#include "String.hpp"
#include "Vector.hpp"
#define ZERODB_CORE_BEGIN namespace zerodb { namespace stl {
#define ZERODB_CORE_END   } }
#include "../core/JsonFwd.hpp"  // ...then the shared core, wrapped in the namespace
#include "../core/JsonNode.hpp"
// ... DocumentStore.hpp, JournalRingBuffer.hpp, JournalWriter.hpp ...
#undef ZERODB_CORE_BEGIN
#undef ZERODB_CORE_END
```

The macros are defined in `all.hpp` — **outside** the core headers — so each core
header's standard-library includes stay at global scope (including
`<variant>`/`<cstdint>` inside a user namespace would open a nested
`zerodb::stl::std` and break libc++).

Consequences:

- Both variants expose **identical interfaces** — the parser, store, and journal
  algorithms are literally the same source, instantiated once per variant.
- Both variants can **coexist in one translation unit**:
  `zerodb::custom::DocumentStore<>` and `zerodb::stl::DocumentStore<>` side by
  side.
- Switching variants is a one-line include change:

```cpp
#include "zerodb/custom/all.hpp"   using namespace zerodb::custom;  // low-allocation
#include "zerodb/stl/all.hpp"      using namespace zerodb::stl;     // STL-backed
```

This lets you:
- Use the **custom** variant when you need deterministic allocation, SSO
  locality, or cannot depend on the STL (bare-metal, kernel, embedded).
- Use the **std** variant when you want battle-tested containers and the
  standard allocator.

---

## Layer Stack

```
┌─────────────────────────────────────────────┐
│        CLI / Server / Benchmark              │  Consumers (choose variant via
│                                              │  -I src + -DUSE_STD)
├─────────────────────────────────────────────┤
│         DocumentStore                        │  Key→doc index (Vector<Entry>),
│                                              │  dot-path CRUD, single-threaded
├────────────────────────────┬────────────────┤
│        JsonParser          │  JsonNode      │  Recursive-descent parser + AST
├────────────────────────────┴────────────────┤
│   String / Vector / Allocator               │  Container layer (custom or std)
├─────────────────────────────────────────────┤
│  ┌─ JournalWriter ──┐  (opt-in)                 │
│  │  Background   │  Lock-free SPSC ring     │
│  │  flush thread │  buffer + binary journal │
│  └───────────────┘                           │
└─────────────────────────────────────────────┘
```

> Core + container layers live in `src/zerodb/{core,custom,stl}/`. The journal
> (the journal) is instantiated only when explicitly enabled: `JOURNAL.START` in the CLI,
> or a `data_dir` argument to the server. Without that, the server and
> benchmarks are purely in-memory.

---

## Component Details

### 1. Containers (`src/zerodb/custom/String.hpp`, `src/zerodb/custom/Vector.hpp`)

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

### 2. Allocator (`src/zerodb/custom/Allocator.hpp`)

A **thread-local arena** with boundary-tag coalescing:

- A single `thread_local uint8_t[]` buffer of size `AllocSize + 2 * sizeof(BlockHeader)`.
- Each block has start/end headers tagged with a magic (`0xCAFEBABE` free,
  `0xDEADBEEF` allocated).
- `deallocate` coalesces adjacent free blocks into one larger free block (both
  forward and backward).
- Returns `nullptr` on OOM — no exceptions.
- The global `DefaultAllocator` (in `Default.hpp`) simply wraps
  `::operator new`/`::operator delete`.

### 3. JSON Type System (`src/zerodb/core/JsonNode.hpp`)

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

### 4. JSON Parser (`src/zerodb/core/JsonParser.hpp`)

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

### 5. Document Store (`src/zerodb/core/DocumentStore.hpp`)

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

### 6. Journal Ring Buffer (`src/zerodb/core/JournalRingBuffer.hpp`)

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
- **Consumer** (the journal flush thread):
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

### 7. Journal Writer (`src/zerodb/core/JournalWriter.hpp`) — Opt-in

Background thread that drains the ring buffer and appends entries to a binary
journal file, plus a static `recover()` function for crash recovery. This is a
**write-behind** journal, not strict write-ahead logging: a mutation is applied
to memory and acknowledged *before* its record is flushed, and the file is
`fflush`-only (no `fsync`) — see the durability note below.

Only the CLI tools (`zerodb_cli_custom.cpp`, `zerodb_cli_std.cpp`)
instantiate a `JournalWriter` when the user runs `JOURNAL.START`. The server
(`zerodb_server.cpp`) enables the journal via an optional second CLI argument
(`zerodb_server <port> <data_dir>`); without it the server and all
benchmarks use `DocumentStore` directly with **no journal**.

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
3. If `op == SET`: parse the value JSON and call `store.set()` (nested path)
   or `store.set_doc()` (empty path). For a nested path on a key that has no
   root document yet, an empty `{}` root is auto-created first — mirroring the
   server's `JSON.SET` auto-create behaviour, so replay is faithful.
4. If `op == DEL`: call `store.del()`.
5. On any read failure (truncated/corrupt), stop replay — partial recovery is
   accepted.

### 7b. Snapshots & Checkpoints (archive directory layout)

A journal with no snapshot must be replayed in full on restart, so recovery time
grows with log size. To bound that, the server periodically **checkpoints**: it
snapshots the
whole in-memory store to disk, then seals the active log into an archived
segment and starts a fresh one. Old segments are **retained** (not deleted) so
the archive preserves history; recovery never needs them in steady state.

**Directory layout** (the journal argument is now a *data directory*):

```
<dir>/store.snap        latest full snapshot (v2 format, overwritten each checkpoint)
<dir>/store.log         active journal segment (v1 record format)
<dir>/store.log.<seq>   sealed, archived segments (seq = 0, 1, 2, ...)
```

**Snapshot format** (`write_snapshot` / `load_snapshot`):

```
[magic: u32 = 0x5A455230][version: u16 = 2][last_sealed_seq: u32][doc_count: u32]
  ┌─ [key_len: u16][key: bytes][json_len: u32][json: bytes]
  └─ repeated for each document (serialized with serialize_fast)
```

The snapshot is written to `store.snap.tmp`, `fsync`ed, atomically
`rename`d to `store.snap`, then the directory is `fsync`ed — so a crash can
never leave a torn snapshot visible.

**Checkpoint ordering** (`JournalWriter::checkpoint`), all on the single server
thread between command batches:

1. `stop()` joins the flush thread and drains the ring into the active log.
2. Compute `next_seq = max_sealed_seq(dir) + 1`.
3. `write_snapshot(dir, store, next_seq)` — the snapshot captures the state at
   the end of the active log. On failure, nothing is rotated and the journal keeps
   appending (safe back-off).
4. Rename `store.log` → `store.log.<next_seq>`, start a fresh active log.

Because the snapshot is durable *before* the active log is sealed, a sealed
segment is always fully covered by the snapshot that sealed it — archived
segments are never replayed in steady state. The `last_sealed_seq` field still
lets recovery defensively replay any segment with a higher sequence number
(a window left by a crash mid-checkpoint).

**Recovery** (`recover_from_dir`):
1. Load `store.snap` (if valid).
2. Replay archived segments with `seq > last_sealed_seq`, then the active
   `store.log`.
3. With no snapshot, replay every archived segment plus the active log — the
   classic full-log behavior, so a pre-snapshot directory recovers unchanged.

**Checkpoint trigger** (server): `ZERODB_SNAP_OPS` (default 100,000) mutations,
or a `ZERODB_SNAP_MS` (default 30,000) time fallback that only fires when there
are unsnapshotted mutations (an idle server never churns snapshots). The
`SNAPSHOT` command forces a checkpoint on demand.

**Durability note**: the journal is **write-behind and `fflush`-only** — it is
*not* strict write-ahead logging. A mutation is applied to memory and
acknowledged to the client *before* its record is flushed, and the flush itself
(10 ms cadence) stops at `fflush` (page cache), never `fsync`. A process crash
can therefore lose the last ~10 ms of acknowledged-but-unflushed writes, and a
power loss can additionally lose flushed-but-unfsynced writes. The snapshot is
the only file given a strict `fsync`. This mirrors the existing opt-in,
best-effort persistence contract.

---

## Key Design Decisions

| Decision | Rationale |
|----------|-----------|
| Header-only | Zero build configuration; drop into any C++17 project. |
| One core, two namespaces | Single shared `src/zerodb/core/` source wrapped into `zerodb::custom` / `zerodb::stl` by `all.hpp` — algorithms stay identical, containers swap. |
| Linear doc index (`Vector<Entry>`) | Simplicity; documents are ≤100 in typical embedded use. |
| Linear object properties (`Vector<JsonProperty>`) | Faster than hash table for small objects (no hashing cost). |
| Recursive-descent parser | O(n) time, no lookahead buffer, simple to prove correct. |
| `int64_t` + `double` for numbers | Preserves integer precision; avoids `float` surprises. |
| Lock-free ring buffer (journal) | No mutex contention between application and journal threads. |
| Journal opt-in | Library, server, and benchmarks don't pay for persistence they don't need. |
| Write-behind, no `fsync` | Records are appended asynchronously after the ack (`fflush`-only); a bounded ~10 ms crash-loss window in exchange for zero write-path cost. |
| Snapshots bound replay | Checkpointing the store keeps restart recovery to the snapshot + active log tail instead of the full log. |
| Logs archived, not deleted | Sealed segments are retained in the data dir; recovery never needs them in steady state, but history survives for future PITR/compaction. |
| Snapshot before rotate | A durable snapshot always precedes sealing the active log, so a sealed segment is always covered — no torn checkpoints. |
| No thread safety in `DocumentStore` | Simplicity; callers provide their own serialization if needed. |
| `get()` returns `std::string` | Caller gets an owned copy; no lifetime management of internal tree. |
| `TCP_NODELAY` on all server sockets | Prevents Nagle+DelayedACK deadlock on tiny `"1\n"` responses. |
| No exceptions | Suitable for `-fno-exceptions` environments. |
| No RTTI | Smaller binary, faster variant access (`std::holds_alternative` not used). |

---

## Server Architecture

`src/zerodb/server/zerodb_server.cpp` is a **single-threaded, event-driven** TCP
server built on a `poll()` loop:

```
loop:
    poll(listener + all client sockets)     // O(N) scan, blocks until ready
    accept new connections into the poll set
    for each ready client socket:
        read all available bytes (non-blocking)
        dispatch every complete command line from the buffer
        queue replies in a per-client output buffer, drain on POLLOUT
    close clients that sent QUIT or hit EOF once their output is drained
```

- All sockets are **non-blocking**; no thread ever blocks on a single client.
- The kernel + poll set absorb thousands of idle connections at zero ongoing
  cost — a slow or idle client no longer stalls the others (no head-of-line
  blocking). Measured: 500 simultaneous connections handled in ~41 ms with no
  errors.
- Command **execution** is still single-threaded (one `DocumentStore`, one
  thread-local arena), so there are no locks and no data races — the poll loop
  is an I/O strategy, not a threading strategy.
- Per-client state is a 64 KB read buffer (so pipelined commands are parsed in
  batch, one `read()` per burst) plus an output buffer drained when the socket
  is writable. Replies queued before a `QUIT` (or EOF) are flushed before the
  connection closes.
- Throughput is bound by per-op latency, not client count; command execution
  serializes exactly one command at a time.

### Nagle's Algorithm + Delayed ACK Deadlock

The server sends tiny `"1\n"` (2-byte) responses for JSON.GET results that
serialize to `"1"`. With Nagle's algorithm enabled (TCP default), the kernel
buffers these small writes waiting for more data or an ACK. Meanwhile, the
client's delayed ACK timer (Linux: 40-200 ms) waits for piggyback data on a
response. After ~200 request/response exchanges, the connection stalls
permanently — the server won't send because Nagle waits for an ACK, and the
client won't ACK because delayed ACK waits for a response.

**Fix**: `setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one))` on:
- Every accepted server socket (`src/zerodb/server/zerodb_server.cpp`)
- Every benchmark client socket (`tests/benchmark.cpp`)

### Main-Connection Deadlock (historical)

Under the old blocking `accept → handle_client` loop, an idle main connection
starved the accept loop (blocked in `read_line()`), so worker connections
couldn't be serviced — the stress test worked around it with
`send_cmd("QUIT")` before spawning workers.

**Obsolete**: with the `poll()` event loop an idle connection occupies a slot
in the poll set and nothing else — it cannot block other clients. The QUIT
workaround remains in `tests/benchmark.cpp` but is now harmless.

---

## Performance Characteristics (P50, latest run)

| Backend | Read (shallow) | Write (shallow) | Stress (5×20k) |
|---------|----------------|-----------------|----------------|
| ZDB Library (custom) | 13 ns | 18 ns | 11.4 ms wall |
| ZDB Library (std) | 15.6 ns | 18 ns | 11.6 ms wall |
| ZDB Server (custom) | 1.5 µs | 1.4 µs | 434 ms wall |
| RedisJSON | 17.4 µs | 15.0 µs | 503 ms wall |
| SQLite JSON1 | 8.3-9.2 µs (initial run, not re-run) | N/A | 467 ms wall (initial run) |
| Dragonfly | 48.2-59.9 µs (initial run, not re-run) | 46.6-48.2 µs | N/A |

- Measured on macOS arm64 with `-O2` via `tests/run_all_bench.sh` (single run;
  machine noise applies). Deep-path reads are ~300 ns (lib) / ~1.4 µs (server).
- Reads are slower than writes because `get()` serializes via `serialize_fast()`.
- The server adds ~115x overhead over the library (TCP + serialize over wire).
- Server stress improved ~3x when the server switched from blocking
  `accept → handle_client` to the `poll()` event loop (batched reads + no
  head-of-line blocking).

---

## Build & Run

Everything builds from the repo root with `-I src`. A Makefile scripts all
targets (outputs to `/tmp`; override with `BIN=`):

```bash
make all            # bench_custom, bench_std, bench_zerodb_server, zerodb_server(+_std), CLI(+_std)
make test           # test_comprehensive(+_std), test_server
make bench_redis    # needs hiredis in /tmp/redis-7.2.0/deps/hiredis
make clean
```

Or compile directly:

```bash
# Unit tests (custom / std)
g++ -std=c++17 -O2 -I src tests/test_comprehensive.cpp -o /tmp/test_custom -lpthread && /tmp/test_custom
g++ -std=c++17 -O2 -I src -DUSE_STD tests/test_comprehensive.cpp -o /tmp/test_std -lpthread && /tmp/test_std

# Server (custom / std), with optional journal data directory
g++ -std=c++17 -O2 -I src src/zerodb/server/zerodb_server.cpp -o /tmp/zerodb_server -lpthread
/tmp/zerodb_server 6380
/tmp/zerodb_server 6380 /tmp/zerodb_data     # enable persistence (snapshot + journal archive)

g++ -std=c++17 -O2 -I src -DUSE_STD src/zerodb/server/zerodb_server.cpp -o /tmp/zerodb_server_std -lpthread
/tmp/zerodb_server_std 6382

# CLI (custom / std)
g++ -std=c++17 -O2 -I src src/zerodb/cli/zerodb_cli_custom.cpp -o /tmp/zerodb_cli_custom
/tmp/zerodb_cli_custom
g++ -std=c++17 -O2 -I src src/zerodb/cli/zerodb_cli_std.cpp -lpthread -o /tmp/zerodb_cli_std
/tmp/zerodb_cli_std
```

### Running the Checks

`make test` only compiles the three test binaries; `test_server` forks
`/tmp/zerodb_server`, so build that first. The Makefile tracks timestamps, so
if a build looks stale, `touch` the edited source before running `make`.

```bash
touch src/zerodb/core/JournalWriter.hpp src/zerodb/core/DocumentStore.hpp \
      src/zerodb/server/zerodb_server.cpp tests/test_comprehensive.cpp tests/test_server.cpp
make server test        # builds /tmp/zerodb_server(_std) + the 3 test binaries

/tmp/test_comprehensive      # unit tests, custom allocator   → expect "87, Passed: 87"
/tmp/test_comprehensive_std  # unit tests, std containers      → expect "82, Passed: 82"
/tmp/test_server             # server + persistence/checkpoint e2e → expect "50, Passed: 50"
```

`test_server` starts its own server on port 7777 (7778 if one is already
listening) and kills any pre-existing 7777 listener first; it exercises the
persistence journal with the `SNAPSHOT` command, kill -9 restarts, and the
auto-checkpoint triggers
via `ZERODB_SNAP_OPS` / `ZERODB_SNAP_MS`. Manual smoke test of the same path:

```bash
rm -rf /tmp/zd_smoke && mkdir -p /tmp/zd_smoke
/tmp/zerodb_server 7777 /tmp/zd_smoke &
# JSON.SET k1 $ {"a":1} ; JSON.SET k2 $ {"b":2} ; SNAPSHOT ; JSON.SET k3 $ {"c":3}
kill -9 %1                 # hard crash; no graceful journal flush
ls /tmp/zd_smoke           # store.snap, store.log.0 (sealed), store.log (tail)
/tmp/zerodb_server 7777 /tmp/zd_smoke &   # JSON.GET k1/k2/k3 all recover
```

### CLI Commands & Usage

```
JSON.SET   doc key.path "value"   — Set a value at a dot-path
JSON.GET   doc key.path           — Get a value at a dot-path
JSON.DEL   doc key.path           — Delete a property at a dot-path
JSON.TYPE  doc key.path           — Return the JSON type of a value
JOURNAL.START  /path/to/journal.bin — Start persistence journal flush (opt-in)
JOURNAL.STOP                          — Stop journal flush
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
| `$` (or an empty path) | Root of the document |
| `$.name` or `name` | Property `name` |
| `$.a.b` or `a.b` | Nested property `b` under `a` |
| `a[1]` | Property **literally named** `a[1]` — brackets are ordinary key characters |
| `$` prefix can be omitted | `JSON.GET users $.alice` ≡ `JSON.GET users alice` |

**Arrays are opaque.** There is no element addressing: `users.0` and
`users[0].name` do **not** index into an array. Paths into an array fail
(`ERR cannot set path` on SET, `null` on GET). To change part of an array,
replace the array as a whole, e.g. `JSON.SET users $ [1,2,3]`. Missing
intermediate keys are auto-created as `{}` only on objects; empty segments
(leading/double/trailing dot) are rejected.

See `USAGE.md` for the full usage guide.

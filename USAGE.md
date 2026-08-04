# ZeroDB — Usage Guide

ZeroDB is a lightweight, embedded-friendly JSON document / key–value store. It
keeps whole JSON documents in memory under arbitrary string keys and exposes
three surfaces for working with them:

1. **A network server** speaking a tiny newline-delimited text protocol.
2. **An interactive CLI** REPL for local experimentation.
3. **A C++ library** (`DocumentStore<>`) you can embed in your own process.

This guide covers all three in detail.

---

## Table of Contents

- [Concepts](#concepts)
- [Building](#building)
- [The network server](#the-network-server)
- [Wire protocol](#wire-protocol)
- [Commands](#commands)
- [Keys and paths](#keys-and-paths)
- [JSON values](#json-values)
- [Persistence: journal, snapshots, recovery](#persistence-journal-snapshots-recovery)
- [The CLI](#the-cli)
- [Embedding the library](#embedding-the-library)
- [Limits and notes](#limits-and-notes)
- [Quick reference](#quick-reference)

---

## Concepts

The mental model is small:

- **Key** — an arbitrary string that names a document. The store is a
  `map<key, JsonNode>` in memory (linear scan of an index vector; fine for
  hundreds of thousands of keys).
- **Document** — any JSON value: object, array, string, number, boolean, or
  null. Most keys hold objects, but a document can legally be `[1,2,3]` or
  `"hello"`.
- **Path** — a dot-separated property traversal into a document, e.g. `a.b.c`.
- **Value** — a JSON fragment. `JSON.SET` replaces whatever is at the path with
  a newly parsed JSON value.

Every write is atomic with respect to a single command: either the whole
operation succeeds, or the document is left untouched.

---

## Building

```bash
make all     # server, CLI, benchmarks (outputs to /tmp; BIN= overrides)
make test    # unit + server integration test binaries
make clean
```

Direct compilation (from the repo root, `-I src`):

```bash
# Network server (custom low-allocation containers) + std-container variant
g++ -std=c++17 -O2 -I src src/zerodb/server/zerodb_server.cpp -o /tmp/zerodb_server -lpthread
g++ -std=c++17 -O2 -I src -DUSE_STD src/zerodb/server/zerodb_server.cpp -o /tmp/zerodb_server_std -lpthread

# Interactive CLI
g++ -std=c++17 -O2 -I src src/zerodb/cli/zerodb_cli_custom.cpp -o /tmp/zerodb_cli_custom
g++ -std=c++17 -O2 -I src src/zerodb/cli/zerodb_cli_std.cpp -lpthread -o /tmp/zerodb_cli_std
```

Two container backends exist and are interchangeable at the API level:

- **custom** (default) — allocation-pooled `Vector`/`String` built for low
  allocations.
- **std** (`-DUSE_STD`) — thin wrappers around `std::vector`/`std::string`.

---

## The network server

```
zerodb_server [port] [data_dir]
```

- **`port`** — TCP port to listen on. Default `6380`. Binds to all interfaces.
- **`data_dir`** — optional. If given, persistence (journal + snapshots) is
  enabled and the directory is created if needed. If omitted, the server is
  purely in-memory and `SNAPSHOT` is rejected.

```bash
/tmp/zerodb_server 6380                 # in-memory only
/tmp/zerodb_server 6380 /tmp/zd_data    # durable
```

The server is single-threaded (one poll event loop) with a background flush
thread for the journal. It supports up to 1024 concurrent clients. It applies
read backpressure (stops reading from a socket) when a client that isn't
draining its replies has more than 1 MiB of pending output, resuming once
output drains below 64 KiB.

### Talking to it

Any tool that can speak TCP + newline-delimited text works:

```bash
# netcat
printf 'PING\n' | nc 127.0.0.1 6380          # → PONG

# Python
python3 -c 'import socket
s = socket.create_connection(("127.0.0.1", 6380))
s.sendall(b"JSON.SET k $ {\\\"a\\\":1}\n")
print(s.recv(1024))'
```

Each line you send is one command; each reply is exactly one line ending in
`\n`. Carriage returns (`\r\n`) are stripped. Blank lines and lines starting
with `#` are ignored.

---

## Wire protocol

### Send

`COMMAND ARG1 ARG2 ... \n`

- Commands and arguments are separated by spaces or tabs.
- **Keys and paths may not contain spaces/tabs** (they are tokenized).
- The JSON value is *everything after the first two tokens* — so it may
  contain spaces, e.g. `JSON.SET k a {"x": 1, "y": 2}`.
- One command per line, up to 65536 bytes. A longer line is answered with
  `ERR command too long` and the connection is closed.

### Receive

Exactly one reply line per command:

- `OK` — the mutation succeeded.
- `PONG` — reply to `PING`.
- A JSON value (for `JSON.GET`) — or the literal `null` if nothing matched.
- `ERR ...` — a human-readable error, one of:
  - `ERR unknown command`
  - `ERR missing key` / `ERR missing path` / `ERR missing value`
  - `ERR invalid JSON`
  - `ERR cannot set path`
  - `ERR no journal`
  - `ERR checkpoint failed`
  - `ERR journal unavailable`
  - `ERR command too long`

There is no pipelining requirement either way: send commands one after another
or interleaved with reads; replies come back in order.

---

## Commands

### `PING`

Health check. Replies `PONG`. Case-insensitive.

```
> PING
PONG
```

### `QUIT`

Closes the connection after any pending replies are flushed. No reply is
sent. Case-insensitive.

### `HELP`

Prints the server-side command summary.

### `JSON.SET <key> <path> <json-value>`

Writes `json-value` at `<path>` inside document `<key>`. If `<key>` does not
exist, it is first created as an empty object `{}`.

- `<path>` may be `$` or empty to replace the **entire document**.
- Auto-creates missing intermediate object levels.
- Replies `OK`, or an error (see below).

```
> JSON.SET users $ {"alice":30,"bob":25}
OK
> JSON.SET users $.charlie 35
OK
> JSON.SET users $ [1,2,3]          # replace the whole document
OK
```

Errors:

| Condition | Reply |
|---|---|
| Missing key / path / value token | `ERR missing key` (etc.) |
| Value is not valid JSON | `ERR invalid JSON` |
| Path targets a non-object (leaf or array) | `ERR cannot set path` |
| Journal has failed and is unavailable | `ERR journal unavailable` |

### `JSON.GET <key> [path]`

Reads a value. If `<path>` is omitted (or is `$`), returns the entire
document. If the key, path, or anything along the path does not exist, returns
`null`.

```
> JSON.GET users
{"alice":30,"bob":25}
> JSON.GET users $.alice
30
> JSON.GET users $.nobody
null
> JSON.GET nosuchkey
null
```

### `JSON.DEL <key> <path>`

Removes a property at `<path>`. If `<path>` is `$`, deletes the **entire
document** (key disappears). Replies `OK` on success and `ERR` when the key or
path does not exist (deleting something that isn't there is an error, not a
no-op).

```
> JSON.DEL users $.bob
OK
> JSON.DEL users $.bob                # already gone
ERR
> JSON.DEL users $
OK                                    # document is now gone
> JSON.GET users
null
```

### `SNAPSHOT`

Forces a checkpoint (only meaningful with a `data_dir`). Drains the journal,
writes a durable snapshot, and rotates the active log into a sealed segment.
Replies `OK`, `ERR no journal` (no data dir), or `ERR checkpoint failed`.

---

## Keys and paths

### Keys

A **key** is an opaque string (no spaces/tabs) identifying a document.
Anything is allowed except the token separators. Keys live at the store level;
two different keys never interfere.

### Paths — the important part

A **path** traverses *inside* a document. The rules, exactly as implemented:

1. **Segments are split on `.`.** `a.b.c` descends into property `a`, then `b`,
   then sets/reads `c`.

2. **The `$` prefix is optional and equivalent to "root".**
   - `$` alone, or an empty path, means the whole document.
   - `$.a.b`, `$a.b`, and `a.b` all mean the same thing.

3. **Every segment is an exact literal property key.** This is the rule that
   matters most:

   - **Arrays are opaque.** There is *no* array-element addressing. You cannot
     write to `arr[0]` or `arr.0`, read `arr[1]`, or delete `arr[2]`.
   - `[` and `]` are ordinary characters in a key. `a[1]` refers to a property
     *literally named* `"a[1]"` — never to element 1 of array `a`.

   ```
   > JSON.SET d $ {"a":[1,2,3]}
   OK
   > JSON.GET d a
   [1,2,3]                 # whole array, read as data
   > JSON.GET d a[1]
   null                    # no property literally named "a[1]" yet
   > JSON.SET d a[1] 99
   OK
   > JSON.GET d
   {"a":[1,2,3],"a[1]":99} # "a[1]" is a brand-new property; the array is untouched
   ```

   To change part of an array you replace the array as a whole:

   ```
   > JSON.SET d a [9,8,7]
   OK
   > JSON.GET d
   {"a":[9,8,7],"a[1]":99}
   ```

4. **Intermediate segments auto-create objects.** `JSON.SET k a.b.c 1` on a
   fresh document creates `{"a":{"b":{"c":1}}}`. Auto-vivification only
   creates objects, and never descends into a leaf or an array:

   ```
   > JSON.SET k a.b.c 1
   OK
   > JSON.GET k
   {"a":{"b":{"c":1}}}
   > JSON.SET k a.x 2            # "a" is now an object → works
   OK
   > JSON.SET k n 5
   OK
   > JSON.SET k n.x 2            # "n" is a number → cannot descend
   ERR cannot set path
   ```

5. **The final segment replaces whatever is there**, provided the *parent* is
   an object. This is the only way to change an array — wholesale replacement:

   ```
   > JSON.SET k arr [1,2,3]
   OK
   > JSON.SET k arr "text"       # replaces the array property
   OK
   ```

6. **Malformed paths are rejected.** Empty segments (a leading dot `.a`, a
   double dot `a..b`, or a trailing dot `a.`) are errors and never create a
   `""` property. Nothing is half-applied.

7. **`JSON.DEL`** removes exactly one property named by the final segment and
   shifts any later sibling keys. Deleting the root (`$`) removes the whole
   document.

### Cheat sheet

| Path | Meaning |
|---|---|
| *(none)* or `$` | the whole document |
| `a` / `$.a` / `$a` | property `a` |
| `a.b.c` | nested property `c` under `b` under `a` |
| `a[1]` | property **literally named** `a[1]` (not array element 1) |
| `a[1].x` | property `x` of the object stored under key `a[1]` |
| `.a`, `a..b`, `a.` | **error** (empty segment) |

---

## JSON values

The value is parsed as strict JSON by `JsonParser<>`. Accepted:

- **Objects** `{"a":1,"b":[1,2]}`
- **Arrays** `[1,2,3]`, `[{"x":1},null]`
- **Strings** `"hello"`, with escapes `\"` `\\` `\/` `\b` `\f` `\n` `\r` `\t`
  and `\uXXXX` (BMP Unicode, encoded as UTF-8)
- **Numbers** — two exact storage types:
  - integer literal (`42`, `-7`) → `int64_t`
  - float literal (contains `.` or `e`/`E`, e.g. `3.14`, `1e3`) → `double`
  - Overflowing either range is a parse error (`ERR invalid JSON`), not a
    silent wrap; there is no int→double fallback.
- **Booleans** `true` / `false`
- **Null** `null`

Numbers round-trip exactly: `42` stays `42`, `3.14` stays `3.14`, `1e3`
serializes as `1000`. No trailing content is allowed after a value — the whole
rest of the line must parse (leading/trailing whitespace is fine).

---

## Persistence: journal, snapshots, recovery

Persistence is opt-in and enabled by passing a `data_dir`:

```
/tmp/zerodb_server 6380 /tmp/zd_data
```

### Files

Inside the data directory:

- `store.log` — the **active journal**: an append-only log of every SET/DEL.
- `store.snap` — the latest **snapshot**: a full serialized copy of all
  documents, written atomically (tmp + `rename`) and fsynced.
- `store.log.<seq>` — **sealed segments**: older journal tails archived when a
  checkpoint rotates the log.

### Journal semantics

- Writes are pushed to a 4096-slot ring buffer and flushed to `store.log` by a
  background thread (**write-behind**: `fflush`, not `fsync`). This is a
  durability/recovery aid, not a strict durable commit log.
- If a flush fails (disk full, I/O error) the journal enters a sticky
  failed state: subsequent `JSON.SET`/`JSON.DEL` are refused with
  `ERR journal unavailable` until a flush succeeds again. Reads still work.

### Snapshots & checkpoints

A **checkpoint** (`SNAPSHOT` command, or automatic) drains the journal, writes
`store.snap`, then renames `store.log` to `store.log.<seq>` and starts a fresh
active log. This bounds recovery: a restart loads the snapshot and replays only
the segments + active log written since.

Automatic checkpoints trigger on either:
- **100 000 mutations** (`SNAPSHOT_EVERY_OPS`), or
- **30 seconds** since the last snapshot with at least one pending mutation
  (`SNAPSHOT_EVERY_MS`) — so an idle server never churns out snapshots.

Both thresholds are overridable via environment variables:

```bash
ZERODB_SNAP_OPS=50000 ZERODB_SNAP_MS=10000 /tmp/zerodb_server 6380 /tmp/zd_data
```

### Crash recovery

Recovery happens automatically at startup when a `data_dir` is given: load
`store.snap` if present, then replay the sealed segments and the active log.
This works even after `kill -9` (no graceful shutdown):

```bash
rm -rf /tmp/zd_smoke && mkdir -p /tmp/zd_smoke
/tmp/zerodb_server 7777 /tmp/zd_smoke &
# ... issue some JSON.SET commands, then SNAPSHOT, then more JSON.SET ...
kill -9 %1                     # hard crash
ls /tmp/zd_smoke               # store.snap, store.log.0, store.log
/tmp/zerodb_server 7777 /tmp/zd_smoke &   # all keys recover
```

Without a `data_dir` the store is purely in-memory: restart loses everything.

---

## The CLI

The CLI is an interactive REPL that embeds `DocumentStore<>` directly (no
server) plus an optional journal.

```
/tmp/zerodb_cli_custom
ZeroDB CLI (custom variant). Type QUIT to exit.
>
```

### CLI commands

```
JSON.SET <key> <path> <json-value>
JSON.GET <key> [path]
JSON.DEL <key> <path>
JSON.TYPE <key> [path]      # → null | boolean | number | string | array | object
JOURNAL.START <path>        # start persisting to an append-only journal file
JOURNAL.STOP                # stop + drain the journal
HELP
QUIT / EXIT
```

- `JSON.TYPE` is **CLI-only** — the server does not implement it.
- `JOURNAL.START`/`JOURNAL.STOP` turn on/off journaling inside the REPL; with a
  journal active, every SET/DEL is also queued for flush. This is the
  persistence knob for CLI usage (there are no snapshots in the CLI).
- **CLI quirk:** `JSON.DEL` takes the *rest of the line* as the path, so keep
  the path a single token (the server tokenizes properly).

### Example session

```
> JSON.SET users $ {"alice":30,"bob":25}
OK
> JSON.SET users $.charlie 35
OK
> JSON.GET users
{"alice":30,"bob":25,"charlie":35}
> JSON.GET users $.alice
30
> JSON.TYPE users $.alice
number
> JSON.DEL users $.bob
OK
> JSON.GET users
{"alice":30,"charlie":35}
> QUIT
```

---

## Embedding the library

The store is a header-only template. Include one container backend, then the
core headers:

```cpp
#include "zerodb/custom/all.hpp"     // or zerodb/stl/all.hpp
using namespace zerodb::custom;

#include "zerodb/core/JsonFwd.hpp"
#include "zerodb/core/JsonNode.hpp"
#include "zerodb/core/JsonParser.hpp"
#include "zerodb/core/DocumentStore.hpp"
#include "zerodb/core/JournalWriter.hpp"   // optional, for persistence
```

### Public API

```cpp
DocumentStore<> store;

// Whole-document management
store.set_doc("key", JsonParser<>::parse("{\"a\":1}", 7));  // insert/replace a doc (takes ownership)
JsonNode *doc = store.get_doc("key");                        // nullptr if absent
store.del_doc("key");

// Path operations — mirror the wire commands 1:1
bool ok = store.set("key", "a.b.c", JsonParser<>::parse("42", 2));  // true/false; value freed on failure
JsonNode *n = store.get_node("key", "a.b.c");                        // nullptr if path missing
std::string s = store.get("key", "a.b.c");                           // serialized JSON or "null"
bool del = store.del("key", "a.b.c");

// Introspection / snapshotting
size_t n = store.doc_count();
store.for_each_doc([&](const char *key, size_t key_len, const char *json, size_t json_len) {
    // callback with each doc's serialized JSON; must not mutate the store
});
```

Notes:

- `set()` **takes ownership** of the parsed value. On failure (bad path) the
  store destroys it — the caller must not use the pointer afterwards.
- The store is **not thread-safe** for concurrent mutation. In the server it's
  driven from the single event-loop thread; the journal flush thread only
  touches its own ring buffer. If you embed it, serialize your writers.
- `JsonParser<>::parse(json, len)` returns `nullptr` (and destroys any partial
  tree) on malformed input.

### Embedding persistence

```cpp
JournalWriter journal;
journal.start("/path/to/store.log");   // background flush thread
// ... perform store mutations, pushing a matching JournalEntry per write ...
journal.checkpoint(data_dir, store);   // snapshot + log rotation, between batches
journal.stop();                        // join flush thread + drain
JournalWriter::recover_from_dir(data_dir, store);  // load snapshot + replay logs
```

---

## Limits and notes

| Item | Value |
|---|---|
| Max command line | 65536 bytes |
| Max concurrent clients | 1024 |
| Journal ring buffer | 4096 entries |
| Auto-checkpoint | 100 000 ops **or** 30 s with pending mutations (env-overridable) |
| Number types | `int64_t` (integer literal) / `double` (float literal) |
| Document roots | any JSON value (object, array, scalar) |
| Keys / paths | any characters except spaces/tabs; `$` and `.` are path syntax |

Behavioral notes worth knowing:

- **Arrays are data, not addressable.** There is no index addressing; use
  whole-array replacement. `a[1]` is a literal key.
- **Object key order is preserved** as insertion order. Replacing a value keeps
  its position; deleting a property shifts the following ones.
- **SET is create-or-replace at the final segment.** Intermediate keys are
  auto-created as `{}` but never over a leaf or array.
- **DEL is strict.** Deleting a non-existent key/path returns `ERR`, not OK.
- **GET never errors on missing data** — it returns the JSON literal `null`
  (so a stored `null` value and a missing path are indistinguishable on read).
- **Single-string `\uXXXX`** escapes encode BMP characters; surrogate-pair
  handling is not implemented.
- The server applies **read backpressure** to slow consumers instead of
  buffering unbounded output.

---

## Quick reference

```text
PING                                    → PONG
QUIT                                    → close
HELP                                    → command list
SNAPSHOT                                → OK | ERR no journal | ERR checkpoint failed
JSON.SET key path json                  → OK | ERR ...
JSON.GET key [path]                     → <json> | null
JSON.DEL key path                       → OK | ERR

Paths:   $ | a.b.c | a[1] (literal key)     (arrays are opaque)
Value:   any JSON value, strict; int vs float preserved exactly
Persistence:  zerodb_server PORT DIR ; SNAPSHOT ; auto at 100k ops / 30s
```

See `design.md` for the architecture and `SUMMARY.md` for the development log.

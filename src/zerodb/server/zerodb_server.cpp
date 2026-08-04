#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cerrno>
#include <thread>
#include <string>
#include <vector>
#include <algorithm>

#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>

#if defined(USE_STD)
  #include "zerodb/stl/all.hpp"
  using namespace zerodb::stl;
#else
  #include "zerodb/custom/all.hpp"
  using namespace zerodb::custom;
#endif

// ---- Configuration ----

static const size_t MAX_CLIENTS = 1024;   // cap on concurrent connections
static const size_t INPUT_CAP  = 1 << 16; // per-client read buffer / max command line
static const size_t OUTPUT_HIGH_WATERMARK = 1u << 20; // pause reads above this pending-output size
static const size_t OUTPUT_LOW_WATERMARK  = 1u << 16; // resume reads once output drains below this

// Snapshot/checkpoint cadence. A snapshot bounds replay on restart: instead of
// replaying the whole log, recovery loads the snapshot and replays only the
// active log written since. Triggered by mutation count, with a time fallback
// (so a burst-then-quiet workload still checkpoints) that only fires when there
// is something to capture. Both thresholds can be overridden at startup via the
// ZERODB_SNAP_OPS and ZERODB_SNAP_MS environment variables.
static const uint64_t SNAPSHOT_EVERY_OPS = 100000;
static const uint64_t SNAPSHOT_EVERY_MS  = 30000;

static uint64_t snap_every_ops()
{
    const char *v = std::getenv("ZERODB_SNAP_OPS");
    if (v && *v) { long n = std::atol(v); if (n > 0) return (uint64_t)n; }
    return SNAPSHOT_EVERY_OPS;
}

static uint64_t snap_every_ms()
{
    const char *v = std::getenv("ZERODB_SNAP_MS");
    if (v && *v) { long n = std::atol(v); if (n > 0) return (uint64_t)n; }
    return SNAPSHOT_EVERY_MS;
}

// Journal/checkpoint state (set in main; mutated from dispatch_command and the
// event loop, both on the single server thread).
static const char *g_data_dir = nullptr;
static uint64_t g_ops_since_snapshot = 0;
static uint64_t g_last_snapshot_ms = 0;

static uint64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---- Raw I/O helpers ----

// Buffered non-blocking reader. Data is appended by read_more(); complete
// lines are extracted with get_line(). No blocking read ever happens.
struct ReadBuf {
    char buf[INPUT_CAP];
    size_t pos;
    size_t end;

    ReadBuf() : pos(0), end(0) {}

    // Copy one \n-terminated line into dst. Returns its length, or -1 if no
    // complete line is buffered yet, or -2 if the line is longer than dst_size
    // (defensive: with dst == INPUT_CAP a longer line triggers read_more's -4
    // before it is ever fully buffered).
    ssize_t get_line(char *dst, size_t dst_size) {
        for (size_t i = pos; i < end; i++) {
            if (buf[i] == '\n') {
                size_t len = i - pos;
                if (len >= dst_size) return -2;
                std::memcpy(dst, buf + pos, len);
                dst[len] = '\0';
                if (len > 0 && dst[len - 1] == '\r') dst[--len] = '\0';
                pos = i + 1;
                return (ssize_t)len;
            }
        }
        return -1;
    }
};

// Read whatever is available into the buffer.
// Returns: >0 bytes appended, 0 on EOF, -1 on EAGAIN, -2 on error,
// -3 on EINTR (caller retries), -4 on overlong line (a single line larger
// than the input buffer).
static ssize_t read_more(int fd, ReadBuf &rb) {
    if (rb.end == sizeof(rb.buf)) {
        if (rb.pos > 0) {
            std::memmove(rb.buf, rb.buf + rb.pos, rb.end - rb.pos);
            rb.end -= rb.pos;
            rb.pos = 0;
        } else {
            return -4; // single line larger than the input buffer
        }
    }
    ssize_t n = ::read(fd, rb.buf + rb.end, sizeof(rb.buf) - rb.end);
    if (n > 0) { rb.end += (size_t)n; return n; }
    if (n == 0) return 0;
    if (errno == EINTR) return -3;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return -1;
    return -2;
}

static void set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

// ---- Parse helpers ----

static const char *skip_spaces(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static const char *next_token(const char *p, std::string &out) {
    p = skip_spaces(p);
    out.clear();
    while (*p && *p != ' ' && *p != '\t') out.push_back(*p++);
    return p;
}

// ---- Command dispatch ----

static void journal_push(JournalWriter *journal, JournalEntry &&e) {
    if (!journal) return;
    while (!journal->buffer().try_push(std::move(e)))
        std::this_thread::yield();
}

// Handle one command line. Replies are appended to `out` (flushed by the event
// loop); QUIT sets `wants_close` so the loop drains and closes.
static void dispatch_command(const char *p, DocumentStore<> &store, JournalWriter *journal,
                             std::string &out, bool &wants_close) {
    if (*p == '\0' || *p == '#') return;

    if (strcmp(p, "PING") == 0 || strcmp(p, "ping") == 0) { out += "PONG\n"; return; }
    if (strcmp(p, "QUIT") == 0 || strcmp(p, "quit") == 0) { wants_close = true; return; }
    if (strcmp(p, "SNAPSHOT") == 0 || strcmp(p, "snapshot") == 0) {
        if (!g_data_dir || !journal) { out += "ERR no journal\n"; return; }
        if (journal->checkpoint(g_data_dir, store) < 0) { out += "ERR checkpoint failed\n"; return; }
        g_ops_since_snapshot = 0;
        g_last_snapshot_ms = now_ms();
        out += "OK\n";
        return;
    }
    if (strcmp(p, "HELP") == 0) {
        out += "JSON.SET key path json\nJSON.GET key [path]\nJSON.DEL key path\nSNAPSHOT\nPING\nQUIT\n";
        return;
    }

    if (strncmp(p, "JSON.SET", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
        p = skip_spaces(p + 8);
        std::string key, path;
        p = next_token(p, key);
        if (key.empty()) { out += "ERR missing key\n"; return; }
        p = next_token(p, path);
        if (path.empty()) { out += "ERR missing path\n"; return; }
        p = skip_spaces(p);
        if (!*p) { out += "ERR missing value\n"; return; }
        const char *val_start = p;

        JsonNode *val = JsonParser<>::parse(val_start, std::strlen(val_start));
        if (!val) { out += "ERR invalid JSON\n"; return; }

        if (journal && journal->flush_failed()) { out += "ERR journal unavailable\n"; return; }

        if (!store.get_doc(key.c_str())) {
            JsonNode *empty = JsonParser<>::parse("{}", 2);
            store.set_doc(key.c_str(), empty);
        }
        if (!store.set(key.c_str(), path.c_str(), val)) {
            out += "ERR cannot set path\n"; // val was released by the store
            return;
        }
        journal_push(journal, JournalEntry{OpCode::SET, String<>(key.c_str()), String<>(path.c_str()), String<>(val_start)});
        g_ops_since_snapshot++;
        out += "OK\n";
        return;
    }

    if (strncmp(p, "JSON.GET", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
        p = skip_spaces(p + 8);
        std::string key, path;
        p = next_token(p, key);
        if (key.empty()) { out += "ERR missing key\n"; return; }
        p = next_token(p, path);
        std::string result = store.get(key.c_str(), path.empty() ? nullptr : path.c_str());
        out.append(result.data(), result.size());
        out += '\n';
        return;
    }

    if (strncmp(p, "JSON.DEL", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
        p = skip_spaces(p + 8);
        std::string key, path;
        p = next_token(p, key);
        if (key.empty()) { out += "ERR missing key\n"; return; }
        p = next_token(p, path);
        if (path.empty()) { out += "ERR missing path\n"; return; }
        if (journal && journal->flush_failed()) { out += "ERR journal unavailable\n"; return; }
        bool ok = store.del(key.c_str(), path.c_str());
        if (ok) {
            journal_push(journal, JournalEntry{OpCode::DEL, String<>(key.c_str()), String<>(path.c_str()), String<>()});
            g_ops_since_snapshot++;
        }
        out += ok ? "OK\n" : "ERR\n";
        return;
    }

    out += "ERR unknown command\n";
}

// ---- Per-connection event handling ----

struct Client {
    int fd;
    ReadBuf rbuf;
    std::string out;   // pending replies
    size_t out_pos;    // bytes already written from out
    bool wants_close;  // QUIT or EOF seen; close once out is drained
    bool read_paused;  // read backpressure: true while out exceeds the high watermark

    Client(int fd_) : fd(fd_), out_pos(0), wants_close(false), read_paused(false) {}
};

// Apply output backpressure. A client that never reads its replies must not
// make us buffer output without bound: while pending output exceeds the high
// watermark we stop polling that socket for reads (TCP then stalls the peer),
// and resume only once output drains below the low watermark (hysteresis).
static void update_read_pause(Client &c) {
    if (c.out.size() >= OUTPUT_HIGH_WATERMARK) c.read_paused = true;
    else if (c.out.size() < OUTPUT_LOW_WATERMARK) c.read_paused = false;
}

static void close_client(Client &c) {
    if (c.fd >= 0) { ::close(c.fd); c.fd = -1; }
}

// Discard any remaining unread input before a clean close. Closing a socket
// with unread data in the kernel buffer emits RST, which drops a pending
// reply (e.g. the "ERR command too long" we just queued). Bounded so an
// abusive peer that keeps sending can't stall us.
static void drain_input(int fd) {
    char tmp[4096];
    size_t total = 0;
    for (;;) {
        ssize_t n = ::read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            total += (size_t)n;
            if (total > (1u << 20)) break;
            continue;
        }
        if (n == 0) break;
        if (errno == EINTR) continue;
        break; // EAGAIN or hard error: nothing more to drain
    }
}

// Drain buffered complete lines. Returns 0 normally, -2 if a line was too
// long for the command buffer (connection must be closed).
static int process_lines(Client &c, DocumentStore<> &store, JournalWriter *journal) {
    char line[INPUT_CAP];
    ssize_t n;
    while (!c.wants_close && (n = c.rbuf.get_line(line, sizeof(line))) >= 0) {
        dispatch_command(skip_spaces(line), store, journal, c.out, c.wants_close);
    }
    return n < -1 ? -2 : 0;
}

// Returns false if the connection must be closed now.
static bool handle_readable(Client &c, DocumentStore<> &store, JournalWriter *journal) {
    if (process_lines(c, store, journal) == -2) {
        c.out += "ERR command too long\n";
        c.wants_close = true;
        return true;
    }
    if (c.wants_close) return true;
    while (true) {
        ssize_t n = read_more(c.fd, c.rbuf);
        if (n > 0) {
            if (process_lines(c, store, journal) == -2) {
                c.out += "ERR command too long\n";
                c.wants_close = true;
                return true;
            }
            if (c.wants_close) return true;
            continue;
        }
        if (n == 0) { c.wants_close = true; return true; } // graceful EOF
        if (n == -3) continue;                             // EINTR
        if (n == -1) return true;                          // EAGAIN -> done reading
        if (n == -4) {
            c.out += "ERR command too long\n";
            c.wants_close = true;
            return true; // overlong single line: reply, then close
        }
        return false;                                      // hard read error
    }
}

// Write pending output without blocking. Returns false on error.
static bool flush_out(Client &c) {
    while (c.out_pos < c.out.size()) {
        ssize_t n = ::write(c.fd, c.out.data() + c.out_pos, c.out.size() - c.out_pos);
        if (n > 0) { c.out_pos += (size_t)n; continue; }
        if (n == 0) break;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        return false;
    }
    if (c.out_pos == c.out.size()) { c.out.clear(); c.out_pos = 0; }
    return true;
}

// ---- Main ----

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN); // writes to closed sockets must not kill us

    int port = 6380;
    if (argc >= 2) port = atoi(argv[1]);
    const char *data_dir = (argc >= 3 && argv[2][0] != '\0') ? argv[2] : nullptr;

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { perror("socket"); return 1; }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(server_fd); return 1;
    }
    if (listen(server_fd, 1024) < 0) {
        perror("listen"); close(server_fd); return 1;
    }
    set_nonblocking(server_fd);

    fprintf(stderr, "ZeroDB server listening on port %d\n", port);
    fflush(stderr);

    DocumentStore<> store;
    JournalWriter journal;
    g_data_dir = data_dir;
    g_last_snapshot_ms = now_ms();
    if (data_dir)
    {
        mkdir(data_dir, 0755); // ignore EEXIST
        JournalWriter::recover_from_dir(data_dir, store);
        std::string active_log = std::string(data_dir) + "/store.log";
        journal.start(active_log.c_str());
        fprintf(stderr, "ZeroDB journal enabled: %s\n", data_dir);
        fflush(stderr);
    }

    std::vector<Client> clients;
    std::vector<pollfd> pfds;

    while (true) {
        pfds.clear();
        pfds.reserve(clients.size() + 1);
        // At the client cap we drop the listener's POLLIN interest; otherwise
        // poll() returns immediately on a pending backlog connection and we
        // busy-loop. Re-armed automatically once a client is removed.
        short listen_ev = clients.size() < MAX_CLIENTS ? POLLIN : 0;
        pfds.push_back({server_fd, listen_ev, 0});
        for (const Client &c : clients) {
            short ev = c.read_paused ? 0 : POLLIN;
            if (c.out_pos < c.out.size()) ev |= POLLOUT;
            pfds.push_back({c.fd, ev, 0});
        }

        int nready = poll(pfds.data(), pfds.size(), -1);
        if (nready < 0) {
            if (errno == EINTR) continue;
            perror("poll"); break;
        }
        if (nready == 0) continue;

        // New connections
        if (pfds[0].revents & POLLIN) {
            while (clients.size() < MAX_CLIENTS) {
                int cfd = accept(server_fd, nullptr, nullptr);
                if (cfd < 0) {
                    if (errno == EINTR) continue;
                    break; // EAGAIN: no more pending connections
                }
                set_nonblocking(cfd);
                int nodelay = 1;
                setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
                clients.emplace_back(cfd);
            }
        }

        // Client events: pfds[i] corresponds to clients[i - 1]
        for (size_t i = 1; i < pfds.size(); i++) {
            Client &c = clients[i - 1];
            short rev = pfds[i].revents;

            if (rev & (POLLERR | POLLNVAL)) { close_client(c); continue; }
            if (rev & POLLIN) {
                if (!handle_readable(c, store, data_dir ? &journal : nullptr)) { close_client(c); continue; }
                if (c.fd < 0) continue;
                if (!flush_out(c)) { close_client(c); continue; } // opportunistic write
                update_read_pause(c);
            }
            if (rev & POLLHUP) c.wants_close = true; // peer gone: process buffered data above, then close
            if (c.fd < 0) continue;
            if (rev & POLLOUT) {
                if (!flush_out(c)) { close_client(c); continue; }
                update_read_pause(c);
            }
            if (c.wants_close && c.out_pos == c.out.size()) { drain_input(c.fd); close_client(c); }
        }

        clients.erase(std::remove_if(clients.begin(), clients.end(),
                      [](const Client &c) { return c.fd < 0; }), clients.end());

        // Snapshot/checkpoint: bounded by mutation count, with a time fallback
        // that only fires when there are unsnapshotted mutations (an idle
        // server must not churn out snapshots).
        if (data_dir)
        {
            uint64_t now = now_ms();
            if (g_ops_since_snapshot >= snap_every_ops() ||
                (g_ops_since_snapshot > 0 && (now - g_last_snapshot_ms) >= snap_every_ms()))
            {
                journal.checkpoint(data_dir, store);
                g_ops_since_snapshot = 0;
                g_last_snapshot_ms = now;
            }
        }
    }

    close(server_fd);
    return 0;
}

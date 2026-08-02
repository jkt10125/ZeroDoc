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

// ---- Raw I/O helpers ----

// Buffered non-blocking reader. Data is appended by read_more(); complete
// lines are extracted with get_line(). No blocking read ever happens.
struct ReadBuf {
    char buf[INPUT_CAP];
    size_t pos;
    size_t end;

    ReadBuf() : pos(0), end(0) {}

    // Copy one \n-terminated line into dst. Returns its length, or -1 if no
    // complete line is buffered yet.
    ssize_t get_line(char *dst, size_t dst_size) {
        for (size_t i = pos; i < end; i++) {
            if (buf[i] == '\n') {
                size_t len = i - pos;
                if (len >= dst_size) len = dst_size - 1;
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
// Returns: >0 bytes appended, 0 on EOF, -1 on EAGAIN, -2 on error/overlong
// line (line larger than INPUT_CAP), -3 on EINTR (caller retries).
static ssize_t read_more(int fd, ReadBuf &rb) {
    if (rb.end == sizeof(rb.buf)) {
        if (rb.pos > 0) {
            std::memmove(rb.buf, rb.buf + rb.pos, rb.end - rb.pos);
            rb.end -= rb.pos;
            rb.pos = 0;
        } else {
            return -2; // single line larger than the input buffer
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

static const char *next_token(const char *p, char *out, size_t out_size) {
    p = skip_spaces(p);
    size_t i = 0;
    while (*p && *p != ' ' && *p != '\t' && i + 1 < out_size) out[i++] = *p++;
    out[i] = '\0';
    return p;
}

// ---- Command dispatch ----

static void wal_push(WalWriter *wal, WalEntry &&e) {
    if (!wal) return;
    while (!wal->buffer().try_push(std::move(e)))
        std::this_thread::yield();
}

// Handle one command line. Replies are appended to `out` (flushed by the event
// loop); QUIT sets `wants_close` so the loop drains and closes.
static void dispatch_command(const char *p, DocumentStore<> &store, WalWriter *wal,
                             std::string &out, bool &wants_close) {
    if (*p == '\0' || *p == '#') return;

    if (strcmp(p, "PING") == 0 || strcmp(p, "ping") == 0) { out += "PONG\n"; return; }
    if (strcmp(p, "QUIT") == 0 || strcmp(p, "quit") == 0) { wants_close = true; return; }
    if (strcmp(p, "HELP") == 0) {
        out += "JSON.SET key path json\nJSON.GET key [path]\nJSON.DEL key path\nPING\nQUIT\n";
        return;
    }

    if (strncmp(p, "JSON.SET", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
        p = skip_spaces(p + 8);
        char key[256], path[4096];
        p = next_token(p, key, sizeof(key));
        if (!*key) { out += "ERR missing key\n"; return; }
        p = next_token(p, path, sizeof(path));
        if (!*path) { out += "ERR missing path\n"; return; }
        p = skip_spaces(p);
        if (!*p) { out += "ERR missing value\n"; return; }
        const char *val_start = p;

        JsonNode *val = JsonParser<>::parse(val_start, std::strlen(val_start));
        if (!val) { out += "ERR invalid JSON\n"; return; }

        if (!store.get_doc(key)) {
            JsonNode *empty = JsonParser<>::parse("{}", 2);
            store.set_doc(key, empty);
        }
        store.set(key, path, val);
        wal_push(wal, WalEntry{OpCode::SET, String<>(key), String<>(path), String<>(val_start)});
        out += "OK\n";
        return;
    }

    if (strncmp(p, "JSON.GET", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
        p = skip_spaces(p + 8);
        char key[256], path[INPUT_CAP];
        p = next_token(p, key, sizeof(key));
        if (!*key) { out += "ERR missing key\n"; return; }
        p = next_token(p, path, sizeof(path));
        const char *path_arg = *p || path[0] ? path : nullptr;
        std::string result = store.get(key, path_arg);
        out.append(result.data(), result.size());
        out += '\n';
        return;
    }

    if (strncmp(p, "JSON.DEL", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
        p = skip_spaces(p + 8);
        char key[256], path[4096];
        p = next_token(p, key, sizeof(key));
        if (!*key) { out += "ERR missing key\n"; return; }
        p = next_token(p, path, sizeof(path));
        if (!*path) { out += "ERR missing path\n"; return; }
        bool ok = store.del(key, path);
        if (ok) wal_push(wal, WalEntry{OpCode::DEL, String<>(key), String<>(path), String<>()});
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

    Client(int fd_) : fd(fd_), out_pos(0), wants_close(false) {}
};

static void close_client(Client &c) {
    if (c.fd >= 0) { ::close(c.fd); c.fd = -1; }
}

static void process_lines(Client &c, DocumentStore<> &store, WalWriter *wal) {
    char line[INPUT_CAP];
    ssize_t n;
    while (!c.wants_close && (n = c.rbuf.get_line(line, sizeof(line))) >= 0) {
        dispatch_command(skip_spaces(line), store, wal, c.out, c.wants_close);
    }
}

// Returns false if the connection must be closed now.
static bool handle_readable(Client &c, DocumentStore<> &store, WalWriter *wal) {
    process_lines(c, store, wal);
    if (c.wants_close) return true;
    while (true) {
        ssize_t n = read_more(c.fd, c.rbuf);
        if (n > 0) {
            process_lines(c, store, wal);
            if (c.wants_close) return true;
            continue;
        }
        if (n == 0) { c.wants_close = true; return true; } // graceful EOF
        if (n == -3) continue;                             // EINTR
        if (n == -1) return true;                          // EAGAIN -> done reading
        return false;                                      // error / overlong line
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
    const char *wal_path = (argc >= 3 && argv[2][0] != '\0') ? argv[2] : nullptr;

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
    WalWriter wal;
    if (wal_path)
    {
        WalWriter::recover(wal_path, store);
        wal.start(wal_path);
        fprintf(stderr, "ZeroDB WAL enabled: %s\n", wal_path);
        fflush(stderr);
    }

    std::vector<Client> clients;
    std::vector<pollfd> pfds;

    while (true) {
        pfds.clear();
        pfds.reserve(clients.size() + 1);
        pfds.push_back({server_fd, POLLIN, 0});
        for (const Client &c : clients) {
            short ev = POLLIN;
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
                if (!handle_readable(c, store, wal_path ? &wal : nullptr)) { close_client(c); continue; }
                if (c.fd < 0) continue;
                flush_out(c); // opportunistic write while the socket is likely writable
            }
            if (c.fd < 0) continue;
            if (rev & POLLOUT) {
                if (!flush_out(c)) { close_client(c); continue; }
            }
            if (c.wants_close && c.out_pos == c.out.size()) close_client(c);
        }

        clients.erase(std::remove_if(clients.begin(), clients.end(),
                      [](const Client &c) { return c.fd < 0; }), clients.end());
    }

    close(server_fd);
    return 0;
}

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cerrno>
#include <thread>

#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>

#if defined(USE_STD)
  #include "zerodb/stl/all.hpp"
  using namespace zerodb::stl;
#else
  #include "zerodb/custom/all.hpp"
  using namespace zerodb::custom;
#endif

// ---- Raw I/O helpers ----

struct ReadBuf {
    int fd;
    char buf[65536];
    size_t pos;
    size_t end;

    ReadBuf(int fd_) : fd(fd_), pos(0), end(0) {}

    bool read_line(char *dst, size_t dst_size) {
        size_t written = 0;
        while (written + 1 < dst_size) {
            if (pos >= end) {
                ssize_t n = ::read(fd, buf, sizeof(buf));
                if (n <= 0) break;
                pos = 0;
                end = (size_t)n;
            }
            char c = buf[pos++];
            if (c == '\n') {
                dst[written] = '\0';
                if (written > 0 && dst[written - 1] == '\r')
                    dst[written - 1] = '\0';
                return true;
            }
            dst[written++] = c;
        }
        dst[written] = '\0';
        return written > 0;
    }
};

static bool write_all(int fd, const char *data, size_t len) {
    while (len > 0) {
        ssize_t n = ::write(fd, data, len);
        if (n <= 0) return false;
        data += n;
        len -= (size_t)n;
    }
    return true;
}

static bool write_str(int fd, const char *s) {
    return write_all(fd, s, std::strlen(s));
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

// ---- Per-connection handler ----

static void wal_push(WalWriter *wal, WalEntry &&e) {
    if (!wal) return;
    while (!wal->buffer().try_push(std::move(e)))
        std::this_thread::yield();
}

static void handle_client(int fd, DocumentStore<> &store, WalWriter *wal) {
    ReadBuf rbuf(fd);
    char line[65536 + 256];
    while (rbuf.read_line(line, sizeof(line))) {
        const char *p = skip_spaces(line);
        if (*p == '\0' || *p == '#') continue;

        if (strcmp(p, "PING") == 0 || strcmp(p, "ping") == 0) {
            write_str(fd, "PONG\n"); continue;
        }
        if (strcmp(p, "QUIT") == 0 || strcmp(p, "quit") == 0) break;
        if (strcmp(p, "HELP") == 0) {
            write_str(fd, "JSON.SET key path json\nJSON.GET key [path]\nJSON.DEL key path\nPING\nQUIT\n");
            continue;
        }

        if (strncmp(p, "JSON.SET", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
            p = skip_spaces(p + 8);
            char key[256], path[4096];
            p = next_token(p, key, sizeof(key));
            if (!*key) { write_str(fd, "ERR missing key\n"); continue; }
            p = next_token(p, path, sizeof(path));
            if (!*path) { write_str(fd, "ERR missing path\n"); continue; }
            p = skip_spaces(p);
            if (!*p) { write_str(fd, "ERR missing value\n"); continue; }
            const char *val_start = p;

            JsonNode *val = JsonParser<>::parse(val_start, std::strlen(val_start));
            if (!val) { write_str(fd, "ERR invalid JSON\n"); continue; }

            if (!store.get_doc(key)) {
                JsonNode *empty = JsonParser<>::parse("{}", 2);
                store.set_doc(key, empty);
            }
            store.set(key, path, val);
            wal_push(wal, WalEntry{OpCode::SET, String<>(key), String<>(path), String<>(val_start)});
            write_str(fd, "OK\n");
            continue;
        }

        if (strncmp(p, "JSON.GET", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
            p = skip_spaces(p + 8);
            char key[256], path[65536];
            p = next_token(p, key, sizeof(key));
            if (!*key) { write_str(fd, "ERR missing key\n"); continue; }
            p = next_token(p, path, sizeof(path));
            const char *path_arg = *p || path[0] ? path : nullptr;

            {
                std::string result = store.get(key, path_arg);
                write_all(fd, result.data(), result.size());
                write_all(fd, "\n", 1);
            }
            continue;
        }

        if (strncmp(p, "JSON.DEL", 8) == 0 && (p[8] == ' ' || p[8] == '\t')) {
            p = skip_spaces(p + 8);
            char key[256], path[4096];
            p = next_token(p, key, sizeof(key));
            if (!*key) { write_str(fd, "ERR missing key\n"); continue; }
            p = next_token(p, path, sizeof(path));
            if (!*path) { write_str(fd, "ERR missing path\n"); continue; }
            bool ok = store.del(key, path);
            if (ok) wal_push(wal, WalEntry{OpCode::DEL, String<>(key), String<>(path), String<>()});
            write_str(fd, ok ? "OK\n" : "ERR\n");
            continue;
        }

        write_str(fd, "ERR unknown command\n");
    }
    close(fd);
}

// ---- Main ----

int main(int argc, char **argv) {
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
    if (listen(server_fd, 16) < 0) {
        perror("listen"); close(server_fd); return 1;
    }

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

    while (true) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            perror("accept"); break;
        }
        int nodelay = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        handle_client(client_fd, store, wal_path ? &wal : nullptr);
    }

    close(server_fd);
    return 0;
}

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <cstdarg>
#include <cerrno>
#include <string>
#include <vector>
#include <thread>
#include <chrono>

#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>

static int g_tests = 0;
static int g_failures = 0;

#define TEST(name) do { printf("  %-48s  ", name); fflush(stdout); g_tests++; } while(0)
#define PASS() do { printf("PASS\n"); } while(0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); g_failures++; } while(0)
#define CHECK(cond, msg) do { if (!(cond)) { FAIL(msg); return; } } while(0)
#define STREQ(a,b) (std::strcmp(a,b) == 0)

// ============================================================
// Raw I/O helpers
// ============================================================

struct ReadBuf {
    int fd;
    char buf[65536];
    size_t pos;
    size_t end;

    ReadBuf() : fd(-1), pos(0), end(0) {}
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

// ============================================================
// Test client
// ============================================================

struct TestClient {
    int fd;
    ReadBuf rbuf;
    char resp[65536 + 256];
    bool ok;

    TestClient() : fd(-1), ok(false) {}

    bool connect(const char *host, int port) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return false;
        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        if (inet_pton(AF_INET, host, &addr.sin_addr) <= 0) { close(); return false; }
        if (::connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(); return false; }
        rbuf = ReadBuf(fd);
        ok = true;
        return true;
    }

    bool send_cmd(const char *fmt, ...) {
        char buf[sizeof(resp)];
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        if (n < 0 || (size_t)n >= sizeof(buf)) return false;
        buf[n] = '\n';
        return write_all(fd, buf, (size_t)n + 1);
    }

    bool recv_line() {
        if (!rbuf.read_line(resp, sizeof(resp))) {
            resp[0] = '\0';
            return false;
        }
        return true;
    }

    bool send_recv(const char *fmt, ...) {
        char cmd[sizeof(resp)];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(cmd, sizeof(cmd), fmt, ap);
        va_end(ap);
        if (!send_cmd("%s", cmd)) return false;
        return recv_line();
    }

    void close() {
        if (fd >= 0) { ::close(fd); fd = -1; }
    }
    ~TestClient() { close(); }
};

// ============================================================
// Server lifecycle
// ============================================================

static pid_t g_server_pid = -1;

static bool start_server(const char *server_path, int port) {
    if (access(server_path, X_OK) != 0) {
        printf("  Server binary not found: %s\n", server_path);
        return false;
    }

    g_server_pid = fork();
    if (g_server_pid < 0) { perror("fork"); return false; }

    if (g_server_pid == 0) {
        char port_str[16];
        std::sprintf(port_str, "%d", port);
        char *const argv[] = { (char *)server_path, port_str, nullptr };
        execv(server_path, argv);
        _exit(1);
    }

    // Wait longer for server to be ready
    for (int tries = 0; tries < 100; tries++) {
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) continue;
        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (::connect(sock, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            ::close(sock);
            return true;
        }
        ::close(sock);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    printf("  Server failed to start after 100 tries\n");
    kill(g_server_pid, SIGKILL);
    waitpid(g_server_pid, nullptr, 0);
    g_server_pid = -1;
    return false;
}

static void stop_server() {
    if (g_server_pid > 0) {
        kill(g_server_pid, SIGTERM);
        waitpid(g_server_pid, nullptr, 0);
        g_server_pid = -1;
    }
}

// ============================================================
// Test helpers
// ============================================================

static const char *JSON_MEDIUM =
    "{\"id\":42,\"name\":\"alice\",\"email\":\"alice@example.com\","
    "\"profile\":{\"age\":30,\"city\":\"NYC\",\"tags\":[\"dev\",\"ops\"]},"
    "\"meta\":{\"created\":\"2024-01-01\",\"score\":9.5}}";

static const char *JSON_DEEP =
    "{\"l0\":{\"l1\":{\"l2\":{\"l3\":{\"l4\":{\"l5\":{\"l6\":{\"l7\":"
    "{\"l8\":{\"l9\":{\"l10\":{\"l11\":{\"l12\":{\"l13\":{\"l14\":"
    "{\"l15\":{\"l16\":{\"l17\":{\"l18\":{\"l19\":{\"l20\":"
    "{\"val\":1}}}}}}}}}}}}}}}}}}}}}}";

static const char *JSON_ARRAY = "{\"arr\":[1,\"two\",false,null,{\"nested\":true}]}";

static int g_doc_counter = 0;
static const char *unique_doc() {
    static char bufs[8][32];
    static int idx = 0;
    char *buf = bufs[(idx++) & 7];
    std::sprintf(buf, "td%d", ++g_doc_counter);
    return buf;
}

// ============================================================
// Connection Tests
// ============================================================

static void test_ping() {
    TEST("PING returns PONG");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("PING"), "send_recv");
    CHECK(STREQ(c.resp, "PONG"), c.resp);
    PASS();
}

static void test_ping_lowercase() {
    TEST("ping (lowercase) returns PONG");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("ping"), "send_recv");
    CHECK(STREQ(c.resp, "PONG"), c.resp);
    PASS();
}

static void test_quit() {
    TEST("QUIT closes connection gracefully");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_cmd("QUIT"), "send");
    bool got = c.recv_line();
    CHECK(!got, "connection closed");
    PASS();
}

static void test_help() {
    TEST("HELP returns usage info");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("HELP"), "send_recv");
    CHECK(std::strlen(c.resp) > 10, "got help text");
    PASS();
}

static void test_unknown_command() {
    TEST("unknown command returns ERR");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("FOOBAR"), "send_recv");
    CHECK(std::strncmp(c.resp, "ERR", 3) == 0, c.resp);
    PASS();
}

// ============================================================
// Basic SET/GET Tests
// ============================================================

static void test_set_get_integer() {
    TEST("SET/GET integer");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s a 42", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s a", d), "GET");
    CHECK(STREQ(c.resp, "42"), c.resp);
    PASS();
}

static void test_set_get_string() {
    TEST("SET/GET string");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s s \"hello world\"", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s s", d), "GET");
    CHECK(STREQ(c.resp, "\"hello world\""), c.resp);
    PASS();
}

static void test_set_get_boolean() {
    TEST("SET/GET boolean true");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s flag true", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s flag", d), "GET");
    CHECK(STREQ(c.resp, "true"), c.resp);
    PASS();
}

static void test_set_get_null() {
    TEST("SET/GET null");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s n null", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s n", d), "GET");
    CHECK(STREQ(c.resp, "null"), c.resp);
    PASS();
}

static void test_set_get_float() {
    TEST("SET/GET float");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s pi 3.14", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s pi", d), "GET");
    CHECK(std::abs(std::atof(c.resp) - 3.14) < 1e-9, c.resp);
    PASS();
}

// ============================================================
// Nested Paths
// ============================================================

static void test_set_get_nested() {
    TEST("SET/GET nested path (auto-create)");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s a.b.c 42", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s a.b.c", d), "GET");
    CHECK(STREQ(c.resp, "42"), c.resp);
    PASS();
}

static void test_set_get_deep() {
    TEST("SET/GET deep path (21 levels)");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s l0.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20.val 1", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s l0.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20.val", d), "GET");
    CHECK(STREQ(c.resp, "1"), c.resp);
    PASS();
}

static void test_set_get_complex_doc() {
    TEST("SET/GET complex document fields");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s id 42", d), "SET id");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.SET %s name \"alice\"", d), "SET name");
    CHECK(c.send_recv("JSON.SET %s email \"alice@example.com\"", d), "SET email");
    CHECK(c.send_recv("JSON.SET %s profile.age 30", d), "SET age");
    CHECK(c.send_recv("JSON.SET %s profile.city \"NYC\"", d), "SET city");
    CHECK(c.send_recv("JSON.GET %s id", d), "GET id");
    CHECK(STREQ(c.resp, "42"), c.resp);
    CHECK(c.send_recv("JSON.GET %s name", d), "GET name");
    CHECK(STREQ(c.resp, "\"alice\""), c.resp);
    CHECK(c.send_recv("JSON.GET %s email", d), "GET email");
    CHECK(STREQ(c.resp, "\"alice@example.com\""), c.resp);
    CHECK(c.send_recv("JSON.GET %s profile.age", d), "GET age");
    CHECK(STREQ(c.resp, "30"), c.resp);
    CHECK(c.send_recv("JSON.GET %s profile.city", d), "GET city");
    CHECK(STREQ(c.resp, "\"NYC\""), c.resp);
    PASS();
}

// ============================================================
// Array as Value
// ============================================================

static void test_array_as_value() {
    TEST("SET/GET array as value");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s arr [1,\"two\",false,null,{\"nested\":true}]", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s arr", d), "GET arr");
    CHECK(std::strstr(c.resp, "\"two\"") != nullptr, "has two");
    CHECK(std::strstr(c.resp, "false") != nullptr, "has false");
    CHECK(std::strstr(c.resp, "true") != nullptr, "has nested.true");
    PASS();
}

// ============================================================
// Root Path
// ============================================================

static void test_get_root() {
    TEST("GET without path returns root object");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s $ {\"x\":1}", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s", d), "GET root");
    CHECK(std::strstr(c.resp, "\"x\"") != nullptr, "has x");
    CHECK(std::strstr(c.resp, "1") != nullptr, "has 1");
    PASS();
}

// ============================================================
// DEL Operations
// ============================================================

static void test_del_existing() {
    TEST("DEL existing path");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s a 1", d), "SET a");
    CHECK(c.send_recv("JSON.SET %s b 2", d), "SET b");
    CHECK(c.send_recv("JSON.SET %s c 3", d), "SET c");
    CHECK(c.send_recv("JSON.DEL %s b", d), "DEL");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s b", d), "GET deleted");
    CHECK(STREQ(c.resp, "null"), c.resp);
    CHECK(c.send_recv("JSON.GET %s a", d), "GET a survives");
    CHECK(STREQ(c.resp, "1"), c.resp);
    PASS();
}

static void test_del_non_existent() {
    TEST("DEL non-existent path returns ERR");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s $ {\"a\":1}", d), "SET");
    CHECK(c.send_recv("JSON.DEL %s nonexistent", d), "DEL");
    CHECK(STREQ(c.resp, "ERR"), c.resp);
    PASS();
}

static void test_del_on_missing_doc() {
    TEST("DEL on non-existent doc returns ERR");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("JSON.DEL %s a", unique_doc()), "DEL");
    CHECK(STREQ(c.resp, "ERR"), c.resp);
    PASS();
}

// ============================================================
// Missing / Error Handling
// ============================================================

static void test_get_missing_key() {
    TEST("GET non-existent key returns null");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("JSON.GET %s a", unique_doc()), "GET");
    CHECK(STREQ(c.resp, "null"), c.resp);
    PASS();
}

static void test_get_missing_path() {
    TEST("GET non-existent path returns null");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s $ {\"a\":1}", d), "SET");
    CHECK(c.send_recv("JSON.GET %s no.such.path", d), "GET");
    CHECK(STREQ(c.resp, "null"), c.resp);
    PASS();
}

static void test_set_missing_key() {
    TEST("SET missing key");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("JSON.SET"), "SET");
    CHECK(std::strncmp(c.resp, "ERR", 3) == 0, c.resp);
    PASS();
}

static void test_set_missing_value() {
    TEST("SET missing value");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("JSON.SET %s a", unique_doc()), "SET");
    CHECK(std::strncmp(c.resp, "ERR", 3) == 0, c.resp);
    PASS();
}

static void test_get_missing_args() {
    TEST("GET missing key");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("JSON.GET"), "GET");
    CHECK(std::strncmp(c.resp, "ERR", 3) == 0, c.resp);
    PASS();
}

static void test_del_missing_args() {
    TEST("DEL missing key");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("JSON.DEL"), "DEL");
    CHECK(std::strncmp(c.resp, "ERR", 3) == 0, c.resp);
    PASS();
}

static void test_invalid_json() {
    TEST("SET invalid JSON returns error");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(c.send_recv("JSON.SET %s a {bad json}", unique_doc()), "SET");
    CHECK(std::strncmp(c.resp, "ERR", 3) == 0, c.resp);
    PASS();
}

// ============================================================
// Overwrite
// ============================================================

static void test_overwrite_path() {
    TEST("Overwrite existing path");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s x 1", d), "SET 1");
    CHECK(c.send_recv("JSON.GET %s x", d), "GET");
    CHECK(STREQ(c.resp, "1"), c.resp);
    CHECK(c.send_recv("JSON.SET %s x 99", d), "SET 99");
    CHECK(c.send_recv("JSON.GET %s x", d), "GET");
    CHECK(STREQ(c.resp, "99"), c.resp);
    PASS();
}

static void test_overwrite_nested_path() {
    TEST("Overwrite nested path replacing intermediate");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s a.b.c 42", d), "SET deep");
    CHECK(c.send_recv("JSON.GET %s a.b.c", d), "GET deep");
    CHECK(STREQ(c.resp, "42"), c.resp);
    CHECK(c.send_recv("JSON.SET %s a.b \"hello\"", d), "SET shallow");
    CHECK(c.send_recv("JSON.GET %s a.b", d), "GET replaced");
    CHECK(STREQ(c.resp, "\"hello\""), c.resp);
    PASS();
}

// ============================================================
// Multi-Document Isolation
// ============================================================

static void test_multi_doc() {
    TEST("Multiple documents are isolated");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *da = unique_doc();
    const char *db = unique_doc();
    CHECK(c.send_recv("JSON.SET %s v 1", da), "SET doc1");
    CHECK(c.send_recv("JSON.SET %s v 2", db), "SET doc2");
    CHECK(c.send_recv("JSON.GET %s v", da), "GET doc1");
    CHECK(STREQ(c.resp, "1"), c.resp);
    CHECK(c.send_recv("JSON.GET %s v", db), "GET doc2");
    CHECK(STREQ(c.resp, "2"), c.resp);
    PASS();
}

// ============================================================
// Edge Cases
// ============================================================

static void test_blank_lines() {
    TEST("Blank lines and comments are ignored");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(write_all(c.fd, "\n# this is a comment\n", 21), "write");
    CHECK(c.send_recv("PING"), "PING");
    CHECK(STREQ(c.resp, "PONG"), c.resp);
    PASS();
}

static void test_large_string_value() {
    TEST("SET/GET large string value (10KB)");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();

    std::string large;
    large += "\"";
    for (int i = 0; i < 10000; i++) large += "x";
    large += "\"";

    CHECK(c.send_recv("JSON.SET %s big %s", d, large.c_str()), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);

    CHECK(c.send_recv("JSON.GET %s big", d), "GET");
    CHECK(std::strlen(c.resp) > 10000, "response large enough");
    CHECK(STREQ(c.resp, large.c_str()), "round-trip exact");
    PASS();
}

static void test_special_chars() {
    TEST("SET/GET string with special characters");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();

    CHECK(c.send_recv("JSON.SET %s esc \"hello \\\"world\\\"\"", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s esc", d), "GET");
    CHECK(STREQ(c.resp, "\"hello \\\"world\\\"\""), c.resp);

    CHECK(c.send_recv("JSON.SET %s unicode \"\\u0041\"", d), "SET uni");
    CHECK(c.send_recv("JSON.GET %s unicode", d), "GET uni");
    CHECK(STREQ(c.resp, "\"A\""), c.resp);
    PASS();
}

static void test_negative_numbers() {
    TEST("SET/GET negative integer");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s neg -42", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s neg", d), "GET");
    CHECK(STREQ(c.resp, "-42"), c.resp);
    PASS();
}

static void test_extra_spaces() {
    TEST("Extra spaces and tabs are tolerated");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("  JSON.SET   %s   a   42  ", d), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("\tJSON.GET\t%s\ta\t", d), "GET");
    CHECK(STREQ(c.resp, "42"), c.resp);
    PASS();
}

static void test_crlf() {
    TEST("CRLF line endings");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    CHECK(write_all(c.fd, "PING\r\n", 6), "write");
    CHECK(c.recv_line(), "recv");
    CHECK(STREQ(c.resp, "PONG"), c.resp);
    PASS();
}

static void test_trailing_data() {
    TEST("Trailing data after path in GET");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s a 42", d), "SET");
    CHECK(c.send_recv("JSON.GET %s a extra junk", d), "GET");
    CHECK(STREQ(c.resp, "42"), c.resp);
    PASS();
}

// ============================================================
// Large Payload Round-trip
// ============================================================

static void test_roundtrip_json() {
    TEST("SET/GET round-trip medium JSON (via root path)");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();
    CHECK(c.send_recv("JSON.SET %s $ %s", d, JSON_MEDIUM), "SET");
    CHECK(STREQ(c.resp, "OK"), c.resp);
    CHECK(c.send_recv("JSON.GET %s", d), "GET root");
    CHECK(std::strstr(c.resp, "\"id\"") != nullptr, "has id");
    CHECK(std::strstr(c.resp, "\"alice\"") != nullptr, "has alice");
    CHECK(std::strstr(c.resp, "\"profile\"") != nullptr, "has profile");
    CHECK(c.send_recv("JSON.GET %s $", d), "GET $");
    CHECK(std::strstr(c.resp, "\"id\"") != nullptr, "has id");
    CHECK(std::strstr(c.resp, "42") != nullptr, "has 42");
    PASS();
}

static void test_large_json_roundtrip() {
    TEST("Large JSON (100 keys) round-trip");
    TestClient c;
    CHECK(c.connect("127.0.0.1", 7777), "connect");
    const char *d = unique_doc();

    for (int i = 0; i < 100; i++) {
        CHECK(c.send_recv("JSON.SET %s k%d \"v%d\"", d, i, i), "SET");
        CHECK(STREQ(c.resp, "OK"), c.resp);
    }

    CHECK(c.send_recv("JSON.GET %s", d), "GET root");
    CHECK(std::strstr(c.resp, "\"k0\"") != nullptr, "has k0");
    CHECK(std::strstr(c.resp, "\"k99\"") != nullptr, "has k99");

    CHECK(c.send_recv("JSON.GET %s k0", d), "GET k0");
    CHECK(STREQ(c.resp, "\"v0\""), c.resp);
    CHECK(c.send_recv("JSON.GET %s k99", d), "GET k99");
    CHECK(STREQ(c.resp, "\"v99\""), c.resp);
    PASS();
}

// ============================================================
// Connection Management
// ============================================================

static void test_reconnect() {
    TEST("Multiple sequential connections");
    for (int i = 0; i < 5; i++) {
        TestClient c;
        CHECK(c.connect("127.0.0.1", 7777), "connect");
        CHECK(c.send_recv("PING"), "recv");
        CHECK(STREQ(c.resp, "PONG"), c.resp);
    }
    PASS();
}

static void test_set_across_connections() {
    TEST("SET persists across connections");
    const char *d = unique_doc();
    {
        TestClient c;
        CHECK(c.connect("127.0.0.1", 7777), "connect1");
        CHECK(c.send_recv("JSON.SET %s val 42", d), "SET");
    }
    {
        TestClient c;
        CHECK(c.connect("127.0.0.1", 7777), "connect2");
        CHECK(c.send_recv("JSON.GET %s val", d), "GET");
        CHECK(STREQ(c.resp, "42"), c.resp);
    }
    PASS();
}

// ============================================================
// Main
// ============================================================

int main() {
    setbuf(stdout, nullptr);

    // Try to use existing server; if not found, start one
    {
        TestClient c;
        if (!c.connect("127.0.0.1", 7777)) {
            printf("No server on port 7777, starting one...\n");
            if (!start_server("/tmp/zerodb_server", 7777)) {
                printf("FAILED to start server\n");
                return 1;
            }
            printf("Server started.\n\n");
        } else {
            printf("Using existing server on port 7777\n\n");
            c.close();
        }
    }

    printf("=== Connection Tests ===\n");
    test_ping();
    test_ping_lowercase();
    test_quit();
    test_help();
    test_unknown_command();

    printf("\n=== Basic SET/GET ===\n");
    test_set_get_integer();
    test_set_get_string();
    test_set_get_boolean();
    test_set_get_null();
    test_set_get_float();

    printf("\n=== Nested Paths ===\n");
    test_set_get_nested();
    test_set_get_deep();
    test_set_get_complex_doc();

    printf("\n=== Array as Value ===\n");
    test_array_as_value();

    printf("\n=== Root Path ===\n");
    test_get_root();

    printf("\n=== DEL Operations ===\n");
    test_del_existing();
    test_del_non_existent();
    test_del_on_missing_doc();

    printf("\n=== Missing / Error Handling ===\n");
    test_get_missing_key();
    test_get_missing_path();
    test_set_missing_key();
    test_set_missing_value();
    test_get_missing_args();
    test_del_missing_args();
    test_invalid_json();

    printf("\n=== Overwrite ===\n");
    test_overwrite_path();
    test_overwrite_nested_path();

    printf("\n=== Multi-Document ===\n");
    test_multi_doc();

    printf("\n=== Edge Cases ===\n");
    test_blank_lines();
    test_large_string_value();
    test_special_chars();
    test_negative_numbers();
    test_extra_spaces();
    test_crlf();
    test_trailing_data();

    printf("\n=== Large Payload ===\n");
    test_roundtrip_json();
    test_large_json_roundtrip();

    printf("\n=== Connection Management ===\n");
    test_reconnect();
    test_set_across_connections();

    if (g_server_pid > 0) stop_server();

    printf("\n=== Results ===\n");
    printf("Total tests: %d, Passed: %d, Failed: %d\n", g_tests, g_tests - g_failures, g_failures);

    return g_failures > 0 ? 1 : 0;
}

#include <cstdio>
#include <cstring>
#include <cmath>
#include <cstdarg>
#include <chrono>
#include <vector>
#include <string>
#include <algorithm>
#include <random>
#include <thread>
#include <atomic>

#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <arpa/inet.h>

#if defined(USE_STD)
  #include "zerodb/stl/all.hpp"
  using namespace zerodb::stl;
  static const char *BACKEND_NAME = "STD";
#elif defined(REDIS_BENCH) || defined(DRAGONFLY_BENCH)
  #include "/tmp/redis-7.2.0/deps/hiredis/hiredis.h"
  #if defined(REDIS_BENCH)
    static const char *BACKEND_NAME = "REDISJSON";
    #define REDIS_PORT 6379
  #else
    static const char *BACKEND_NAME = "DRAGONFLY";
    #define REDIS_PORT 6381
  #endif
#elif defined(ZERODB_SERVER_BENCH)
  static const char *BACKEND_NAME = "ZERODB_SERVER";
#else
  #include "zerodb/custom/all.hpp"
  using namespace zerodb::custom;
  static const char *BACKEND_NAME = "CUSTOM";
#endif

using Clock = std::chrono::steady_clock;

struct Stats {
    std::vector<double> samples;
    void add(double v) { samples.push_back(v); }
    void report(const char *label, int count) {
        if (samples.empty()) { printf("  %-30s  no data\n", label); return; }
        std::sort(samples.begin(), samples.end());
        size_t n = samples.size();
        double p50  = samples[n * 50 / 100];
        double p99  = samples[(size_t)(n * 0.99)];
        double p999 = samples[(size_t)(n * 0.999)];
        double pmax = samples.back();
        double sum = 0;
        for (auto v : samples) sum += v;
        double mean = sum / n;
        printf("  %-30s  cnt=%7d  p50=%9.1f  p99=%9.1f  p99.9=%9.1f  max=%9.1f  mean=%9.1f  (ns)\n",
               label, count, p50, p99, p999, pmax, mean);
    }
};

static double now_ns() {
    return (double)std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
}

// Batch size for timing in-process ops. The macOS clock ticks at ~42ns, so
// ops faster than one tick would read as 0. Timing TIMER_BATCH ops together
// and dividing gives effective sub-tick resolution.
static constexpr int TIMER_BATCH = 16;

// ============================================================
// JSON payloads
// ============================================================

static const char *JSON_SMALL  = "{\"a\":1,\"b\":\"hello\",\"c\":true}";

static const char *JSON_MEDIUM =
    "{\"id\":42,\"name\":\"alice\",\"email\":\"alice@example.com\","
    "\"profile\":{\"age\":30,\"city\":\"NYC\",\"tags\":[\"dev\",\"ops\"]},"
    "\"meta\":{\"created\":\"2024-01-01\",\"score\":9.5}}";

static const char *JSON_LARGE = R"({
    "users": [
        {"id":1,"name":"Alice","roles":["admin","editor"],"address":{"city":"NYC","zip":10001}},
        {"id":2,"name":"Bob","roles":["viewer"],"address":{"city":"SF","zip":94102}},
        {"id":3,"name":"Carol","roles":["editor","viewer"],"address":{"city":"CHI","zip":60601}},
        {"id":4,"name":"Dave","roles":["admin"],"address":{"city":"NYC","zip":10002}},
        {"id":5,"name":"Eve","roles":["viewer","guest"],"address":{"city":"LA","zip":90001}}
    ],
    "config":{"version":2,"debug":false,"max_retries":3,"timeout_ms":5000},
    "stats":{"total":5,"avg_age":31.4,"tags":["alpha","beta","gamma"]}
})";

static const char *JSON_DEEP =
    "{\"l0\":{\"l1\":{\"l2\":{\"l3\":{\"l4\":{\"l5\":{\"l6\":{\"l7\":"
    "{\"l8\":{\"l9\":{\"l10\":{\"l11\":{\"l12\":{\"l13\":{\"l14\":"
    "{\"l15\":{\"l16\":{\"l17\":{\"l18\":{\"l19\":{\"l20\":"
    "{\"val\":1}}}}}}}}}}}}}}}}}}}}}}";

// ============================================================
// ZeroDB benchmarks
// ============================================================

#if !defined(REDIS_BENCH) && !defined(ZERODB_SERVER_BENCH) && !defined(DRAGONFLY_BENCH)

static void destroy_tree(JsonNode *node) {
    if (!node) return;
    if (node->type == JsonType::Object) {
        auto &p = std::get<Vector<JsonProperty>>(node->data);
        for (size_t i = 0; i < p.size(); i++) destroy_tree(p[i].value);
    } else if (node->type == JsonType::Array) {
        auto &e = std::get<Vector<JsonNode *>>(node->data);
        for (size_t i = 0; i < e.size(); i++) destroy_tree(e[i]);
    }
    node->~JsonNode();
    DefaultAllocator::deallocate(node);
}

static JsonNode *parse_one(const char *json) {
    return JsonParser<>::parse(json, std::strlen(json));
}

// ---- Parse Throughput ----
static void bench_parse() {
    printf("\n--- Parse Throughput ---\n");
    struct { const char *name; const char *json; } cases[] = {
        {"SMALL",  JSON_SMALL},
        {"MEDIUM", JSON_MEDIUM},
        {"LARGE",  JSON_LARGE},
        {"DEEP",   JSON_DEEP},
    };
    for (auto &c : cases) {
        size_t len = std::strlen(c.json);
        int repeat = (len < 200) ? 100000 : 20000;
        double start = now_ns();
        for (int i = 0; i < repeat; i++) {
            JsonNode *n = parse_one(c.json);
            if (!n) { printf("  PARSE ERROR on %s\n", c.name); break; }
            destroy_tree(n);
        }
        double elapsed = now_ns() - start;
        double mb = (double)len * repeat / 1e6;
        double mbps = mb / (elapsed / 1e9);
        printf("  %-10s  %7d x %6zu B = %8.2f MB  %8.1f ms  %8.1f MB/s\n",
               c.name, repeat, len, mb, elapsed / 1e6, mbps);
    }
}

// ---- Read Latency ----
static void bench_read() {
    printf("\n--- Read Latency (JSON.GET) ---\n");
    DocumentStore<> store;
    store.set_doc("d1", parse_one(JSON_MEDIUM));
    store.set_doc("d2", parse_one(JSON_LARGE));
    store.set_doc("d3", parse_one(JSON_DEEP));

    struct { const char *k; const char *p; const char *label; } cases[] = {
        {"d1", "a",                     "shallow int"},
        {"d1", "b",                     "shallow string"},
        {"d1", "profile.age",           "nested int (2 levels)"},
        {"d1", "profile.city",          "nested string (2 levels)"},
        {"d2", "config.version",        "nested in large (3 levels)"},
        {"d2", "users.0.name",          "array element (3 levels)"},
        {"d3", "l0.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20.val", "deep path (21 levels)"},
        {"d1", "nonexistent",           "miss"},
    };
    for (auto &c : cases) {
        Stats s;
        const int REP = 100000;
        for (int i = 0; i < 1000; i++) store.get(c.k, c.p); // warm
        for (int i = 0; i < REP / TIMER_BATCH; i++) {
            double t0 = now_ns();
            for (int j = 0; j < TIMER_BATCH; j++) store.get(c.k, c.p);
            s.add((now_ns() - t0) / TIMER_BATCH);
        }
        s.report(c.label, REP);
    }
}

// ---- Write Latency ----
static void bench_write() {
    for (int with_journal = 0; with_journal <= 1; with_journal++) {
        printf("\n--- Write Latency (JSON.SET, %s) ---\n", with_journal ? "with journal" : "no journal");
        JournalWriter journal;
        if (with_journal) {
            std::remove("/tmp/bench_journal.bin");
            journal.start("/tmp/bench_journal.bin");
        }

        DocumentStore<> store;
        int REP = 50000;

        // Shallow SET
        store.set_doc("w", parse_one("{}"));
        Stats s_shallow;
        for (int i = 0; i < REP / TIMER_BATCH; i++) {
            JsonNode *vals[TIMER_BATCH];
            for (int j = 0; j < TIMER_BATCH; j++) vals[j] = parse_one("42");
            double t0 = now_ns();
            for (int j = 0; j < TIMER_BATCH; j++) store.set("w", "x", vals[j]);
            s_shallow.add((now_ns() - t0) / TIMER_BATCH);
        }
        s_shallow.report("shallow set", REP);

        // Nested SET (auto-create intermediates on first call)
        store.set_doc("w", parse_one("{}"));
        Stats s_nested;
        for (int i = 0; i < REP / TIMER_BATCH; i++) {
            JsonNode *vals[TIMER_BATCH];
            for (int j = 0; j < TIMER_BATCH; j++) vals[j] = parse_one("\"deep\"");
            double t0 = now_ns();
            for (int j = 0; j < TIMER_BATCH; j++) store.set("w", "a.b.c.d.e", vals[j]);
            s_nested.add((now_ns() - t0) / TIMER_BATCH);
        }
        s_nested.report("nested set (5 levels, auto-create)", REP);

        if (with_journal) journal.stop();
        std::remove("/tmp/bench_journal.bin");
    }
}

// ---- Stress ----
static void bench_stress() {
    printf("\n--- Stress Test (mixed SET/GET/DEL, 5 threads) ---\n");

    const int OPS_PER_THREAD = 20000;
    const int THREADS = 5;

    std::atomic<long long> total_time{0};
    std::atomic<int> total_ops{0};

    auto worker = [&](int tid) {
        DocumentStore<> store;
        char key[32];
        std::sprintf(key, "doc:%d", tid);
        store.set_doc(key, parse_one("{}"));

        std::mt19937 rng{(unsigned int)(tid * 12345)};
        for (int i = 0; i < OPS_PER_THREAD / TIMER_BATCH; i++) {
            double t0 = now_ns();
            for (int j = 0; j < TIMER_BATCH; j++) {
                int op = rng() % 3;
                char path[32];
                std::sprintf(path, "p%d", (int)(rng() % 10));
                if (op == 0) {
                    JsonNode *v = parse_one("1");
                    store.set(key, path, v);
                } else if (op == 1) {
                    store.get(key, path);
                } else {
                    store.del(key, path);
                }
            }
            total_time.fetch_add((long long)((now_ns() - t0) / TIMER_BATCH));
        }
        total_ops += OPS_PER_THREAD;
    };

    std::vector<std::thread> threads;
    double t0 = now_ns();
    for (int i = 0; i < THREADS; i++) threads.emplace_back(worker, i);
    for (auto &t : threads) t.join();
    double elapsed_ns = now_ns() - t0;

    double avg = (double)total_time.load() / total_ops.load();
    printf("  %d threads x %d ops = %d total  %.2f ms wall  %.0f ns avg\n",
           THREADS, OPS_PER_THREAD, total_ops.load(), elapsed_ns / 1e6, avg);
}

#endif // !REDIS_BENCH && !ZERODB_SERVER_BENCH && !DRAGONFLY_BENCH

// ============================================================
// ZeroDB Server helpers (plain TCP, text protocol, raw I/O)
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

struct ZeroDBConn {
    int fd;
    ReadBuf rbuf;

    static ZeroDBConn connect(const char *host, int port) {
        ZeroDBConn c;
        c.fd = socket(AF_INET, SOCK_STREAM, 0);
        if (c.fd < 0) { perror("socket"); exit(1); }
        int nodelay = 1;
        setsockopt(c.fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        inet_pton(AF_INET, host, &addr.sin_addr);
        if (::connect(c.fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            perror("connect"); exit(1);
        }
        c.rbuf.fd = c.fd;
        c.rbuf.pos = 0;
        c.rbuf.end = 0;
        return c;
    }

    bool send_cmd(const char *fmt, ...) {
        char buf[65536 + 256];
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        if (n < 0 || (size_t)n >= sizeof(buf)) return false;
        buf[n] = '\n';
        return write_all(fd, buf, (size_t)n + 1);
    }

    void recv_line(char *buf, size_t size) {
        if (!rbuf.read_line(buf, size)) buf[0] = '\0';
    }

    void close() {
        ::close(fd);
    }
};

// ============================================================
// Main
// ============================================================

int main() {
    printf("=== ZeroDB Benchmark: %s ===\n", BACKEND_NAME);

#if !defined(REDIS_BENCH) && !defined(DRAGONFLY_BENCH)
  #ifdef ZERODB_SERVER_BENCH
    int SERVER_PORT = 6380;
    #ifdef ZDB_PORT
      SERVER_PORT = ZDB_PORT;
    #endif
    printf("\n--- Connecting to ZeroDB server at 127.0.0.1:%d ---\n", SERVER_PORT);
    ZeroDBConn zdb = ZeroDBConn::connect("127.0.0.1", SERVER_PORT);
    printf("  Connected\n");

    char resp[65536];
    // Verify ping
    zdb.send_cmd("PING");
    zdb.recv_line(resp, sizeof(resp));
    if (strcmp(resp, "PONG") != 0) { printf("  PING failed: %s\n", resp); return 1; }

    // Setup: populate documents
    zdb.send_cmd("JSON.SET d1 $ %s", JSON_MEDIUM);
    zdb.recv_line(resp, sizeof(resp));

    zdb.send_cmd("JSON.SET d2 $ %s", JSON_LARGE);
    zdb.recv_line(resp, sizeof(resp));

    zdb.send_cmd("JSON.SET d3 $ %s", JSON_DEEP);
    zdb.recv_line(resp, sizeof(resp));

    printf("\n--- Read Latency (JSON.GET via ZeroDB Server) ---\n");
    struct { const char *cmd; const char *label; } cases[] = {
        {"JSON.GET d1 $",           "root doc"},
        {"JSON.GET d1 a",           "shallow int"},
        {"JSON.GET d1 b",           "shallow string"},
        {"JSON.GET d1 profile.age", "nested int"},
        {"JSON.GET d1 profile.city","nested string"},
        {"JSON.GET d2 config.version", "nested in large"},
        {"JSON.GET d2 users.0.name",   "array element"},
        {"JSON.GET d2 users",          "array root"},
        {"JSON.GET d3 l0.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20.val", "deep path"},
        {"JSON.GET d1 nonexistent",     "miss"},
    };
    for (auto &tc : cases) {
        Stats s;
        int REP = 5000;
        for (int i = 0; i < 100; i++) { zdb.send_cmd(tc.cmd); zdb.recv_line(resp, sizeof(resp)); }
        for (int i = 0; i < REP; i++) {
            double t0 = now_ns();
            zdb.send_cmd(tc.cmd);
            zdb.recv_line(resp, sizeof(resp));
            s.add(now_ns() - t0);
        }
        s.report(tc.label, REP);
    }

    printf("\n--- Write Latency (JSON.SET via ZeroDB Server) ---\n");
    {
        Stats s;
        int REP = 5000;
        for (int i = 0; i < REP; i++) {
            double t0 = now_ns();
            zdb.send_cmd("JSON.SET w $ %s", "{\"x\":42}");
            zdb.recv_line(resp, sizeof(resp));
            s.add(now_ns() - t0);
        }
        s.report("JSON.SET (root document)", REP);
    }
    {
        Stats s;
        int REP = 5000;
        for (int i = 0; i < REP; i++) {
            double t0 = now_ns();
            zdb.send_cmd("JSON.SET w a.b.c %s", "\"deep\"");
            zdb.recv_line(resp, sizeof(resp));
            s.add(now_ns() - t0);
        }
        s.report("JSON.SET (nested path)", REP);
    }

    // Disconnect main connection so server can accept worker threads
    zdb.send_cmd("QUIT");
    zdb.close();

    printf("\n--- Stress Test via ZeroDB Server (5 threads) ---\n");
    {
        const int OPS = 20000;
        const int THREADS = 5;
        std::atomic<long long> total_time{0};
        std::atomic<int> total_ops{0};
        auto worker = [&](int tid) {
            ZeroDBConn c = ZeroDBConn::connect("127.0.0.1", SERVER_PORT);
            char resp[65536];
            std::mt19937 rng{(unsigned int)(tid * 12345)};
            char doc_key[32];
            std::sprintf(doc_key, "stress:%d", tid);
            c.send_cmd("JSON.SET %s $ %s", doc_key, "{}");
            c.recv_line(resp, sizeof(resp));
            for (int i = 0; i < OPS; i++) {
                int op = rng() % 3;
                char path[32];
                std::sprintf(path, "p%d", (int)(rng() % 10));
                double t0 = now_ns();
                if (op == 0) {
                    c.send_cmd("JSON.SET %s %s %s", doc_key, path, "1");
                    c.recv_line(resp, sizeof(resp));
                } else if (op == 1) {
                    c.send_cmd("JSON.GET %s %s", doc_key, path);
                    c.recv_line(resp, sizeof(resp));
                } else {
                    c.send_cmd("JSON.DEL %s %s", doc_key, path);
                    c.recv_line(resp, sizeof(resp));
                }
                total_time.fetch_add((long long)(now_ns() - t0));
            }
            c.send_cmd("QUIT");
            c.close();
            total_ops += OPS;
        };
        std::vector<std::thread> threads;
        double t0 = now_ns();
        for (int i = 0; i < THREADS; i++) threads.emplace_back(worker, i);
        for (auto &t : threads) t.join();
        double wall_ns = now_ns() - t0;
        double avg = (double)total_time.load() / total_ops.load();
        printf("  %d x %d = %d ops  %.2f ms wall  %.0f ns avg  %.0f ns/op wall\n",
               THREADS, OPS, total_ops.load(), wall_ns / 1e6, avg, wall_ns / total_ops.load());
    }

  #else   // plain library benchmark
    bench_parse();
    bench_read();
    bench_write();
    bench_stress();
  #endif
#else   // REDIS_BENCH or DRAGONFLY_BENCH
    #if defined(REDIS_BENCH)
      printf("\n--- Connecting to Redis at 127.0.0.1:%d ---\n", REDIS_PORT);
    #else
      printf("\n--- Connecting to Dragonfly at 127.0.0.1:%d ---\n", REDIS_PORT);
    #endif
    redisContext *ctx = redisConnect("127.0.0.1", REDIS_PORT);
    if (!ctx || ctx->err) {
        printf("  FAILED: %s\n", ctx ? ctx->errstr : "alloc");
        return 1;
    }
    printf("  Connected\n");

    // Flush and setup documents
    redisReply *r;
    r = (redisReply *)redisCommand(ctx, "FLUSHALL"); freeReplyObject(r);

    // Check if RedisJSON module is loaded
    bool has_json = false;
    r = (redisReply *)redisCommand(ctx, "JSON.SET d1 $ %s", JSON_MEDIUM);
    if (r && r->type != REDIS_REPLY_ERROR) has_json = true;
    freeReplyObject(r);

    if (!has_json) {
        // Fallback: basic string SET/GET (no JSON module). Just measure network RTT.
        printf("\n--- Network Round-Trip (Redis string SET/GET, no JSON module) ---\n");
        Stats s;
        int REP = 5000;
        for (int i = 0; i < REP; i++) {
            double t0 = now_ns();
            r = (redisReply *)redisCommand(ctx, "SET key:%d %s", i, "\"hello\"");
            s.add(now_ns() - t0);
            freeReplyObject(r);
        }
        s.report("SET string (network baseline)", REP);
    } else {
        // Initialize remaining documents
        r = (redisReply *)redisCommand(ctx, "JSON.SET d2 $ %s", JSON_LARGE);
        freeReplyObject(r);
        r = (redisReply *)redisCommand(ctx, "JSON.SET d3 $ %s", JSON_DEEP);
        freeReplyObject(r);

        printf("\n--- Read Latency (JSON.GET via RedisJSON) ---\n");
        struct { const char *cmd; const char *label; } cases[] = {
            {"JSON.GET d1 $",           "root doc"},
            {"JSON.GET d1 a",           "shallow int"},
            {"JSON.GET d1 b",           "shallow string"},
            {"JSON.GET d1 profile.age", "nested int"},
            {"JSON.GET d1 profile.city","nested string"},
            {"JSON.GET d2 config.version", "nested in large"},
            {"JSON.GET d2 users[0].name",  "array element"},
            {"JSON.GET d2 users",          "array root"},
            {"JSON.GET d3 l0.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20.val", "deep path"},
            {"JSON.GET d1 nonexistent",     "miss"},
        };
        for (auto &tc : cases) {
            Stats s;
            int REP = 5000;
            for (int i = 0; i < 100; i++) { r = (redisReply *)redisCommand(ctx, tc.cmd); freeReplyObject(r); }
            for (int i = 0; i < REP; i++) {
                double t0 = now_ns();
                r = (redisReply *)redisCommand(ctx, tc.cmd);
                s.add(now_ns() - t0);
                freeReplyObject(r);
            }
            s.report(tc.label, REP);
        }

        printf("\n--- Write Latency (JSON.SET via RedisJSON) ---\n");
        {
            Stats s;
            int REP = 5000;
            for (int i = 0; i < REP; i++) {
                double t0 = now_ns();
                r = (redisReply *)redisCommand(ctx, "JSON.SET w $ %s", "{\"x\":42}");
                s.add(now_ns() - t0);
                freeReplyObject(r);
            }
            s.report("JSON.SET (root document)", REP);
        }
        {
            Stats s;
            int REP = 5000;
            for (int i = 0; i < REP; i++) {
                double t0 = now_ns();
                r = (redisReply *)redisCommand(ctx, "JSON.SET w a.b.c %s", "\"deep\"");
                s.add(now_ns() - t0);
                freeReplyObject(r);
            }
            s.report("JSON.SET (nested path)", REP);
        }
    }

    printf("\n--- Stress Test via %s (5 threads) ---\n", BACKEND_NAME);
    {
        const int OPS = 20000;
        const int THREADS = 5;
        std::atomic<long long> total_time{0};
        std::atomic<int> total_ops{0};
        auto worker = [&](int tid) {
            redisContext *c = redisConnect("127.0.0.1", REDIS_PORT);
            std::mt19937 rng{(unsigned int)(tid * 12345)};
            char doc_key[32];
            std::sprintf(doc_key, "stress:%d", tid);
            redisReply *r;
            r = (redisReply *)redisCommand(c, "JSON.SET %s $ %s", doc_key, "{}"); freeReplyObject(r);
            for (int i = 0; i < OPS; i++) {
                int op = rng() % 3;
                char path[32];
                std::sprintf(path, "p%d", (int)(rng() % 10));
                double t0 = now_ns();
                if (op == 0) {
                    r = (redisReply *)redisCommand(c, "JSON.SET %s %s %s", doc_key, path, "1"); freeReplyObject(r);
                } else if (op == 1) {
                    r = (redisReply *)redisCommand(c, "JSON.GET %s %s", doc_key, path); freeReplyObject(r);
                } else {
                    r = (redisReply *)redisCommand(c, "JSON.DEL %s %s", doc_key, path); freeReplyObject(r);
                }
                total_time.fetch_add((long long)(now_ns() - t0));
            }
            redisFree(c);
            total_ops += OPS;
        };
        std::vector<std::thread> threads;
        double t0 = now_ns();
        for (int i = 0; i < THREADS; i++) threads.emplace_back(worker, i);
        for (auto &t : threads) t.join();
        double wall_ns = now_ns() - t0;
        double avg = (double)total_time.load() / total_ops.load();
        printf("  %d x %d = %d ops  %.2f ms wall  %.0f ns avg  %.0f ns/op wall\n",
               THREADS, OPS, total_ops.load(), wall_ns / 1e6, avg, wall_ns / total_ops.load());
    }

    r = (redisReply *)redisCommand(ctx, "FLUSHALL"); freeReplyObject(r);
    redisFree(ctx);
#endif

    printf("\n=== Benchmark Complete: %s ===\n", BACKEND_NAME);
    return 0;
}

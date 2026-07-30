#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <chrono>
#include <vector>
#include <algorithm>
#include <thread>
#include <atomic>
#include <random>

#include <sys/stat.h>
#include <unistd.h>

#include "custom/WalWriter.hpp"
#include "custom/JsonParser.hpp"

// SQLite amalgamation
#include "/tmp/sqlite-amalgamation-3450200/sqlite3.h"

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
               label, (int)n, p50, p99, p999, pmax, mean);
    }
};

static double now_ns() {
    return (double)std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
}

// JSON payloads (same as benchmark.cpp)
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
// ZDB Library (CUSTOM variant) — embedded, in-process
// ============================================================
static void bench_zdb_lib() {
    printf("\n--- ZDB Library (in-process CUSTOM variant) ---\n");
    DocumentStore<> store;
    store.set_doc("d1", JsonParser<>::parse(JSON_MEDIUM, strlen(JSON_MEDIUM)));
    store.set_doc("d2", JsonParser<>::parse(JSON_LARGE, strlen(JSON_LARGE)));
    store.set_doc("d3", JsonParser<>::parse(JSON_DEEP, strlen(JSON_DEEP)));

    struct { const char *k; const char *p; const char *label; } cases[] = {
        {"d1", "id",                    "shallow int"},
        {"d1", "profile.age",           "nested int"},
        {"d1", "profile.tags",          "nested array"},
        {"d2", "config.version",        "nested in large"},
        {"d2", "users.0.name",          "array element"},
        {"d3", "l0.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20.val", "deep path"},
    };
    for (auto &c : cases) {
        Stats s;
        int REP = 100000;
        for (int i = 0; i < 1000; i++) store.get(c.k, c.p);
        for (int i = 0; i < REP; i++) {
            double t0 = now_ns();
            store.get(c.k, c.p);
            s.add(now_ns() - t0);
        }
        s.report(c.label, REP);
    }
}

// ============================================================
// SQLite with JSON1
// ============================================================
static sqlite3 *g_db = nullptr;

static void sqlite_init() {
    unlink("/tmp/bench_embedded.db");
    sqlite3_open("/tmp/bench_embedded.db", &g_db);

    // Enable JSON1 extension (built-in since 3.38.0)
    sqlite3_exec(g_db, "CREATE TABLE IF NOT EXISTS docs (key TEXT PRIMARY KEY, val TEXT)", 0, 0, 0);
    sqlite3_exec(g_db, "PRAGMA synchronous=OFF", 0, 0, 0);
    sqlite3_exec(g_db, "PRAGMA journal_mode=OFF", 0, 0, 0);

    // Insert docs
    sqlite3_stmt *stmt;
    sqlite3_prepare_v2(g_db, "INSERT OR REPLACE INTO docs VALUES (?1, ?2)", -1, &stmt, 0);
    sqlite3_bind_text(stmt, 1, "d1", -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, JSON_MEDIUM, -1, SQLITE_STATIC);
    sqlite3_step(stmt);
    sqlite3_reset(stmt);
    sqlite3_bind_text(stmt, 1, "d2", -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, JSON_LARGE, -1, SQLITE_STATIC);
    sqlite3_step(stmt);
    sqlite3_reset(stmt);
    sqlite3_bind_text(stmt, 1, "d3", -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, JSON_DEEP, -1, SQLITE_STATIC);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

static const char *sqlite_path(const char *zdb_path) {
    // Convert ZDB bare paths to SQLite JSON paths
    // ZDB: "config.version" → SQLite: "$.config.version"
    // ZDB: "users.0.name" → SQLite: "$.users[0].name"
    static char buf[4096];
    buf[0] = '$';
    buf[1] = '.';
    size_t pos = 2;
    for (const char *p = zdb_path; *p && pos < sizeof(buf) - 2; p++) {
        if (*p == '.') {
            // Check if next char is digit (array index)
            if (*(p+1) >= '0' && *(p+1) <= '9') {
                buf[pos++] = '[';
                p++;
                while (*p >= '0' && *p <= '9' && pos < sizeof(buf) - 2) {
                    buf[pos++] = *p++;
                }
                buf[pos++] = ']';
                if (*p == '.') continue;
                if (*p) { p--; continue; }
                break;
            }
        }
        buf[pos++] = *p;
    }
    buf[pos] = '\0';
    return buf;
}

static void bench_sqlite() {
    printf("\n--- SQLite with JSON1 ---\n");
    sqlite_init();

    struct { const char *key; const char *path; const char *label; } cases[] = {
        {"d1", "id",              "shallow int"},
        {"d1", "profile.age",     "nested int"},
        {"d1", "profile.tags",    "nested array"},
        {"d2", "config.version",  "nested in large"},
        {"d2", "users.0.name",    "array element"},
        {"d3", "l0.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20.val", "deep path"},
    };
    int REP = 10000;
    for (auto &c : cases) {
        Stats s;
        const char *spath = sqlite_path(c.path);
        char sql[4096];
        snprintf(sql, sizeof(sql),
            "SELECT json_extract(val, '%s') FROM docs WHERE key = ?1", spath);
        sqlite3_stmt *stmt;
        sqlite3_prepare_v2(g_db, sql, -1, &stmt, 0);
        // Warmup — bind + step + extract string + reset
        for (int i = 0; i < 100; i++) {
            sqlite3_bind_text(stmt, 1, c.key, -1, SQLITE_STATIC);
            sqlite3_step(stmt);
            const unsigned char *t = sqlite3_column_text(stmt, 0);
            std::string r(t ? (const char *)t : "");
            (void)r;
            sqlite3_reset(stmt);
        }
        // Measure — bind + step + extract string + reset
        for (int i = 0; i < REP; i++) {
            double t0 = now_ns();
            sqlite3_bind_text(stmt, 1, c.key, -1, SQLITE_STATIC);
            sqlite3_step(stmt);
            const unsigned char *t = sqlite3_column_text(stmt, 0);
            std::string r(t ? (const char *)t : "");
            (void)r;
            sqlite3_reset(stmt);
            s.add(now_ns() - t0);
        }
        sqlite3_finalize(stmt);
        s.report(c.label, REP);
    }
    sqlite3_close(g_db);
    unlink("/tmp/bench_embedded.db");
}

// ============================================================
// Stress Test — ZDB lib (independent stores per thread)
// ============================================================
static void stress_zdb_independent() {
    printf("\n--- ZDB Stress (independent stores, 5 threads) ---\n");
    const int OPS = 20000;
    const int THREADS = 5;
    std::atomic<long long> total_time{0};
    std::atomic<int> total_ops{0};
    auto worker = [&](int tid) {
        DocumentStore<> store;
        char key[32];
        std::sprintf(key, "doc:%d", tid);
        store.set_doc(key, JsonParser<>::parse("{}", 2));
        std::mt19937 rng{(unsigned int)(tid * 12345)};
        for (int i = 0; i < OPS; i++) {
            int op = rng() % 3;
            char path[32];
            std::sprintf(path, "p%d", (int)(rng() % 10));
            double t0 = now_ns();
            if (op == 0) {
                JsonNode *v = JsonParser<>::parse("1", 1);
                store.set(key, path, v);
            } else if (op == 1) {
                store.get(key, path);
            } else {
                store.del(key, path);
            }
            total_time.fetch_add((long long)(now_ns() - t0));
        }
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

// ============================================================
// Stress Test — SQLite (independent DB files per thread)
// ============================================================
static void stress_sqlite_independent() {
    printf("\n--- SQLite Stress (independent DBs, 5 threads) ---\n");
    const int OPS = 20000;
    const int THREADS = 5;
    std::atomic<long long> total_time{0};
    std::atomic<int> total_ops{0};
    auto worker = [&](int tid) {
        char dbpath[64];
        std::sprintf(dbpath, "/tmp/bench_stress_%d.db", tid);
        unlink(dbpath);
        sqlite3 *db;
        sqlite3_open(dbpath, &db);
        sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS docs (key TEXT PRIMARY KEY, val TEXT)", 0, 0, 0);
        sqlite3_exec(db, "PRAGMA synchronous=OFF", 0, 0, 0);
        sqlite3_exec(db, "PRAGMA journal_mode=OFF", 0, 0, 0);
        // Pre-insert a doc
        sqlite3_exec(db, "INSERT OR REPLACE INTO docs VALUES ('doc', '{}')", 0, 0, 0);
        std::mt19937 rng{(unsigned int)(tid * 54321)};
        char sql_set[256], sql_get[256], sql_del[256];
        std::sprintf(sql_get, "SELECT val FROM docs WHERE key = 'doc'");
        // Prepare statements once per thread
        sqlite3_stmt *s_get, *s_del;
        sqlite3_prepare_v2(db, sql_get, -1, &s_get, 0);
        // For SET: JSON_SET with various paths — use a simple SET approach
        sqlite3_stmt *s_set;
        sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO docs VALUES ('doc', ?1)", -1, &s_set, 0);
        for (int i = 0; i < OPS; i++) {
            int op = rng() % 3;
            double t0 = now_ns();
            if (op == 0) {
                // SET: just overwrite the whole doc with a small JSON
                char val[64];
                int p = (int)(rng() % 10);
                std::sprintf(val, "{\"p%d\":1}", p);
                sqlite3_bind_text(s_set, 1, val, -1, SQLITE_STATIC);
                sqlite3_step(s_set);
                sqlite3_reset(s_set);
            } else if (op == 1) {
                // GET
                sqlite3_step(s_get);
                (void)sqlite3_column_text(s_get, 0);
                sqlite3_reset(s_get);
            } else {
                // DEL: delete the whole doc
                sqlite3_exec(db, "DELETE FROM docs WHERE key = 'doc'", 0, 0, 0);
                // Re-insert so next ops have something to read
                sqlite3_exec(db, "INSERT OR REPLACE INTO docs VALUES ('doc', '{}')", 0, 0, 0);
            }
            total_time.fetch_add((long long)(now_ns() - t0));
        }
        sqlite3_finalize(s_get);
        sqlite3_finalize(s_set);
        sqlite3_close(db);
        unlink(dbpath);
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

int main() {
    printf("=== Embedded Database JSON Benchmarks ===\n");
    bench_zdb_lib();
    bench_sqlite();
    stress_zdb_independent();
    stress_sqlite_independent();
    printf("\n=== Complete ===\n");
    return 0;
}

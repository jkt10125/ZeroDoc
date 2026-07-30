#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <thread>
#include <vector>
#include <atomic>
#include <random>
#include <chrono>
#include <algorithm>

double now_ns() {
    auto t = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(t.time_since_epoch()).count();
}

struct RESPConn {
    int fd = -1;
    char buf[1048576];
    int pos = 0, len = 0;

    static RESPConn connect(const char* host, int port) {
        RESPConn c;
        c.fd = socket(AF_INET, SOCK_STREAM, 0);
        if (c.fd < 0) { perror("socket"); exit(1); }
        int one = 1;
        setsockopt(c.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr(host);
        addr.sin_port = htons(port);
        if (::connect(c.fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
            perror("connect"); ::close(c.fd); exit(1);
        }
        return c;
    }

    void send_cmd(int argc, const char** argv) {
        char buf2[1048576];
        int p = 0;
        p += snprintf(buf2 + p, sizeof(buf2) - p, "*%d\r\n", argc);
        for (int i = 0; i < argc; i++) {
            int l = strlen(argv[i]);
            p += snprintf(buf2 + p, sizeof(buf2) - p, "$%d\r\n%s\r\n", l, argv[i]);
        }
        int r = ::write(fd, buf2, p);
        (void)r;
    }

    // Fill buffer if needed
    bool fill() {
        if (pos >= len) {
            pos = 0;
            len = ::read(fd, buf, sizeof(buf));
            if (len <= 0) return false;
        }
        return true;
    }

    // Skip one RESP response
    bool skip_response() {
        if (!fill()) return false;
        char c = buf[pos];
        if (c == '+' || c == '-' || c == ':') {
            while (pos < len && buf[pos] != '\n') pos++;
            if (pos < len) pos++;
            return true;
        }
        if (c == '$') {
            pos++;
            int blen = 0;
            while (pos < len && buf[pos] != '\r') { blen = blen * 10 + (buf[pos] - '0'); pos++; }
            if (pos + 1 >= len) return false;
            pos += 2;
            if (blen >= 0) {
                if (pos + blen + 2 > len) return false;
                pos += blen + 2;
            }
            return true;
        }
        if (c == '*') {
            pos++;
            int arrlen = 0;
            while (pos < len && buf[pos] != '\r') { arrlen = arrlen * 10 + (buf[pos] - '0'); pos++; }
            if (pos + 1 >= len) return false;
            pos += 2;
            for (int i = 0; i < arrlen; i++) if (!skip_response()) return false;
            return true;
        }
        return false;
    }

    void close() { if (fd >= 0) { ::close(fd); fd = -1; } }
};

// Quick inline benchmark
void benchmark_backend(const char* label, const char* host, int port) {
    printf("\n=== %s ===\n", label);

    RESPConn c = RESPConn::connect(host, port);

    // Test connection
    const char* ping[] = {"PING"};
    c.send_cmd(1, ping);
    c.skip_response();
    printf("  Connected\n");

    // Set up test documents
    const char* args1[] = {"JSON.SET", "d1", "$", "{\"name\":\"test\",\"age\":30,\"items\":[1,2,3],\"nested\":{\"x\":10,\"y\":20},\"large\":{\"a\":1,\"b\":2,\"c\":[3,4,5],\"d\":{\"e\":6,\"f\":7,\"g\":[8,9]}},\"deep\":{\"l1\":{\"l2\":{\"l3\":{\"l4\":{\"l5\":{\"l6\":{\"l7\":{\"l8\":{\"l9\":{\"l10\":{\"l11\":{\"l12\":{\"l13\":{\"l14\":{\"l15\":{\"l16\":{\"l17\":{\"l18\":{\"l19\":{\"l20\":\"bottom\"}}}}}}}}}}}}}}}}}}}}}}"};
    const char* args2[] = {"JSON.SET", "d2", "$", "{\"users\":[{\"name\":\"alice\",\"scores\":[90,85,95]},{\"name\":\"bob\",\"scores\":[70,80,75]}]}"};
    c.send_cmd(4, args1); c.skip_response();
    c.send_cmd(4, args2); c.skip_response();

    const int READS = 5000;
    struct ReadTest { const char* key; const char* path; const char* label; };
    ReadTest tests[] = {
        {"d1", "$", "root doc"},
        {"d1", "$.age", "shallow int"},
        {"d1", "$.name", "shallow string"},
        {"d1", "$.nested.x", "nested int"},
        {"d1", "$.nested.y", "nested string"},
        {"d1", "$.large.d.e", "nested in large"},
        {"d1", "$.items[0]", "array element"},
        {"d2", "$", "array root"},
        {"d1", "$.deep.l1.l2.l3.l4.l5.l6.l7.l8.l9.l10.l11.l12.l13.l14.l15.l16.l17.l18.l19.l20", "deep path"},
        {"d1", "$.nonexistent", "miss"},
    };
    int ntests = sizeof(tests) / sizeof(tests[0]);

    printf("\n--- Read Latency (JSON.GET) ---\n");
    for (int t = 0; t < ntests; t++) {
        std::vector<double> latencies;
        latencies.reserve(READS);
        const char* args[] = {"JSON.GET", tests[t].key, tests[t].path};
        for (int i = 0; i < READS; i++) {
            double t0 = now_ns();
            c.send_cmd(3, args);
            c.skip_response();
            latencies.push_back(now_ns() - t0);
        }
        std::sort(latencies.begin(), latencies.end());
        double p50 = latencies[(int)(READS * 0.50)];
        double p99 = latencies[(int)(READS * 0.99)];
        double p999 = latencies[(int)(READS * 0.999)];
        double maxv = latencies.back();
        double sum = 0; for (auto v : latencies) sum += v;
        double mean = sum / READS;
        printf("  %-30s cnt=%7d  p50=%10.1f  p99=%10.1f  p99.9=%10.1f  max=%10.1f  mean=%10.1f  (ns)\n",
               tests[t].label, READS, p50, p99, p999, maxv, mean);
    }

    // Write benchmark
    const int WRITES = 5000;
    printf("\n--- Write Latency (JSON.SET) ---\n");
    const char* wkey = "d1";
    for (int pass = 0; pass < 2; pass++) {
        const char* wpath = (pass == 0) ? "$" : "$.nested";
        const char* wlabel = (pass == 0) ? "JSON.SET (root document)" : "JSON.SET (nested path)";
        const char* wval = (pass == 0) ? "{\"a\":1}" : "{\"x\":100}";
        std::vector<double> latencies;
        latencies.reserve(WRITES);
        const char* args[] = {"JSON.SET", wkey, wpath, wval};
        for (int i = 0; i < WRITES; i++) {
            double t0 = now_ns();
            c.send_cmd(4, args);
            c.skip_response();
            latencies.push_back(now_ns() - t0);
        }
        std::sort(latencies.begin(), latencies.end());
        double p50 = latencies[(int)(WRITES * 0.50)];
        double p99 = latencies[(int)(WRITES * 0.99)];
        double p999 = latencies[(int)(WRITES * 0.999)];
        double maxv = latencies.back();
        double sum = 0; for (auto v : latencies) sum += v;
        double mean = sum / WRITES;
        printf("  %-30s cnt=%7d  p50=%10.1f  p99=%10.1f  p99.9=%10.1f  max=%10.1f  mean=%10.1f  (ns)\n",
               wlabel, WRITES, p50, p99, p999, maxv, mean);
    }

    // Close connection
    const char* quit[] = {"QUIT"};
    c.send_cmd(1, quit);
    c.close();
}

int main() {
    benchmark_backend("Redis (RedisJSON) at 127.0.0.1:6379", "127.0.0.1", 6379);
    benchmark_backend("Dragonfly at 127.0.0.1:6381", "127.0.0.1", 6381);
    return 0;
}

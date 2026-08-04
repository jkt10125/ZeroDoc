#include <thread>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

ZERODB_CORE_BEGIN

class JournalWriter
{
public:
    JournalWriter() = default;
    ~JournalWriter() { stop(); }

    bool start(const char *path)
    {
        m_path = path;
        // If the file already exists (e.g. after a restart), seed the size so
        // the first flush doesn't append a redundant second header. A second
        // header would desync recover() and silently drop the previous run's
        // records. An empty/absent file keeps m_file_size == 0 so a header is
        // written on the first flush.
        m_flush_error.store(false, std::memory_order_release);
        seed_file_size();
        m_running.store(true, std::memory_order_release);
        m_thread = std::thread(&JournalWriter::flush_loop, this);
        return true;
    }

    void stop()
    {
        m_running.store(false, std::memory_order_release);
        if (m_thread.joinable())
        {
            m_thread.join();
        }
        flush_all();
    }

    JournalRingBuffer<4096> &buffer() { return m_buffer; }

    // True if the most recent flush attempt failed (disk full, I/O error).
    // Sticky until a flush succeeds again. Writes are rejected while set.
    bool flush_failed() const
    {
        return m_flush_error.load(std::memory_order_acquire);
    }

    // Checkpoint the store. Drains the active log, writes a durable snapshot
    // that covers it, then seals the active log into an archived segment
    // (store.log.<seq>) and starts a fresh active log. Returns the new segment
    // sequence number, or -1 if no snapshot could be written (in which case the
    // Journal keeps appending to the same active log and nothing was rotated).
    //
    // Must be called while no entries are being pushed; the single-threaded
    // server invokes it between command batches.
    int checkpoint(const char *dir, DocumentStore<> &store)
    {
        stop(); // join the flush thread; flush_all drains the ring into the active log

        uint32_t next_seq = max_sealed_seq(dir);
        if (next_seq == (uint32_t)-1) next_seq = 0;
        else next_seq++;

        if (!write_snapshot(dir, store, next_seq))
        {
            begin_writing();
            return -1;
        }

        String<> active = make_path(dir, "store.log");
        String<> sealed = make_path(dir, segment_name(next_seq).c_str());
        std::remove(sealed.c_str()); // stale leftover from a crashed checkpoint
        if (std::rename(active.c_str(), sealed.c_str()) != 0 && errno != ENOENT)
        {
            begin_writing();
            return -1;
        }

        begin_writing();
        return (int)next_seq;
    }

    // ---- Static recovery / snapshot API ----

    // Durable full-state snapshot of `store`. Format:
    //   magic(4) version(=2)(2) last_sealed_seq(4) doc_count(4)
    //   { key_len(2) key  json_len(4) json }*  (doc_count times)
    // Written to store.snap.tmp, fsynced, then atomically renamed to
    // store.snap and the directory fsynced.
    static bool write_snapshot(const char *dir, DocumentStore<> &store, uint32_t last_sealed_seq)
    {
        String<> tmp = make_path(dir, "store.snap.tmp");
        String<> dst = make_path(dir, "store.snap");
        FILE *f = std::fopen(tmp.c_str(), "wb");
        if (!f) return false;

        bool ok = true;
        if (!write_u32(f, 0x5A455230u)) ok = false;
        if (!write_u16(f, 2)) ok = false;
        if (!write_u32(f, last_sealed_seq)) ok = false;
        if (!write_u32(f, (uint32_t)store.doc_count())) ok = false;
        if (ok)
        {
            store.for_each_doc([&](const char *key, size_t key_len, const char *json, size_t json_len) {
                if (!ok) return;
                if (key_len > 0xFFFF || json_len > 0xFFFFFFFF) { ok = false; return; }
                uint16_t kl = (uint16_t)key_len;
                uint32_t jl = (uint32_t)json_len;
                if (!write_u16(f, kl)) { ok = false; return; }
                if (key_len && std::fwrite(key, 1, key_len, f) != key_len) { ok = false; return; }
                if (!write_u32(f, jl)) { ok = false; return; }
                if (json_len && std::fwrite(json, 1, json_len, f) != json_len) { ok = false; return; }
            });
        }
        std::fflush(f);
        if (ok && ::fsync(fileno(f)) != 0) ok = false;
        std::fclose(f);
        if (!ok) { std::remove(tmp.c_str()); return false; }
        if (std::rename(tmp.c_str(), dst.c_str()) != 0) return false;
        fsync_dir(dir);
        return true;
    }

    // Load store.snap into `store` (overwriting keys). Returns false if no
    // valid snapshot exists; `last_sealed_seq` is only meaningful when true.
    // On a truncated snapshot the partially-loaded keys are harmless: the
    // caller falls back to full log replay, which overwrites them.
    static bool load_snapshot(const char *dir, DocumentStore<> &store, uint32_t &last_sealed_seq)
    {
        String<> path = make_path(dir, "store.snap");
        FILE *f = std::fopen(path.c_str(), "rb");
        if (!f) return false;

        uint32_t magic;
        uint16_t version;
        uint32_t count;
        if (!read_u32(f, magic) || magic != 0x5A455230u ||
            !read_u16(f, version) || version != 2 ||
            !read_u32(f, last_sealed_seq) ||
            !read_u32(f, count))
        {
            std::fclose(f);
            return false;
        }

        for (uint32_t i = 0; i < count; i++)
        {
            uint16_t kl;
            uint32_t jl;
            if (!read_u16(f, kl)) break;
            char *key = (char *)std::malloc(kl ? kl : 1);
            if (kl && std::fread(key, 1, kl, f) != kl)
            {
                std::free(key);
                std::fclose(f);
                return false;
            }
            if (!read_u32(f, jl))
            {
                std::free(key);
                std::fclose(f);
                return false;
            }
            char *json = (char *)std::malloc(jl ? jl : 1);
            if (!json || (jl && std::fread(json, 1, jl, f) != jl))
            {
                std::free(key);
                std::free(json);
                std::fclose(f);
                return false;
            }
            JsonNode *node = JsonParser<>::parse(json, jl);
            if (node) store.set_doc(key, node);
            std::free(key);
            std::free(json);
        }

        std::fclose(f);
        return true;
    }

    // Recover a whole data directory. Loads the snapshot (if any), then
    // replays sealed segments newer than the snapshot (defensive; in steady
    // state none exist because a checkpoint only seals segments it already
    // captured), then the active log tail. With no snapshot this is a full
    // replay of every segment plus the active log -- the classic version-1
    // behavior -- so a directory written by a pre-snapshot server still
    // recovers correctly.
    static void recover_from_dir(const char *dir, DocumentStore<> &store)
    {
        uint32_t snap_seq = 0;
        bool have_snap = load_snapshot(dir, store, snap_seq);
        uint32_t s = have_snap ? snap_seq + 1 : 0;
        for (;; s++)
        {
            String<> path = make_path(dir, segment_name(s).c_str());
            if (!file_exists(path.c_str())) break;
            replay_file(path.c_str(), store);
        }
        String<> active = make_path(dir, "store.log");
        replay_file(active.c_str(), store);
    }

    // Recover a single version-1 log file (backward compatible).
    static void recover(const char *path, DocumentStore<> &store)
    {
        replay_file(path, store);
    }

private:
    void flush_loop()
    {
        while (m_running.load(std::memory_order_acquire))
        {
            flush_all();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    void flush_all()
    {
        if (m_buffer.is_empty()) return;

        FILE *f = std::fopen(m_path.c_str(), "ab");
        if (!f)
        {
            m_flush_error.store(true, std::memory_order_release);
            return;
        }

        bool ok = true;
        if (m_file_size == 0)
        {
            uint32_t magic = 0x5A455230;
            uint16_t version = 1;
            ok = std::fwrite(&magic, sizeof(magic), 1, f) == 1 &&
                 std::fwrite(&version, sizeof(version), 1, f) == 1;
            if (ok) m_file_size += sizeof(magic) + sizeof(version);
        }

        JournalEntry entry;
        while (ok && m_buffer.try_pop(entry))
        {
            uint8_t op = static_cast<uint8_t>(entry.op);
            uint16_t key_len = static_cast<uint16_t>(entry.key.size());
            uint16_t path_len = static_cast<uint16_t>(entry.path.size());
            uint32_t value_len = static_cast<uint32_t>(entry.value.size());

            size_t expect = 1 + sizeof(key_len) + key_len +
                            sizeof(path_len) + path_len +
                            sizeof(value_len) + value_len;
            size_t written = std::fwrite(&op, 1, 1, f);
            written += std::fwrite(&key_len, sizeof(key_len), 1, f) * sizeof(key_len);
            written += std::fwrite(entry.key.c_str(), 1, key_len, f);
            written += std::fwrite(&path_len, sizeof(path_len), 1, f) * sizeof(path_len);
            written += std::fwrite(entry.path.c_str(), 1, path_len, f);
            written += std::fwrite(&value_len, sizeof(value_len), 1, f) * sizeof(value_len);
            written += std::fwrite(entry.value.c_str(), 1, value_len, f);

            if (written != expect)
            {
                // Put the failed entry back so nothing is silently dropped;
                // it is retried (or retained) once the disk recovers.
                m_buffer.try_push(std::move(entry));
                ok = false;
                break;
            }

            m_file_size += expect;
        }

        if (std::fflush(f) != 0) ok = false;
        if (!ok)
        {
            // Discard any partial header/record written past the last good
            // offset so recovery never replays a truncated record.
            ::ftruncate(fileno(f), (off_t)m_file_size);
            m_flush_error.store(true, std::memory_order_release);
        }
        else
        {
            m_flush_error.store(false, std::memory_order_release);
        }
        std::fclose(f);
    }

    void seed_file_size()
    {
        m_file_size = 0;
        FILE *probe = std::fopen(m_path.c_str(), "rb");
        if (probe)
        {
            std::fseek(probe, 0, SEEK_END);
            long size = std::ftell(probe);
            if (size > 0) m_file_size = (size_t)size;
            std::fclose(probe);
        }
    }

    // Spawn a fresh flush thread (used to resume after checkpoint).
    void begin_writing()
    {
        seed_file_size();
        m_running.store(true, std::memory_order_release);
        m_thread = std::thread(&JournalWriter::flush_loop, this);
    }

    // ---- Record replay ----

    static void replay_file(const char *path, DocumentStore<> &store)
    {
        FILE *f = std::fopen(path, "rb");
        if (!f) return;

        uint32_t magic;
        uint16_t version;
        if (std::fread(&magic, sizeof(magic), 1, f) != 1) { std::fclose(f); return; }
        if (std::fread(&version, sizeof(version), 1, f) != 1) { std::fclose(f); return; }
        replay_records(f, store);
        std::fclose(f);
    }

    static void replay_records(FILE *f, DocumentStore<> &store)
    {
        while (true)
        {
            uint8_t op;
            if (std::fread(&op, 1, 1, f) != 1) break;

            uint16_t key_len;
            uint16_t path_len;
            uint32_t value_len;

            if (std::fread(&key_len, sizeof(key_len), 1, f) != 1) break;
            String<> key;
            for (uint16_t i = 0; i < key_len; i++)
            {
                char c;
                if (std::fread(&c, 1, 1, f) != 1) return;
                key.push_back(c);
            }

            if (std::fread(&path_len, sizeof(path_len), 1, f) != 1) break;
            String<> path;
            for (uint16_t i = 0; i < path_len; i++)
            {
                char c;
                if (std::fread(&c, 1, 1, f) != 1) return;
                path.push_back(c);
            }

            if (std::fread(&value_len, sizeof(value_len), 1, f) != 1) break;
            String<> value;
            for (uint32_t i = 0; i < value_len; i++)
            {
                char c;
                if (std::fread(&c, 1, 1, f) != 1) return;
                value.push_back(c);
            }

            if (op == static_cast<uint8_t>(OpCode::SET))
            {
                JsonNode *val = JsonParser<>::parse(value.c_str(), value.size());
                if (!val) continue;
                if (path.size() == 0)
                {
                    store.set_doc(key.c_str(), val);
                }
                else
                {
                    if (!store.get_doc(key.c_str()))
                    {
                        JsonNode *empty = JsonParser<>::parse("{}", 2);
                        store.set_doc(key.c_str(), empty);
                    }
                    store.set(key.c_str(), path.c_str(), val);
                }
            }
            else if (op == static_cast<uint8_t>(OpCode::DEL))
            {
                store.del(key.c_str(), path.c_str());
            }
        }
    }

    // ---- File helpers ----

    static String<> make_path(const char *dir, const char *name)
    {
        String<> p;
        for (const char *c = dir; *c; c++) p.push_back(*c);
        p.push_back('/');
        for (const char *c = name; *c; c++) p.push_back(*c);
        return p;
    }

    static String<> segment_name(uint32_t seq)
    {
        char tmp[32];
        int n = std::snprintf(tmp, sizeof(tmp), "store.log.%u", seq);
        String<> s;
        for (int i = 0; i < n; i++) s.push_back(tmp[i]);
        return s;
    }

    static bool file_exists(const char *path)
    {
        FILE *f = std::fopen(path, "rb");
        if (!f) return false;
        std::fclose(f);
        return true;
    }

    static bool write_u16(FILE *f, uint16_t v)
    {
        return std::fwrite(&v, sizeof(v), 1, f) == 1;
    }

    static bool write_u32(FILE *f, uint32_t v)
    {
        return std::fwrite(&v, sizeof(v), 1, f) == 1;
    }

    static bool read_u16(FILE *f, uint16_t &v)
    {
        return std::fread(&v, sizeof(v), 1, f) == 1;
    }

    static bool read_u32(FILE *f, uint32_t &v)
    {
        return std::fread(&v, sizeof(v), 1, f) == 1;
    }

    static void fsync_dir(const char *dir)
    {
        int fd = ::open(dir, O_RDONLY | O_DIRECTORY);
        if (fd >= 0)
        {
            ::fsync(fd);
            ::close(fd);
        }
    }

    // Highest sequence number among store.log.<seq> segments, or (uint32_t)-1
    // if there are none.
    static uint32_t max_sealed_seq(const char *dir)
    {
        const char *prefix = "store.log.";
        const size_t plen = 10;
        uint32_t best = 0;
        bool found = false;
        DIR *d = ::opendir(dir);
        if (!d) return (uint32_t)-1;
        struct dirent *ent;
        while ((ent = ::readdir(d)) != nullptr)
        {
            if (std::strncmp(ent->d_name, prefix, plen) != 0) continue;
            bool numeric = ent->d_name[plen] != '\0';
            for (const char *q = ent->d_name + plen; numeric && *q; q++)
                if (*q < '0' || *q > '9') numeric = false;
            if (!numeric) continue;
            unsigned long v = std::strtoul(ent->d_name + plen, nullptr, 10);
            if (!found || v > best) { best = (uint32_t)v; found = true; }
        }
        ::closedir(d);
        return found ? best : (uint32_t)-1;
    }

    JournalRingBuffer<4096> m_buffer;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_flush_error{false};
    String<> m_path;
    size_t m_file_size = 0;
};

ZERODB_CORE_END

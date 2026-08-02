#include <thread>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>

ZERODB_CORE_BEGIN

class WalWriter
{
public:
    WalWriter() = default;
    ~WalWriter() { stop(); }

    bool start(const char *path)
    {
        m_path = path;
        // If the file already exists (e.g. after a restart), seed the size so
        // the first flush doesn't append a redundant second header. A second
        // header would desync recover() and silently drop the previous run's
        // records. An empty/absent file keeps m_file_size == 0 so a header is
        // written on the first flush.
        m_file_size = 0;
        FILE *probe = std::fopen(path, "rb");
        if (probe)
        {
            std::fseek(probe, 0, SEEK_END);
            long size = std::ftell(probe);
            if (size > 0) m_file_size = (size_t)size;
            std::fclose(probe);
        }
        m_running.store(true, std::memory_order_release);
        m_thread = std::thread(&WalWriter::flush_loop, this);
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

    WalRingBuffer<4096> &buffer() { return m_buffer; }

    static void recover(const char *path, DocumentStore<> &store)
    {
        FILE *f = std::fopen(path, "rb");
        if (!f) return;

        uint32_t magic;
        uint16_t version;
        if (std::fread(&magic, sizeof(magic), 1, f) != 1) { std::fclose(f); return; }
        if (std::fread(&version, sizeof(version), 1, f) != 1) { std::fclose(f); return; }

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
                if (std::fread(&c, 1, 1, f) != 1) { std::fclose(f); return; }
                key.push_back(c);
            }

            if (std::fread(&path_len, sizeof(path_len), 1, f) != 1) break;
            String<> path;
            for (uint16_t i = 0; i < path_len; i++)
            {
                char c;
                if (std::fread(&c, 1, 1, f) != 1) { std::fclose(f); return; }
                path.push_back(c);
            }

            if (std::fread(&value_len, sizeof(value_len), 1, f) != 1) break;
            String<> value;
            for (uint32_t i = 0; i < value_len; i++)
            {
                char c;
                if (std::fread(&c, 1, 1, f) != 1) { std::fclose(f); return; }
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

        std::fclose(f);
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
        if (!f) return;

        if (m_file_size == 0)
        {
            uint32_t magic = 0x5A455230;
            uint16_t version = 1;
            std::fwrite(&magic, sizeof(magic), 1, f);
            std::fwrite(&version, sizeof(version), 1, f);
        }

        WalEntry entry;
        while (m_buffer.try_pop(entry))
        {
            uint8_t op = static_cast<uint8_t>(entry.op);
            uint16_t key_len = static_cast<uint16_t>(entry.key.size());
            uint16_t path_len = static_cast<uint16_t>(entry.path.size());
            uint32_t value_len = static_cast<uint32_t>(entry.value.size());

            std::fwrite(&op, 1, 1, f);
            std::fwrite(&key_len, sizeof(key_len), 1, f);
            std::fwrite(entry.key.c_str(), 1, key_len, f);
            std::fwrite(&path_len, sizeof(path_len), 1, f);
            std::fwrite(entry.path.c_str(), 1, path_len, f);
            std::fwrite(&value_len, sizeof(value_len), 1, f);
            std::fwrite(entry.value.c_str(), 1, value_len, f);

            m_file_size += 1 + 2 + key_len + 2 + path_len + 4 + value_len;
        }

        std::fflush(f);
        std::fclose(f);
    }

    WalRingBuffer<4096> m_buffer;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    String<> m_path;
    size_t m_file_size = 0;
};

ZERODB_CORE_END

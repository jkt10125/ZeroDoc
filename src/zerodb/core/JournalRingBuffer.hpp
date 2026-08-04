#include <atomic>
#include <cstdint>
#include <cstring>

ZERODB_CORE_BEGIN

enum class OpCode : uint8_t
{
    SET = 0,
    DEL = 1
};

struct JournalEntry
{
    OpCode op;
    String<> key;
    String<> path;
    String<> value;
};

template <size_t Capacity = 4096>
class JournalRingBuffer
{
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be power of 2");

    struct alignas(64) Slot
    {
        std::atomic<uint64_t> seq{0};
        JournalEntry entry;
    };

public:
    JournalRingBuffer()
    {
        for (size_t i = 0; i < Capacity; i++)
        {
            m_buffer[i].seq.store(i, std::memory_order_relaxed);
        }
    }

    bool try_push(JournalEntry &&e)
    {
        uint64_t tail = m_tail.load(std::memory_order_relaxed);
        Slot &slot = m_buffer[tail & (Capacity - 1)];
        if (slot.seq.load(std::memory_order_acquire) != tail)
            return false;
        slot.entry = std::move(e);
        slot.seq.store(tail + 1, std::memory_order_release);
        m_tail.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool try_pop(JournalEntry &e)
    {
        uint64_t head = m_head.load(std::memory_order_relaxed);
        Slot &slot = m_buffer[head & (Capacity - 1)];
        if (slot.seq.load(std::memory_order_acquire) != head + 1)
            return false;
        e = std::move(slot.entry);
        slot.seq.store(head + Capacity, std::memory_order_release);
        m_head.store(head + 1, std::memory_order_release);
        return true;
    }

    bool is_full() const
    {
        return m_tail.load(std::memory_order_acquire) - m_head.load(std::memory_order_acquire) >= Capacity;
    }

    bool is_empty() const
    {
        return m_tail.load(std::memory_order_acquire) == m_head.load(std::memory_order_acquire);
    }

    size_t fill_count() const
    {
        return static_cast<size_t>(m_tail.load(std::memory_order_acquire) - m_head.load(std::memory_order_acquire));
    }

private:
    Slot m_buffer[Capacity];
    alignas(64) std::atomic<uint64_t> m_head{0};
    alignas(64) std::atomic<uint64_t> m_tail{0};
};

ZERODB_CORE_END

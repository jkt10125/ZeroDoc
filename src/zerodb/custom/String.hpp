#pragma once

#include "Default.hpp"
#include <iostream>
#include <cstring>
#include <algorithm>
#include <cstdint>

namespace zerodb {
namespace custom {

template <typename Allocator = DefaultAllocator>
class String
{
private:
    static constexpr size_t SSO_CAP = 16;

    union DataUnion
    {
        char Local[SSO_CAP];
        size_t Capacity;
    };

    char *m_data;
    size_t m_size; // Includes '\0'
    DataUnion m_union;
    bool m_isLarge;

    void set_to_small()
    {
        m_isLarge = false;
        m_data = m_union.Local;
        m_size = 1;
        m_data[0] = '\0';
    }

    static size_t bit_ceil(size_t val)
    {
        if (val < 2) return val;
        return size_t(1) << (64 - __builtin_clzll(val - 1));
    }

public:
    String() { set_to_small(); }

    String(const char *str)
    {
        size_t len = std::strlen(str);
        m_size = len + 1;
        
        if (m_size < SSO_CAP)
        {
            m_isLarge = false;
            m_data = m_union.Local;
        }
        else
        {
            m_isLarge = true;
            m_union.Capacity = bit_ceil(m_size);
            m_data = Allocator::template allocate<char>(m_union.Capacity);
        }
        std::memcpy(m_data, str, m_size);
    }

    String(const char *str, size_t len)
    {
        m_size = len + 1;
        if (m_size < SSO_CAP)
        {
            m_isLarge = false;
            m_data = m_union.Local;
        }
        else
        {
            m_isLarge = true;
            m_union.Capacity = bit_ceil(m_size);
            m_data = Allocator::template allocate<char>(m_union.Capacity);
        }
        std::memcpy(m_data, str, len);
        m_data[len] = '\0';
    }

    ~String() { if (m_isLarge) Allocator::deallocate(m_data); }

    // --- Branchless Accessors ---
    char *c_str() { return m_data; }
    const char *c_str() const { return m_data; }
    char &operator[](size_t index) { return m_data[index]; }
    const char &operator[](size_t index) const { return m_data[index]; }
    size_t size() const { return m_size - 1; } // User sees count excluding '\0'

    void push_back(char c)
    {
        // Branchless calculation
        size_t cap = SSO_CAP + m_isLarge * (m_union.Capacity - SSO_CAP);
        
        if (m_size == cap)
        {
            size_t newCap = 32 + m_isLarge * (m_union.Capacity * 2 - 32);
            char *newBlock = Allocator::template allocate<char>(newCap);
            std::memcpy(newBlock, m_data, m_size);

            if (m_isLarge) Allocator::deallocate(m_data);
            
            m_data = newBlock;
            m_isLarge = true;
            m_union.Capacity = newCap;
        }
        
        m_data[m_size - 1] = c;
        m_data[m_size] = '\0';
        m_size++;
    }

    void insert(size_t index, char c)
    {
        if (index > size()) return;
        push_back('\0'); // Make space
        std::memmove(m_data + index + 1, m_data + index, (m_size - 1) - index);
        m_data[index] = c;
    }

    void pop_back()
    {
        if (m_size > 1) {
            m_data[--m_size - 1] = '\0';
        }
    }

    void clear()
    {
        if (m_isLarge) Allocator::deallocate(m_data);
        set_to_small();
    }

    // finds the first index where the character is c
    size_t find(char c)
    {
        size_t idx = 0, len = size();
        while (idx < len)
        {
            if (m_data[idx] == c)
            {
                break;
            }
            ++idx;
        }
        return idx;
    }

    // --- Rule of 5 ---
    String(const String &other) : m_isLarge(other.m_isLarge), m_size(other.m_size)
    {
        if (m_isLarge)
        {
            m_union.Capacity = other.m_union.Capacity;
            m_data = Allocator::template allocate<char>(m_union.Capacity);
            std::memcpy(m_data, other.m_data, m_size);
        }
        else
        {
            m_data = m_union.Local;
            std::memcpy(m_data, other.m_data, m_size);
        }
    }

    String(String &&other) noexcept : m_isLarge(other.m_isLarge), m_size(other.m_size)
    {
        if (m_isLarge)
        {
            m_data = other.m_data;
            m_union.Capacity = other.m_union.Capacity;
            other.set_to_small();
        }
        else
        {
            m_data = m_union.Local;
            std::memcpy(m_data, other.m_data, m_size);
        }
    }

    String &operator=(const String &other)
    {
        if (this == &other) return *this;
        if (m_isLarge) Allocator::deallocate(m_data);

        m_isLarge = other.m_isLarge;
        m_size = other.m_size;
        if (m_isLarge)
        {
            m_union.Capacity = other.m_union.Capacity;
            m_data = Allocator::template allocate<char>(m_union.Capacity);
            std::memcpy(m_data, other.m_data, m_size);
        }
        else
        {
            m_data = m_union.Local;
            std::memcpy(m_data, other.m_data, m_size);
        }
        return *this;
    }

    String &operator=(String &&other) noexcept
    {
        if (this == &other) return *this;
        if (m_isLarge) Allocator::deallocate(m_data);

        m_isLarge = other.m_isLarge;
        m_size = other.m_size;
        if (m_isLarge)
        {
            m_data = other.m_data;
            m_union.Capacity = other.m_union.Capacity;
            other.set_to_small();
        }
        else
        {
            m_data = m_union.Local;
            std::memcpy(m_data, other.m_data, m_size);
        }
        return *this;
    }
};

} // namespace custom
} // namespace zerodb
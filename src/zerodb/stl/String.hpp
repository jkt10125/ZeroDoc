#pragma once

#include "Default.hpp"
#include <string>
#include <cstring>

namespace zerodb {
namespace stl {

template <typename Allocator = DefaultAllocator>
class String
{
    std::string m_data;

public:
    String() = default;
    String(const char *str) : m_data(str) {}
    String(const char *str, size_t len) : m_data(str, len) {}

    char *c_str() { return m_data.data(); }
    const char *c_str() const { return m_data.c_str(); }
    char &operator[](size_t index) { return m_data[index]; }
    const char &operator[](size_t index) const { return m_data[index]; }
    size_t size() const { return m_data.size(); }

    void push_back(char c) { m_data.push_back(c); }

    void insert(size_t index, char c)
    {
        m_data.insert(m_data.begin() + static_cast<std::ptrdiff_t>(index), c);
    }

    void pop_back() { m_data.pop_back(); }

    void clear() { m_data.clear(); }

    size_t find(char c)
    {
        auto pos = m_data.find(c);
        return pos == std::string::npos ? m_data.size() : pos;
    }

    String(const String &) = default;
    String(String &&) = default;
    String &operator=(const String &) = default;
    String &operator=(String &&) = default;
};

} // namespace stl
} // namespace zerodb

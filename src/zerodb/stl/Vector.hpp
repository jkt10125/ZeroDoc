#pragma once

#include "Default.hpp"
#include <vector>
#include <cstring>
#include <type_traits>
#include <utility>

namespace zerodb {
namespace stl {

template <typename T, typename Allocator = DefaultAllocator>
class Vector
{
    std::vector<T> m_data;

public:
    void push_back(const T &value) { m_data.push_back(value); }
    void push_back(T &&value) { m_data.push_back(std::move(value)); }

    template <typename... Args>
    void emplace_back(Args &&...args)
    {
        m_data.emplace_back(std::forward<Args>(args)...);
    }

    void pop_back() { m_data.pop_back(); }
    void clear() { m_data.clear(); }
    void shrink_to_fit() { m_data.shrink_to_fit(); }

    size_t size() const { return m_data.size(); }
    size_t capacity() const { return m_data.capacity(); }

    T *data() { return m_data.data(); }
    const T *data() const { return m_data.data(); }

    void insert(size_t index, const T &value)
    {
        m_data.insert(m_data.begin() + static_cast<std::ptrdiff_t>(index), value);
    }

    void erase(size_t index)
    {
        m_data.erase(m_data.begin() + static_cast<std::ptrdiff_t>(index));
    }

    T &operator[](size_t index) { return m_data[index]; }
    const T &operator[](size_t index) const { return m_data[index]; }

    T *begin() { return m_data.data(); }
    T *end() { return m_data.data() + m_data.size(); }
    const T *begin() const { return m_data.data(); }
    const T *end() const { return m_data.data() + m_data.size(); }

    Vector() = default;
    Vector(size_t count, const T &value) : m_data(count, value) {}
    Vector(std::initializer_list<T> init) : m_data(init) {}
    Vector(const Vector &) = default;
    Vector(Vector &&) = default;
    Vector &operator=(const Vector &) = default;
    Vector &operator=(Vector &&) = default;
};

} // namespace stl
} // namespace zerodb

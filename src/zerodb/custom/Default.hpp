#pragma once

#include <cstddef>

namespace zerodb {
namespace custom {

template <typename Key>
struct DefaultComparator
{
    bool operator()(const Key &lhs, const Key &rhs) const noexcept
    {
        return lhs < rhs;
    }
};

struct DefaultAllocator
{
    template <typename T>
    constexpr static T *allocate(const size_t Size)
    {
        return static_cast<T *>(::operator new(Size * sizeof(T)));
    }

    template <typename T>
    constexpr static bool deallocate(T *ptr)
    {
        ::operator delete(ptr);
        return true;
    }
};

} // namespace custom
} // namespace zerodb
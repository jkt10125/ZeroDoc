#pragma once

#include "Default.hpp"

#include <cstddef>
#include <type_traits>
#include <cstring>
#include <utility>
#include <new>
#include <iostream>

namespace zerodb {
namespace custom {

template <typename T, typename Allocator = DefaultAllocator>
struct Vector
{
private:
    T *_data = nullptr;
    size_t _size = 0;
    size_t _capacity = 0;

public:
    // Assumption: bit_ceil(0) = 0
    static size_t bit_ceil(size_t val)
    {
        if (val < 2) [[unlikely]]
        {
            return val;
        }
        --val;
        return size_t(1) << (sizeof(size_t) * 8 - __builtin_clzll(val));
    }

    // Assumption: all the calculations regarding the resizing should
    // already be performed
    void realloc(size_t newcapacity)
    {
        if (newcapacity == _capacity) [[unlikely]]
        {
            return;
        }
        if (!newcapacity) [[unlikely]]
        {
            clear();
            Allocator::deallocate(_data);
            _data = nullptr;
            _capacity = 0;
            return;
        }

        // 1. allocate
        // 2. copy
        // 3. delete

        // safe guard
        if (newcapacity < _size) [[unlikely]]
        {
            truncate(newcapacity);
        }

        T *newBlock = Allocator::template allocate<T>(newcapacity);
        if constexpr (std::is_trivially_copyable_v<T>)
        {
            std::memcpy(newBlock, _data, _size * sizeof(T));
        }
        else
        {
            for (size_t i = 0; i < _size; i++)
            {
                new (newBlock + i) T(std::move_if_noexcept(_data[i]));
                _data[i].~T();
            }
        }
        Allocator::deallocate(_data);
        _data = newBlock;
        _capacity = newcapacity;
    }

    void push_back(const T &value)
    {
        if (_size == _capacity) [[unlikely]]
        {
            realloc(_capacity ? 2 * _capacity : 1);
        }
        new (_data + _size) T(value);
        ++_size;
    }

    void shrink_to_fit()
    {
        realloc(bit_ceil(_size));
    }

    void pop_back()
    {
        --_size;
        if constexpr (!std::is_trivially_destructible_v<T>)
        {
            _data[_size].~T();
        }
    }

    void truncate(size_t endIdx)
    {
        if constexpr (!std::is_trivially_destructible_v<T>)
        {
            for (size_t i = endIdx; i < _size; i++)
            {
                _data[i].~T();
            }
        }
        _size = endIdx;
    }

    void clear()
    {
        truncate(0);
    }

    void push_back(T &&value)
    {
        if (_size == _capacity) [[unlikely]]
        {
            realloc(_capacity ? 2 * _capacity : 1);
        }
        new (_data + _size) T(std::move_if_noexcept(value));
        ++_size;
    }

    template <typename... Args>
    void emplace_back(Args &&...args)
    {
        if (_size == _capacity) [[unlikely]]
        {
            realloc(_capacity ? 2 * _capacity : 1);
        }
        new (_data + _size) T(std::forward<Args>(args)...);
        ++_size;
    }

    size_t capacity() const
    {
        return _capacity;
    }

    size_t size() const
    {
        return _size;
    }

    T *data() noexcept { return _data; }
    const T *data() const noexcept { return _data; }

    void insert(size_t index, const T &value)
    {
        if (index > _size)
        {
            return;
        }

        if (_size == _capacity) [[unlikely]]
        {
            realloc(_capacity ? 2 * _capacity : 1);
        }

        if constexpr (std::is_trivially_copyable_v<T>)
        {
            // For trivial types, we can skip individual destructors entirely
            // and shift the remaining memory block in a single bound operation.
            std::memmove(_data + index + 1, _data + index, (_size - index) * sizeof(T));
        }
        else
        {
            // Fallback for complex/non-trivial types
            for (size_t i = _size; i > index; --i)
            {
                new (_data + i) T(std::move_if_noexcept(_data[i - 1]));
                _data[i - 1].~T();
            }
        }

        new (_data + index) T(value);
        ++_size;
    }

    void erase(size_t index)
    {
        if (index >= _size)
        {
            return;
        }

        if constexpr (std::is_trivially_copyable_v<T>)
        {
            // For trivial types, we can skip individual destructors entirely
            // and shift the remaining memory block in a single bound operation.
            if (index + 1 < _size)
            {
                size_t elements_to_move = _size - index - 1;
                std::memmove(_data + index, _data + index + 1, elements_to_move * sizeof(T));
            }
        }
        else
        {
            // Fallback for complex/non-trivial types
            _data[index].~T();

            for (size_t i = index + 1; i < _size; ++i)
            {
                // Note: placement new onto an active object technically requires 
                // destroying the target first, or using std::move assignment if implemented.
                new (_data + i - 1) T(std::move_if_noexcept(_data[i]));
                _data[i].~T();
            }
        }

        --_size;
    }

    const T &operator[](size_t index) const
    {
        // assert(index < _size)
        return _data[index];
    }

    T &operator[](size_t index)
    {
        // assert(index < _size)
        return _data[index];
    }

    void steal(Vector &other)
    {
        _data = other._data;
        _size = other._size;
        _capacity = other._capacity;

        other._data = nullptr;
        other._size = 0;
        other._capacity = 0;
    }

    Vector(Vector &&other) noexcept
    {
        steal(other);
    }

    Vector &operator=(Vector &&other) noexcept
    {
        if (this == &other)
        {
            return *this;
        }
        clear();
        Allocator::deallocate(_data);

        steal(other);

        return *this;
    }

    Vector() = default;

    Vector(size_t initialcapacity, const T &value) : _size(initialcapacity), _capacity(bit_ceil(initialcapacity))
    {
        if (_capacity)
        {
            _data = Allocator::template allocate<T>(_capacity);
        }
        for (size_t i = 0; i < _size; i++)
        {
            new (_data + i) T(value);
        }
    }

    Vector(std::initializer_list<T> initList) : _size(initList.size()), _capacity(bit_ceil(initList.size()))
    {
        if (!_capacity)
        {
            _data = nullptr;
            return;
        }
        _data = Allocator::template allocate<T>(_capacity);
        size_t i = 0;
        for (const T &value : initList)
        {
            new (_data + i) T(value);
            ++i;
        }
    }

    Vector(const Vector &other) : _size(other._size), _capacity(bit_ceil(other._size))
    {
        if (!_capacity)
        {
            _data = nullptr;
            return;
        }
        _data = Allocator::template allocate<T>(_capacity);
        if constexpr (std::is_trivially_copyable_v<T>)
        {
            std::memcpy(_data, other._data, _size * sizeof(T));
        }
        else
        {
            for (size_t i = 0; i < other._size; i++)
            {
                new (_data + i) T(other._data[i]);
            }
        }
    }

    // Returning a reference so that (a = b) = c is consistent
    Vector &operator=(const Vector &other)
    {
        if (this == &other)
        {
            return *this;
        }
        clear();
        // realloc optimization
        if (_capacity < other._size)
        {
            Allocator::deallocate(_data);
            _capacity = bit_ceil(other._size);
            _data = Allocator::template allocate<T>(_capacity);
        }
        _size = other._size;
        if constexpr (std::is_trivially_copyable_v<T>)
        {
            std::memcpy(_data, other._data, _size * sizeof(T));
        }
        else
        {
            for (size_t i = 0; i < other._size; i++)
            {
                new (_data + i) T(other._data[i]);
            }
        }
        return *this;
    }

    T *find(const T &value) const
    {
        size_t idx = 0;
        for (; idx < _size; ++idx)
        {
            if (_data[idx] == value)
            {
                break;
            }
        }
        return _data + idx;
    }

    // Assumption: the vector is sorted in Predicate order
    // Output : min index which satisfies the predicate (FFFFTTTTT)
    template <typename Pred>
    T *sorted_find(const T &value, Pred predicate) const
    {
        if (_size == 0)
        {
            return _data; // empty -> return end (data + size)
        }
        size_t left = 0, right = _size - 1;
        size_t idx = _size;
        while (left <= right)
        {
            size_t mid = left + (right - left) / 2;
            if (predicate(_data[mid]))
            {
                idx = mid;
                // Important step as we are dealing with unsigned integers and we want to avoid underflow.
                if (mid == 0)
                {
                    break;
                }
                right = mid - 1;
            }
            else
            {
                left = mid + 1;
            }
        }
        return _data + idx;
    }

    T *begin() noexcept { return _data; }
    T *end() noexcept { return _data + _size; }
    const T *begin() const noexcept { return _data; }
    const T *end() const noexcept { return _data + _size; }

    ~Vector()
    {
        clear();
        Allocator::deallocate(_data);
    }
};

} // namespace custom
} // namespace zerodb
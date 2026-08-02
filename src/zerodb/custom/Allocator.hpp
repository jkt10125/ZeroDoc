#pragma once

#include "Vector.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <iostream>

namespace zerodb {
namespace custom {

/*
 * NOTE: This version of Allocator is thread safe but it comes
 * with a caveat that the allocated memory should only be deallocated
 * by the thread who has created it. If you want to allocate memory
 * which is shared across different threads then neither allocate
 * nor deallocate the memory using any of the underlying threads.
 */
template <size_t AllocSize>
struct Allocator
{
    struct BlockHeader
    {
        size_t Magic;
        size_t Size;

        constexpr static size_t MagicValue[] = {0xCAFEBABE, 0xDEADBEEF};
    };

    constexpr static size_t HeaderSize = sizeof(BlockHeader);
    constexpr static size_t TotalSize = AllocSize + 2 * HeaderSize;

    constexpr static size_t Undef = static_cast<size_t>(-1);
    constexpr static size_t alignment = 8;

    inline static thread_local uint8_t AllocData[TotalSize];
    inline static thread_local bool isInitialized = false;

    static size_t align(size_t val)
    {
        return (val + alignment - 1) & ~(alignment - 1);
    }

    static void set_header(size_t start, size_t end, size_t marker)
    {
        size_t startHeaderOffset = start - HeaderSize;
        size_t endHeaderOffset = end + 1;
        size_t BlockSize = end - start + 1;

        BlockHeader *startHeader = reinterpret_cast<BlockHeader *>(AllocData + startHeaderOffset);
        BlockHeader *endHeader = reinterpret_cast<BlockHeader *>(AllocData + endHeaderOffset);

        startHeader->Magic = marker;
        startHeader->Size = BlockSize;
        endHeader->Magic = marker;
        endHeader->Size = BlockSize;
    }

    template <typename T>
    static T *allocate(size_t Size)
    {
        if (Size == 0)
        {
            return nullptr;
        }

        size_t requiredSize = align(Size * sizeof(T));

        if (!isInitialized)
        {
            set_header(HeaderSize, AllocSize + HeaderSize - 1, BlockHeader::MagicValue[0]);
            isInitialized = true;
        }

        size_t offset = HeaderSize;
        while (offset < TotalSize)
        {
            BlockHeader *offsetHeader = reinterpret_cast<BlockHeader *>(AllocData + offset - HeaderSize);
            if (offsetHeader->Magic == BlockHeader::MagicValue[0] && offsetHeader->Size >= requiredSize)
            {
                if (offsetHeader->Size > requiredSize + 2 * HeaderSize)
                {
                    set_header(offset, offset + offsetHeader->Size - requiredSize - 2 * HeaderSize - 1, BlockHeader::MagicValue[0]);
                    offset += offsetHeader->Size + 2 * HeaderSize;
                    set_header(offset, offset + requiredSize - 1, BlockHeader::MagicValue[1]);
                }
                else
                {
                    set_header(offset, offset + offsetHeader->Size - 1, BlockHeader::MagicValue[1]);
                }
                return reinterpret_cast<T *>(AllocData + offset);
            }
            offset += offsetHeader->Size + 2 * HeaderSize;
        }

        // We have not found any valid chunk so returning null
        return nullptr;
    }

    template <typename T>
    static bool deallocate(T *ptr)
    {
        if (ptr == nullptr)
        {
            return true;
        }

        const uint8_t *payload = reinterpret_cast<const uint8_t *>(ptr);
        const size_t payloadOffset = static_cast<size_t>(payload - AllocData);
        if (payloadOffset < HeaderSize || payloadOffset >= TotalSize)
        {
            return false;
        }

        const size_t blockOffset = payloadOffset - HeaderSize;
        BlockHeader *header = reinterpret_cast<BlockHeader *>(AllocData + blockOffset);
        if (header->Magic != BlockHeader::MagicValue[1])
        {
            return false;
        }

        set_header(payloadOffset, payloadOffset + header->Size - 1, BlockHeader::MagicValue[0]);

        coalesce(payloadOffset);
        return true;
    }

    static size_t get_next_offset_if_free(size_t offset)
    {
        BlockHeader *CurrStartHeader = reinterpret_cast<BlockHeader *>(AllocData + offset - HeaderSize);
        BlockHeader *nextStartHeader = reinterpret_cast<BlockHeader *>(AllocData + offset + HeaderSize + CurrStartHeader->Size);
        if (nextStartHeader->Magic != BlockHeader::MagicValue[0])
        {
            return Allocator::Undef;
        }
        return offset + CurrStartHeader->Size + 2 * HeaderSize;
    }

    static size_t get_prev_offset_if_free(size_t offset)
    {
        BlockHeader *prevEndHeader = reinterpret_cast<BlockHeader *>(AllocData + offset - 2 * HeaderSize);
        if (prevEndHeader->Magic != BlockHeader::MagicValue[0])
        {
            return Allocator::Undef;
        }
        return offset - 2 * HeaderSize - prevEndHeader->Size;
    }

    template <typename T>
    static size_t get_size(const T *ptr)
    {
        const uint8_t *payload = reinterpret_cast<const uint8_t *>(ptr);
        const size_t payloadOffset = static_cast<size_t>(payload - AllocData);
        BlockHeader *Header = reinterpret_cast<BlockHeader *>(AllocData + payloadOffset - HeaderSize);
        return Header->Size;
    }

    // Assumption: offset is a valid offset of a block header in AllocData,, which is currently free
    static void coalesce(size_t offset)
    {
        BlockHeader *CurrStartHeader = reinterpret_cast<BlockHeader *>(AllocData + offset - HeaderSize);
        if (offset + 3 * HeaderSize + CurrStartHeader->Size < TotalSize)
        {
            size_t nextOffset = get_next_offset_if_free(offset);
            if (nextOffset != Allocator::Undef)
            {
                BlockHeader *NextStartHeader = reinterpret_cast<BlockHeader *>(AllocData + nextOffset - HeaderSize);
                set_header(offset, offset + CurrStartHeader->Size + NextStartHeader->Size + 2 * HeaderSize - 1, BlockHeader::MagicValue[0]);
            }
        }
        if (offset > 3 * HeaderSize)
        {
            size_t prevOffset = get_prev_offset_if_free(offset);
            if (prevOffset != Allocator::Undef)
            {
                BlockHeader *PrevStartHeader = reinterpret_cast<BlockHeader *>(AllocData + prevOffset - HeaderSize);
                set_header(prevOffset, prevOffset + PrevStartHeader->Size + CurrStartHeader->Size + 2 * HeaderSize - 1, BlockHeader::MagicValue[0]);
            }
        }
    }
};

} // namespace custom
} // namespace zerodb

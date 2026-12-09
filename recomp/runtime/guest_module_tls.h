#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace recomp
{
    // Owned by a guest thread. One instance per PT_TLS module and guest thread.
    // Module-relative TLS offsets address both the template and its zero fill.
    class GuestModuleTls
    {
    public:
        GuestModuleTls(const void* initial, size_t initialSize, size_t totalSize, size_t alignment)
        {
            if (!alignment || (alignment & (alignment - 1)) || initialSize > totalSize ||
                (initialSize && !initial) || totalSize > (std::numeric_limits<size_t>::max)() - alignment)
                throw std::invalid_argument("Invalid guest TLS template");
            m_storage.resize(totalSize + alignment - 1);
            const auto address = reinterpret_cast<uintptr_t>(m_storage.data());
            m_start = static_cast<size_t>((-address) & (alignment - 1));
            m_size = totalSize;
            if (initialSize)
                std::memcpy(m_storage.data() + m_start, initial, initialSize);
        }

        GuestModuleTls(const GuestModuleTls&) = delete;
        GuestModuleTls& operator=(const GuestModuleTls&) = delete;

        uint8_t* Address(size_t offset, size_t length)
        {
            if (offset > m_size || length > m_size - offset || m_storage.empty())
                throw std::out_of_range("Guest TLS address outside module");
            return m_storage.data() + m_start + offset;
        }

    private:
        std::vector<uint8_t> m_storage;
        size_t m_start = 0;
        size_t m_size = 0;
    };
}

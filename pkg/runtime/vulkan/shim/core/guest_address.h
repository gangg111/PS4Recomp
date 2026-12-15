// SPDX-License-Identifier: GPL-2.0-or-later
//
// Guest addresses in the video core (docs/vulkan-renderer-port.md, "Guest addresses are not host
// addresses"). shadPS4 maps guest memory at the guest's own addresses and turns an address from a
// PM4 packet or a register into a pointer with a cast. The runtime places guest memory at
// mem_base (ps4_guest_memory_base), set once before the video core starts and fixed from then on,
// so the places that make a pointer from a guest address go through FromGuestAddress.

#pragma once

#include <cstdint>
#include <type_traits>

#include "common/assert.h"
#include "common/types.h"

extern "C" uint8_t* ps4_guest_memory_base(uint64_t* size);

namespace Core {

/// The host address of guest address 0 (the guest view, where page tracking applies).
inline u8* GuestMemoryBase() {
    uint64_t size;
    return ps4_guest_memory_base(&size);
}

/// A guest address as T. A pointer T points into the guest view (mem_base + addr), and guest
/// address 0 is nullptr, as the identity mapping gives; an integer T is the guest address itself.
template <typename T>
T FromGuestAddress(u64 addr) {
    if constexpr (std::is_pointer_v<T>) {
        if (addr == 0) {
            return nullptr;
        }
        return reinterpret_cast<T>(GuestMemoryBase() + addr);
    } else {
        static_assert(std::is_integral_v<T> && sizeof(T) == sizeof(u64),
                      "a guest address is a 64-bit integer or a pointer");
        return static_cast<T>(addr);
    }
}

/// The guest address of host pointer `host`, which must point into the guest view.
inline VAddr ToGuestAddress(const void* host) {
    uint64_t size;
    const auto base = reinterpret_cast<uintptr_t>(ps4_guest_memory_base(&size));
    const auto p = reinterpret_cast<uintptr_t>(host);
    ASSERT_MSG(base != 0 && p >= base && p - base < size,
               "Host pointer {:#x} is not in guest memory", p);
    return p - base;
}

} // namespace Core

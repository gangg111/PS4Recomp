// SPDX-License-Identifier: GPL-2.0-or-later
//
// The video core's memory facade over the runtime's guest memory (core/memory.h).

#include "core/memory.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstring>
#include <sys/mman.h>
#include <vector>

#include "common/assert.h"
#include "ps4_direct_mem.h"
#include "ps4_guest_fault.h"

namespace Core {

namespace {

u8* GuestBase(u64* size) {
    u8* base = ps4_guest_memory_base(size);
    ASSERT_MSG(base != nullptr, "Guest memory is not set up");
    return base;
}

} // namespace

void AddressSpace::Protect(VAddr virtual_addr, u64 size, MemoryPermission perms) {
    u64 guest_size = 0;
    u8* base = GuestBase(&guest_size);
    ASSERT_MSG(virtual_addr + size <= guest_size && virtual_addr + size >= virtual_addr,
               "Protecting {:#x}+{:#x} outside guest memory", virtual_addr, size);
    int flags = PROT_NONE;
    if (True(perms & MemoryPermission::Read)) {
        flags |= PROT_READ;
    }
    if (True(perms & MemoryPermission::Write)) {
        flags |= PROT_WRITE;
    }
    const int ret = mprotect(base + virtual_addr, size, flags);
    ASSERT_MSG(ret == 0, "mprotect failed: {}", std::strerror(errno));
}

boost::icl::interval_set<VAddr> AddressSpace::GetUsableRegions() {
    u64 guest_size = 0;
    GuestBase(&guest_size);
    boost::icl::interval_set<VAddr> regions;
    regions.insert({VAddr{0}, VAddr{guest_size}});
    return regions;
}

u64 MemoryManager::ClampRangeSize(VAddr virtual_addr, u64 size) {
    static constexpr u64 MinSizeToClamp = 1ULL << 30;
    // Small ranges are not clamped, so most buffers do not pay for the lookup.
    if (size < MinSizeToClamp) {
        return size;
    }
    u64 guest_size = 0;
    GuestBase(&guest_size);
    ASSERT_MSG(guest != nullptr && virtual_addr < guest_size,
               "Attempted to access invalid address {:#x}", virtual_addr);

    // The mapped run from virtual_addr ends where the next unmapped range starts. The list is read
    // twice when it changes between sizing and filling it.
    std::vector<std::array<u64, 2>> unmapped;
    u64 gen = 0;
    for (;;) {
        u64 gen_before = 0;
        const size_t n = recomp_vm_unmapped_ranges(guest, nullptr, 0, &gen_before);
        unmapped.resize(n);
        const size_t got = recomp_vm_unmapped_ranges(
            guest, reinterpret_cast<uint64_t(*)[2]>(unmapped.data()), n, &gen);
        if (got == n && gen == gen_before) {
            break;
        }
    }
    u64 end = guest_size;
    for (const auto& r : unmapped) {
        ASSERT_MSG(virtual_addr < r[0] || virtual_addr >= r[1],
                   "Attempted to access invalid address {:#x}", virtual_addr);
        if (r[0] > virtual_addr) {
            end = r[0];
            break;
        }
    }
    return std::min(size, end - virtual_addr);
}

void MemoryManager::CopySparseMemory(VAddr source, u8* dest, u64 size) {
    while (size) {
        u8* host = nullptr;
        u64 n = ps4_guest_backing(source, size, &host);
        if (n) {
            std::memcpy(dest, host, n);
        } else {
            // No physical pages: zeros up to the next 16 KiB page, where a mapping may start.
            n = std::min<u64>(size, 0x4000 - (source & 0x3fff));
            std::memset(dest, 0, n);
        }
        size -= n;
        source += n;
        dest += n;
    }
}

bool MemoryManager::TryReadBacking(VAddr source, void* dest, u64 size) const {
    u8* dst = static_cast<u8*>(dest);
    while (size) {
        u8* host = nullptr;
        const u64 n = ps4_guest_backing(source, size, &host);
        if (!n) {
            return false;
        }
        std::memcpy(dst, host, n);
        size -= n;
        source += n;
        dst += n;
    }
    return true;
}

bool MemoryManager::TryWriteBacking(void* address, const void* data, u64 size) {
    VAddr addr = std::bit_cast<VAddr>(address);
    const u8* src = static_cast<const u8*>(data);
    bool wrote = false;
    while (size) {
        u8* host = nullptr;
        const u64 n = ps4_guest_backing(addr, size, &host);
        if (!n) {
            break;
        }
        std::memcpy(host, src, n);
        wrote = true;
        size -= n;
        addr += n;
        src += n;
    }
    return wrote;
}

} // namespace Core

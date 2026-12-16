// SPDX-License-Identifier: GPL-2.0-or-later
//
// Replaces shadPS4's core/memory.h for the video core (docs/shadps4-video-custom-patches.md,
// "Memory facade"). shadPS4's MemoryManager owns the guest's address space; here the runtime owns
// it (pkg/runtime/kernel/memory/ps4_direct_mem.c, recomp_runtime.c's VM), and this facade gives the
// video core the part of MemoryManager it uses, over guest addresses:
// - reads and writes go through the host view of the guest's physical pages
//   (ps4_guest_backing), which the page tracker's protection does not affect, as shadPS4's
//   backing view;
// - Protect changes the protection of the guest view, guest address G at host mem_base + G.

#pragma once

#include "common/enum.h"
#include "common/singleton.h"
#include "common/types.h"

#include <boost/icl/interval_set.hpp>

struct GuestContext;

namespace Vulkan {
class Rasterizer;
}

namespace Core {

enum class MemoryPermission : u32 {
    None = 0,
    Read = 1 << 0,
    Write = 1 << 1,
    ReadWrite = Read | Write,
    Execute = 1 << 2,
    ReadWriteExecute = Read | Write | Execute,
};
DECLARE_ENUM_FLAG_OPERATORS(MemoryPermission)

/// The guest view of guest memory.
class AddressSpace {
public:
    /// Sets the protection of guest [virtual_addr, virtual_addr + size), which must be whole host
    /// pages. Execute is ignored: guest code is never executed from guest memory.
    void Protect(VAddr virtual_addr, u64 size, MemoryPermission perms);

    /// The guest addresses the guest can use: [0, guest memory size).
    boost::icl::interval_set<VAddr> GetUsableRegions();
};

class MemoryManager {
public:
    /// The process whose address space ClampRangeSize reads. The runtime sets it before the video
    /// core starts.
    void SetGuest(GuestContext* ctx) {
        guest = ctx;
    }

    void SetRasterizer(Vulkan::Rasterizer* rasterizer_) {
        rasterizer = rasterizer_;
    }

    Vulkan::Rasterizer* GetRasterizer() const {
        return rasterizer;
    }

    AddressSpace& GetAddressSpace() {
        return impl;
    }

    bool IsValidGpuMapping(VAddr virtual_addr, u64 size) const {
        // The PS4's GPU can only handle 40 bit addresses.
        const VAddr max_gpu_address{0x10000000000};
        return virtual_addr + size < max_gpu_address;
    }

    /// Clamps a range of 1 GiB or more to the guest memory mapped contiguously from virtual_addr,
    /// as shadPS4's MemoryManager::ClampRangeSize.
    u64 ClampRangeSize(VAddr virtual_addr, u64 size);

    /// Copies guest [source, source + size) to dest through the host view; memory without
    /// physical pages reads as zeros.
    void CopySparseMemory(VAddr source, u8* dest, u64 size);

    /// Copies guest [source, source + size) to dest through the host view. False, with dest
    /// partly written, when part of the range has no physical pages.
    bool TryReadBacking(VAddr source, void* dest, u64 size) const;

    /// Writes data to guest memory at address (a guest address) through the host view, also
    /// where the guest view is write-protected. False when address has no physical pages; the
    /// write stops where the physical pages end, as shadPS4's.
    bool TryWriteBacking(void* address, const void* data, u64 size);

private:
    AddressSpace impl;
    GuestContext* guest{};
    Vulkan::Rasterizer* rasterizer{};
};

using Memory = Common::Singleton<MemoryManager>;

} // namespace Core

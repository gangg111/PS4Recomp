// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import "testing"

// TestDirectMem runs testdata/direct_mem/main.c: releasing direct memory frees exactly the
// released range and unmaps its guest mappings, as shadPS4's DmemManager::Free, and
// sceKernelVirtualQuery reports reserved, direct and flexible mappings as shadPS4 does, and
// flexible, pool and direct memory have the host view ps4_guest_backing gives the video core.
func TestDirectMem(t *testing.T) {
	bin := buildHostCFlags(t, "direct_mem", []string{kernelInclude},
		"testdata/direct_mem/vm_standins.c", "../runtime/kernel/memory/ps4_direct_mem.c")
	runHostCases(t, bin, []string{"release", "query", "flexible", "pool", "direct"})
}

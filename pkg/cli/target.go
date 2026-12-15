// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"fmt"

	"ps4-recomp/pkg/asmdialect"
)

// Platforms the recompiled program can be emitted for (-target).
const (
	targetMacOS   = "macos-arm64"
	targetAndroid = "android-arm64"
)

// targetDialect returns the assembly dialect of platform target.
func targetDialect(target string) (asmdialect.Dialect, error) {
	switch target {
	case targetMacOS:
		return asmdialect.MachO, nil
	case targetAndroid:
		return asmdialect.ELF, nil
	}
	return asmdialect.MachO, fmt.Errorf("unknown -target %q (want %s or %s)", target, targetMacOS, targetAndroid)
}

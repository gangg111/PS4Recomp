// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"testing"

	"ps4-recomp/pkg/asmdialect"
)

func TestTargetFlag(t *testing.T) {
	cfg, err := ParseArgs([]string{"eboot.bin"})
	if err != nil || cfg.Target != targetMacOS {
		t.Fatalf("default target: %v, %v; want %s", cfg, err, targetMacOS)
	}
	cfg, err = ParseArgs([]string{"eboot.bin", "-target", "android-arm64", "-compile=false"})
	if err != nil || cfg.Target != targetAndroid {
		t.Fatalf("-target android-arm64 -compile=false: %v, %v", cfg, err)
	}
	if d, err := targetDialect(cfg.Target); err != nil || d != asmdialect.ELF {
		t.Fatalf("android-arm64 dialect %v, %v; want elf", d, err)
	}
	// Building for Android does not exist yet: asking for it fails instead of building for the host.
	if _, err := ParseArgs([]string{"eboot.bin", "-target", "android-arm64"}); err == nil {
		t.Error("-target android-arm64 with -compile accepted")
	}
	if _, err := ParseArgs([]string{"eboot.bin", "-target", "windows-x64", "-compile=false"}); err == nil {
		t.Error("unknown -target accepted")
	}
}

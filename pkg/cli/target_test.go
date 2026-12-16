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
	cfg, err = ParseArgs([]string{"eboot.bin", "-target", "android-arm64", "-icon", "/art.png"})
	if err != nil || cfg.Icon != "/art.png" || cfg.ElfPath != "eboot.bin" {
		t.Fatalf("-icon: %v, %v", cfg, err)
	}
	cfg, err = ParseArgs([]string{"eboot.bin", "-target", "android-arm64", "-ndk", "/ndk"})
	if err != nil || !cfg.Compile || cfg.NDK != "/ndk" {
		t.Fatalf("-target android-arm64 -ndk /ndk: %v, %v", cfg, err)
	}
	// What only the macOS build does is refused instead of being ignored.
	for _, f := range []string{"-run", "-standalone", "-asan"} {
		if _, err := ParseArgs([]string{"eboot.bin", "-target", "android-arm64", f}); err == nil {
			t.Errorf("-target android-arm64 %s accepted", f)
		}
	}
	if _, err := ParseArgs([]string{"eboot.bin", "-target", "windows-x64", "-compile=false"}); err == nil {
		t.Error("unknown -target accepted")
	}
}

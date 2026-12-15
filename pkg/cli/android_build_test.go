// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"strings"
	"testing"
)

func TestAndroidPackage(t *testing.T) {
	for in, want := range map[string]string{
		"org.ps4recomp.CUSA12345":   "org.ps4recomp.cusa12345",
		"org.ps4recomp.hello_world": "org.ps4recomp.hello_world",
		"org.ps4recomp.9lives":      "org.ps4recomp.t9lives",
		"org.ps4recomp.my-game":     "org.ps4recomp.my_game",
		"game":                      "org.ps4recomp.game",
		"org..ps4recomp.x":          "org.ps4recomp.x",
	} {
		if got := androidPackage(in); got != want {
			t.Errorf("androidPackage(%q) = %q, want %q", in, got, want)
		}
	}
}

// TestAndroidCMakeLists: the project links the game sources into the runtime's title library
// with the game's optimization level, and quotes paths with spaces.
func TestAndroidCMakeLists(t *testing.T) {
	got := androidCMakeLists(`C:\repo\pkg\runtime\android`, []string{`C:\out dir\main.c`, "/o/code_000.s"}, "2", false)
	for _, want := range []string{
		`add_subdirectory("C:/repo/pkg/runtime/android" runtime)`,
		"ps4_add_android_title(ps4_title\n    \"C:/out dir/main.c\"\n    \"/o/code_000.s\")",
		"target_compile_options(ps4_title PRIVATE -O2\n",
	} {
		if !strings.Contains(got, want) {
			t.Errorf("missing %q in:\n%s", want, got)
		}
	}
	if strings.Contains(got, " -g") {
		t.Errorf("-g without debug:\n%s", got)
	}
	if !strings.Contains(androidCMakeLists("/r", nil, "0", true), "-O0 -g") {
		t.Error("debug build without -g")
	}
}

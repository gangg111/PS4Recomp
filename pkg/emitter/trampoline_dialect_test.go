// SPDX-License-Identifier: GPL-2.0-or-later

package emitter

import (
	"strings"
	"testing"

	"ps4-recomp/pkg/asmdialect"
)

// Every placeholder of the trampoline template is replaced in both dialects, and the ELF
// rendering keeps no Mach-O spelling outside comments.
func TestTrampolineDialects(t *testing.T) {
	for _, d := range []asmdialect.Dialect{asmdialect.MachO, asmdialect.ELF} {
		asm := trampolineAsm(d)
		for _, tok := range []string{"%S%", "%L%", "%HI%", "%LO%", "%LOEND%", "%GUEST_SECTION%", "%SPLIT_LOCK_STORAGE%"} {
			if strings.Contains(asm, tok) {
				t.Errorf("%v: placeholder %s left in the trampoline", d, tok)
			}
		}
	}
	for i, line := range strings.Split(trampolineAsm(asmdialect.ELF), "\n") {
		code, _, _ := strings.Cut(line, "//")
		for _, macho := range []string{"@PAGE", "__TEXT", "__DATA", ".zerofill", " _recomp_", " _g_dispatch", "Lenter_guest_ret:"} {
			if strings.Contains(code, macho) && !strings.Contains(code, ".L") {
				t.Errorf("ELF trampoline line %d keeps Mach-O spelling %q: %s", i+1, macho, line)
			}
		}
	}
}

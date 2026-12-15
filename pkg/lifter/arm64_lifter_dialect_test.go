// SPDX-License-Identifier: GPL-2.0-or-later

package lifter

import (
	"testing"

	"ps4-recomp/pkg/asmdialect"
)

// The Mach-O lines are the literals the lifter emitted before dialects existed; the ELF ones
// name the same runtime symbols without the underscore and use :lo12: addressing.
func TestDialectLines(t *testing.T) {
	m := linesByDialect[asmdialect.MachO]
	e := linesByDialect[asmdialect.ELF]
	cases := []struct{ name, macho, gotM, elf, gotE string }{
		{"bIndirectJump", "    b _recomp_indirect_jump", m.bIndirectJump, "    b recomp_indirect_jump", e.bIndirectJump},
		{"blIndirectCall", "    bl _recomp_indirect_call", m.blIndirectCall, "    bl recomp_indirect_call", e.blIndirectCall},
		{"bRetMismatch", "    b _recomp_ret_mismatch", m.bRetMismatch, "    b recomp_ret_mismatch", e.bRetMismatch},
		{"bUnsupported", "    b _recomp_unsupported_instruction", m.bUnsupported, "    b recomp_unsupported_instruction", e.bUnsupported},
		{"blSpinPause", "    bl _recomp_spin_pause", m.blSpinPause, "    bl recomp_spin_pause", e.blSpinPause},
		{"blVaeskeygenassist", "    bl   _recomp_vaeskeygenassist", m.blVaeskeygenassist, "    bl   recomp_vaeskeygenassist", e.blVaeskeygenassist},
		{"blVpcmpistri", "    bl   _recomp_vpcmpistri", m.blVpcmpistri, "    bl   recomp_vpcmpistri", e.blVpcmpistri},
		{"blVpcmpeStri", "    bl   _recomp_vpcmpe_stri", m.blVpcmpeStri, "    bl   recomp_vpcmpe_stri", e.blVpcmpeStri},
		{"blX87Fcos", "    bl   _recomp_x87_fcos", m.blX87Fcos, "    bl   recomp_x87_fcos", e.blX87Fcos},
		{"adrpSplitLock", "    adrp x30, _recomp_split_lock@PAGE", m.adrpSplitLock, "    adrp x30, recomp_split_lock", e.adrpSplitLock},
		{"addSplitLock", "    add x30, x30, _recomp_split_lock@PAGEOFF", m.addSplitLock, "    add x30, x30, :lo12:recomp_split_lock", e.addSplitLock},
		{"fnLabelPrefix", "L_fn_", m.fnLabelPrefix, ".L_fn_", e.fnLabelPrefix},
	}
	for _, c := range cases {
		if c.gotM != c.macho {
			t.Errorf("%s Mach-O: %q, want %q", c.name, c.gotM, c.macho)
		}
		if c.gotE != c.elf {
			t.Errorf("%s ELF: %q, want %q", c.name, c.gotE, c.elf)
		}
	}
}

// A clone keeps the dialect, and the default is Mach-O.
func TestDialectDefaultAndClone(t *testing.T) {
	l := NewArm64Lifter(nil)
	if l.Dialect() != asmdialect.MachO {
		t.Fatalf("default dialect %v, want macho", l.Dialect())
	}
	l.SetDialect(asmdialect.ELF)
	if c := l.Clone(); c.Dialect() != asmdialect.ELF {
		t.Fatalf("clone dialect %v, want elf", c.Dialect())
	}
}

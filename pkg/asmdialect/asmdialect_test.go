// SPDX-License-Identifier: GPL-2.0-or-later

package asmdialect

import "testing"

func TestParseRoundTrip(t *testing.T) {
	for _, d := range []Dialect{MachO, ELF} {
		got, err := Parse(d.String())
		if err != nil || got != d {
			t.Errorf("Parse(%q) = %v, %v; want %v", d.String(), got, err, d)
		}
	}
	if _, err := Parse("coff"); err == nil {
		t.Error("Parse(coff) accepted an unknown dialect")
	}
}

// The two spellings of "x0 = &sym" and of the split-lock storage, as the assembler of each
// format expects them.
func TestSpellings(t *testing.T) {
	cases := []struct {
		d                  Dialect
		adrp, add, zfill   string
		section, relroSect string
	}{
		{MachO, "adrp x0, _sym@PAGE", "add x0, x0, _sym@PAGEOFF",
			".zerofill __DATA,__bss,_lock,64,6",
			".section __TEXT,__recomp_guest,regular,pure_instructions", ".section __DATA,__const"},
		{ELF, "adrp x0, sym", "add x0, x0, :lo12:sym",
			".bss\n.p2align 6\nlock:\n    .zero 64",
			`.section recomp_guest,"ax",%progbits`, `.section .data.rel.ro,"aw",%progbits`},
	}
	for _, c := range cases {
		s := c.d.SymPrefix() + "sym"
		if got := "adrp x0, " + s + c.d.PageHiSuffix(); got != c.adrp {
			t.Errorf("%v adrp: %q, want %q", c.d, got, c.adrp)
		}
		if got := "add x0, x0, " + c.d.PageLoPrefix() + s + c.d.PageLoSuffix(); got != c.add {
			t.Errorf("%v add: %q, want %q", c.d, got, c.add)
		}
		if got := c.d.ZeroFill(c.d.SymPrefix()+"lock", 64, 6); got != c.zfill {
			t.Errorf("%v ZeroFill: %q, want %q", c.d, got, c.zfill)
		}
		if got := c.d.GuestTextSection(); got != c.section {
			t.Errorf("%v GuestTextSection: %q, want %q", c.d, got, c.section)
		}
		if got := c.d.RelroSection(); got != c.relroSect {
			t.Errorf("%v RelroSection: %q, want %q", c.d, got, c.relroSect)
		}
	}
}

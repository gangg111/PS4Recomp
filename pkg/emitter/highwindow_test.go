// SPDX-License-Identifier: GPL-2.0-or-later

package emitter

import (
	"bytes"
	"debug/elf"
	"encoding/binary"
	"os"
	"regexp"
	"strconv"
	"strings"
	"testing"

	"ps4-recomp/pkg/disasm"
	"ps4-recomp/pkg/elfloader"
)

func TestHighWindowMove(t *testing.T) {
	neg := func(v uint64) uint64 { return -v }
	cases := []struct {
		v, want      uint64
		inWindow, ok bool
	}{
		{0xe3ffffc000, 0xbffffc000, true, true},           // GT7's MAP_FIXED page: 0xe3ffffc000 - 0xd800000000
		{0xe400000000, 0xc00000000, true, true},           // its heap base
		{neg(0xe400000000), neg(0xc00000000), true, true}, // ptr - base
		{0xfbffc00000, 0x23ffc00000, true, true},          // libc's PS4 user maximum
		{0xfbffffffff, 0x23ffffffff, true, true},          // an inclusive end
		{0xfc00000000, 0x2400000000, true, true},          // the end of the PS4 user space: the guest top
		{0xe000000000, 0x800000000, true, true},           // the window's low end: 48 GiB
		{0xf2000000f2, 0xf2000000f2, true, false},         // packed fields, kept
		{0xdfffffc000, 0xdfffffc000, false, false},        // below the window
		{0x8400000000, 0x8400000000, false, false},        // a bit mask GT7 tests with BT
		{0xfc00004000, 0xfc00004000, false, false},        // above the user space
	}
	for _, c := range cases {
		got, in, ok := highWindowMove(c.v)
		if in != c.inWindow || ok != c.ok || (ok && got != c.want) {
			t.Errorf("highWindowMove(0x%x) = 0x%x, %v, %v; want 0x%x, %v, %v", c.v, got, in, ok, c.want, c.inWindow, c.ok)
		}
	}
}

func TestRelocateHighWindow(t *testing.T) {
	const code, data, slot = 0x700000, 0x701000, 0x701100
	img := make([]byte, 0x702000)
	p := code
	emit := func(b ...byte) { p += copy(img[p:], b) }
	movabs := func(rex, reg byte, v uint64) int {
		at := p
		emit(rex, 0xb8+reg)
		binary.LittleEndian.PutUint64(img[p:], v)
		p += 8
		return at
	}
	ripRel := func(op, modrm byte) { // op r64, [rip+slot] or op [rip+slot], r64
		emit(0x48, op, modrm)
		binary.LittleEndian.PutUint32(img[p:], uint32(slot-(p+4)))
		p += 4
	}
	rax := movabs(0x48, 0, 0xe3ffffc000) // a mapping address,
	emit(0x48, 0x8b, 0x10)               // mov rdx, [rax]: dereferenced
	rbx := movabs(0x48, 3, neg64(0xe400000000))
	emit(0x48, 0x01, 0xd3)               // add rbx, rdx: an offset from the heap base
	rcx := movabs(0x48, 1, 0xf2000000f2) // packed fields: not a page boundary
	movabs(0x48, 2, 0x8400000000)        // not in the window
	rsi := movabs(0x48, 6, 0xfc00000000)
	emit(0x48, 0x85, 0xf7) // test rdi, rsi: a mask
	rdi := movabs(0x48, 7, 0xec00000000)
	ripRel(0x89, 0x3d)                  // mov [rip+slot], rdi: stored to a global,
	ripRel(0x8b, 0x05)                  // mov rax, [rip+slot]
	emit(0x48, 0x8b, 0x08)              // mov rcx, [rax]: which is loaded as an address
	r9 := movabs(0x49, 1, 0xe400000000) // never used
	emit(0xc3)

	loaded := &elfloader.LoadedELF{
		MemoryImage:  img,
		ExecRanges:   []elfloader.AddrRange{{Start: code, End: data}},
		FuncBounds:   []elfloader.AddrRange{{Start: code, End: uint64(p)}},
		SymbolByAddr: map[uint64]elfloader.Symbol{},
		SymbolByName: map[string]elfloader.Symbol{},
		Segments: []*elfloader.Segment{
			{Vaddr: code, Memsz: 0x1000, Flags: elf.PF_R | elf.PF_X},
			{Vaddr: data, Memsz: 0x1000, Flags: elf.PF_R | elf.PF_W},
		},
	}
	// A data page holding one window page boundary and one packed value.
	binary.LittleEndian.PutUint64(img[data:], 0xe400000000)
	binary.LittleEndian.PutUint64(img[data+8:], 0xe0000000e0)
	d, err := disasm.NewDisassembler(loaded)
	if err != nil {
		t.Fatal(err)
	}
	rep, err := RelocateHighWindow(loaded, d, []uint64{code})
	if err != nil {
		t.Fatal(err)
	}
	for _, c := range []struct {
		name string
		at   int
		want uint64
	}{
		{"mov rax", rax, 0xbffffc000},        // 0xe3ffffc000 - 0xd800000000
		{"mov rbx", rbx, neg64(0xc00000000)}, // -(0xe400000000 - 0xd800000000)
		{"mov rcx", rcx, 0xf2000000f2},       // kept
		{"mov rsi", rsi, 0xfc00000000},       // kept: a mask
		{"mov rdi", rdi, 0x1400000000},       // 0xec00000000 - 0xd800000000
		{"mov r9", r9, 0xe400000000},         // kept: no use
	} {
		if v := binary.LittleEndian.Uint64(img[c.at+2:]); v != c.want {
			t.Errorf("%s: 0x%x, want 0x%x", c.name, v, c.want)
		}
	}
	if rep.Moved() != 3 || len(rep.Sites) != 6 || rep.DataQwords != 1 {
		t.Errorf("report: %d moved, %d sites, %d data qwords; want 3, 6, 1", rep.Moved(), len(rep.Sites), rep.DataQwords)
	}
	var buf bytes.Buffer
	if err := rep.Write(&buf); err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{"moved: MOV address operand", "moved: ADD", "kept: mask: TEST",
		"moved: global 0x701100 loaded as an address", "kept: no address use found", "kept: not a page boundary"} {
		if !strings.Contains(buf.String(), want) {
			t.Errorf("report lacks %q:\n%s", want, buf.String())
		}
	}
}

// The runtime's copy of the numbers (pkg/runtime/core/ps4_high_window.h) must match.
func TestHighWindowHeaderMatches(t *testing.T) {
	src, err := os.ReadFile("../runtime/core/ps4_high_window.h")
	if err != nil {
		t.Fatal(err)
	}
	want := map[string]uint64{
		"PS4_HIGH_WINDOW_LOW":       HighWindowLow,
		"PS4_HIGH_WINDOW_HIGH":      HighWindowHigh,
		"PS4_HIGH_WINDOW_GUEST_TOP": HighWindowGuestTop,
		"PS4_HIGH_WINDOW_SHIFT":     HighWindowShift,
	}
	re := regexp.MustCompile(`#define (PS4_HIGH_WINDOW_\w+) 0x([0-9A-Fa-f]+)ULL`)
	found := 0
	for _, m := range re.FindAllStringSubmatch(string(src), -1) {
		w, ok := want[m[1]]
		if !ok {
			continue
		}
		v, _ := strconv.ParseUint(m[2], 16, 64)
		if v != w {
			t.Errorf("%s = 0x%x in the header, 0x%x in Go", m[1], v, w)
		}
		found++
	}
	if found != len(want) {
		t.Errorf("found %d of %d numbers in the header", found, len(want))
	}
}

func neg64(v uint64) uint64 { return -v }

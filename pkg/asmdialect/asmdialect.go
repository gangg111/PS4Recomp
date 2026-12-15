// SPDX-License-Identifier: GPL-2.0-or-later

// Package asmdialect describes the object-format conventions of the emitted ARM64 assembly:
// Mach-O for macOS (the upstream target) and ELF for Android and Linux. The instructions are
// the same in both; only symbol names, local labels, page addressing and section directives
// differ. Every method returns a constant string, so using a dialect allocates nothing.
package asmdialect

import (
	"fmt"
	"strconv"
)

// Dialect is the object format the emitted assembly is written for. The zero value is MachO.
type Dialect uint8

const (
	// MachO is Apple's format: C symbols carry a leading underscore, assembler-local labels
	// start with "L", page addresses use @PAGE/@PAGEOFF and sections are SEGMENT,section.
	MachO Dialect = iota
	// ELF is the System V format used by Android and Linux: C symbols have no prefix,
	// assembler-local labels start with ".L", page addresses use :lo12: and sections are
	// named; the guest code section is recomp_guest, a C identifier, so the linker defines
	// __start_recomp_guest and __stop_recomp_guest for it.
	ELF
)

// Parse returns the dialect named s ("macho" or "elf").
func Parse(s string) (Dialect, error) {
	switch s {
	case "macho":
		return MachO, nil
	case "elf":
		return ELF, nil
	}
	return MachO, fmt.Errorf("unknown assembly dialect %q (want macho or elf)", s)
}

// String returns the name Parse accepts.
func (d Dialect) String() string {
	if d == ELF {
		return "elf"
	}
	return "macho"
}

// SymPrefix is prepended to a C name to form its assembly symbol.
func (d Dialect) SymPrefix() string {
	if d == ELF {
		return ""
	}
	return "_"
}

// LocalPrefix starts an assembler-local label, which stays out of the object's symbol table.
func (d Dialect) LocalPrefix() string {
	if d == ELF {
		return ".L"
	}
	return "L"
}

// PageHiSuffix follows the symbol operand of ADRP.
func (d Dialect) PageHiSuffix() string {
	if d == ELF {
		return ""
	}
	return "@PAGE"
}

// PageLoPrefix precedes, and PageLoSuffix follows, the symbol operand of the ADD (or load)
// that completes an ADRP with the low 12 bits of the address.
func (d Dialect) PageLoPrefix() string {
	if d == ELF {
		return ":lo12:"
	}
	return ""
}

// PageLoSuffix: see PageLoPrefix.
func (d Dialect) PageLoSuffix() string {
	if d == ELF {
		return ""
	}
	return "@PAGEOFF"
}

// GuestTextSection is the directive that switches to the section holding all code that runs
// with the guest registers pinned in host registers. The runtime tells guest code from host
// code by this section's bounds (recomp_pc_in_guest_code).
func (d Dialect) GuestTextSection() string {
	if d == ELF {
		return `.section recomp_guest,"ax",%progbits`
	}
	return ".section __TEXT,__recomp_guest,regular,pure_instructions"
}

// ZeroFill returns the directives that define sym as size zero bytes aligned to 2^alignLog2,
// in the zero-initialized data section. The current section afterwards is unspecified.
func (d Dialect) ZeroFill(sym string, size, alignLog2 int) string {
	if d == ELF {
		return ".bss\n.p2align " + strconv.Itoa(alignLog2) + "\n" + sym + ":\n    .zero " + strconv.Itoa(size)
	}
	return ".zerofill __DATA,__bss," + sym + "," + strconv.Itoa(size) + "," + strconv.Itoa(alignLog2)
}

// RelroSection is the directive that switches to read-only data holding code addresses. In a
// position-independent ELF image these need load-time relocations, so they go to .data.rel.ro
// (read-only after relocation) instead of .rodata.
func (d Dialect) RelroSection() string {
	if d == ELF {
		return `.section .data.rel.ro,"aw",%progbits`
	}
	return ".section __DATA,__const"
}

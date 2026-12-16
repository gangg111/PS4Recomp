// SPDX-License-Identifier: GPL-2.0-or-later

package emitter

import (
	"encoding/binary"
	"fmt"
	"io"
	"sort"

	"ps4-recomp/pkg/disasm"
	"ps4-recomp/pkg/elfloader"

	"golang.org/x/arch/x86/x86asm"
)

// The high window: guest addresses a host with a 39-bit address space cannot reach.
//
// Every guest access is host = mem_base + guest address, and the host mapping lies above every
// guest address, so on Android (39-bit, 512 GiB of user address space) the guest space ends at
// HighWindowGuestTop. PS4 games still name addresses near the top of the PS4 user space: Gran
// Turismo 7's malloc maps MAP_FIXED at 0xe3ffffc000 and keeps three 32 GiB heap arenas from
// 0xe400000000. Those addresses reach the code only as 64-bit immediates (MOV r64, imm64), so the
// build moves them: the PS4 range [HighWindowLow, HighWindowHigh] is shifted down by
// HighWindowShift, to [32 GiB, 144 GiB]. The shift is affine, so offsets from a base
// (ptr - 0xe400000000) and bounds against the PS4 user maximum stay consistent: the game sees a
// smaller PS4 address space. It is a multiple of 32 GiB, so alignments up to that size hold.
//
// The moved range overlaps PS4 addresses the code uses as they are: Gran Turismo 7 maps its GPU
// memory at 0x1000000000 (64 GiB). The shift puts the arenas' bases at 48, 80 and 112 GiB, where
// such a mapping does not meet them: an arena grows up from its base and never holds more than
// the console's 5.5 GiB of direct memory. (A shift of 0xD4_0000_0000 put the first arena at
// 64 GiB, and the GPU mapping replaced the heap's first pages.) The runtime keeps the guest space
// above 44 GiB for fixed mappings only (pkg/runtime/core/ps4_high_window.h, which repeats these
// numbers).
const (
	HighWindowLow      = 0xE0_0000_0000 // lowest PS4 address moved
	HighWindowHigh     = 0xFC_0000_0000 // end of the PS4 user address space, moved too
	HighWindowShift    = 0xD8_0000_0000 // 27 * 32 GiB: 0xe400000000 moves to 48 GiB
	HighWindowGuestTop = 0x28_0000_0000 // 160 GiB: the guest space of an Android title
	highWindowPage     = 0x4000         // PS4 page: mapping addresses and bounds are page multiples
)

// HighWindowSite is one MOV r64, imm64 whose immediate lies in the high window.
type HighWindowSite struct {
	PC       uint64
	Old, New uint64
	Moved    bool   // false: kept as it is
	Use      string // what decided: the first use of the value, or why it was kept
}

// HighWindowReport lists what RelocateHighWindow did.
type HighWindowReport struct {
	Sites []HighWindowSite
	// DataQwords counts 8-byte aligned values of data segments in the window that are page
	// boundaries: pointers there would not be moved.
	DataQwords int
}

// Moved is the number of rewritten immediates.
func (r *HighWindowReport) Moved() int {
	n := 0
	for _, s := range r.Sites {
		if s.Moved {
			n++
		}
	}
	return n
}

// highWindowMove returns the relocated value of immediate v, if it is a high window address: a
// page boundary in [HighWindowLow, HighWindowHigh], the last byte before one (an inclusive end,
// as max | 0x3fff), or the negation of either (an offset from a window base).
func highWindowMove(v uint64) (moved uint64, inWindow, ok bool) {
	page := func(x uint64) bool { return x%highWindowPage == 0 || (x+1)%highWindowPage == 0 }
	if v >= HighWindowLow && v <= HighWindowHigh {
		return v - HighWindowShift, true, page(v)
	}
	if n := -v; n >= HighWindowLow && n <= HighWindowHigh {
		return v + HighWindowShift, true, page(n)
	}
	return v, false, false
}

// highWindowFlow is what following a value through the code found: a use as an address (a
// memory operand's base or index, ADD, SUB, CMP, or an argument register at a call), a use as
// a mask (TEST or a bit test of it, or AND, OR, XOR of it into other bits), and the globals it
// was stored to. Bits applied to the value itself (OR RAX, 0x3fffff rounding a bound) keep it
// an address.
type highWindowFlow struct {
	addr, mask bool
	why        string
	slots      []uint64
}

const highWindowFlowBudget = 256 // instructions followed per value

type flowPos struct {
	b    *disasm.BasicBlock
	i    int
	held [16]bool
}

// flowScratch is follow's working memory, reused across the values of a walk.
type flowScratch struct {
	queue   []flowPos
	visited map[uint64]bool
}

// follow traces the value held in the register family start (regIndex) from insts[i+1] of block
// b of fn on, through register copies and into successor blocks, until each path uses it,
// loses it or returns. Stores do not decide: the value is followed further, and a global it is
// stored to is remembered, to be decided by the loads of that global.
func (f *highWindowFlow) follow(sc *flowScratch, fn *disasm.Function, b *disasm.BasicBlock, i, start int) {
	first := flowPos{b: b, i: i + 1}
	first.held[start] = true
	// Breadth first: the nearest uses decide before the budget runs out in one long branch.
	queue := append(sc.queue[:0], first)
	clear(sc.visited)
	visited := sc.visited
	visited[b.StartAddr] = true
	budget := highWindowFlowBudget
	defer func() { sc.queue = queue[:0] }()
	for head := 0; head < len(queue) && budget > 0; head++ {
		p := queue[head]
		live := true
		for ; live && p.i < len(p.b.Insts) && budget > 0; p.i++ {
			budget--
			live = f.step(&p.b.Insts[p.i], &p.held)
			if f.mask {
				return
			}
		}
		if !live || p.i < len(p.b.Insts) {
			continue
		}
		succ, n := blockSuccs(p.b)
		for _, s := range succ[:n] {
			if nb := fn.Blocks[s]; nb != nil && !visited[s] {
				visited[s] = true
				queue = append(queue, flowPos{b: nb, held: p.held})
			}
		}
	}
}

// step applies one instruction to the registers holding the value and reports whether any
// still does (false ends the path).
func (f *highWindowFlow) step(in *disasm.Instruction, held *[16]bool) bool {
	inst := &in.Inst
	name := inst.Op.String()
	switch inst.Op {
	case x86asm.RET, x86asm.UD2, x86asm.HLT:
		return false
	case x86asm.CALL:
		for _, r := range [...]x86asm.Reg{x86asm.RDI, x86asm.RSI, x86asm.RDX, x86asm.RCX, x86asm.R8, x86asm.R9} {
			if held[regIndex(r)] {
				f.setAddr("call argument")
			}
		}
		for _, r := range [...]x86asm.Reg{x86asm.RAX, x86asm.RCX, x86asm.RDX, x86asm.RSI, x86asm.RDI,
			x86asm.R8, x86asm.R9, x86asm.R10, x86asm.R11} {
			held[regIndex(r)] = false // caller-saved: the callee's values now
		}
		return anyHeld(held)
	}
	for _, a := range inst.Args {
		if m, ok := a.(x86asm.Mem); ok && (holds(held, m.Base) || holds(held, m.Index)) {
			f.setAddr(name + " address operand")
			return true
		}
	}
	dstReg, dstIsReg := inst.Args[0].(x86asm.Reg)
	srcRead := false
	for _, a := range inst.Args[1:] {
		if r, ok := a.(x86asm.Reg); ok && holds(held, r) {
			srcRead = true
		}
	}
	dstRead := dstIsReg && holds(held, dstReg)
	if !srcRead && !dstRead {
		if dstIsReg && isGP(dstReg) {
			held[regIndex(dstReg)] = false // overwritten
		}
		return anyHeld(held)
	}
	switch inst.Op {
	case x86asm.MOV:
		if m, ok := inst.Args[0].(x86asm.Mem); ok {
			if r, _ := inst.Args[1].(x86asm.Reg); isReg64(r) && m.Base == x86asm.RIP && m.Index == 0 {
				f.slots = append(f.slots, in.Address+uint64(inst.Len)+uint64(m.Disp))
			}
			return true // a store: follow on
		}
		if dstIsReg && isReg64(dstReg) {
			held[regIndex(dstReg)] = srcRead // a copy, or overwritten
			return anyHeld(held)
		}
	case x86asm.ADD, x86asm.SUB, x86asm.CMP:
		f.setAddr(name)
		return true
	case x86asm.TEST, x86asm.BT, x86asm.BTS, x86asm.BTR, x86asm.BTC:
		f.mask, f.why = true, name
		return false
	case x86asm.AND, x86asm.OR, x86asm.XOR, x86asm.ANDN:
		if srcRead { // the value applied to other bits: a mask
			f.mask, f.why = true, name
			return false
		}
		return true // other bits applied to the value (an address aligned or rounded): follow on
	}
	return false // another use (truncation, multiplication, a vector move): undecided
}

// blockSuccs returns the blocks control reaches after b's last instruction (BasicBlock.Succs is
// not filled by the CFG analysis): a direct jump's target, a conditional one's and the
// fallthrough, or the fallthrough; none after RET or an indirect jump.
func blockSuccs(b *disasm.BasicBlock) (s [2]uint64, n int) {
	if len(b.Insts) == 0 {
		return s, 0
	}
	last := &b.Insts[len(b.Insts)-1]
	op := last.Inst.Op
	next := last.Address + uint64(last.Inst.Len)
	rel, isRel := last.Inst.Args[0].(x86asm.Rel)
	switch {
	case op == x86asm.RET || op == x86asm.UD2 || op == x86asm.HLT:
		return s, 0
	case op == x86asm.JMP:
		if !isRel {
			return s, 0
		}
		s[0] = next + uint64(int64(rel))
		return s, 1
	case op >= x86asm.JA && op <= x86asm.JS && op != x86asm.JMP:
		s[0], s[1] = next+uint64(int64(rel)), next
		return s, 2
	}
	s[0] = next
	return s, 1
}

func (f *highWindowFlow) setAddr(why string) {
	if !f.addr {
		f.addr, f.why = true, why
	}
}

func anyHeld(held *[16]bool) bool {
	for _, h := range held {
		if h {
			return true
		}
	}
	return false
}

func isGP(r x86asm.Reg) bool    { return r >= x86asm.AL && r <= x86asm.R15 }
func isReg64(r x86asm.Reg) bool { return r >= x86asm.RAX && r <= x86asm.R15 }

func holds(held *[16]bool, r x86asm.Reg) bool { return isGP(r) && held[regIndex(r)] }

// slotUse records how the 8-byte loads of a global use the loaded value.
type slotUse struct{ addr, mask bool }

// regIndex is the 64-bit register family of a general register: 0 RAX .. 15 R15 (AH is RAX's).
func regIndex(r x86asm.Reg) int {
	switch {
	case r >= x86asm.RAX && r <= x86asm.R15:
		return int(r - x86asm.RAX)
	case r >= x86asm.EAX && r <= x86asm.R15L:
		return int(r - x86asm.EAX)
	case r >= x86asm.AX && r <= x86asm.R15W:
		return int(r - x86asm.AX)
	case r >= x86asm.AL && r < x86asm.AL+4:
		return int(r - x86asm.AL)
	case r >= x86asm.AL+4 && r <= x86asm.R15B:
		return int(r - x86asm.AL - 4) // AH..BH, SPB..DIB, R8B..R15B
	}
	return 0
}

// RelocateHighWindow rewrites, in the loaded image, the immediate of every reachable
// MOV r64, imm64 that is a high window address (highWindowMove) and used as one: some path uses
// it, or a load of a global it was stored to, as an address and none as a mask (a moved mask
// would compute wrong results silently, while an address left in place faults at once, above a
// 39-bit address space). It runs after the CFG analysis and before the code and guest_image.bin
// are emitted, so both see the moved values; instruction lengths do not change.
func RelocateHighWindow(loaded *elfloader.LoadedELF, d *disasm.Disassembler, entries []uint64) (*HighWindowReport, error) {
	type candidate struct {
		site  HighWindowSite
		move  uint64
		flow  highWindowFlow
		ilen  uint64
		align bool
	}
	var cands []candidate
	seen := make(map[uint64]bool)
	slots := make(map[uint64]slotUse)
	sc := flowScratch{visited: make(map[uint64]bool, 64)}
	err := d.Clone().WalkReachable(entries, func(fn *disasm.Function) error {
		for _, b := range fn.Blocks {
			for i := range b.Insts {
				in := &b.Insts[i]
				if in.Inst.Op != x86asm.MOV {
					continue
				}
				dst, _ := in.Inst.Args[0].(x86asm.Reg)
				if !isReg64(dst) {
					continue
				}
				// A load of a global: how its value is used.
				if m, ok := in.Inst.Args[1].(x86asm.Mem); ok && m.Base == x86asm.RIP && m.Index == 0 {
					var f highWindowFlow
					f.follow(&sc, fn, b, i, regIndex(dst))
					if f.addr || f.mask {
						slot := in.Address + uint64(in.Inst.Len) + uint64(m.Disp)
						u := slots[slot]
						u.addr, u.mask = u.addr || f.addr, u.mask || f.mask
						slots[slot] = u
					}
					continue
				}
				imm, isImm := in.Inst.Args[1].(x86asm.Imm)
				if !isImm || in.Inst.Len != 10 || seen[in.Address] {
					continue
				}
				v := uint64(imm)
				nv, inWindow, align := highWindowMove(v)
				if !inWindow {
					continue
				}
				seen[in.Address] = true
				c := candidate{site: HighWindowSite{PC: in.Address, Old: v, New: v}, move: nv,
					ilen: uint64(in.Inst.Len), align: align}
				if align {
					c.flow.follow(&sc, fn, b, i, regIndex(dst))
				}
				cands = append(cands, c)
			}
		}
		return nil
	})
	if err != nil {
		return nil, err
	}
	rep := &HighWindowReport{}
	for _, c := range cands {
		s := c.site
		addr, mask, why := c.flow.addr, c.flow.mask, c.flow.why
		for _, slot := range c.flow.slots {
			u := slots[slot]
			if u.mask && !mask {
				mask, why = true, fmt.Sprintf("global 0x%x loaded as a mask", slot)
			}
			if u.addr && !addr {
				addr, why = true, fmt.Sprintf("global 0x%x loaded as an address", slot)
			}
		}
		switch {
		case !c.align:
			s.Use = "not a page boundary"
		case mask:
			s.Use = "mask: " + why
		case addr:
			if err := patchImm64(loaded, s.PC+c.ilen-8, s.Old, c.move); err != nil {
				return nil, err
			}
			s.New, s.Moved, s.Use = c.move, true, why
		default:
			s.Use = "no address use found"
		}
		rep.Sites = append(rep.Sites, s)
	}
	sort.Slice(rep.Sites, func(i, j int) bool { return rep.Sites[i].PC < rep.Sites[j].PC })
	img := loaded.MemoryImage
	for _, s := range loaded.Segments {
		if s.Flags&1 != 0 { // executable
			continue
		}
		end := min(s.Vaddr+s.Memsz, uint64(len(img)))
		for a := (s.Vaddr + 7) &^ 7; a+8 <= end; a += 8 {
			v := binary.LittleEndian.Uint64(img[a:])
			if v >= HighWindowLow && v <= HighWindowHigh && v%highWindowPage == 0 {
				rep.DataQwords++
			}
		}
	}
	return rep, nil
}

// patchImm64 replaces the 8-byte immediate old at addr with new in the memory image, which the
// disassembler decodes and guest_image.bin is written from.
func patchImm64(loaded *elfloader.LoadedELF, addr, old, new uint64) error {
	img := loaded.MemoryImage
	if addr+8 > uint64(len(img)) || addr+8 < addr {
		return fmt.Errorf("high window: immediate at 0x%x is outside the memory image", addr)
	}
	b := img[addr : addr+8]
	if got := binary.LittleEndian.Uint64(b); got != old {
		return fmt.Errorf("high window: immediate at 0x%x is 0x%x, decoded 0x%x", addr, got, old)
	}
	binary.LittleEndian.PutUint64(b, new)
	return nil
}

// Write lists every site, for hle_report-style review.
func (r *HighWindowReport) Write(w io.Writer) error {
	if _, err := fmt.Fprintf(w, "High window: PS4 [0x%x, 0x%x] moved down by 0x%x (guest space 0x%x)\n",
		uint64(HighWindowLow), uint64(HighWindowHigh), uint64(HighWindowShift), uint64(HighWindowGuestTop)); err != nil {
		return err
	}
	for _, s := range r.Sites {
		state := "moved"
		if !s.Moved {
			state = "kept"
		}
		if _, err := fmt.Fprintf(w, "  0x%x: 0x%x -> 0x%x %s: %s\n", s.PC, s.Old, s.New, state, s.Use); err != nil {
			return err
		}
	}
	_, err := fmt.Fprintf(w, "Data: %d page-aligned qwords in the window (not moved)\n", r.DataQwords)
	return err
}

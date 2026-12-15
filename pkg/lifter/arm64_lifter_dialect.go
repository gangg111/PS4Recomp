// SPDX-License-Identifier: GPL-2.0-or-later

package lifter

import "ps4-recomp/pkg/asmdialect"

// dialectLines are the fixed assembly lines that name runtime symbols, spelled for one
// assembly dialect. They are built once per dialect so lifting allocates nothing for them.
type dialectLines struct {
	bIndirectJump      string
	blIndirectCall     string
	bRetMismatch       string
	bUnsupported       string
	blSpinPause        string
	blVaeskeygenassist string
	blVpcmpistri       string
	blVpcmpeStri       string
	blX87Fcos          string
	// adrpSplitLock and addSplitLock point x30 at recomp_split_lock, the runtime's split-lock
	// word (emitter trampoline): 0 free, 1 held.
	adrpSplitLock string
	addSplitLock  string
	// fnLabelPrefix starts every block label of a recompiled function.
	fnLabelPrefix string
}

func newDialectLines(d asmdialect.Dialect) dialectLines {
	s := d.SymPrefix()
	return dialectLines{
		bIndirectJump:      "    b " + s + "recomp_indirect_jump",
		blIndirectCall:     "    bl " + s + "recomp_indirect_call",
		bRetMismatch:       "    b " + s + "recomp_ret_mismatch",
		bUnsupported:       "    b " + s + "recomp_unsupported_instruction",
		blSpinPause:        "    bl " + s + "recomp_spin_pause",
		blVaeskeygenassist: "    bl   " + s + "recomp_vaeskeygenassist",
		blVpcmpistri:       "    bl   " + s + "recomp_vpcmpistri",
		blVpcmpeStri:       "    bl   " + s + "recomp_vpcmpe_stri",
		blX87Fcos:          "    bl   " + s + "recomp_x87_fcos",
		adrpSplitLock:      "    adrp x30, " + s + "recomp_split_lock" + d.PageHiSuffix(),
		addSplitLock:       "    add x30, x30, " + d.PageLoPrefix() + s + "recomp_split_lock" + d.PageLoSuffix(),
		fnLabelPrefix:      d.LocalPrefix() + "_fn_",
	}
}

var linesByDialect = [...]dialectLines{
	asmdialect.MachO: newDialectLines(asmdialect.MachO),
	asmdialect.ELF:   newDialectLines(asmdialect.ELF),
}

// SetDialect selects the object format the lifted assembly is written for (Mach-O by
// default). Call it before lifting; clones inherit it.
func (l *Arm64Lifter) SetDialect(d asmdialect.Dialect) { l.dialect = d }

// Dialect returns the object format the lifted assembly is written for.
func (l *Arm64Lifter) Dialect() asmdialect.Dialect { return l.dialect }

// lp is the prefix of assembler-local labels.
func (l *Arm64Lifter) lp() string { return l.dialect.LocalPrefix() }

// sym is the prefix that turns a C name into its assembly symbol.
func (l *Arm64Lifter) sym() string { return l.dialect.SymPrefix() }

// calls returns the fixed runtime-symbol lines of the lifter's dialect.
func (l *Arm64Lifter) calls() *dialectLines { return &linesByDialect[l.dialect] }

// The prefixes boxed once as fmt arguments: passing l.lp() or l.sym() to fmt.Sprintf would
// convert the string to an interface, one allocation per label.
var (
	localPrefixArg = [...]any{asmdialect.MachO: asmdialect.MachO.LocalPrefix(), asmdialect.ELF: asmdialect.ELF.LocalPrefix()}
	symPrefixArg   = [...]any{asmdialect.MachO: asmdialect.MachO.SymPrefix(), asmdialect.ELF: asmdialect.ELF.SymPrefix()}
)

// lpArg is lp as a fmt argument.
func (l *Arm64Lifter) lpArg() any { return localPrefixArg[l.dialect] }

// symArg is sym as a fmt argument.
func (l *Arm64Lifter) symArg() any { return symPrefixArg[l.dialect] }

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace fluffy {

enum class OpKind : std::uint8_t {
  NotDecoded,  // Marks an empty slot in the decode cache.
  Undefined,
  // Shift, add, subtract, move and compare.
  LslImm,
  LsrImm,
  AsrImm,
  AddReg,
  SubReg,
  AddImm,
  SubImm,
  MovImm,
  CmpImm,
  // Data processing.
  And,
  Eor,
  LslReg,
  LsrReg,
  AsrReg,
  Adc,
  Sbc,
  RorReg,
  Tst,
  Rsb,
  CmpReg,
  Cmn,
  Orr,
  Mul,
  Bic,
  Mvn,
  // High registers and branches.
  AddHigh,
  AddToPc,
  MovHigh,
  MovToPc,
  Bx,
  Blx,
  B,
  BCond,
  Bl,
  // Load and store.
  LdrLiteral,
  StoreReg,
  LoadReg,
  LoadSignedReg,
  StoreImm,
  LoadImm,
  Push,
  Pop,
  PopPc,
  Stm,
  Ldm,
  // Addresses and stack.
  Adr,
  AddSpImm,
  AdjustSp,
  // Extend and reverse.
  Sxth,
  Sxtb,
  Uxth,
  Uxtb,
  Rev,
  Rev16,
  Revsh,
  // System.
  Cps,
  Bkpt,
  Svc,
  Nop,
  Wfe,
  Wfi,
  Sev,
  Mrs,
  Msr,
  Barrier,  // On Armv7-M, imm is the option's top bits: 4 DSB, 5 DMB, kIsb ISB.

  // --- Armv7-M ---
  // Operands are packed as listed. "Rd" etc. are register numbers; `S` sets flags.
  Cbz,    // a Rn, c nonzero (CBNZ), imm offset
  It,     // imm firstcond:mask
  CpsV7,  // imm bit 0 disable, bit 1 PRIMASK, bit 2 FAULTMASK
  Udf,    // Undefined: UsageFault. imm is the length in bytes.
  Bxns,   // c Rm. Armv8-M with the Security extension, as is BLXNS.
  Blxns,
  // From here to SevW, all are 32-bit.
  Clrex,
  NoCoprocessor,  // Coprocessor space with no coprocessor: UsageFault.
  Coprocessor,    // Coprocessors 0 to 7 on Armv8-M: imm is the instruction, first halfword high.
  // Data processing with a modified immediate: a Rd, b Rn, c flags (kS, kCarry), imm value.
  // With kCarry, a flag-setting logical operation sets C to bit 31 of the value.
  AndImm,
  BicImm,
  OrrImm,
  OrnImm,
  EorImm,
  AddImmW,
  AdcImm,
  SbcImm,
  SubImmW,
  RsbImm,
  MovImmW,
  MvnImm,
  TstImm,
  TeqImm,
  CmnImmW,
  CmpImmW,
  // The same with a shifted register: a Rd, b Rn, c flags, imm Rm | type << 8 | amount << 16.
  // Types: 0 LSL, 1 LSR, 2 ASR, 3 ROR, 4 RRX.
  AndShift,
  BicShift,
  OrrShift,
  OrnShift,
  EorShift,
  AddShift,
  AdcShift,
  SbcShift,
  SubShift,
  RsbShift,
  MovShift,
  MvnShift,
  TstShift,
  TeqShift,
  CmnShift,
  CmpShift,
  ShiftRegW,  // a Rd, b Rn, c flags, imm Rm | type << 8
  AddWide,    // a Rd, b Rn, imm 12-bit value. ADDW, and ADR with Rn = PC.
  SubWide,
  Movw,  // a Rd, imm
  Movt,  // a Rd, imm
  Ssat,  // a Rd, b Rn, imm saturate-to | type << 8 | amount << 16. Bits, not bits - 1.
  Usat,
  Ssat16,  // a Rd, b Rn, imm bits
  Usat16,
  Sbfx,  // a Rd, b Rn, imm lsb | width << 8
  Ubfx,
  Bfi,     // a Rd, b Rn (15 for BFC), imm lsb | msb << 8
  Pkh,     // a Rd, b Rn, c Rm, imm amount | top-bottom << 8
  Extend,  // a Rd, b Rn (15 for none), c Rm, imm kind | rotation << 8. Kinds below.
  Mla,     // a Rd, b Rn, c Rm, imm Ra
  Mls,
  MulW,     // a Rd, b Rn, c Rm
  LongMul,  // a RdLo, b Rn, c Rm, imm RdHi | kind << 8. Kinds below.
  Sdiv,     // a Rd, b Rn, c Rm
  Udiv,
  Clz,  // a Rd, c Rm
  Rbit,
  Sel,         // a Rd, b Rn, c Rm
  Saturating,  // a Rd, b Rn, c Rm, imm 0 QADD, 1 QDADD, 2 QSUB, 3 QDSUB
  Parallel,    // a Rd, b Rn, c Rm, imm operation | prefix << 4. See thumb2.cpp.
  DspMul,      // a Rd, b Rn, c Rm, imm Ra (15 for none) | kind << 8 | options << 16
  Usad8,       // a Rd, b Rn, c Rm, imm Ra (15 for none)
  Tbb,         // b Rn, c Rm, imm 1 for halfwords
  // Single loads and stores: a Rt, b Rn, c size | kSigned | kUser | kIndex | kWriteback |
  // kAdd, imm offset. Rn = PC means a literal.
  LoadW,
  StoreW,
  LoadRegW,  // a Rt, b Rn, c size | kSigned, imm Rm | shift << 8
  StoreRegW,
  LoadDual,  // a Rt, b Rn, c kIndex | kWriteback | kAdd, imm offset | Rt2 << 16
  StoreDual,
  Ldrex,  // a Rt, b Rn, c size, imm offset
  Strex,  // a Rd, b Rn, c size | Rt << 4, imm offset
  LdmW,   // b Rn, c kWriteback | kDecrement, imm register list
  StmW,
  Hint,  // A 32-bit hint with no effect, or PLD and PLI.
  // Floating point. S registers are numbered 0 to 31, and D register n is S 2n and
  // S 2n + 1. Every one of these checks CPACR first.
  VUdf,          // Undefined, unless the coprocessor is disabled.
  VArith,        // a Sd, b Sn, c Sm, imm FpOp
  VUnary,        // a Sd, c Sm, imm 0 VMOV, 1 VABS, 2 VNEG, 3 VSQRT
  VMovImm,       // a Sd, imm value
  VCmp,          // a Sd, c Sm, imm bit 0 E (quiet NaNs are invalid too), bit 1 with zero
  VCvt,          // a Sd, c Sm, imm CvtKind | details, as kCvt* below
  VMovToCore,    // a Rt, b Sn
  VMovFromCore,  // a Sn, b Rt
  VMovPair,      // a Rt, b Rt2, c Sm (and Sm + 1), imm 1 to the core registers
  VMrs,          // a Rt (15: the flags go to APSR)
  VMsr,          // b Rt
  VLdr,          // a Sd, b Rn, c words (1 or 2), imm offset, added
  VStr,
  VLdm,  // a first S, b Rn, c kWriteback | kDecrement, imm words
  VStm,
  // FPv5.
  VSel,   // a Sd, b Sn, c Sm, imm condition: Sn if it passes, else Sm
  VRint,  // a Sd, c Sm, imm Rounding | kRintFpscr | kRintExact
  // Armv8-M Mainline.
  Lda,  // a Rt, b Rn, c size: load-acquire, which must be aligned
  Stl,  // a Rt, b Rn, c size: store-release
  Tt,   // a Rd, b Rn, imm bit 0 T (unprivileged), bit 1 A (Non-secure)
  // The Security extension.
  Sg,
  Vlstm,  // b Rn
  Vlldm,
  // 32-bit forms of 16-bit kinds, with the same operands.
  BW,
  BCondW,
  RevW,
  Rev16W,
  RevshW,
  WfeW,
  WfiW,
  SevW,

  // Never decoded, and kept last so that one comparison finds both.
  Breakpoint,  // Set by a debugger.
  Hooked,      // An instruction with a code hook, which runs first.
};

// A decoded instruction. The meaning of a, b, c and imm depends on the kind:
//   a  destination or transferred register, or condition, or access size in `c`
//   b  first operand or base register
//   c  second operand register, or access size for loads and stores
//   imm  immediate, sign-extended offset, register list, or index register
struct Op {
  OpKind kind = OpKind::NotDecoded;
  std::uint8_t a = 0;
  std::uint8_t b = 0;
  std::uint8_t c = 0;
  std::uint32_t imm = 0;
};

inline constexpr std::uint32_t kIsb = 6;  // Barrier's imm for ISB.

// Flags in Op::c for Armv7-M kinds.
inline constexpr std::uint8_t kS = 1;       // Sets flags.
inline constexpr std::uint8_t kCarry = 2;   // Modified immediate sets C.
inline constexpr std::uint8_t kSigned = 8;  // Loads: sign-extend.
inline constexpr std::uint8_t kUser = 16;   // LDRT and STRT: unprivileged.
inline constexpr std::uint8_t kIndex = 32;  // Pre-indexed: the offset applies before access.
inline constexpr std::uint8_t kWriteback = 64;
inline constexpr std::uint8_t kAdd = 128;      // The offset is added, not subtracted.
inline constexpr std::uint8_t kDecrement = 1;  // LdmW and StmW: decrement before.

// Op::a of a Hint that is a PLD, with a base register and an offset or a shifted register.
inline constexpr std::uint8_t kPreload = 1;
inline constexpr std::uint8_t kPreloadReg = 2;

// For FPv5 data processing only, Op::a carries precision above the S index.
inline constexpr std::uint8_t kDouble = 0x80;

// Floating-point arithmetic, for OpKind::VArith.
enum class FpOp : std::uint8_t {
  Vmla,
  Vmls,
  Vnmla,
  Vnmls,
  Vmul,
  Vnmul,
  Vadd,
  Vsub,
  Vdiv,
  Vfma,
  Vfms,
  Vfnma,
  Vfnms,
  Vmaxnm,  // FPv5
  Vminnm,
};

// For OpKind::VRint: round as FPSCR says, not as the mode in bits 0 to 2, and set the inexact
// flag (VRINTX).
inline constexpr std::uint32_t kRintFpscr = 8;
inline constexpr std::uint32_t kRintExact = 16;

// Conversions, for OpKind::VCvt: the kind in bits 0 to 3, then flags, and fraction bits.
enum class CvtKind : std::uint8_t { ToFixed, FromFixed, ToHalf, FromHalf, Widen, Narrow };
inline constexpr std::uint32_t kCvtUnsigned = 1U << 4;       // Or for half precision: the top half.
inline constexpr std::uint32_t kCvtFpscrRounding = 1U << 5;  // Else to zero, or to nearest.
inline constexpr std::uint32_t kCvt16 = 1U << 6;             // A 16-bit fixed-point value.
inline constexpr unsigned kCvtFractionShift = 8;
// FPv5's VCVTA, VCVTN, VCVTP and VCVTM: to an integer with this rounding, in bits 16 to 18.
inline constexpr std::uint32_t kCvtGivenRounding = 1U << 7;
inline constexpr std::uint32_t kCvtPair = 1U << 19;  // In-place conversion into Dd.
inline constexpr unsigned kCvtRoundingShift = 16;

// Extend kinds, for OpKind::Extend.
enum class ExtendKind : std::uint8_t { Sxth, Uxth, Sxtb16, Uxtb16, Sxtb, Uxtb };

// Long multiply kinds, for OpKind::LongMul.
enum class LongKind : std::uint8_t {
  Smull,
  Umull,
  Smlal,
  Umlal,
  Umaal,
  SmlalXY,  // options in bits 16 and up: bit 0 N top, bit 1 M top
  Smlald,   // option bit 0: exchange
  Smlsld,
};

// DSP multiply kinds, for OpKind::DspMul. Options: bit 0 N top or exchange or round,
// bit 1 M top.
enum class DspKind : std::uint8_t { SmulXY, SmulwY, Smuad, Smusd, Smmul, Smmls };

// True if this halfword is the first half of a 32-bit instruction.
constexpr bool is_wide(std::uint32_t first) { return (first & 0xF800) >= 0xE800; }

// Whether a decoded instruction is 32 bits long.
[[nodiscard]] constexpr bool is_wide_kind(const Op& op) {
  if (op.kind >= OpKind::Clrex && op.kind <= OpKind::SevW) return true;
  switch (op.kind) {
    case OpKind::Udf:
      return op.imm == 4;
    case OpKind::Bl:
    case OpKind::Msr:
    case OpKind::Mrs:
    case OpKind::Barrier:
      return true;
    default:
      return false;
  }
}

// Decodes an Armv6-M instruction. `second` is used only for 32-bit instructions.
[[nodiscard]] Op decode_v6m(std::uint32_t first, std::uint32_t second);
// Armv7-M with optional DSP and FPU. With an FPU, v8 selects FPv5-SP,
// fpv5 without v8 selects the M7's FPv5-D16, and neither selects FPv4-SP.
[[nodiscard]] Op decode_v7m(std::uint32_t first, std::uint32_t second, bool dsp, bool fpu = false,
                            bool v8 = false, bool fpv5 = false);

}  // namespace fluffy

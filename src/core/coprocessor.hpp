// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace fluffy {

// One instruction for a coprocessor on a Cortex-M33's coprocessor interface, or one of its
// custom instructions (CDE). The core has checked CPACR and NSACR and read the operands; the
// coprocessor does the work and gives the result back.
struct CoprocessorCall {
  enum class Kind : std::uint8_t {
    Mcr,   // Writes n (Rt) to the coprocessor.
    Mrc,   // Reads d (into Rt, or into APSR.NZCV from bits 31:28 if `to_flags`).
    Mcrr,  // Writes n: Rt in the low word, Rt2 in the high one.
    Mrrc,  // Reads d, the same way round.
    Cdp,   // An operation inside the coprocessor.
    // Custom instructions. d is the destination's value before (for the accumulating forms)
    // and its result after: a core register, or with `dual` a pair (Rd low, Rd+1 high).
    Cx1,  // d = f(imm), or f(d, imm)
    Cx2,  // d = f(n, imm), or f(d, n, imm)
    Cx3,  // d = f(n, m, imm), or f(d, n, m, imm)
    // Floating-point custom instructions: single-precision, or with `dual` double.
    // Note: Vcx2 takes its source register in m (Arm VCX2 Sd, Sm, #imm).
    Vcx1,  // d = f(imm), or f(d, imm)
    Vcx2,  // d = f(m, imm), or f(d, m, imm)
    Vcx3,  // d = f(n, m, imm), or f(d, n, m, imm)
  };
  Kind kind = Kind::Cdp;
  std::uint8_t number = 0;  // The coprocessor: 0 to 7.
  // MCR2, MRC2, MCRR2, MRRC2 and CDP2 (instruction bit 28); for CDE, the accumulating forms.
  bool two = false;
  bool dual = false;
  bool to_flags = false;  // MRC to APSR_nzcv, or CX1 to CX3 with APSR_nzcv as Rd.
  bool secure = true;     // The state of the code that ran it.
  bool privileged = true;
  // The fields of MCR to CDP, as the instruction has them.
  std::uint8_t opc1 = 0;
  std::uint8_t opc2 = 0;
  std::uint8_t crd = 0;
  std::uint8_t crn = 0;
  std::uint8_t crm = 0;
  std::uint32_t imm = 0;  // CDE only.
  std::uint64_t d = 0;
  std::uint64_t n = 0;
  std::uint64_t m = 0;
  // Cycles the coprocessor holds the core for, after the first.
  std::uint32_t stall = 0;
};

// A coprocessor, or a set of custom instructions, attached to one core with Cpu::attach. It
// is called on the thread running the system, at the instruction's cycle.
class Coprocessor {
 public:
  virtual ~Coprocessor() = default;
  // False if the coprocessor does not accept the instruction: an UNDEFINSTR UsageFault.
  virtual bool execute(CoprocessorCall& call) = 0;
  // When the core resets.
  virtual void reset() {}
};

}  // namespace fluffy

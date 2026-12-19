// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

// Arm floating-point arithmetic, bit for bit:
// results, NaN propagation, flush-to-zero, rounding modes and the cumulative exception flags.
// Values are IEEE 754 binary64, binary32 or binary16 bit patterns. Every function takes the FPSCR,
// reads its mode bits and sets its flag bits.
namespace fluffy::fpu {

// FPSCR bits.
inline constexpr std::uint32_t kInvalid = 1U;                // IOC
inline constexpr std::uint32_t kDivideByZero = 2U;           // DZC
inline constexpr std::uint32_t kOverflow = 4U;               // OFC
inline constexpr std::uint32_t kUnderflow = 8U;              // UFC
inline constexpr std::uint32_t kInexact = 16U;               // IXC
inline constexpr std::uint32_t kInputDenormal = 128U;        // IDC
inline constexpr std::uint32_t kAlternativeHalf = 1U << 26;  // AHP
inline constexpr std::uint32_t kDefaultNan = 1U << 25;       // DN
inline constexpr std::uint32_t kFlushToZero = 1U << 24;      // FZ

// FPSCR's four modes, then ties away from zero, which only FPv5's VRINTA and VCVTA use.
enum class Rounding : unsigned { Nearest, PlusInfinity, MinusInfinity, Zero, TiesAway };

[[nodiscard]] constexpr Rounding rounding(std::uint32_t fpscr) {
  return static_cast<Rounding>(fpscr >> 22 & 3);
}

inline constexpr std::uint32_t kSign = 0x8000'0000U;

// b is negated for subtraction after any NaN in it has been chosen.
std::uint32_t add(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr);
std::uint32_t sub(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr);
std::uint32_t mul(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr);
std::uint32_t div(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr);
std::uint32_t sqrt(std::uint32_t a, std::uint32_t& fpscr);
// addend + a * b, rounded once.
std::uint32_t fused_mul_add(std::uint32_t addend, std::uint32_t a, std::uint32_t b,
                            std::uint32_t& fpscr);
// The flags NZCV, in bits 31 to 28. A quiet NaN is an invalid operation only if `signal`.
std::uint32_t compare(std::uint32_t a, std::uint32_t b, bool signal, std::uint32_t& fpscr);

// To a fixed-point number of `size` bits (16 or 32) with `fraction` fraction bits, which
// saturates. A 16-bit result is extended to 32 bits as its signedness says.
std::uint32_t to_fixed(std::uint32_t a, bool is_unsigned, unsigned size, unsigned fraction,
                       Rounding mode, std::uint32_t& fpscr);
// From the low `size` bits of `value`.
std::uint32_t from_fixed(std::uint32_t value, bool is_unsigned, unsigned size, unsigned fraction,
                         Rounding mode, std::uint32_t& fpscr);
// FPv5: to an integral value, still in floating point. Inexact only if `exact`, as for
// VRINTX.
std::uint32_t round_to_integral(std::uint32_t a, Rounding mode, bool exact, std::uint32_t& fpscr);
// FPv5: IEEE 754-2008's maxNum and minNum, which prefer a number to a quiet NaN.
std::uint32_t max_number(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr);
std::uint32_t min_number(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr);

// To and from half precision, IEEE or Arm's alternative format as AHP says.
std::uint16_t to_half(std::uint32_t a, std::uint32_t& fpscr);
std::uint32_t from_half(std::uint16_t h, std::uint32_t& fpscr);

namespace binary64 {
// b is negated for subtraction after any NaN in it has been chosen.
std::uint64_t add(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr);
std::uint64_t sub(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr);
std::uint64_t mul(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr);
std::uint64_t div(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr);
std::uint64_t sqrt(std::uint64_t a, std::uint32_t& fpscr);
// addend + a * b, rounded once.
std::uint64_t fused_mul_add(std::uint64_t addend, std::uint64_t a, std::uint64_t b,
                            std::uint32_t& fpscr);
// The flags NZCV, in bits 31 to 28. A quiet NaN is an invalid operation only if `signal`.
std::uint32_t compare(std::uint64_t a, std::uint64_t b, bool signal, std::uint32_t& fpscr);

// To a fixed-point number of `size` bits (16 or 32) with `fraction` fraction bits, which
// saturates. A 16-bit result is extended to 32 bits as its signedness says.
std::uint32_t to_fixed(std::uint64_t a, bool is_unsigned, unsigned size, unsigned fraction,
                       Rounding mode, std::uint32_t& fpscr);
// From the low `size` bits of `value`.
std::uint64_t from_fixed(std::uint32_t value, bool is_unsigned, unsigned size, unsigned fraction,
                         Rounding mode, std::uint32_t& fpscr);
// FPv5: to an integral value, still in floating point. Inexact only if `exact`, as for
// VRINTX.
std::uint64_t round_to_integral(std::uint64_t a, Rounding mode, bool exact, std::uint32_t& fpscr);
// FPv5: IEEE 754-2008's maxNum and minNum, which prefer a number to a quiet NaN.
std::uint64_t max_number(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr);
std::uint64_t min_number(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr);

// To and from half precision, IEEE or Arm's alternative format as AHP says.
std::uint16_t to_half(std::uint64_t a, std::uint32_t& fpscr);
std::uint64_t from_half(std::uint16_t h, std::uint32_t& fpscr);

std::uint64_t widen(std::uint32_t bits, std::uint32_t& fpscr);
std::uint32_t narrow(std::uint64_t bits, std::uint32_t& fpscr);
}  // namespace binary64

// The value of VMOV's 8-bit immediate.
[[nodiscard]] constexpr std::uint32_t expand_immediate(std::uint32_t imm8) {
  return (imm8 & 0x80U) << 24 | ((imm8 & 0x40U) != 0 ? 0x3E00'0000U : 0x4000'0000U) |
         (imm8 & 0x3FU) << 19;
}

}  // namespace fluffy::fpu

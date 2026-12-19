// SPDX-License-Identifier: Apache-2.0
#include "core/fpu.hpp"

#include <gtest/gtest.h>

#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <random>

namespace fluffy::fpu {
namespace {

constexpr std::uint32_t kDefault = 0x7FC0'0000;
constexpr std::uint32_t kInf = 0x7F80'0000;
constexpr std::uint32_t kOne = 0x3F80'0000;
constexpr std::uint32_t kMinNormal = 0x0080'0000;

std::uint32_t bits(float x) { return std::bit_cast<std::uint32_t>(x); }
float value(std::uint32_t x) { return std::bit_cast<float>(x); }

// Numbers of every kind, often near the edges of the range.
std::uint32_t random_number(std::mt19937& engine) {
  const auto random = [&engine] { return static_cast<std::uint32_t>(engine()); };
  const std::uint32_t sign = (random() & 1) << 31;
  std::uint32_t exponent = 0;
  switch (random() % 8) {
    case 0:
      exponent = random() % 4;  // Denormal or tiny.
      break;
    case 1:
      exponent = 250 + random() % 5;  // Huge.
      break;
    case 2:
      exponent = 120 + random() % 16;
      break;
    default:
      exponent = 1 + random() % 254;
      break;
  }
  std::uint32_t fraction = random() & 0x7F'FFFF;
  if (random() % 4 == 0) fraction &= 0x7F'0000;  // Few bits, so results are often exact.
  return sign | exponent << 23 | fraction;
}

std::uint32_t host_flags() {
  std::uint32_t flags = 0;
  if (std::fetestexcept(FE_INVALID) != 0) flags |= kInvalid;
  if (std::fetestexcept(FE_DIVBYZERO) != 0) flags |= kDivideByZero;
  if (std::fetestexcept(FE_OVERFLOW) != 0) flags |= kOverflow;
  if (std::fetestexcept(FE_UNDERFLOW) != 0) flags |= kUnderflow;
  if (std::fetestexcept(FE_INEXACT) != 0) flags |= kInexact;
  return flags;
}

// The host follows IEEE 754 as Arm does, except that it detects tininess after rounding, and
// its default NaN is negative.
TEST(Fpu, MatchesTheHostOnNumbers) {
  std::mt19937 random(7);
  const int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
  for (unsigned mode = 0; mode < 4; ++mode) {
    for (int i = 0; i < 200'000; ++i) {
      const std::uint32_t a = random_number(random);
      const std::uint32_t b = random_number(random);
      const std::uint32_t c = random_number(random);
      const unsigned op = static_cast<unsigned>(i) % 6;
      volatile float x = value(a);
      volatile float y = value(b);
      volatile float z = value(c);
      std::fesetround(modes[mode]);
      std::feclearexcept(FE_ALL_EXCEPT);
      volatile float expected = 0;
      switch (op) {
        case 0:
          expected = x + y;
          break;
        case 1:
          expected = x - y;
          break;
        case 2:
          expected = x * y;
          break;
        case 3:
          expected = x / y;
          break;
        case 4:
          expected = std::sqrt(x);
          break;
        default:
          expected = std::fma(x, y, z);
          break;
      }
      std::uint32_t host = host_flags();
      std::fesetround(FE_TONEAREST);
      std::uint32_t fpscr = mode << 22;
      std::uint32_t result = 0;
      switch (op) {
        case 0:
          result = add(a, b, fpscr);
          break;
        case 1:
          result = sub(a, b, fpscr);
          break;
        case 2:
          result = mul(a, b, fpscr);
          break;
        case 3:
          result = div(a, b, fpscr);
          break;
        case 4:
          result = sqrt(a, fpscr);
          break;
        default:
          result = fused_mul_add(c, a, b, fpscr);
          break;
      }
      const std::uint32_t want = std::isnan(expected) ? kDefault : bits(expected);
      // Tininess differs only for results that round to the smallest normal.
      if ((result & 0x7FFF'FFFF) == kMinNormal) {
        host &= ~kUnderflow;
        fpscr &= ~kUnderflow;
      }
      ASSERT_EQ(result, want) << "op " << op << " mode " << mode << std::hex << " a " << a << " b "
                              << b << " c " << c;
      ASSERT_EQ(fpscr & 0x1F, host)
          << "op " << op << " mode " << mode << std::hex << " a " << a << " b " << b << " c " << c;
    }
  }
}

TEST(Fpu, DoubleRoundingAndFlags) {
  std::mt19937_64 random(723);
  const auto finite = [&]() {
    auto word = random();
    if ((word >> 52 & 0x7ff) == 0x7ff) word ^= 1ULL << 52;
    return word;
  };
  const int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
  for (unsigned mode = 0; mode < 4; ++mode) {
    for (unsigned i = 0; i < 50000; ++i) {
      const auto a = finite(), b = finite(), c = finite();
      volatile double x = std::bit_cast<double>(a);
      volatile double y = std::bit_cast<double>(b);
      volatile double z = std::bit_cast<double>(c);
      std::fesetround(modes[mode]);
      std::feclearexcept(FE_ALL_EXCEPT);
      volatile double expected = 0;
      switch (i % 6) {
        case 0:
          expected = x + y;
          break;
        case 1:
          expected = x - y;
          break;
        case 2:
          expected = x * y;
          break;
        case 3:
          expected = x / y;
          break;
        case 4:
          expected = std::sqrt(x);
          break;
        default:
          expected = std::fma(x, y, z);
          break;
      }
      auto flags = host_flags();
      std::fesetround(FE_TONEAREST);
      std::uint32_t f = mode << 22;
      std::uint64_t result = 0;
      switch (i % 6) {
        case 0:
          result = binary64::add(a, b, f);
          break;
        case 1:
          result = binary64::sub(a, b, f);
          break;
        case 2:
          result = binary64::mul(a, b, f);
          break;
        case 3:
          result = binary64::div(a, b, f);
          break;
        case 4:
          result = binary64::sqrt(a, f);
          break;
        default:
          result = binary64::fused_mul_add(c, a, b, f);
          break;
      }
      if ((result << 1) == (1ULL << 53)) {
        flags &= ~kUnderflow;
        f &= ~kUnderflow;
      }
      ASSERT_EQ(result, std::isnan(expected) ? 0x7ff8000000000000ULL
                                             : std::bit_cast<std::uint64_t>(expected))
          << i;
      ASSERT_EQ(f & 31, flags) << i;
    }
  }
}

TEST(Fpu, DoubleConversionsAndSpecialValues) {
  std::uint32_t f = 0;
  EXPECT_EQ(binary64::widen(0x7f800001, f), 0x7ff8000020000000ULL);
  EXPECT_EQ(f, kInvalid);
  f = kDefaultNan;
  EXPECT_EQ(binary64::narrow(0xfff9000000000000ULL, f), kDefault);
  f = kFlushToZero;
  EXPECT_EQ(binary64::mul(1, 0xbff0000000000000ULL, f), 1ULL << 63);
  EXPECT_EQ(f, kFlushToZero | kInputDenormal);
  f = 0;
  EXPECT_EQ(binary64::narrow(0x3ff0000010000000ULL, f), kOne);
  EXPECT_EQ(f, kInexact);
  f = 1U << 22;
  EXPECT_EQ(binary64::narrow(0x3ff0000010000000ULL, f), kOne + 1);
  EXPECT_EQ(binary64::from_half(0x3c00, f), 0x3ff0000000000000ULL);
  EXPECT_EQ(binary64::to_half(0x3ff0000000000000ULL, f), 0x3c00);
}

TEST(Fpu, NaNs) {
  constexpr std::uint32_t kQuiet = 0x7FC0'1234;
  constexpr std::uint32_t kSignalling = 0xFF80'5678;
  std::uint32_t fpscr = 0;
  EXPECT_EQ(add(kOne, kQuiet, fpscr), kQuiet);
  EXPECT_EQ(fpscr, 0U);
  // A signalling NaN wins over an earlier quiet one, and becomes quiet.
  EXPECT_EQ(add(kQuiet, kSignalling, fpscr), 0xFFC0'5678U);
  EXPECT_EQ(fpscr, kInvalid);
  // Subtraction does not change the sign of a NaN.
  fpscr = 0;
  EXPECT_EQ(sub(kOne, kQuiet, fpscr), kQuiet);
  // Default NaN mode.
  fpscr = kDefaultNan;
  EXPECT_EQ(mul(kQuiet, kOne, fpscr), kDefault);
  // Fused: the addend comes first, and a quiet NaN plus infinity times zero is invalid.
  fpscr = 0;
  EXPECT_EQ(fused_mul_add(kQuiet, 0x7FC0'0001, kOne, fpscr), kQuiet);
  EXPECT_EQ(fused_mul_add(kQuiet, kInf, 0, fpscr), kDefault);
  EXPECT_EQ(fpscr, kInvalid);
  fpscr = 0;
  EXPECT_EQ(sqrt(0xBF80'0000, fpscr), kDefault);
  EXPECT_EQ(fpscr, kInvalid);
  fpscr = 0;
  EXPECT_EQ(sqrt(0x8000'0000, fpscr), 0x8000'0000U);
  EXPECT_EQ(fpscr, 0U);
}

TEST(Fpu, FlushToZero) {
  std::uint32_t fpscr = kFlushToZero;
  EXPECT_EQ(add(0x0000'0001, kOne, fpscr), kOne);
  EXPECT_EQ(fpscr, kFlushToZero | kInputDenormal);
  // Tiny results become zero with only the underflow flag.
  fpscr = kFlushToZero;
  EXPECT_EQ(mul(0x0080'0000, 0x3F00'0000, fpscr), 0U);
  EXPECT_EQ(fpscr, kFlushToZero | kUnderflow);
  // Tininess is before rounding, without flushing too.
  fpscr = 0;
  EXPECT_EQ(mul(0x007F'FFFF, 0x3F80'0001, fpscr), kMinNormal);
  EXPECT_EQ(fpscr, kUnderflow | kInexact);
}

TEST(Fpu, Compare) {
  std::uint32_t fpscr = 0;
  EXPECT_EQ(compare(kOne, kOne, false, fpscr), 0x6000'0000U);
  EXPECT_EQ(compare(0, 0x8000'0000, false, fpscr), 0x6000'0000U);
  EXPECT_EQ(compare(0xBF80'0000, kOne, false, fpscr), 0x8000'0000U);
  EXPECT_EQ(compare(kInf, kOne, false, fpscr), 0x2000'0000U);
  EXPECT_EQ(compare(kDefault, kOne, false, fpscr), 0x3000'0000U);
  EXPECT_EQ(fpscr, 0U);
  EXPECT_EQ(compare(kDefault, kOne, true, fpscr), 0x3000'0000U);
  EXPECT_EQ(fpscr, kInvalid);
}

TEST(Fpu, Conversions) {
  std::uint32_t fpscr = 0;
  EXPECT_EQ(to_fixed(0x4020'0000, false, 32, 0, Rounding::Zero, fpscr), 2U);  // 2.5
  EXPECT_EQ(fpscr, kInexact);
  fpscr = 0;
  EXPECT_EQ(to_fixed(0x4020'0000, false, 32, 0, Rounding::Nearest, fpscr), 2U);
  EXPECT_EQ(to_fixed(0x4060'0000, false, 32, 0, Rounding::Nearest, fpscr), 4U);  // 3.5
  EXPECT_EQ(to_fixed(0xC060'0000, false, 32, 0, Rounding::MinusInfinity, fpscr), 0xFFFF'FFFCU);
  fpscr = 0;
  EXPECT_EQ(to_fixed(0x4F00'0000, false, 32, 0, Rounding::Zero, fpscr), 0x7FFF'FFFFU);  // 2^31
  EXPECT_EQ(fpscr, kInvalid);
  fpscr = 0;
  EXPECT_EQ(to_fixed(0xCF00'0000, false, 32, 0, Rounding::Zero, fpscr), 0x8000'0000U);
  EXPECT_EQ(fpscr, 0U);
  EXPECT_EQ(to_fixed(0xBF80'0000, true, 32, 0, Rounding::Zero, fpscr), 0U);
  EXPECT_EQ(fpscr, kInvalid);
  fpscr = 0;
  EXPECT_EQ(to_fixed(0xBE80'0000, true, 32, 0, Rounding::Zero, fpscr), 0U);  // -0.25
  EXPECT_EQ(fpscr, kInexact);
  fpscr = 0;
  EXPECT_EQ(to_fixed(kDefault, false, 32, 0, Rounding::Zero, fpscr), 0U);
  EXPECT_EQ(fpscr, kInvalid);
  fpscr = 0;
  // Fixed point: -1.5 with 8 fraction bits in 16 bits, sign-extended.
  EXPECT_EQ(to_fixed(0xBFC0'0000, false, 16, 8, Rounding::Zero, fpscr), 0xFFFF'FE80U);
  EXPECT_EQ(from_fixed(0xFE80, false, 16, 8, Rounding::Nearest, fpscr), 0xBFC0'0000U);
  EXPECT_EQ(fpscr, 0U);
  EXPECT_EQ(from_fixed(0xFFFF'FFFF, true, 32, 0, Rounding::Nearest, fpscr), 0x4F80'0000U);
  EXPECT_EQ(fpscr, kInexact);
  fpscr = 0;
  EXPECT_EQ(from_fixed(0xFFFF'FFFF, true, 32, 0, Rounding::Zero, fpscr), 0x4F7F'FFFFU);
}

TEST(Fpu, HalfPrecision) {
  std::uint32_t fpscr = 0;
  EXPECT_EQ(to_half(kOne, fpscr), 0x3C00U);
  EXPECT_EQ(from_half(0x3C00, fpscr), kOne);
  EXPECT_EQ(from_half(0x0001, fpscr), 0x3380'0000U);  // The smallest denormal, 2^-24.
  EXPECT_EQ(to_half(0x3380'0000, fpscr), 0x0001U);
  EXPECT_EQ(fpscr, 0U);
  EXPECT_EQ(to_half(0x4780'0000, fpscr), 0x7C00U);  // 65536 overflows.
  EXPECT_EQ(fpscr, kOverflow | kInexact);
  fpscr = kAlternativeHalf;
  EXPECT_EQ(to_half(0x4780'0000, fpscr), 0x7C00U);  // Fine in Arm's format.
  EXPECT_EQ(from_half(0x7C00, fpscr), 0x4780'0000U);
  EXPECT_EQ(to_half(kInf, fpscr), 0x7FFFU);
  EXPECT_EQ(fpscr, kAlternativeHalf | kInvalid);
  fpscr = 0;
  EXPECT_EQ(to_half(0x7F80'2001, fpscr), 0x7E01U);  // Signalling, made quiet.
  EXPECT_EQ(fpscr, kInvalid);
  fpscr = 0;
  EXPECT_EQ(from_half(0xFD00, fpscr), 0xFFE0'0000U);
  EXPECT_EQ(fpscr, kInvalid);
}

TEST(Fpu, Immediates) {
  EXPECT_EQ(expand_immediate(0x70), kOne);          // 1.0
  EXPECT_EQ(expand_immediate(0x00), 0x4000'0000U);  // 2.0
  EXPECT_EQ(expand_immediate(0xF8), 0xBFC0'0000U);  // -1.5
}

}  // namespace
}  // namespace fluffy::fpu

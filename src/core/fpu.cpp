// SPDX-License-Identifier: Apache-2.0
#include "core/fpu.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <utility>

namespace fluffy::fpu {
namespace {

__extension__ using Wide = unsigned __int128;  // GCC and Clang have it.

constexpr std::uint32_t kQuietNan = 0x7FC0'0000U;
constexpr std::uint32_t kInfinity = 0x7F80'0000U;

enum class Type : std::uint8_t { Zero, Number, Infinity, Quiet, Signalling };

// A number is mant * 2^exp.
struct Value {
  Type type = Type::Zero;
  bool sign = false;
  int exp = 0;
  std::uint64_t mant = 0;
};

// A denormal input is zero in flush-to-zero mode.
Value unpack(std::uint32_t x, std::uint32_t& fpscr) {
  const bool sign = (x >> 31) != 0;
  const unsigned e = x >> 23 & 0xFF;
  const std::uint32_t f = x & 0x7F'FFFF;
  if (e == 0) {
    if (f == 0) return {Type::Zero, sign, 0, 0};
    if ((fpscr & kFlushToZero) != 0) {
      fpscr |= kInputDenormal;
      return {Type::Zero, sign, 0, 0};
    }
    return {Type::Number, sign, -149, f};
  }
  if (e == 0xFF) {
    if (f == 0) return {Type::Infinity, sign, 0, 0};
    return {(f & 0x40'0000) != 0 ? Type::Quiet : Type::Signalling, sign, 0, 0};
  }
  return {Type::Number, sign, static_cast<int>(e) - 150, f | 0x80'0000U};
}

bool is_nan(const Value& v) { return v.type == Type::Quiet || v.type == Type::Signalling; }

std::uint32_t signed_zero(bool sign) { return sign ? kSign : 0; }
std::uint32_t infinity(bool sign) { return signed_zero(sign) | kInfinity; }

std::uint32_t invalid(std::uint32_t& fpscr) {
  fpscr |= kInvalid;
  return kQuietNan;
}

// A NaN operand becomes the result, made quiet, or the default NaN.
std::uint32_t nan_result(const Value& v, std::uint32_t x, std::uint32_t& fpscr) {
  if (v.type == Type::Signalling) fpscr |= kInvalid;
  return (fpscr & kDefaultNan) != 0 ? kQuietNan : x | 0x40'0000U;
}

// Chooses the NaN result of an operation, if any: the first signalling NaN, or else the
// first quiet one.
template <std::size_t N>
bool nans(const std::array<Value, N>& v, const std::array<std::uint32_t, N>& x,
          std::uint32_t& fpscr, std::uint32_t& result) {
  for (const Type type : {Type::Signalling, Type::Quiet}) {
    for (std::size_t i = 0; i < N; ++i) {
      if (v[i].type == type) {
        result = nan_result(v[i], x[i], fpscr);
        return true;
      }
    }
  }
  return false;
}

struct Format {
  int width;
  int fraction;
  int bias;
  std::uint64_t max_biased;  // Of a finite number.
  bool flush;                // Whether FZ applies to results.
  bool alternative;          // Arm's half precision, with no infinity or NaN.
};
constexpr Format kSingle{32, 23, 127, 254, true, false};
constexpr Format kHalf{16, 10, 15, 30, false, false};
constexpr Format kArmHalf{16, 10, 15, 31, false, true};

// Rounds mant * 2^exp, where mant is not zero. `sticky` stands for nonzero bits below mant.
// Tininess is detected before rounding.
std::uint32_t round(bool sign, int exp, std::uint64_t mant, bool sticky, std::uint32_t& fpscr,
                    Rounding mode, const Format& format = kSingle) {
  const int lead = std::countl_zero(mant);
  mant <<= lead;
  exp -= lead;
  const int top = exp + 63;  // The exponent of the leading bit.
  const int min_exp = 1 - format.bias;
  const std::uint32_t sign_bit = sign ? 1U << (format.width - 1) : 0;
  const bool tiny = top < min_exp;
  if (tiny && format.flush && (fpscr & kFlushToZero) != 0) {
    fpscr |= kUnderflow;
    return sign_bit;
  }
  int shift = 63 - format.fraction;
  std::uint64_t field = 0;  // The exponent field, less one for the leading bit.
  if (tiny) {
    shift += min_exp - top;
  } else {
    field = static_cast<std::uint64_t>(top + format.bias - 1);
  }
  std::uint64_t kept = 0;
  bool half = false;
  if (shift < 64) {
    kept = mant >> shift;
    half = (mant >> (shift - 1) & 1) != 0;
    sticky = sticky || (mant & ((std::uint64_t{1} << (shift - 1)) - 1)) != 0;
  } else if (shift == 64) {
    half = (mant >> 63) != 0;
    sticky = sticky || (mant << 1) != 0;
  } else {
    sticky = true;
  }
  const bool inexact = half || sticky;
  bool up = false;
  switch (mode) {
    case Rounding::Nearest:
      up = half && (sticky || (kept & 1) != 0);
      break;
    case Rounding::PlusInfinity:
      up = inexact && !sign;
      break;
    case Rounding::MinusInfinity:
      up = inexact && sign;
      break;
    case Rounding::Zero:
      break;
    case Rounding::TiesAway:
      up = half;
      break;
  }
  kept += up ? 1 : 0;
  if (tiny && inexact) fpscr |= kUnderflow;
  const std::uint64_t bits = (field << format.fraction) + kept;
  if ((bits >> format.fraction) > format.max_biased) {
    const std::uint32_t largest = static_cast<std::uint32_t>(
        (format.max_biased << format.fraction) | ((std::uint64_t{1} << format.fraction) - 1));
    if (format.alternative) {
      fpscr |= kInvalid;
      return sign_bit | largest;
    }
    fpscr |= kOverflow | kInexact;
    const bool to_infinity = mode == Rounding::Nearest || mode == Rounding::TiesAway ||
                             (mode == Rounding::PlusInfinity && !sign) ||
                             (mode == Rounding::MinusInfinity && sign);
    return sign_bit |
           (to_infinity ? static_cast<std::uint32_t>((format.max_biased + 1) << format.fraction)
                        : largest);
  }
  if (inexact) fpscr |= kInexact;
  return sign_bit | static_cast<std::uint32_t>(bits);
}

std::uint32_t round_wide(bool sign, int exp, Wide mant, std::uint32_t& fpscr, Rounding mode) {
  const auto high = static_cast<std::uint64_t>(mant >> 64);
  if (high == 0) return round(sign, exp, static_cast<std::uint64_t>(mant), false, fpscr, mode);
  const int shift = 64 - std::countl_zero(high);
  const bool sticky = (mant & ((Wide{1} << shift) - 1)) != 0;
  return round(sign, exp + shift, static_cast<std::uint64_t>(mant >> shift), sticky, fpscr, mode);
}

struct Exact {
  bool sign = false;
  int exp = 0;
  Wide mant = 0;
};

int leading_zeros(Wide x) {
  const auto high = static_cast<std::uint64_t>(x >> 64);
  return high != 0 ? std::countl_zero(high) : 64 + std::countl_zero(static_cast<std::uint64_t>(x));
}

// Rounds x + y. Each is a value of at most 64 bits.
std::uint32_t sum(Exact x, Exact y, std::uint32_t& fpscr) {
  const Rounding mode = rounding(fpscr);
  if (x.mant == 0 && y.mant == 0) {
    return x.sign == y.sign ? signed_zero(x.sign) : signed_zero(mode == Rounding::MinusInfinity);
  }
  if (x.mant == 0) return round_wide(y.sign, y.exp, y.mant, fpscr, mode);
  if (y.mant == 0) return round_wide(x.sign, x.exp, x.mant, fpscr, mode);
  // Leading bits at bit 125, leaving room for a carry.
  for (Exact* v : {&x, &y}) {
    const int shift = leading_zeros(v->mant) - 2;
    v->mant <<= shift;
    v->exp -= shift;
  }
  if (x.exp < y.exp) std::swap(x, y);
  const int distance = x.exp - y.exp;
  if (distance >= 126) {
    y.mant = 1;  // Far below what rounding can see, but not zero.
  } else if (distance > 0) {
    const bool lost = (y.mant & ((Wide{1} << distance) - 1)) != 0;
    y.mant = (y.mant >> distance) | (lost ? 1 : 0);
  }
  Wide mant = 0;
  bool sign = x.sign;
  if (x.sign == y.sign) {
    mant = x.mant + y.mant;
  } else if (x.mant >= y.mant) {
    mant = x.mant - y.mant;
  } else {
    mant = y.mant - x.mant;
    sign = y.sign;
  }
  if (mant == 0) return signed_zero(mode == Rounding::MinusInfinity);
  return round_wide(sign, x.exp, mant, fpscr, mode);
}

Exact exact(const Value& v) { return {v.sign, v.exp, v.mant}; }

std::uint32_t add_or_sub(std::uint32_t a, std::uint32_t b, bool negate, std::uint32_t& fpscr) {
  const Value va = unpack(a, fpscr);
  const Value vb = unpack(b, fpscr);
  if (std::uint32_t result = 0; nans<2>({va, vb}, {a, b}, fpscr, result)) return result;
  const bool sign_b = vb.sign != negate;
  if (va.type == Type::Infinity && vb.type == Type::Infinity && va.sign != sign_b) {
    return invalid(fpscr);
  }
  if (va.type == Type::Infinity) return infinity(va.sign);
  if (vb.type == Type::Infinity) return infinity(sign_b);
  return sum(exact(va), {sign_b, vb.exp, vb.mant}, fpscr);
}

// Moves the leading bit of a nonzero number to bit 23.
void normalise(Value& v) {
  const int shift = std::countl_zero(v.mant) - 40;
  v.mant <<= shift;
  v.exp -= shift;
}

std::uint64_t square_root(std::uint64_t x) {
  auto root = static_cast<std::uint64_t>(std::sqrt(static_cast<double>(x)));
  while (root * root > x) --root;
  while ((root + 1) * (root + 1) <= x) ++root;
  return root;
}

}  // namespace

std::uint32_t add(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return add_or_sub(a, b, false, fpscr);
}

std::uint32_t sub(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return add_or_sub(a, b, true, fpscr);
}

std::uint32_t mul(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  const Value va = unpack(a, fpscr);
  const Value vb = unpack(b, fpscr);
  if (std::uint32_t result = 0; nans<2>({va, vb}, {a, b}, fpscr, result)) return result;
  if ((va.type == Type::Infinity && vb.type == Type::Zero) ||
      (va.type == Type::Zero && vb.type == Type::Infinity)) {
    return invalid(fpscr);
  }
  const bool sign = va.sign != vb.sign;
  if (va.type == Type::Infinity || vb.type == Type::Infinity) return infinity(sign);
  if (va.type == Type::Zero || vb.type == Type::Zero) return signed_zero(sign);
  return round(sign, va.exp + vb.exp, va.mant * vb.mant, false, fpscr, rounding(fpscr));
}

std::uint32_t div(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  Value va = unpack(a, fpscr);
  Value vb = unpack(b, fpscr);
  if (std::uint32_t result = 0; nans<2>({va, vb}, {a, b}, fpscr, result)) return result;
  if ((va.type == Type::Infinity && vb.type == Type::Infinity) ||
      (va.type == Type::Zero && vb.type == Type::Zero)) {
    return invalid(fpscr);
  }
  const bool sign = va.sign != vb.sign;
  if (va.type == Type::Infinity || vb.type == Type::Zero) {
    if (va.type != Type::Infinity) fpscr |= kDivideByZero;
    return infinity(sign);
  }
  if (va.type == Type::Zero || vb.type == Type::Infinity) return signed_zero(sign);
  normalise(va);
  normalise(vb);
  const std::uint64_t numerator = va.mant << 40;
  return round(sign, va.exp - 40 - vb.exp, numerator / vb.mant, numerator % vb.mant != 0, fpscr,
               rounding(fpscr));
}

std::uint32_t sqrt(std::uint32_t a, std::uint32_t& fpscr) {
  Value v = unpack(a, fpscr);
  if (is_nan(v)) return nan_result(v, a, fpscr);
  if (v.type == Type::Zero) return signed_zero(v.sign);
  if (v.sign) return invalid(fpscr);
  if (v.type == Type::Infinity) return kInfinity;
  normalise(v);
  if ((v.exp & 1) != 0) {
    v.mant <<= 1;
    --v.exp;
  }
  v.mant <<= 38;
  v.exp -= 38;
  const std::uint64_t root = square_root(v.mant);
  return round(false, v.exp / 2, root, root * root != v.mant, fpscr, rounding(fpscr));
}

std::uint32_t fused_mul_add(std::uint32_t addend, std::uint32_t a, std::uint32_t b,
                            std::uint32_t& fpscr) {
  const Value vc = unpack(addend, fpscr);
  const Value va = unpack(a, fpscr);
  const Value vb = unpack(b, fpscr);
  const bool invalid_product = (va.type == Type::Infinity && vb.type == Type::Zero) ||
                               (va.type == Type::Zero && vb.type == Type::Infinity);
  if (std::uint32_t result = 0; nans<3>({vc, va, vb}, {addend, a, b}, fpscr, result)) {
    // A quiet NaN added to infinity times zero is still invalid.
    return vc.type == Type::Quiet && invalid_product ? invalid(fpscr) : result;
  }
  const bool sign = va.sign != vb.sign;
  const bool infinite = va.type == Type::Infinity || vb.type == Type::Infinity;
  const bool zero = va.type == Type::Zero || vb.type == Type::Zero;
  if (invalid_product || (vc.type == Type::Infinity && infinite && vc.sign != sign)) {
    return invalid(fpscr);
  }
  if (vc.type == Type::Infinity) return infinity(vc.sign);
  if (infinite) return infinity(sign);
  const Exact product =
      zero ? Exact{sign, 0, 0} : Exact{sign, va.exp + vb.exp, Wide{va.mant} * vb.mant};
  return sum(exact(vc), product, fpscr);
}

std::uint32_t compare(std::uint32_t a, std::uint32_t b, bool signal, std::uint32_t& fpscr) {
  const Value va = unpack(a, fpscr);
  const Value vb = unpack(b, fpscr);
  if (is_nan(va) || is_nan(vb)) {
    if (signal || va.type == Type::Signalling || vb.type == Type::Signalling) fpscr |= kInvalid;
    return 0x3000'0000;
  }
  // No NaNs, and denormals flushed, so the host compares exactly.
  const auto x = std::bit_cast<float>(va.type == Type::Zero ? a & kSign : a);
  const auto y = std::bit_cast<float>(vb.type == Type::Zero ? b & kSign : b);
  if (x == y) return 0x6000'0000;
  return x < y ? 0x8000'0000 : 0x2000'0000;
}

std::uint32_t to_fixed(std::uint32_t a, bool is_unsigned, unsigned size, unsigned fraction,
                       Rounding mode, std::uint32_t& fpscr) {
  const Value v = unpack(a, fpscr);
  if (is_nan(v)) {
    fpscr |= kInvalid;
    return 0;
  }
  bool overflow = v.type == Type::Infinity;
  bool inexact = false;
  std::uint64_t magnitude = 0;
  if (v.type == Type::Number) {
    const int shift = v.exp + static_cast<int>(fraction);
    if (shift > 40) {
      overflow = true;
    } else if (shift >= 0) {
      magnitude = v.mant << shift;
    } else {
      const int drop = -shift;
      std::uint64_t kept = 0;
      bool half = false;
      bool sticky = false;
      if (drop < 64) {
        kept = v.mant >> drop;
        half = (v.mant >> (drop - 1) & 1) != 0;
        sticky = (v.mant & ((std::uint64_t{1} << (drop - 1)) - 1)) != 0;
      } else {
        sticky = true;
      }
      inexact = half || sticky;
      bool up = false;
      switch (mode) {
        case Rounding::Nearest:
          up = half && (sticky || (kept & 1) != 0);
          break;
        case Rounding::PlusInfinity:
          up = inexact && !v.sign;
          break;
        case Rounding::MinusInfinity:
          up = inexact && v.sign;
          break;
        case Rounding::Zero:
          break;
        case Rounding::TiesAway:
          up = half;
          break;
      }
      magnitude = kept + (up ? 1 : 0);
    }
  }
  const std::uint64_t limit = std::uint64_t{1} << (size - (is_unsigned ? 0 : 1));
  if (!overflow) {
    if (is_unsigned) {
      overflow = v.sign ? magnitude != 0 : magnitude >= limit;
    } else {
      overflow = v.sign ? magnitude > limit : magnitude >= limit;
    }
  }
  std::uint64_t result = 0;
  if (overflow) {
    fpscr |= kInvalid;
    if (is_unsigned) {
      result = v.sign ? 0 : limit - 1;
    } else {
      result = v.sign ? ~limit + 1 : limit - 1;
    }
  } else {
    if (inexact) fpscr |= kInexact;
    result = v.sign ? ~magnitude + 1 : magnitude;
  }
  auto word = static_cast<std::uint32_t>(result);
  if (size == 16) {
    word &= 0xFFFF;
    if (!is_unsigned && (word & 0x8000) != 0) word |= 0xFFFF'0000U;
  }
  return word;
}

std::uint32_t from_fixed(std::uint32_t value, bool is_unsigned, unsigned size, unsigned fraction,
                         Rounding mode, std::uint32_t& fpscr) {
  std::int64_t number = 0;
  if (size == 16) {
    number = is_unsigned ? std::int64_t{value & 0xFFFF}
                         : std::int64_t{static_cast<std::int16_t>(value & 0xFFFF)};
  } else {
    number = is_unsigned ? std::int64_t{value} : std::int64_t{static_cast<std::int32_t>(value)};
  }
  if (number == 0) return 0;
  const bool sign = number < 0;
  const auto magnitude = static_cast<std::uint64_t>(sign ? -number : number);
  return round(sign, -static_cast<int>(fraction), magnitude, false, fpscr, mode);
}

std::uint32_t round_to_integral(std::uint32_t a, Rounding mode, bool exact,
                                std::uint32_t& fpscr) {
  const Value v = unpack(a, fpscr);
  if (is_nan(v)) return nan_result(v, a, fpscr);
  if (v.type == Type::Zero) return signed_zero(v.sign);
  if (v.type == Type::Infinity || v.exp >= 0) return a;  // Already integral.
  // Whole is the integer part, and half and sticky the fraction's top bit and the rest.
  const int drop = -v.exp;
  const std::uint64_t whole = drop < 64 ? v.mant >> drop : 0;
  const bool half = drop <= 64 && (v.mant >> (drop - 1) & 1) != 0;
  const bool sticky = drop > 64 || (v.mant & ((std::uint64_t{1} << (drop - 1)) - 1)) != 0;
  bool up = false;
  switch (mode) {
    case Rounding::Nearest:
      up = half && (sticky || (whole & 1) != 0);
      break;
    case Rounding::PlusInfinity:
      up = (half || sticky) && !v.sign;
      break;
    case Rounding::MinusInfinity:
      up = (half || sticky) && v.sign;
      break;
    case Rounding::Zero:
      break;
    case Rounding::TiesAway:
      up = half;
      break;
  }
  if (exact && (half || sticky)) fpscr |= kInexact;
  const std::uint64_t result = whole + (up ? 1 : 0);
  if (result == 0) return signed_zero(v.sign);
  std::uint32_t ignored = fpscr;  // Exact, as the result has at most 24 bits.
  return round(v.sign, 0, result, false, ignored, Rounding::Zero);
}

namespace {

// maxNum and minNum: a quiet NaN gives way to a number. Otherwise NaNs are handled as by
// any other operation, and +0 is greater than -0.
std::uint32_t max_or_min(std::uint32_t a, std::uint32_t b, bool max, std::uint32_t& fpscr) {
  Value va = unpack(a, fpscr);
  Value vb = unpack(b, fpscr);
  if (va.type == Type::Quiet && !is_nan(vb)) {
    a = max ? infinity(true) : infinity(false);
    va = unpack(a, fpscr);
  } else if (vb.type == Type::Quiet && !is_nan(va)) {
    b = max ? infinity(true) : infinity(false);
    vb = unpack(b, fpscr);
  }
  std::uint32_t result = 0;
  if (nans(std::array{va, vb}, std::array{a, b}, fpscr, result)) return result;
  if (va.type == Type::Zero && vb.type == Type::Zero) {
    return signed_zero(max ? va.sign && vb.sign : va.sign || vb.sign);
  }
  // Flushed denormals count as zeros.
  const auto x = std::bit_cast<float>(va.type == Type::Zero ? a & kSign : a);
  const auto y = std::bit_cast<float>(vb.type == Type::Zero ? b & kSign : b);
  const bool first = max ? x > y : x < y;
  const Value& chosen = first ? va : vb;
  if (chosen.type == Type::Zero) return signed_zero(chosen.sign);
  return first ? a : b;
}

}  // namespace

std::uint32_t max_number(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return max_or_min(a, b, true, fpscr);
}

std::uint32_t min_number(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return max_or_min(a, b, false, fpscr);
}

std::uint16_t to_half(std::uint32_t a, std::uint32_t& fpscr) {
  const bool alternative = (fpscr & kAlternativeHalf) != 0;
  const Value v = unpack(a, fpscr);
  const std::uint32_t sign = v.sign ? 0x8000 : 0;
  std::uint32_t result = 0;
  if (is_nan(v)) {
    if (alternative) {
      fpscr |= kInvalid;
      result = sign;
    } else {
      if (v.type == Type::Signalling) fpscr |= kInvalid;
      result = (fpscr & kDefaultNan) != 0 ? 0x7E00 : sign | 0x7E00 | (a >> 13 & 0x3FF);
    }
  } else if (v.type == Type::Infinity) {
    if (alternative) fpscr |= kInvalid;
    result = sign | (alternative ? 0x7FFF : 0x7C00);
  } else if (v.type == Type::Zero) {
    result = sign;
  } else {
    result =
        round(v.sign, v.exp, v.mant, false, fpscr, rounding(fpscr), alternative ? kArmHalf : kHalf);
  }
  return static_cast<std::uint16_t>(result);
}

std::uint32_t from_half(std::uint16_t h, std::uint32_t& fpscr) {
  const bool alternative = (fpscr & kAlternativeHalf) != 0;
  const bool sign = (h >> 15) != 0;
  const unsigned e = h >> 10 & 0x1F;
  const std::uint32_t f = h & 0x3FFU;
  if (e == 0) {
    if (f == 0) return signed_zero(sign);
    return round(sign, -24, f, false, fpscr, Rounding::Nearest);  // Exact.
  }
  if (e == 0x1F && !alternative) {
    if (f == 0) return infinity(sign);
    if ((f & 0x200) == 0) fpscr |= kInvalid;
    return (fpscr & kDefaultNan) != 0 ? kQuietNan : signed_zero(sign) | kQuietNan | f << 13;
  }
  return round(sign, static_cast<int>(e) - 25, f | 0x400, false, fpscr, Rounding::Nearest);
}

}  // namespace fluffy::fpu

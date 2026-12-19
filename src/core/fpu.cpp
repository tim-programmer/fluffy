// SPDX-License-Identifier: Apache-2.0
#include "core/fpu.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <type_traits>
#include <utility>

namespace fluffy::fpu {
namespace {

__extension__ using Wide = unsigned __int128;  // GCC and Clang have it.

enum class Type : std::uint8_t { Zero, Number, Infinity, Quiet, Signalling };

// A number is mant * 2^exp.
struct Value {
  Type type = Type::Zero;
  bool sign = false;
  int exp = 0;
  std::uint64_t mant = 0;
};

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

// The integer algorithms below share rounding, exception and NaN handling.
// A binary64 product needs 106 bits before the fused addition.
template <typename Word>
struct Arithmetic {
  static constexpr bool dp = sizeof(Word) == 8;
  using Float = std::conditional_t<dp, double, float>;
  using Product = std::conditional_t<dp, Wide, std::uint64_t>;
  static constexpr Format format = dp ? Format{64, 52, 1023, 2046, true, false} : kSingle;
  static constexpr int fraction_bits = format.fraction;
  static constexpr Word sign_mask = Word{1} << (format.width - 1);
  static constexpr Word hidden = Word{1} << fraction_bits;
  static constexpr Word quiet = hidden >> 1;
  static constexpr Word kInfinity = sign_mask - hidden;
  static constexpr Word kQuietNan = kInfinity | quiet;

  // A denormal input is zero in flush-to-zero mode.
  static Value unpack(Word x, std::uint32_t& fpscr) {
    const bool sign = (x & sign_mask) != 0;
    const auto e = (x & ~sign_mask) >> fraction_bits;
    const Word f = x & (hidden - 1);
    if (e == 0) {
      if (f == 0) return {Type::Zero, sign, 0, 0};
      if ((fpscr & kFlushToZero) != 0) {
        fpscr |= kInputDenormal;
        return {Type::Zero, sign, 0, 0};
      }
      return {Type::Number, sign, 1 - format.bias - fraction_bits, f};
    }
    if (e == format.max_biased + 1) {
      if (f == 0) return {Type::Infinity, sign, 0, 0};
      return {(f & quiet) != 0 ? Type::Quiet : Type::Signalling, sign, 0, 0};
    }
    return {Type::Number, sign, static_cast<int>(e) - format.bias - fraction_bits, f | hidden};
  }

  static bool is_nan(const Value& v) { return v.type == Type::Quiet || v.type == Type::Signalling; }

  static Word signed_zero(bool sign) { return sign ? sign_mask : 0; }
  static Word infinity(bool sign) { return signed_zero(sign) | kInfinity; }

  static Word invalid(std::uint32_t& fpscr) {
    fpscr |= kInvalid;
    return kQuietNan;
  }

  // A NaN operand becomes the result, made quiet, or the default NaN.
  static Word nan_result(const Value& v, Word x, std::uint32_t& fpscr) {
    if (v.type == Type::Signalling) fpscr |= kInvalid;
    return (fpscr & kDefaultNan) != 0 ? kQuietNan : x | quiet;
  }

  // Chooses the NaN result of an operation, if any: the first signalling NaN, or else the
  // first quiet one.
  template <std::size_t N>
  static bool nans(const std::array<Value, N>& v, const std::array<Word, N>& x,
                   std::uint32_t& fpscr, Word& result) {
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

  // Rounds mant * 2^exp, where mant is not zero. `sticky` stands for nonzero bits below mant.
  // Tininess is detected before rounding.
  static Word round(bool sign, int exp, std::uint64_t mant, bool sticky, std::uint32_t& fpscr,
                    Rounding mode, const Format& target = format) {
    const int lead = std::countl_zero(mant);
    mant <<= lead;
    exp -= lead;
    const int top = exp + 63;  // The exponent of the leading bit.
    const int min_exp = 1 - target.bias;
    const Word sign_bit = sign ? Word{1} << (target.width - 1) : 0;
    const bool tiny = top < min_exp;
    if (tiny && target.flush && (fpscr & kFlushToZero) != 0) {
      fpscr |= kUnderflow;
      return sign_bit;
    }
    int shift = 63 - target.fraction;
    std::uint64_t field = 0;  // The exponent field, less one for the leading bit.
    if (tiny) {
      shift += min_exp - top;
    } else {
      field = static_cast<std::uint64_t>(top + target.bias - 1);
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
    const std::uint64_t bits = (field << target.fraction) + kept;
    if ((bits >> target.fraction) > target.max_biased) {
      const Word largest = static_cast<Word>((target.max_biased << target.fraction) |
                                             ((std::uint64_t{1} << target.fraction) - 1));
      if (target.alternative) {
        fpscr |= kInvalid;
        return sign_bit | largest;
      }
      fpscr |= kOverflow | kInexact;
      const bool to_infinity = mode == Rounding::Nearest || mode == Rounding::TiesAway ||
                               (mode == Rounding::PlusInfinity && !sign) ||
                               (mode == Rounding::MinusInfinity && sign);
      return sign_bit | (to_infinity ? static_cast<Word>((target.max_biased + 1) << target.fraction)
                                     : largest);
    }
    if (inexact) fpscr |= kInexact;
    return sign_bit | static_cast<Word>(bits);
  }

  static Word round_wide(bool sign, int exp, Wide mant, std::uint32_t& fpscr, Rounding mode) {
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

  static int leading_zeros(Wide x) {
    const auto high = static_cast<std::uint64_t>(x >> 64);
    return high != 0 ? std::countl_zero(high)
                     : 64 + std::countl_zero(static_cast<std::uint64_t>(x));
  }

  // Rounds x + y. Each is a value of at most 106 bits.
  static Word sum(Exact x, Exact y, std::uint32_t& fpscr) {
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

  static Exact exact(const Value& v) { return {v.sign, v.exp, v.mant}; }

  static Word add_or_sub(Word a, Word b, bool negate, std::uint32_t& fpscr) {
    const Value va = unpack(a, fpscr);
    const Value vb = unpack(b, fpscr);
    if (Word result = 0; nans<2>({va, vb}, {a, b}, fpscr, result)) return result;
    const bool sign_b = vb.sign != negate;
    if (va.type == Type::Infinity && vb.type == Type::Infinity && va.sign != sign_b) {
      return invalid(fpscr);
    }
    if (va.type == Type::Infinity) return infinity(va.sign);
    if (vb.type == Type::Infinity) return infinity(sign_b);
    return sum(exact(va), {sign_b, vb.exp, vb.mant}, fpscr);
  }

  // Moves the leading bit of a nonzero number to the hidden bit.
  static void normalise(Value& v) {
    const int shift = std::countl_zero(v.mant) - (63 - fraction_bits);
    v.mant <<= shift;
    v.exp -= shift;
  }

  static std::uint64_t square_root(Product x) {
    auto root = static_cast<std::uint64_t>(std::sqrt(static_cast<double>(x)));
    while (Product{root} * root > x) --root;
    while (Product{root + 1} * (root + 1) <= x) ++root;
    return root;
  }

  static Word add(Word a, Word b, std::uint32_t& fpscr) { return add_or_sub(a, b, false, fpscr); }

  static Word sub(Word a, Word b, std::uint32_t& fpscr) { return add_or_sub(a, b, true, fpscr); }

  static Word mul(Word a, Word b, std::uint32_t& fpscr) {
    const Value va = unpack(a, fpscr);
    const Value vb = unpack(b, fpscr);
    if (Word result = 0; nans<2>({va, vb}, {a, b}, fpscr, result)) return result;
    if ((va.type == Type::Infinity && vb.type == Type::Zero) ||
        (va.type == Type::Zero && vb.type == Type::Infinity)) {
      return invalid(fpscr);
    }
    const bool sign = va.sign != vb.sign;
    if (va.type == Type::Infinity || vb.type == Type::Infinity) return infinity(sign);
    if (va.type == Type::Zero || vb.type == Type::Zero) return signed_zero(sign);
    return round_wide(sign, va.exp + vb.exp, Product{va.mant} * vb.mant, fpscr, rounding(fpscr));
  }

  static Word div(Word a, Word b, std::uint32_t& fpscr) {
    Value va = unpack(a, fpscr);
    Value vb = unpack(b, fpscr);
    if (Word result = 0; nans<2>({va, vb}, {a, b}, fpscr, result)) return result;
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
    constexpr int extra = dp ? 62 : 40;
    const Product numerator = Product{va.mant} << extra;
    return round(sign, va.exp - extra - vb.exp, static_cast<std::uint64_t>(numerator / vb.mant),
                 numerator % vb.mant != 0, fpscr, rounding(fpscr));
  }

  static Word sqrt(Word a, std::uint32_t& fpscr) {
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
    constexpr int extra = dp ? 70 : 38;
    const Product radicand = Product{v.mant} << extra;
    v.exp -= extra;
    const std::uint64_t root = square_root(radicand);
    return round(false, v.exp / 2, root, Product{root} * root != radicand, fpscr, rounding(fpscr));
  }

  static Word fused_mul_add(Word addend, Word a, Word b, std::uint32_t& fpscr) {
    const Value vc = unpack(addend, fpscr);
    const Value va = unpack(a, fpscr);
    const Value vb = unpack(b, fpscr);
    const bool invalid_product = (va.type == Type::Infinity && vb.type == Type::Zero) ||
                                 (va.type == Type::Zero && vb.type == Type::Infinity);
    if (Word result = 0; nans<3>({vc, va, vb}, {addend, a, b}, fpscr, result)) {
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

  static std::uint32_t compare(Word a, Word b, bool signal, std::uint32_t& fpscr) {
    const Value va = unpack(a, fpscr);
    const Value vb = unpack(b, fpscr);
    if (is_nan(va) || is_nan(vb)) {
      if (signal || va.type == Type::Signalling || vb.type == Type::Signalling) fpscr |= kInvalid;
      return 0x3000'0000;
    }
    // No NaNs, and denormals flushed, so the host compares exactly.
    const auto x = std::bit_cast<Float>(va.type == Type::Zero ? a & sign_mask : a);
    const auto y = std::bit_cast<Float>(vb.type == Type::Zero ? b & sign_mask : b);
    if (x == y) return 0x6000'0000;
    return x < y ? 0x8000'0000 : 0x2000'0000;
  }

  static std::uint32_t to_fixed(Word a, bool is_unsigned, unsigned size, unsigned fraction,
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
      if (shift > 63 - fraction_bits) {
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

  static Word from_fixed(std::uint32_t value, bool is_unsigned, unsigned size, unsigned fraction,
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

  static Word round_to_integral(Word a, Rounding mode, bool exact, std::uint32_t& fpscr) {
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
    std::uint32_t ignored = fpscr;  // Exact, as the result has at most one significand.
    return round(v.sign, 0, result, false, ignored, Rounding::Zero);
  }

  // maxNum and minNum: a quiet NaN gives way to a number. Otherwise NaNs are handled as by
  // any other operation, and +0 is greater than -0.
  static Word max_or_min(Word a, Word b, bool max, std::uint32_t& fpscr) {
    Value va = unpack(a, fpscr);
    Value vb = unpack(b, fpscr);
    if (va.type == Type::Quiet && !is_nan(vb)) {
      a = max ? infinity(true) : infinity(false);
      va = unpack(a, fpscr);
    } else if (vb.type == Type::Quiet && !is_nan(va)) {
      b = max ? infinity(true) : infinity(false);
      vb = unpack(b, fpscr);
    }
    Word result = 0;
    if (nans(std::array{va, vb}, std::array{a, b}, fpscr, result)) return result;
    if (va.type == Type::Zero && vb.type == Type::Zero) {
      return signed_zero(max ? va.sign && vb.sign : va.sign || vb.sign);
    }
    // Flushed denormals count as zeros.
    const auto x = std::bit_cast<Float>(va.type == Type::Zero ? a & sign_mask : a);
    const auto y = std::bit_cast<Float>(vb.type == Type::Zero ? b & sign_mask : b);
    const bool first = max ? x > y : x < y;
    const Value& chosen = first ? va : vb;
    if (chosen.type == Type::Zero) return signed_zero(chosen.sign);
    return first ? a : b;
  }

  static Word max_number(Word a, Word b, std::uint32_t& fpscr) {
    return max_or_min(a, b, true, fpscr);
  }

  static Word min_number(Word a, Word b, std::uint32_t& fpscr) {
    return max_or_min(a, b, false, fpscr);
  }

  static std::uint16_t to_half(Word a, std::uint32_t& fpscr) {
    const bool alternative = (fpscr & kAlternativeHalf) != 0;
    const Value v = unpack(a, fpscr);
    const Word sign = v.sign ? 0x8000 : 0;
    Word result = 0;
    if (is_nan(v)) {
      if (alternative) {
        fpscr |= kInvalid;
        result = sign;
      } else {
        if (v.type == Type::Signalling) fpscr |= kInvalid;
        result = (fpscr & kDefaultNan) != 0 ? 0x7E00
                                            : sign | 0x7E00 | (a >> (fraction_bits - 10) & 0x3FF);
      }
    } else if (v.type == Type::Infinity) {
      if (alternative) fpscr |= kInvalid;
      result = sign | (alternative ? 0x7FFF : 0x7C00);
    } else if (v.type == Type::Zero) {
      result = sign;
    } else {
      result = round(v.sign, v.exp, v.mant, false, fpscr, rounding(fpscr),
                     alternative ? kArmHalf : kHalf);
    }
    return static_cast<std::uint16_t>(result);
  }

  static Word from_half(std::uint16_t h, std::uint32_t& fpscr) {
    const bool alternative = (fpscr & kAlternativeHalf) != 0;
    const bool sign = (h >> 15) != 0;
    const unsigned e = h >> 10 & 0x1F;
    const Word f = h & 0x3FFU;
    if (e == 0) {
      if (f == 0) return signed_zero(sign);
      return round(sign, -24, f, false, fpscr, Rounding::Nearest);  // Exact.
    }
    if (e == 0x1F && !alternative) {
      if (f == 0) return infinity(sign);
      if ((f & 0x200) == 0) fpscr |= kInvalid;
      return (fpscr & kDefaultNan) != 0 ? kQuietNan
                                        : signed_zero(sign) | kQuietNan | f << (fraction_bits - 10);
    }
    return round(sign, static_cast<int>(e) - 25, f | 0x400, false, fpscr, Rounding::Nearest);
  }
};

using Single = Arithmetic<std::uint32_t>;
using Double = Arithmetic<std::uint64_t>;

}  // namespace

std::uint32_t add(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return Single::add(a, b, fpscr);
}
std::uint32_t sub(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return Single::sub(a, b, fpscr);
}
std::uint32_t mul(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return Single::mul(a, b, fpscr);
}
std::uint32_t div(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return Single::div(a, b, fpscr);
}
std::uint32_t sqrt(std::uint32_t a, std::uint32_t& fpscr) { return Single::sqrt(a, fpscr); }
std::uint32_t fused_mul_add(std::uint32_t addend, std::uint32_t a, std::uint32_t b,
                            std::uint32_t& fpscr) {
  return Single::fused_mul_add(addend, a, b, fpscr);
}
std::uint32_t compare(std::uint32_t a, std::uint32_t b, bool signal, std::uint32_t& fpscr) {
  return Single::compare(a, b, signal, fpscr);
}
std::uint32_t to_fixed(std::uint32_t a, bool is_unsigned, unsigned size, unsigned fraction,
                       Rounding mode, std::uint32_t& fpscr) {
  return Single::to_fixed(a, is_unsigned, size, fraction, mode, fpscr);
}
std::uint32_t from_fixed(std::uint32_t value, bool is_unsigned, unsigned size, unsigned fraction,
                         Rounding mode, std::uint32_t& fpscr) {
  return Single::from_fixed(value, is_unsigned, size, fraction, mode, fpscr);
}
std::uint32_t round_to_integral(std::uint32_t a, Rounding mode, bool exact, std::uint32_t& fpscr) {
  return Single::round_to_integral(a, mode, exact, fpscr);
}
std::uint32_t max_number(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return Single::max_number(a, b, fpscr);
}
std::uint32_t min_number(std::uint32_t a, std::uint32_t b, std::uint32_t& fpscr) {
  return Single::min_number(a, b, fpscr);
}
std::uint16_t to_half(std::uint32_t a, std::uint32_t& fpscr) { return Single::to_half(a, fpscr); }
std::uint32_t from_half(std::uint16_t h, std::uint32_t& fpscr) {
  return Single::from_half(h, fpscr);
}

namespace binary64 {
std::uint64_t add(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr) {
  return Double::add(a, b, fpscr);
}
std::uint64_t sub(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr) {
  return Double::sub(a, b, fpscr);
}
std::uint64_t mul(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr) {
  return Double::mul(a, b, fpscr);
}
std::uint64_t div(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr) {
  return Double::div(a, b, fpscr);
}
std::uint64_t sqrt(std::uint64_t a, std::uint32_t& fpscr) { return Double::sqrt(a, fpscr); }
std::uint64_t fused_mul_add(std::uint64_t addend, std::uint64_t a, std::uint64_t b,
                            std::uint32_t& fpscr) {
  return Double::fused_mul_add(addend, a, b, fpscr);
}
std::uint32_t compare(std::uint64_t a, std::uint64_t b, bool signal, std::uint32_t& fpscr) {
  return Double::compare(a, b, signal, fpscr);
}
std::uint32_t to_fixed(std::uint64_t a, bool is_unsigned, unsigned size, unsigned fraction,
                       Rounding mode, std::uint32_t& fpscr) {
  return Double::to_fixed(a, is_unsigned, size, fraction, mode, fpscr);
}
std::uint64_t from_fixed(std::uint32_t value, bool is_unsigned, unsigned size, unsigned fraction,
                         Rounding mode, std::uint32_t& fpscr) {
  return Double::from_fixed(value, is_unsigned, size, fraction, mode, fpscr);
}
std::uint64_t round_to_integral(std::uint64_t a, Rounding mode, bool exact, std::uint32_t& fpscr) {
  return Double::round_to_integral(a, mode, exact, fpscr);
}
std::uint64_t max_number(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr) {
  return Double::max_number(a, b, fpscr);
}
std::uint64_t min_number(std::uint64_t a, std::uint64_t b, std::uint32_t& fpscr) {
  return Double::min_number(a, b, fpscr);
}
std::uint16_t to_half(std::uint64_t a, std::uint32_t& fpscr) { return Double::to_half(a, fpscr); }
std::uint64_t from_half(std::uint16_t h, std::uint32_t& fpscr) {
  return Double::from_half(h, fpscr);
}

std::uint64_t widen(std::uint32_t bits, std::uint32_t& fpscr) {
  const auto v = Single::unpack(bits, fpscr);
  if (Single::is_nan(v)) {
    const auto nan = Single::nan_result(v, bits, fpscr);
    return Double::signed_zero(nan >> 31) | Double::kQuietNan |
           (static_cast<std::uint64_t>(nan & 0x7fffff) << 29);
  }
  if (v.type == Type::Infinity) return Double::infinity(v.sign);
  if (v.type == Type::Zero) return Double::signed_zero(v.sign);
  return Double::round(v.sign, v.exp, v.mant, false, fpscr, Rounding::Nearest);
}

std::uint32_t narrow(std::uint64_t bits, std::uint32_t& fpscr) {
  const auto v = Double::unpack(bits, fpscr);
  if (Double::is_nan(v)) {
    const auto nan = Double::nan_result(v, bits, fpscr);
    return Single::signed_zero(nan >> 63) | Single::kQuietNan |
           static_cast<std::uint32_t>((nan >> 29) & 0x7fffff);
  }
  if (v.type == Type::Infinity) return Single::infinity(v.sign);
  if (v.type == Type::Zero) return Single::signed_zero(v.sign);
  return Single::round(v.sign, v.exp, v.mant, false, fpscr, rounding(fpscr));
}
}  // namespace binary64
}  // namespace fluffy::fpu

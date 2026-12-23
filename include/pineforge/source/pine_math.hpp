#pragma once
// math.asin, math.acos, math.atan and math.log10 of a running Pine script,
// with the last digit TradingView gives them.
//
// Recorded on TradingView 2026-12-23: a running script takes the steps of Sun's
// fdlibm for asin, acos and atan, and its log10 is the double nearest to the
// exact logarithm. A C library ends in another digit now and then, and not every
// C library in the same one. The functions below are made of steps that every
// machine rounds alike, as long as the compiler fuses none of them
// (-ffp-contract=off, which the library hands to its users).
//
// pine_asin follows e_asin.c, pine_acos e_acos.c and pine_atan s_atan.c, with
// the numbers in them. The notice of those files:
//
// ====================================================
// Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
//
// Developed at SunSoft, a Sun Microsystems, Inc. business.
// Permission to use, copy, modify, and distribute this
// software is freely granted, provided that this notice
// is preserved.
// ====================================================
#include <pineforge/na.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>

namespace pineforge::source {

namespace pine_math_detail {

// pi / 2 and pi / 4, each with what its digits leave out.
constexpr double kQuarterTurn = 1.57079632679489655800e+00;
constexpr double kQuarterTurnRest = 6.12323399573676603587e-17;
constexpr double kEighthTurn = 7.85398163397448278999e-01;
constexpr double kEighthTurnRest = 3.06161699786838301793e-17;

// The number without the lower half of its bits.
inline double upper_half(double x) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &x, sizeof bits);
    bits &= 0xffffffff00000000u;
    std::memcpy(&x, &bits, sizeof x);
    return x;
}

// (asin(s) - s) / s, where t is s * s and at most 1 / 4.
inline double asin_part(double t) {
    const double above =
        t * (1.66666666666666657415e-01 + t * (-3.25565818622400915405e-01
        + t * (2.01212532134862925881e-01 + t * (-4.00555345006794114027e-02
        + t * (7.91534994289814532176e-04 + t * 3.47933107596021167570e-05)))));
    const double below =
        1.0 + t * (-2.40339491173441421878e+00 + t * (2.02094576023350569471e+00
        + t * (-6.88283971605453293030e-01 + t * 7.70381505559019352791e-02)));
    return above / below;
}

// A number in two parts, the second below the last digit of the first.
struct TwoPart {
    double high, low;
};

// a + b with nothing lost, where a is the larger or zero.
inline TwoPart joined(double a, double b) {
    const double high = a + b;
    return {high, b - (high - a)};
}

inline TwoPart sum(TwoPart a, TwoPart b) {
    const TwoPart high = joined(a.high, b.high);
    return joined(high.high, high.low + (a.low + b.low));
}

inline TwoPart product(TwoPart a, TwoPart b) {
    const double high = a.high * b.high;
    return joined(high, std::fma(a.high, b.high, -high) + (a.high * b.low + a.low * b.high));
}

// The logarithm of part * 2^twos. That of the part, a number near 1, is
// 2 * (s + s^3 / 3 + s^5 / 5 + ...) with s = (part - 1) / (part + 1). The first
// terms and the sum are worked out in two parts each: the error is below a
// hundred-thousandth of the last digit.
inline double careful_log10(double part, double twos) {
    const double above = part - 1.0;
    const TwoPart below = joined(1.0, part);
    const double quotient = above / below.high;
    const TwoPart s = joined(quotient, (std::fma(-quotient, below.high, above)
                                        - quotient * below.low) / below.high);
    const TwoPart z = product(s, s);
    const double t = z.high;
    const double tail =
        1.0 / 7 + t * (1.0 / 9 + t * (1.0 / 11 + t * (1.0 / 13 + t * (1.0 / 15
        + t * (1.0 / 17 + t * (1.0 / 19 + t * (1.0 / 21 + t * (1.0 / 23 + t * (1.0 / 25
        + t * (1.0 / 27))))))))));
    TwoPart series = sum({0.2, -1.1102230246251566e-17}, product(z, {tail, 0.0}));
    series = sum({1.0 / 3, 1.850371707708594e-17}, product(z, series));
    series = sum({1.0, 0.0}, product(z, series));
    // Times 2 / log(10), and the powers of two times log10(2).
    const TwoPart part_log =
        product(product(s, series), {0.8685889638065036, 2.19663930043353e-17});
    const TwoPart twos_log =
        product({twos, 0.0}, {0.3010299956639812, -2.8037281277851704e-18});
    return sum(twos_log, part_log).high;
}

}  // namespace pine_math_detail

inline double pine_asin(double x) {
    using namespace pine_math_detail;
    const double size = std::fabs(x);
    if (!(size <= 1.0)) return na<double>();
    if (size < 0.5) return x + x * asin_part(x * x);
    const double t = (1.0 - size) * 0.5;
    const double r = asin_part(t);
    const double s = std::sqrt(t);
    double result;
    if (size >= 0.974999904632568359375) {
        result = kQuarterTurn - (2.0 * (s + s * r) - kQuarterTurnRest);
    } else {
        const double w = upper_half(s);
        const double c = (t - w * w) / (s + w);
        result = kEighthTurn
            - ((2.0 * s * r - (kQuarterTurnRest - 2.0 * c)) - (kEighthTurn - 2.0 * w));
    }
    return std::copysign(result, x);
}

inline double pine_acos(double x) {
    using namespace pine_math_detail;
    const double size = std::fabs(x);
    if (!(size <= 1.0)) return na<double>();
    if (x == 1.0) return 0.0;
    if (size < 0.5) return kQuarterTurn - (x - (kQuarterTurnRest - x * asin_part(x * x)));
    const double t = (1.0 - size) * 0.5;
    const double r = asin_part(t);
    const double s = std::sqrt(t);
    if (x < 0.0) return 2.0 * kQuarterTurn - 2.0 * (s + (r * s - kQuarterTurnRest));
    const double w = upper_half(s);
    return 2.0 * (w + (r * s + (t - w * w) / (s + w)));
}

inline double pine_atan(double x) {
    using namespace pine_math_detail;
    const double size = std::fabs(x);
    // atan(size) is the angle, its rest and atan(t), where t is small.
    double t = size, angle = 0.0, rest = 0.0;
    if (size >= 2.4375) {
        t = -1.0 / size;
        angle = kQuarterTurn;
        rest = kQuarterTurnRest;
    } else if (size >= 1.1875) {
        t = (size - 1.5) / (1.0 + 1.5 * size);
        angle = 9.82793723247329054082e-01;
        rest = 1.39033110312309984516e-17;
    } else if (size >= 0.6875) {
        t = (size - 1.0) / (size + 1.0);
        angle = kEighthTurn;
        rest = kEighthTurnRest;
    } else if (size >= 0.4375) {
        t = (2.0 * size - 1.0) / (2.0 + size);
        angle = 4.63647609000806093515e-01;
        rest = 2.26987774529616870924e-17;
    }
    const double z = t * t;
    const double w = z * z;
    const double odd =
        z * (3.33333333333329318027e-01 + w * (1.42857142725034663711e-01
        + w * (9.09088713343650656196e-02 + w * (6.66107313738753120669e-02
        + w * (4.97687799461593236017e-02 + w * 1.62858201153657823623e-02)))));
    const double even =
        w * (-1.99999999998764832476e-01 + w * (-1.11111104054623557880e-01
        + w * (-7.69187620504482999495e-02 + w * (-5.83357013379057348645e-02
        + w * -3.65315727442169155270e-02))));
    return std::copysign(angle - ((t * (odd + even) - rest) - t), x);
}

// The series of careful_log10 in fewer steps: an upper half has so few bits that
// the products of two lose nothing, and only what is small is rounded. The error
// is below 2^-61 of the result. Where one of 2^-60 could change the last digit,
// for one number in a hundred, careful_log10 decides.
inline double pine_log10(double x) {
    using namespace pine_math_detail;
    if (!(x > 0.0) || std::isinf(x)) return std::log10(x);
    int exponent = 0;
    double part = std::frexp(x, &exponent);
    if (part < 0.70710678118654752) {
        part *= 2.0;
        --exponent;
    }
    const double twos = exponent;
    const double above = part - 1.0, below = part + 1.0;
    const double s = above / below;
    const double s_up = upper_half(s), below_up = upper_half(below);
    const double s_low =
        ((above - s_up * below_up) - s_up * (part - (below_up - 1.0))) / below;
    // The logarithm of the part is s * (3 + s^2 + 3 s^4 / 5 + 3 s^6 / 7 + ...) * 2 / 3.
    const double t = s * s, t2 = t * t, t4 = t2 * t2;
    const double rest = ((3.0 / 5 + t * (3.0 / 7)) + t2 * (3.0 / 9 + t * (3.0 / 11)))
        + t4 * (((3.0 / 13 + t * (3.0 / 15)) + t2 * (3.0 / 17 + t * (3.0 / 19)))
            + t4 * (3.0 / 21 + t * (3.0 / 23)));
    const double more = t2 * rest + s_low * (s_up + s);
    const double square = s_up * s_up;
    const double series_up = upper_half(3.0 + square + more);
    const double series_low = more - ((series_up - 3.0) - square);
    const double whole = s_up * series_up;
    const double whole_low = s_low * series_up + series_low * s;
    const double log_up = upper_half(whole + whole_low);
    const double log_low = whole_low - (log_up - whole);
    // Times 2 / (3 log(10)), and the powers of two times log10(2), each number in two parts.
    const double twos_up = twos * 0.30102992057800293;
    const double part_up = 0.28952956199645996 * log_up;
    const double high = twos_up + part_up;
    const double low = (part_up - (high - twos_up))
        + ((9.260570792416325e-08 * log_up + 0.2895296546021679 * log_low)
           + twos * 7.508597826552624e-08);
    const double edge = std::fabs(high) * 0x1p-60;
    const double result = high + (low - edge);
    return result == high + (low + edge) ? result : careful_log10(part, twos);
}

}  // namespace pineforge::source

#pragma once
// math.asin, math.acos, math.atan, math.log10, math.cos and math.tan of a running
// Pine script, with the last digit TradingView gives them.
//
// Recorded on TradingView 2026-12-23: a running script takes the steps of Sun's
// fdlibm for asin, acos and atan, and its log10, cos and tan are the double
// nearest to the exact value, but for one recorded cosine, that of 823974.5.
// A C library ends in another digit now and then, and not every C library in the
// same one. The functions below are made of steps that every machine rounds
// alike, as long as the compiler fuses none of them (-ffp-contract=off, which the
// library hands to its users).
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

// a + b with nothing lost, whichever is the larger.
inline TwoPart added(double a, double b) {
    const double high = a + b;
    const double taken = high - a;
    return {high, (a - (high - taken)) + (b - taken)};
}

// The double nearest to a / b.
inline double divided(TwoPart a, TwoPart b) {
    const double high = a.high / b.high;
    return high + ((std::fma(-high, b.high, a.high) + a.low) - high * b.low) / b.high;
}

// Below 2^20 quarter turns.
constexpr double kLargestAngle = 1.6e6;

// An angle is a whole number of quarter turns and a rest of at most an eighth.
struct Angle {
    int turns;
    TwoPart rest;
};

// Pi / 2 stands here in four pieces. The first three are so short that their
// products with the number of turns lose nothing.
inline Angle reduced(double x) {
    const double turns = std::nearbyint(x * 0.6366197723675814);
    const TwoPart first = added(x - turns * 0x1.921fb544p+0, -turns * 0x1.0b4611a6p-34);
    const TwoPart second = added(first.high, -turns * 0x1.3198a2ep-69);
    const double low = (first.low + second.low) - turns * 0x1.b839a252049c1p-104;
    return {static_cast<int>(turns), joined(second.high, low)};
}

// For a rest r and z = r * r the cosine is 1 - z / 2! + z^2 / 4! - z^3 / 6! + ...,
// and the sine is r * (1 - z / 3! + z^2 / 5! - z^3 / 7! + ...). The first terms and
// the sums are worked out in two parts each: the error is below a ten-thousandth
// of the last digit.
inline TwoPart cosine(TwoPart r) {
    const TwoPart z = product(r, r);
    const double t = z.high;
    const double tail =
        1.0 / 40320 - t * (1.0 / 3628800 - t * (1.0 / 479001600 - t * (1.0 / 87178291200.0
        - t * (1.0 / 20922789888000.0 - t * (1.0 / 6402373705728000.0
        - t * (1.0 / 2432902008176640000.0))))));
    TwoPart series = sum({-1.0 / 720, 0x1.f49f49f49f49fp-65}, product(z, {tail, 0.0}));
    series = sum({1.0 / 24, 0x1.5555555555555p-59}, product(z, series));
    series = sum({-0.5, 0.0}, product(z, series));
    return sum({1.0, 0.0}, product(z, series));
}

inline TwoPart sine(TwoPart r) {
    const TwoPart z = product(r, r);
    const double t = z.high;
    const double tail =
        1.0 / 362880 - t * (1.0 / 39916800 - t * (1.0 / 6227020800.0 - t * (1.0 / 1307674368000.0
        - t * (1.0 / 355687428096000.0 - t * (1.0 / 121645100408832000.0
        - t * (1.0 / 51090942171709440000.0))))));
    TwoPart series = sum({-1.0 / 5040, -0x1.a01a01a01a01ap-73}, product(z, {tail, 0.0}));
    series = sum({1.0 / 120, 0x1.1111111111111p-63}, product(z, series));
    series = sum({-1.0 / 6, -0x1.5555555555555p-57}, product(z, series));
    return product(r, sum({1.0, 0.0}, product(z, series)));
}

// The numbers from 0.70703125 to 1.4140625 in 64 stretches. The factor of a
// stretch, a multiple of 1/1024, brings each of its numbers close to 1; beside it
// stands -log10(factor) in two parts. The stretch around 1 has the factor 1.
struct LogRow {
    double factor, log, log_rest;
};

inline constexpr LogRow kLogRows[64] = {
    {1.40625, -0.14806246757507324, -6.788036446112012e-08},
    {1.3916015625, -0.14351487159729004, -3.6107427017203994e-08},
    {1.3759765625, -0.13861095905303955, -7.741650492424646e-08},
    {1.361328125, -0.1339627504348755, -6.668730317784469e-08},
    {1.34765625, -0.1295790672302246, -6.253119994986415e-08},
    {1.3330078125, -0.12483268976211548, -4.9748474113469965e-09},
    {1.3193359375, -0.12035536766052246, -2.4721696178234566e-08},
    {1.3056640625, -0.11583143472671509, -1.5895457328319246e-08},
    {1.29296875, -0.1115880012512207, -2.721264847377323e-08},
    {1.2802734375, -0.107302725315094, -9.735178331421125e-09},
    {1.267578125, -0.10297471284866333, -2.297587514400908e-08},
    {1.2548828125, -0.09860312938690186, -4.1640599534343016e-08},
    {1.2431640625, -0.0945284366607666, -1.0353076841985577e-08},
    {1.23046875, -0.09007054567337036, -4.28043805870505e-08},
    {1.21875, -0.08591461181640625, -1.689018698043284e-08},
    {1.2080078125, -0.08206969499588013, -4.799342857454433e-08},
    {1.1962890625, -0.07783609628677368, -3.577396563721894e-08},
    {1.185546875, -0.07391870021820068, -2.9881226140442795e-08},
    {1.173828125, -0.06960445642471313, -5.4602195629196575e-08},
    {1.1640625, -0.06597626209259033, -3.667181533972994e-08},
    {1.1533203125, -0.06194993853569031, -2.43801253932907e-09},
    {1.142578125, -0.05788588523864746, -1.986770223072167e-08},
    {1.1328125, -0.054158031940460205, -6.466463205448106e-10},
    {1.123046875, -0.05039787292480469, -1.078899504401665e-08},
    {1.11328125, -0.04660487174987793, -2.2946782712220213e-08},
    {1.103515625, -0.042778462171554565, -2.467205320522815e-08},
    {1.09375, -0.03891804814338684, -1.788698281860947e-08},
    {1.0849609375, -0.03541409969329834, -2.6077573230442494e-09},
    {1.0751953125, -0.031487345695495605, -1.6636444217676416e-08},
    {1.06640625, -0.027922675013542175, -6.7153643002108694e-09},
    {1.0576171875, -0.024328485131263733, -1.485424467532015e-08},
    {1.048828125, -0.02070431411266327, -1.0611061580898791e-08},
    {1.041015625, -0.017457246780395508, -1.270345998979767e-09},
    {1.0322265625, -0.01377502828836441, -2.3792499050435096e-09},
    {1.0244140625, -0.010475531220436096, -3.3330981157840556e-10},
    {1.015625, -0.0067333802580833435, -2.4008850592044734e-09},
    {1.0078125, -0.003379739820957184, -8.304234133660532e-10},
    {1.0, 0.0, 0.0},
    {0.984375, 0.00683942437171936, 1.585861056285988e-10},
    {0.9697265625, 0.013350702822208405, 5.322222371693205e-09},
    {0.955078125, 0.01996108889579773, 1.2956412782496343e-08},
    {0.94140625, 0.026222914457321167, 8.27966001064084e-09},
    {0.927734375, 0.03257632255554199, 2.8795422193627294e-08},
    {0.9140625, 0.03902408480644226, 2.3095264461957424e-08},
    {0.9013671875, 0.04509824514389038, 1.047000951597868e-08},
    {0.888671875, 0.05125856399536133, 3.2335702409366755e-10},
    {0.876953125, 0.05702361464500427, 5.327503309543686e-09},
    {0.865234375, 0.0628662109375, 2.3815261196693546e-08},
    {0.853515625, 0.06878846883773804, 5.516767087941016e-08},
    {0.841796875, 0.07479268312454224, 7.690556919845244e-09},
    {0.8310546875, 0.08037036657333374, 2.9981890336226785e-08},
    {0.8203125, 0.08602064847946167, 2.2098468623780792e-08},
    {0.810546875, 0.09122180938720703, 5.4876531017054626e-08},
    {0.7998046875, 0.09701603651046753, 1.8368925948331738e-08},
    {0.7900390625, 0.10235142707824707, 7.949292577501261e-09},
    {0.7802734375, 0.10775315761566162, 1.971015893808925e-08},
    {0.771484375, 0.11267280578613281, 5.956323771164257e-08},
    {0.76171875, 0.11820530891418457, 4.503514698010962e-08},
    {0.7529296875, 0.12324553728103638, 4.130781860072634e-08},
    {0.744140625, 0.12834489345550537, 9.184470608428788e-08},
    {0.7353515625, 0.13350486755371094, 1.1288540043800181e-07},
    {0.7275390625, 0.1381436586380005, 2.5253518620812514e-08},
    {0.71875, 0.14342212677001953, 1.5532293565950917e-08},
    {0.7109375, 0.14816856384277344, 1.348400132907745e-08},
};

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

// The number is part * 2^twos, and a row of the table brings the part to 1 + r.
// The way to r loses nothing, and the first term of the series is kept in two
// parts. What is rounded is small: its error stays below edge. Where that could
// still reach the last digit, for one ordinary number in seven hundred,
// careful_log10 decides.
inline double pine_log10(double x) {
    using namespace pine_math_detail;
    if (!(x > 0.0) || std::isinf(x)) return std::log10(x);
    // Part and twos are read from the number's bits, after a number too small for
    // all of its digits is made larger.
    double twos = 0.0;
    if (x < 0x1p-1022) {
        x *= 0x1p54;
        twos = -54.0;
    }
    constexpr std::uint64_t kLeastPart = 0x3fe6a00000000000u;  // 0.70703125
    std::uint64_t bits = 0;
    std::memcpy(&bits, &x, sizeof bits);
    bits += 0x3ff0000000000000u - kLeastPart;
    twos += static_cast<int>(bits >> 52) - 1023;
    const LogRow& row = kLogRows[(bits >> 46) & 63];
    bits = (bits & 0x000fffffffffffffu) + kLeastPart;
    double part = 0.0;
    std::memcpy(&part, &bits, sizeof part);
    const double part_up = upper_half(part);
    double r_up = part_up * row.factor - 1.0;
    double r_low = (part - part_up) * row.factor;
    const double r = r_up + r_low;
    // Logarithms are taken in two parts each, the upper one so short that its
    // products lose nothing: log10(2), the row's, and 1 / log(10).
    const double base = twos * 0.30102992057800293 + row.log;
    if (base == 0.0) {
        // Close to 1 the result is as small as r, and r_up has to hold most of it.
        r_up = upper_half(r);
        r_low = r - r_up;
    }
    constexpr double kShare = 0.4342944819032518;
    constexpr double kShareUp = 0.4342944622039795, kShareRest = 1.9699272335463627e-08;
    const double up = r_up * kShareUp;
    const double high = base + up;
    // log10(1 + r) = (r - r^2 / 2 + r^3 / 3 - ...) / log(10), here from r^2 on.
    const double r2 = r * r, r4 = r2 * r2;
    const double tail = r2
        * (((-kShare / 2 + r * (kShare / 3)) + r2 * (-kShare / 4 + r * (kShare / 5)))
            + r4 * ((-kShare / 6 + r * (kShare / 7)) + r2 * (-kShare / 8 + r * (kShare / 9))));
    const double low = (((up - (high - base)) + (twos * 7.508597826552624e-08 + row.log_rest))
        + (r_low * kShareUp + r * kShareRest)) + tail;
    const double edge = r2 * 0x1p-52 + std::fabs(high) * 0x1p-63;
    const double result = high + (low - edge);
    return result == high + (low + edge) ? result : careful_log10(part, twos);
}

// A larger angle, and what is no number, keeps the answer of the C library.
inline double pine_cos(double x) {
    using namespace pine_math_detail;
    if (!(std::fabs(x) <= kLargestAngle)) return std::cos(x);
    const Angle angle = reduced(x);
    const int quarter = angle.turns & 3;
    const double size = (quarter & 1) ? sine(angle.rest).high : cosine(angle.rest).high;
    return quarter == 1 || quarter == 2 ? -size : size;
}

inline double pine_tan(double x) {
    using namespace pine_math_detail;
    if (x == 0.0 || !(std::fabs(x) <= kLargestAngle)) return std::tan(x);
    const Angle angle = reduced(x);
    const TwoPart above = sine(angle.rest), below = cosine(angle.rest);
    return (angle.turns & 1) ? -divided(below, above) : divided(above, below);
}

}  // namespace pineforge::source

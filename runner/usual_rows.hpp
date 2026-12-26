// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/pineforge.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#define PINEFORGE_WIDE_STEPS 1
#endif

// Two questions about all rows of a piece of a price file together. Ten years of minutes are five million rows, and
// hardly one of them has anything to look at. Newer x86 processors take 32 characters or four prices in one step, so
// each question is asked in two ways, and both say the same.
namespace pineforge::batch {

// How many commas. One byte counts those of 240 characters, so the compiler can add up sixteen places at a time.
// std::count adds up 64 bits for each character, and that takes a twentieth of the time of reading a file.
inline std::uint64_t commas_plain(std::string_view text) {
    std::uint64_t all = 0;
    while (!text.empty()) {
        const auto part = text.substr(0, 240);
        unsigned char some = 0;
        for (const char c : part) some += c == ',';
        all += some;
        text.remove_prefix(part.size());
    }
    return all;
}

// Whether each row has a low above 0 and its open and its close between the low and the high. OddRows::look() has
// nothing to count in such rows.
inline bool usual_prices_plain(const pf_bar_t* bars, std::size_t count) {
    for (; count; --count, ++bars)
        if (!(bars->low > 0 && bars->low <= bars->open && bars->low <= bars->close && bars->open <= bars->high
              && bars->close <= bars->high)) return false;
    return true;
}

#ifdef PINEFORGE_WIDE_STEPS
__attribute__((target("avx2")))
inline std::uint64_t commas_wide(std::string_view text) {
    const __m256i comma = _mm256_set1_epi8(','), none = _mm256_setzero_si256();
    const char* at = text.data();
    const char* const end = at + text.size();
    __m256i all = none;
    while (end - at >= 128) {
        // Each byte counts those at its own place, of 252 characters at most.
        const char* const until = at + 128 * std::min<std::ptrdiff_t>((end - at) / 128, 63);
        __m256i some = none;
        for (; at != until; at += 128)
            for (int part = 0; part < 128; part += 32) {
                const __m256i here = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(at + part));
                some = _mm256_sub_epi8(some, _mm256_cmpeq_epi8(here, comma));
            }
        all = _mm256_add_epi64(all, _mm256_sad_epu8(some, none));
    }
    std::uint64_t sums[4];
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(sums), all);
    return sums[0] + sums[1] + sums[2] + sums[3] + commas_plain({at, static_cast<std::size_t>(end - at)});
}

__attribute__((target("avx2")))
inline bool usual_prices_wide(const pf_bar_t* bars, std::size_t count) {
    static_assert(offsetof(pf_bar_t, open) == 0 && offsetof(pf_bar_t, high) == 8 && offsetof(pf_bar_t, low) == 16
                  && offsetof(pf_bar_t, close) == 24);
    const __m256d zero = _mm256_setzero_pd();
    __m256d fits = _mm256_cmp_pd(zero, zero, _CMP_EQ_OQ), least = _mm256_set1_pd(1);
    for (; count > 1; count -= 2, bars += 2) {
        const __m256d one = _mm256_loadu_pd(reinterpret_cast<const double*>(bars));
        const __m256d two = _mm256_loadu_pd(reinterpret_cast<const double*>(bars + 1));
        // The two opens and the two lows, and up to where they may reach: the highs and the closes.
        const __m256d from = _mm256_unpacklo_pd(one, two), to = _mm256_unpackhi_pd(one, two);
        fits = _mm256_and_pd(fits, _mm256_cmp_pd(from, to, _CMP_LE_OQ));
        // The lows and the closes, up to the opens and the highs.
        fits = _mm256_and_pd(fits, _mm256_cmp_pd(_mm256_permute2f128_pd(from, to, 0x31),
                                                 _mm256_permute2f128_pd(from, to, 0x20), _CMP_LE_OQ));
        least = _mm256_min_pd(least, from);
    }
    fits = _mm256_and_pd(fits, _mm256_cmp_pd(least, zero, _CMP_GT_OQ));
    return _mm256_movemask_pd(fits) == 15 && usual_prices_plain(bars, count);
}

inline bool wide_steps() {
    static const bool has = __builtin_cpu_supports("avx2");
    return has;
}
#endif

inline std::uint64_t commas(std::string_view text) {
#ifdef PINEFORGE_WIDE_STEPS
    if (text.size() >= 128 && wide_steps()) return commas_wide(text);
#endif
    return commas_plain(text);
}

inline bool usual_prices(const pf_bar_t* bars, std::size_t count) {
#ifdef PINEFORGE_WIDE_STEPS
    if (wide_steps()) return usual_prices_wide(bars, count);
#endif
    return usual_prices_plain(bars, count);
}

} // namespace pineforge::batch

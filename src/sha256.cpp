#include "sha256.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#if defined(__x86_64__) && defined(__GNUC__)
#include <cpuid.h>
#include <immintrin.h>
#elif defined(__aarch64__) && defined(__linux__)
#include <arm_neon.h>
#include <sys/auxv.h>
#endif

namespace pineforge {
namespace report_sink {
namespace {

alignas(16) constexpr std::uint32_t round_constants[] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

std::uint32_t rotate_right(std::uint32_t value, unsigned shift) noexcept {
    return (value >> shift) | (value << (32 - shift));
}

void compress_plain(std::uint32_t* words, const std::uint8_t* block) noexcept {
    std::uint32_t schedule[64];
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned offset = 4 * i;
        schedule[i] = (std::uint32_t(block[offset]) << 24)
            | (std::uint32_t(block[offset + 1]) << 16)
            | (std::uint32_t(block[offset + 2]) << 8)
            | std::uint32_t(block[offset + 3]);
    }
    for (unsigned i = 16; i < 64; ++i) {
        const auto x = schedule[i - 15];
        const auto y = schedule[i - 2];
        const auto small0 = rotate_right(x, 7) ^ rotate_right(x, 18) ^ (x >> 3);
        const auto small1 = rotate_right(y, 17) ^ rotate_right(y, 19) ^ (y >> 10);
        schedule[i] = schedule[i - 16] + small0 + schedule[i - 7] + small1;
    }
    auto a = words[0];
    auto b = words[1];
    auto c = words[2];
    auto d = words[3];
    auto e = words[4];
    auto f = words[5];
    auto g = words[6];
    auto h = words[7];
    for (unsigned i = 0; i < 64; ++i) {
        const auto big1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        const auto choose = (e & f) ^ (~e & g);
        const auto first = h + big1 + choose + round_constants[i] + schedule[i];
        const auto big0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        const auto majority = (a & b) ^ (a & c) ^ (b & c);
        const auto second = big0 + majority;
        h = g;
        g = f;
        f = e;
        e = d + first;
        d = c;
        c = b;
        b = a;
        a = first + second;
    }
    words[0] += a;
    words[1] += b;
    words[2] += c;
    words[3] += d;
    words[4] += e;
    words[5] += f;
    words[6] += g;
    words[7] += h;
}

#if defined(__x86_64__) && defined(__GNUC__)
#define PINEFORGE_SHA256_INSTRUCTIONS 1

// Whether the processor has the SHA instructions, and the SSE4.1 that carries the words to them.
bool has_sha_instructions() noexcept {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & bit_SSE4_1)) return false;
    return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b >> 29 & 1);
}

// The same rounds, four at a time. The instructions keep the words as (a,b,e,f) and (c,d,g,h).
__attribute__((target("sha,sse4.1")))
void compress_instructions(std::uint32_t* words, const std::uint8_t* data, std::size_t blocks) noexcept {
    const auto load = [](const void* at) { return _mm_loadu_si128(static_cast<const __m128i*>(at)); };
    const __m128i big_endian = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    const __m128i cdab = _mm_shuffle_epi32(load(words), 0xB1);
    const __m128i efgh = _mm_shuffle_epi32(load(words + 4), 0x1B);
    __m128i abef = _mm_alignr_epi8(cdab, efgh, 8);
    __m128i cdgh = _mm_blend_epi16(efgh, cdab, 0xF0);
    for (; blocks; --blocks, data += 64) {
        const __m128i abef_before = abef, cdgh_before = cdgh;
        __m128i w0 = _mm_shuffle_epi8(load(data), big_endian);
        __m128i w1 = _mm_shuffle_epi8(load(data + 16), big_endian);
        __m128i w2 = _mm_shuffle_epi8(load(data + 32), big_endian);
        __m128i w3 = _mm_shuffle_epi8(load(data + 48), big_endian);
        for (unsigned i = 0; i < 64; i += 4) {
            const __m128i sum = _mm_add_epi32(w0, load(round_constants + i));
            cdgh = _mm_sha256rnds2_epu32(cdgh, abef, sum);
            abef = _mm_sha256rnds2_epu32(abef, cdgh, _mm_shuffle_epi32(sum, 0x0E));
            const __m128i next = _mm_sha256msg2_epu32(
                _mm_add_epi32(_mm_sha256msg1_epu32(w0, w1), _mm_alignr_epi8(w3, w2, 4)), w3);
            w0 = w1;
            w1 = w2;
            w2 = w3;
            w3 = next;
        }
        abef = _mm_add_epi32(abef, abef_before);
        cdgh = _mm_add_epi32(cdgh, cdgh_before);
    }
    const __m128i feba = _mm_shuffle_epi32(abef, 0x1B);
    const __m128i dchg = _mm_shuffle_epi32(cdgh, 0xB1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(words), _mm_blend_epi16(feba, dchg, 0xF0));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(words + 4), _mm_alignr_epi8(dchg, feba, 8));
}
#elif defined(__aarch64__) && defined(__linux__) && (!defined(__clang__) || __clang_major__ >= 16)
// An older Clang takes these instructions for a whole file only.
#define PINEFORGE_SHA256_INSTRUCTIONS 1

// Whether the processor has the SHA-256 instructions, as the system says.
bool has_sha_instructions() noexcept { return (getauxval(AT_HWCAP) & HWCAP_SHA2) != 0; }

// The same rounds, four at a time. These instructions keep the words in their own order.
// GCC 11 and 12 know them only by the name crypto, and later compilers take it too.
__attribute__((target("+crypto")))
void compress_instructions(std::uint32_t* words, const std::uint8_t* data, std::size_t blocks) noexcept {
    const auto load = [](const std::uint8_t* at) { return vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(at))); };
    uint32x4_t abcd = vld1q_u32(words), efgh = vld1q_u32(words + 4);
    for (; blocks; --blocks, data += 64) {
        const uint32x4_t abcd_before = abcd, efgh_before = efgh;
        uint32x4_t w0 = load(data), w1 = load(data + 16), w2 = load(data + 32), w3 = load(data + 48);
        for (unsigned i = 0; i < 64; i += 4) {
            const uint32x4_t sum = vaddq_u32(w0, vld1q_u32(round_constants + i));
            const uint32x4_t abcd_next = vsha256hq_u32(abcd, efgh, sum);
            efgh = vsha256h2q_u32(efgh, abcd, sum);
            abcd = abcd_next;
            const uint32x4_t next = vsha256su1q_u32(vsha256su0q_u32(w0, w1), w2, w3);
            w0 = w1;
            w1 = w2;
            w2 = w3;
            w3 = next;
        }
        abcd = vaddq_u32(abcd, abcd_before);
        efgh = vaddq_u32(efgh, efgh_before);
    }
    vst1q_u32(words, abcd);
    vst1q_u32(words + 4, efgh);
}
#endif

// A test sets PINEFORGE_SHA256_ONE_BY_ONE to have what every other processor gets.
#if defined(PINEFORGE_SHA256_INSTRUCTIONS) && defined(__x86_64__) && !defined(PINEFORGE_SHA256_ONE_BY_ONE)
#define PINEFORGE_SHA256_TWO_AT_ONCE 1
#define PINEFORGE_SHA256_STEP __attribute__((target("sha,sse4.1"), always_inline)) inline

// One of two digests that go on together: its words as compress_instructions() keeps them, and the last sixteen of the
// schedule.
struct Lane {
    __m128i abef, cdgh, abef_before, cdgh_before, schedule[4];
};

PINEFORGE_SHA256_STEP void take_words(Lane& lane, const std::uint32_t* words) noexcept {
    const __m128i cdab = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(words)), 0xB1);
    const __m128i efgh = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(words + 4)), 0x1B);
    lane.abef = _mm_alignr_epi8(cdab, efgh, 8);
    lane.cdgh = _mm_blend_epi16(efgh, cdab, 0xF0);
}

PINEFORGE_SHA256_STEP void give_words(const Lane& lane, std::uint32_t* words) noexcept {
    const __m128i feba = _mm_shuffle_epi32(lane.abef, 0x1B);
    const __m128i dchg = _mm_shuffle_epi32(lane.cdgh, 0xB1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(words), _mm_blend_epi16(feba, dchg, 0xF0));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(words + 4), _mm_alignr_epi8(dchg, feba, 8));
}

PINEFORGE_SHA256_STEP __m128i four_words(const std::uint8_t* data) noexcept {
    return _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(data)),
                            _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3));
}

PINEFORGE_SHA256_STEP void begin_block(Lane& lane, const std::uint8_t* data) noexcept {
    lane.schedule[0] = four_words(data);
    lane.schedule[1] = four_words(data + 16);
    lane.schedule[2] = four_words(data + 32);
    lane.schedule[3] = four_words(data + 48);
    lane.abef_before = lane.abef;
    lane.cdgh_before = lane.cdgh;
}

PINEFORGE_SHA256_STEP void end_block(Lane& lane) noexcept {
    lane.abef = _mm_add_epi32(lane.abef, lane.abef_before);
    lane.cdgh = _mm_add_epi32(lane.cdgh, lane.cdgh_before);
}

// Four rounds, the ones from 4 * `at` on among the sixteen of `constants`. Then the next four words of the schedule take
// the place of those that they have used, if more rounds follow behind the sixteen.
template<int at, bool more>
PINEFORGE_SHA256_STEP void four_rounds(Lane& lane, const std::uint32_t* constants) noexcept {
    const __m128i now = lane.schedule[at], second = lane.schedule[(at + 1) % 4];
    const __m128i third = lane.schedule[(at + 2) % 4], fourth = lane.schedule[(at + 3) % 4];
    const __m128i sum = _mm_add_epi32(now, _mm_load_si128(reinterpret_cast<const __m128i*>(constants + 4 * at)));
    lane.cdgh = _mm_sha256rnds2_epu32(lane.cdgh, lane.abef, sum);
    lane.abef = _mm_sha256rnds2_epu32(lane.abef, lane.cdgh, _mm_shuffle_epi32(sum, 0x0E));
    if constexpr (more)
        lane.schedule[at] = _mm_sha256msg2_epu32(
            _mm_add_epi32(_mm_sha256msg1_epu32(now, second), _mm_alignr_epi8(fourth, third, 4)), fourth);
}

template<bool more>
PINEFORGE_SHA256_STEP void sixteen_rounds(Lane& one, Lane& other, const std::uint32_t* constants) noexcept {
    four_rounds<0, more>(one, constants);
    four_rounds<0, more>(other, constants);
    four_rounds<1, more>(one, constants);
    four_rounds<1, more>(other, constants);
    four_rounds<2, more>(one, constants);
    four_rounds<2, more>(other, constants);
    four_rounds<3, more>(one, constants);
    four_rounds<3, more>(other, constants);
}

// The rounds of compress_instructions() for as many blocks of two digests.
__attribute__((target("sha,sse4.1")))
void compress_two(std::uint32_t* words, const std::uint8_t* data, std::uint32_t* other_words,
                  const std::uint8_t* other_data, std::size_t blocks) noexcept {
    Lane one, other;
    take_words(one, words);
    take_words(other, other_words);
    for (; blocks; --blocks, data += 64, other_data += 64) {
        begin_block(one, data);
        begin_block(other, other_data);
        sixteen_rounds<true>(one, other, round_constants);
        sixteen_rounds<true>(one, other, round_constants + 16);
        sixteen_rounds<true>(one, other, round_constants + 32);
        sixteen_rounds<false>(one, other, round_constants + 48);
        end_block(one);
        end_block(other);
    }
    give_words(one, words);
    give_words(other, other_words);
}
#undef PINEFORGE_SHA256_STEP
#endif

} // namespace

Sha256::Sha256() noexcept
    : words_{{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
              0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}} {}

void Sha256::compress(const std::uint8_t* data, std::size_t blocks) noexcept {
#ifdef PINEFORGE_SHA256_INSTRUCTIONS
    static const bool instructions = has_sha_instructions();
    if (instructions) return compress_instructions(words_.data(), data, blocks);
#endif
    for (; blocks; --blocks, data += block_.size()) compress_plain(words_.data(), data);
}

void Sha256::update(std::string_view bytes) {
    const auto max_bytes = std::numeric_limits<std::uint64_t>::max() / 8;
    if (bytes.size() > max_bytes - bytes_)
        throw std::length_error("SHA-256 message exceeds the FIPS 180-4 length bound");
    bytes_ += bytes.size();
    if (used_ != 0) {
        const auto take = std::min(block_.size() - used_, bytes.size());
        if (take != 0) std::memcpy(block_.data() + used_, bytes.data(), take);
        used_ += take;
        bytes.remove_prefix(take);
        if (used_ == block_.size()) {
            compress(block_.data(), 1);
            used_ = 0;
        }
    }
    if (const auto blocks = bytes.size() / block_.size()) {
        compress(reinterpret_cast<const std::uint8_t*>(bytes.data()), blocks);
        bytes.remove_prefix(blocks * block_.size());
    }
    if (!bytes.empty()) {
        std::memcpy(block_.data(), bytes.data(), bytes.size());
        used_ = bytes.size();
    }
}

void Sha256::update_both(Sha256& one, std::string_view bytes, Sha256& other, std::string_view others) {
#ifdef PINEFORGE_SHA256_TWO_AT_ONCE
    static const bool instructions = has_sha_instructions();
    if (instructions) {
        // A block that has begun is filled up first, each by itself.
        const auto fill_up = [](Sha256& its, std::string_view& more) {
            const auto take = its.used_ == 0 ? 0 : std::min(its.block_.size() - its.used_, more.size());
            its.update(more.substr(0, take));
            more.remove_prefix(take);
        };
        fill_up(one, bytes);
        fill_up(other, others);
        const auto blocks = std::min(bytes.size(), others.size()) / one.block_.size();
        const auto size = blocks * one.block_.size();
        const auto most = std::numeric_limits<std::uint64_t>::max() / 8;
        if (blocks && size <= most - one.bytes_ && size <= most - other.bytes_) {
            compress_two(one.words_.data(), reinterpret_cast<const std::uint8_t*>(bytes.data()),
                         other.words_.data(), reinterpret_cast<const std::uint8_t*>(others.data()), blocks);
            one.bytes_ += size;
            other.bytes_ += size;
            bytes.remove_prefix(size);
            others.remove_prefix(size);
        }
    }
#endif
    one.update(bytes);
    other.update(others);
}

std::array<std::uint8_t, 32> Sha256::digest() const noexcept {
    Sha256 copy = *this;
    const auto bits = bytes_ * 8;
    copy.block_[copy.used_++] = 0x80;
    if (copy.used_ > 56) {
        std::fill(copy.block_.begin() + copy.used_, copy.block_.end(), 0);
        copy.compress(copy.block_.data(), 1);
        copy.used_ = 0;
    }
    std::fill(copy.block_.begin() + copy.used_, copy.block_.begin() + 56, 0);
    for (unsigned i = 0; i < 8; ++i)
        copy.block_[63 - i] = static_cast<std::uint8_t>(bits >> (8 * i));
    copy.compress(copy.block_.data(), 1);
    std::array<std::uint8_t, 32> result{};
    for (unsigned i = 0; i < 8; ++i)
        for (unsigned j = 0; j < 4; ++j)
            result[4 * i + j] = static_cast<std::uint8_t>(copy.words_[i] >> (24 - 8 * j));
    return result;
}

std::string Sha256::hex_digest() const {
    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (auto byte : digest()) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

} // namespace report_sink
} // namespace pineforge

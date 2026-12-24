#include <pineforge/order_action.hpp>
#include "read_through_cache_test_support.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>

namespace {
namespace order = pineforge::order_action;
using namespace read_through_cache_test;

bool same(double a, double b) {
    return std::memcmp(&a, &b, sizeof a) == 0;
}

double block_count(double size) {
    double whole;
    const double tail = std::modf(size / (order::quantity_block * order::quantity_unit), &whole);
    return whole + std::round(tail * order::quantity_block) / order::quantity_block;
}

void money() {
    using Limits = std::numeric_limits<double>;
    const double half = 0.5 * order::quantity_unit;
    const double edge = 0x1p53 * order::quantity_unit;
    const double values[] = {
        0.0, -0.0, Limits::denorm_min(), -Limits::denorm_min(),
        std::nextafter(half, 0.0), half, -half, std::nextafter(half, 1.0),
        1.0000000005, 1.2345678905, order::quantity_block * order::quantity_unit,
        std::nextafter(edge, 0.0), edge, std::nextafter(edge, Limits::max()),
        0x1p53, 0x1p54, 0x1p990, std::nextafter(0x1p990, Limits::max()),
        Limits::max(), -Limits::max(), Limits::infinity(), -Limits::infinity(), Limits::quiet_NaN()
    };
    for (double size : values) {
        const double count = block_count(size);
        CACHE_CHECK(same(order::scaled_quantity_count(size), count));
        for (double amount : {0.0, -0.0, 1.2345678905}) {
            for (double total : {0.0, 3.0, Limits::infinity(), Limits::quiet_NaN()}) {
                const order::CommissionBasis basis{amount, block_count(total)};
                CACHE_CHECK(same(order::commission_share(basis, size), basis.share_for_count(count)));
                // Knowing that the amount is rounded changes no share of it.
                const order::CommissionBasis plain{order::rounded_money(amount), basis.count};
                const order::CommissionBasis known{plain.amount, plain.count, true};
                for (double part : {count, basis.count})
                    CACHE_CHECK(same(known.share_for_count(part), plain.share_for_count(part)));
            }
        }
    }
    // That holds because a rounded amount is its own rounding. From 2^-40 to 2^52.
    std::mt19937_64 random(73427);
    for (int i = 0; i < 200'000; ++i) {
        const std::uint64_t word = random();
        const double value = std::ldexp(1 + static_cast<double>(word >> 12) * 0x1p-52,
                                        static_cast<int>(word % 92) - 40);
        const double once = order::rounded_money(value);
        CACHE_CHECK(same(order::rounded_money(once), once));
    }
    // The size that pays all of a fee, and a size of nothing, get what the division gives them.
    const auto divided = [](const order::CommissionBasis& basis, double part) {
        if (basis.amount == 0.0 && !std::signbit(part) && part <= 0x1p990) return basis.amount;
        return basis.portion(part).amount;
    };
    const auto equal = [](double a, double b) { return same(a, b) || (std::isnan(a) && std::isnan(b)); };
    for (const auto how : {order::Arithmetic::Plain, order::Arithmetic::TenDigits}) {
        for (double amount : {0.0, -0.0, 1.23456789, -1.23456789, Limits::infinity()}) {
            for (double all : values) {
                const double count = order::scaled_quantity_count(all);
                const order::CommissionBasis unsaid{amount, count, true, how};
                const auto known = order::CommissionBasis::booked(amount, all, count, how);
                for (double part : values) {
                    const auto lot = known.portion(part), counted = unsaid.portion(part);
                    CACHE_CHECK(equal(order::commission_share(known, part), divided(unsaid, part)));
                    CACHE_CHECK(equal(lot.amount, counted.amount) && equal(lot.count, counted.count));
                    // A fee of zero is its own share, on either side of zero.
                    if (amount == 0 && std::abs(part) <= 0x1p990) CACHE_CHECK(same(lot.amount, amount));
                }
            }
        }
    }
}

void reads(unsigned slots, ReadThroughCacheReplacement replacement) {
    Backing backing;
    for (unsigned page : {0u, 1u, 2u, 3u, 12u}) backing.seed(key(page), pattern(page));
    ReadThroughCache cache(policy(slots, replacement), backing.callbacks());
    const auto read = [&](unsigned page, bool hit, bool evict) {
        const auto before = cache.stats();
        const auto calls = backing.reads;
        Page bytes{};
        const auto status = cache.get(key(page), buffer(bytes));
        CACHE_CHECK(status == (page == 36 ? ScratchStatus::not_found : ScratchStatus::ok));
        if (page != 36) CACHE_CHECK(bytes == pattern(page));
        const auto after = cache.stats();
        CACHE_CHECK(backing.reads == calls + !hit);
        CACHE_CHECK(after.hits == before.hits + hit);
        CACHE_CHECK(after.misses == before.misses + !hit);
        CACHE_CHECK(after.evictions == before.evictions + evict);
        CACHE_CHECK(after.bypass_reads == before.bypass_reads + (slots == 0));
    };
    // For this key the low hash byte is ac, a0 and 88 for pages 0, 12
    // and 36. They collide under both three and four slot division.
    read(0, false, false);
    read(0, slots != 0, false);
    for (unsigned i = 1; i < slots; ++i) read(i, false, false);
    read(12, false, slots != 0);
    read(12, slots != 0, false);
    if (slots > 1) {
        read(1, true, false);
        read(1, true, false);
    }
    read(36, false, slots != 0);
    read(36, false, false);
    if (slots > 1) read(1, true, false);
    const bool associative = replacement != ReadThroughCacheReplacement::direct_mapped;
    read(12, slots > 1 && associative, false);
    if (slots > 1) read(2, !associative, false);
}
} // namespace

int main() {
    using Replacement = pineforge::detail::ReadThroughCacheReplacement;
    money();
    for (unsigned slots : {1u, 3u, 4u, 0u})
        for (auto kind : {Replacement::direct_mapped, Replacement::clock, Replacement::lru})
            reads(slots, kind);
    return read_through_cache_test::finish("order fast paths");
}

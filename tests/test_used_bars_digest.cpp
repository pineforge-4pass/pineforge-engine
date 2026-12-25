// The state hash of a script's run takes in a digest of the bars that the run has used. It has to
// differ whichever bit of a bar differs, and also if the highest bits of two neighbouring numbers
// change together: a multiply alone leaves the highest bit where it is, and the second change
// would undo the first.
#include "../src/source/pine_host_reads.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using source::detail::with_bar;
using source::detail::with_number;
using source::detail::with_word;

constexpr std::uint64_t start = 1469598103934665603ULL;
int failures = 0;

void fail(const std::string& what) {
    ++failures;
    std::cerr << what << '\n';
}

using Bars = std::array<Bar, 3>;
using Words = std::array<std::uint64_t, sizeof(Bars) / sizeof(std::uint64_t)>;

std::uint64_t digest_of(const Words& words) {
    Bars bars{};
    std::memcpy(bars.data(), words.data(), sizeof words);
    auto digest = start;
    for (const Bar& bar : bars) digest = with_bar(digest, bar);
    return digest;
}

void each_bit_and_each_pair() {
    const Bars bars{{{101.25, 103.5, 99.75, 102.5, 1250.0, 1'700'000'000'000},
                     {102.5, 104.25, 101.5, 103.75, 980.0, 1'700'000'060'000},
                     {103.75, 105.0, 102.25, 104.5, 1410.0, 1'700'000'120'000}}};
    Words words{};
    std::memcpy(words.data(), bars.data(), sizeof words);
    const auto whole = digest_of(words);
    for (std::size_t at = 0; at < words.size(); ++at) {
        for (int bit = 0; bit < 64; ++bit) {
            auto changed = words;
            changed[at] ^= std::uint64_t{1} << bit;
            if (digest_of(changed) == whole)
                fail("bit " + std::to_string(bit) + " of number " + std::to_string(at) + " is lost");
            if (at + 1 == words.size()) continue;
            for (int next = 0; next < 64; ++next) {
                auto both = changed;
                both[at + 1] ^= std::uint64_t{1} << next;
                if (digest_of(both) == whole)
                    fail("bit " + std::to_string(next) + " of number " + std::to_string(at + 1)
                         + " undoes bit " + std::to_string(bit) + " of the one before");
            }
        }
    }
}

void each_flag() {
    const std::array<std::uint64_t, 4> flags{1, 0, 0, 1};
    const auto digest_of_flags = [](const std::array<std::uint64_t, 4>& row) {
        auto digest = start;
        for (const auto flag : row) digest = with_word(digest, flag);
        return digest;
    };
    for (std::size_t at = 0; at < flags.size(); ++at) {
        auto turned = flags;
        turned[at] ^= 1U;
        if (digest_of_flags(turned) == digest_of_flags(flags))
            fail("the flag of bar " + std::to_string(at) + " is lost");
    }
}

// Two numbers are the same here exactly where they are the same for the rest of the hash.
void one_spelling_of_a_number() {
    using Limits = std::numeric_limits<double>;
    const auto of = [](std::uint64_t bits) {
        double number = 0.0;
        std::memcpy(&number, &bits, sizeof number);
        return number;
    };
    const double numbers[] = {
        0.0, -0.0, 1.0, -1.0, Limits::denorm_min(), -Limits::denorm_min(), Limits::max(),
        Limits::infinity(), -Limits::infinity(), Limits::quiet_NaN(), -Limits::quiet_NaN(),
        of(0x7FF0000000000001ULL), of(0xFFF8000000000002ULL)};
    for (const double one : numbers) {
        for (const double other : numbers) {
            BrokerStateHashSink first, second;
            first.d(one);
            second.d(other);
            if ((first.h == second.h) != (with_number(start, one) == with_number(start, other)))
                fail(std::to_string(one) + " and " + std::to_string(other) + " are told apart otherwise");
        }
    }
}

class Script final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {}
};

std::uint64_t state_after(const std::vector<Bar>& bars) {
    Script script;
    script.run(bars.data(), static_cast<int>(bars.size()));
    if (!script.last_error().empty()) fail("the run failed: " + script.last_error());
    return script.broker_state_hash();
}

// The script does nothing, so the digest alone remembers a bar that is long gone.
void each_number_of_a_run() {
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i)
        bars.push_back({100.0 + i, 102.0 + i, 98.0 + i, 101.0 + i, 500.0 + i,
                        1'700'000'040'000 + i * std::int64_t{60'000}});
    const auto whole = state_after(bars);
    if (state_after(bars) != whole) fail("the same bars give another state");
    const auto without = [&](const char* number, void (*change)(Bar&)) {
        auto other = bars;
        change(other[2]);
        if (state_after(other) == whole) fail(std::string("the state doesn't see the ") + number);
    };
    without("open", [](Bar& bar) { bar.open += 0.25; });
    without("high", [](Bar& bar) { bar.high += 0.25; });
    without("low", [](Bar& bar) { bar.low -= 0.25; });
    without("close", [](Bar& bar) { bar.close += 0.25; });
    without("volume", [](Bar& bar) { bar.volume += 1.0; });
    without("time", [](Bar& bar) { bar.timestamp += 1'000; });
}

} // namespace

int main() {
    each_bit_and_each_pair();
    each_flag();
    one_spelling_of_a_number();
    each_number_of_a_run();
    return failures == 0 ? 0 : 1;
}

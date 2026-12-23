#include <pineforge/cache_policy.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include "../src/source/pine_intent_state.hpp"
#include "../src/source/pine_host_reads.hpp"
#include "../src/source/multi_day_periods.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

#define REQUIRE(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

void intent_statements() {
    namespace capture = source::detail;
    CacheDefaults::LinkWindows small, large;
    small.intent_window_bytes = 113;
    large.intent_window_bytes = 1024 * 1024;
    capture::PineIntentRows rows(small), reference(large);
    std::string text(5000, 'a');
    text[11] = '\0';
    for (int i = 0; i < 96; ++i) {
        text.back() = static_cast<char>(i);
        for (auto* target : {&rows, &reference}) {
            target->push_back({capture::IntentCancel{text}, {}, {}});
            target->push_back({capture::IntentRiskMaxDrawdown{0.5 + i, i % 2 != 0}, {}, {}});
        }
    }
    text.clear();
    // Both commands and risk calls count, even across spill boundaries.
    REQUIRE(rows.size() == 2 * 96);
    // The long string cannot expand the resident window.
    REQUIRE(rows.resident_bytes() <= small.intent_window_bytes);
    BrokerStateHashSink actual, expected;
    rows.replay(actual);
    reference.replay(expected);
    // Preserve the hash including the bytes after embedded NULs.
    REQUIRE(actual.h == expected.h);
    rows.clear();
    rows.push_back({capture::IntentCancelAll{}, {}, {}});
    reference.clear();
    reference.push_back({capture::IntentCancelAll{}, {}, {}});
    // A new evaluation drops every preceding statement.
    REQUIRE(rows.size() == 1);
    rows.replay(actual);
    reference.replay(expected);
    // Stale spill bytes do not join the next fold.
    REQUIRE(actual.h == expected.h);
}
void partition_eviction() {
    CacheDefaults::LinkWindows small, large;
    small.partition_cache_bytes = 8192;
    large.partition_cache_bytes = 512 * 1024;
    source::detail::TimeframeChangeState rows(nullptr, 1, small), reference(nullptr, 1, large);
    std::vector<Bar> bars(90);
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i].timestamp = 1609459200000LL + static_cast<std::int64_t>(i) * 86400000;
    source::MultiDayFeeds feeds;
    feeds.chart = bars.data();
    feeds.n_chart = static_cast<int>(bars.size());
    feeds.daily_chart = true;
    feeds.tz = "UTC";
    feeds.session = "24x7";
    std::size_t builds = 0, reference_builds = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (int days = 2; days < 40; ++days) {
            feeds.days = days;
            const auto ask = [&](auto& state, std::size_t& count) {
                auto periods = source::detail::timeframe_change_periods(state, days, [&] {
                    ++count;
                    return source::make_multi_day_period_source(feeds);
                });
                std::int64_t open = 0;
                bool last = false;
                // An evicted plan must still answer a date in the feed.
                REQUIRE(periods && periods->stamp_at(bars[73].timestamp, open, last));
                return std::make_pair(open, last);
            };
            // Rebuilding gives the same period stamp and terminal flag.
            REQUIRE(ask(rows, builds) == ask(reference, reference_builds));
            // Charge the directory, plans and lazy generators.
            REQUIRE(rows.resident_bytes() <= small.partition_cache_bytes);
        }
    }
    // Only the constrained directory needs to replan on a second sweep.
    REQUIRE(reference_builds == 38);
    REQUIRE(builds > reference_builds);
}
} // namespace

int main() {
    intent_statements();
    partition_eviction();
}

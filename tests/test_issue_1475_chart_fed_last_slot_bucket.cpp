// Last-slot request buckets fed from the chart (#1475).
// TradingView: a request bucket whose only bar is its last slot returns that bar's close,
// measured 2026-12-08.
// The chart-fed layout of these rows: Engine-only: no TradingView side.

#include <pineforge/bar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <cstdio>

using namespace pineforge;

namespace {

constexpr std::int64_t kSlotMs = 15 * 60 * 1000;
constexpr std::int64_t kOpenMs = 9 * 60 * 60 * 1000;
constexpr std::int64_t at(int slot) { return kOpenMs + slot * kSlotMs; }

Bar bar_at(int slot, double close) {
    return Bar{close, close + 1.0, close - 1.0, close, 1.0, at(slot)};
}

bool expect(const char* row, const AggregatedBar& result, bool complete,
            int bucket_slot, double close, int input_count) {
    const auto label = at(bucket_slot);
    if (result.is_complete == complete && result.bar.timestamp == label
        && result.bar.close == close && result.sub_bar_count == input_count) {
        return true;
    }
    std::fprintf(stderr,
        "FAIL %s: complete=%d label=%lld close=%g inputs=%d; expected %d %lld %g %d\n",
        row, result.is_complete, static_cast<long long>(result.bar.timestamp),
        result.bar.close, result.sub_bar_count,
        complete, static_cast<long long>(label), close, input_count);
    return false;
}

// S2: a new bucket whose only input is its last slot returns its close on that
// input after the preceding bucket was already complete. #1475
bool row_s2_complete_bucket_then_last_slot() {
    TimeframeAggregator agg("30", "15", "UTC", "0900-1200");
    agg.feed(bar_at(0, 110));
    agg.feed(bar_at(1, 120));
    return expect("S2 last slot", agg.feed(bar_at(3, 90)), true, 2, 90, 1);
}

// K: a full bucket still completes on its last input exactly once. #1475
bool row_k_full_bucket() {
    TimeframeAggregator agg("30", "15", "UTC", "0900-1200");
    const bool first = expect("K first slot", agg.feed(bar_at(0, 110)), false, 0, 110, 1);
    const bool last = expect("K last slot", agg.feed(bar_at(1, 120)), true, 0, 120, 2);
    const bool next = expect("K next bucket", agg.feed(bar_at(2, 90)), false, 2, 90, 1);
    return first && last && next;
}

// M: a bucket missing its last input still completes on the next bucket's
// first input through boundary emission. #1475
bool row_m_missing_last_input() {
    TimeframeAggregator agg("30", "15", "UTC", "0900-1200");
    agg.feed(bar_at(0, 110));
    return expect("M next bucket", agg.feed(bar_at(2, 90)), true, 0, 110, 1);
}

// F: a bucket whose only input is its first slot remains pending. #1475
bool row_f_first_slot_pending() {
    TimeframeAggregator agg("30", "15", "UTC", "0900-1200");
    agg.feed(bar_at(0, 110));
    agg.feed(bar_at(1, 120));
    const bool first = expect("F first slot", agg.feed(bar_at(2, 90)), false, 2, 90, 1);
    const bool next = expect("F missing last slot", agg.feed(bar_at(4, 80)), true, 2, 90, 1);
    return first && next;
}

// X: the last-slot singleton is delivered exactly once across its own input
// and the next bucket's input. #1475
bool row_x_no_duplicate_completion() {
    TimeframeAggregator agg("30", "15", "UTC", "0900-1200");
    agg.feed(bar_at(0, 110));
    agg.feed(bar_at(1, 120));
    const auto last = agg.feed(bar_at(3, 90));
    const auto next = agg.feed(bar_at(4, 80));
    const int completions = (last.is_complete && last.bar.timestamp == at(2))
        + (next.is_complete && next.bar.timestamp == at(2));
    if (completions == 1) return true;
    std::fprintf(stderr, "FAIL X: singleton completed %d times; expected 1\n", completions);
    return false;
}

}  // namespace

int main() {
    const bool s2 = row_s2_complete_bucket_then_last_slot();
    const bool k = row_k_full_bucket();
    const bool m = row_m_missing_last_input();
    const bool f = row_f_first_slot_pending();
    const bool x = row_x_no_duplicate_completion();
    return s2 && k && m && f && x ? 0 : 1;
}

// A requested intraday bucket whose only bar is its last slot (#1423).
//
// A "30" request on a 15-minute chart, lookahead off. One bucket holds only
// its first slot (the next slot has no bar), and the next bucket holds only
// its last slot (its first slot has no bar either). The bar in that last slot
// is the first input of its bucket, and its close reaches the bucket's end.
//
// The rules (TimeframeAggregator::feed_ratio_mode): a bucket whose last slot
// has no bar completes on the next bucket's first bar; and a bucket completes
// on the bar whose close reaches its end, whatever its other slots hold (the
// real-end rule). Both apply to the same bar here, so that bar completes two
// buckets: first the earlier one, then its own. The chart body on that bar
// reads its own bucket. Before the fix it read 102, the earlier bucket's
// close, on both rows: the real-end rule ran only when a bar merged into a
// bucket that already held one, so the own bucket waited for the next bar.
//
// Every bar closes at its own value: 100, 101, 102, then 103 on the bar in
// the last slot, then 104, 105. Expected, derived from the rules: the "30"
// close seen on each chart bar is na, 101, 101, 103, 103, 105, and the
// completed closes are 101, 102, 103, 105 (no bucket dropped or repeated).
// Two rows: a 24x7 chart on UTC, and a two-leg session whose night leg opens
// at 17:25 and anchors its own grid there.
// Engine-only: no TradingView side.

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using pineforge::Bar;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;

int failures = 0;

std::int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// A wall-clock time in a zone `offset_hours` ahead of UTC all year.
std::int64_t wall_ms(int y, int m, int d, int h, int mi, int offset_hours) {
    return days_from_civil(y, m, d) * kDay + (h - offset_hours) * kHour + mi * kMinute;
}

class HalfHourHost : public pineforge::source::PineStrategyHost {
public:
    HalfHourHost() {
        const char* input_tf = "15";
        const char* half_hour = "30";
        register_security_eval(0, half_hour, input_tf, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        req_latest_ = bar.close;
        completed_.push_back(bar.close);
    }
    void on_source_bar(const Bar&) override { req_seen_.push_back(req_latest_); }
    const std::vector<double>& seen() const { return req_seen_; }
    const std::vector<double>& completed() const { return completed_; }

private:
    double req_latest_ = 0.0;  // 0 = na: no bucket completed yet
    std::vector<double> req_seen_;
    std::vector<double> completed_;
};

// Bars at `first` + 0, 15, 30, 75, 90, 105 minutes: the slots at 45 and 60
// minutes have no bar.
std::vector<Bar> chart_from(std::int64_t first) {
    const int offsets[] = {0, 15, 30, 75, 90, 105};
    std::vector<Bar> bars;
    double value = 100.0;
    for (int offset : offsets) {
        bars.push_back(Bar{value, value, value, value, 1.0, first + offset * kMinute});
        value += 1.0;
    }
    return bars;
}

void row(const char* name, const std::vector<Bar>& bars, const char* zone,
         const char* session) {
    const std::vector<double> expected_seen{0.0, 101.0, 101.0, 103.0, 103.0, 105.0};
    const std::vector<double> expected_completed{101.0, 102.0, 103.0, 105.0};
    HalfHourHost host;
    host.set_syminfo_timezone(zone);
    if (session != nullptr) host.set_syminfo_session(session);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty()) {
        ++failures;
        std::printf("ROW %s FAIL \"run succeeds\" \"%s\"\n", name, host.last_error().c_str());
        return;
    }
    const std::vector<double>& seen = host.seen();
    if (seen.size() != expected_seen.size()) {
        ++failures;
        std::printf("ROW %s FAIL \"chart bars %zu\" \"NOT COMPARED: chart bars %zu\"\n", name,
                    expected_seen.size(), seen.size());
        return;
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
        if (seen[i] == expected_seen[i]) continue;
        ++failures;
        std::printf("ROW %s FAIL \"bar %zu (%lld) sees %.17g\" \"%.17g\"\n", name, i,
                    static_cast<long long>(bars[i].timestamp), expected_seen[i], seen[i]);
        return;
    }
    if (host.completed() != expected_completed) {
        ++failures;
        std::printf("ROW %s FAIL \"4 completed buckets 101 102 103 105\" \"%zu completed\"\n",
                    name, host.completed().size());
        return;
    }
    std::printf("ROW %s PASS\n", name);
}

}  // namespace

int main() {
    // 24x7 on UTC: "30" buckets open at :00 and :30.
    row("utc_bucket_with_only_its_last_slot", chart_from(wall_ms(2025, 3, 4, 0, 0, 0)), "UTC",
        nullptr);
    // A two-leg session, night leg first, on a zone 8 hours ahead of UTC:
    // the night leg opens 17:25 and its "30" buckets open at 17:25, 17:55,
    // 18:25 and 18:55.
    row("night_leg_bucket_with_only_its_last_slot", chart_from(wall_ms(2025, 3, 4, 17, 25, 8)),
        "Asia/Taipei", "1725-0500,0845-1345");
    std::printf("test_issue_1423_bucket_last_slot_only: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}

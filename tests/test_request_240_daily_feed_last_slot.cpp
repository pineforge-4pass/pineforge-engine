// A "240" request.security close of the chart's own series on a two-window session (a night
// window 17:25-05:00 declared first, then a day window 08:45-13:46, UTC), 15-minute chart,
// lookahead off, no symbol calendar, with the chart's daily bars installed as a native "D" feed.
//
// The rule: the requested 240 bar changes on the chart bar whose close reaches the bucket's end
// (the window's last slot, 04:55 for the night window). When that slot has no bar, it changes on
// the next present bar, still carrying the old bucket's open and its last present bar's close.
// A next bar on a later calendar day does not by itself end the bucket earlier: a night window
// followed by a weekday holiday and a weekend belongs to the next trading day.
//
// Chart: Wednesday's night window (all 47 slots) and Thursday's day window, then Thursday's night
// window, then no bar on Friday (a holiday) or the weekend, then Monday's day window. Every chart
// bar closes at its own value, so a bucket's close names its last present bar.

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

using pineforge::Bar;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
constexpr std::int64_t kWednesday = 20152;  // days since the epoch; a Wednesday
constexpr std::int64_t kThursday = kWednesday + 1;
constexpr std::int64_t kFriday = kWednesday + 2;
constexpr std::int64_t kMonday = kWednesday + 5;
constexpr char kSession[] = "1725-0500,0845-1346";

int failures = 0;

std::int64_t utc_ms(std::int64_t day, int h, int mi) {
    return day * kDay + h * kHour + mi * kMinute;
}

struct Seen {
    std::int64_t open = 0;  // the requested bar's open, 0 = na
    double close = 0.0;
};

class FourHourRequest : public pineforge::source::PineStrategyHost {
public:
    FourHourRequest() {
        const char* input_tf = "15";
        const char* requested = "240";
        register_security_eval(0, requested, input_tf, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id == 0 && is_complete) latest_ = Seen{bar.timestamp, bar.close};
    }
    void on_source_bar(const Bar&) override { seen_.push_back(latest_); }
    const std::vector<Seen>& seen() const { return seen_; }

private:
    Seen latest_;
    std::vector<Seen> seen_;
};

struct Chart {
    std::vector<Bar> bars;
    std::vector<Bar> daily;  // the native "D" feed
};

void append(Chart& chart, std::int64_t first, int count) {
    for (int k = 0; k < count; ++k) {
        const double value = 1000.0 + static_cast<double>(chart.bars.size());
        chart.bars.push_back(Bar{value, value, value, value, 1.0, first + k * 15 * kMinute});
    }
}

void add_daily(Chart& chart, std::int64_t stamp, double value) {
    chart.daily.push_back(Bar{value, value, value, value, 1.0, stamp});
}

// `last_slot`: whether Thursday's night window holds its 04:55 slot.
Chart make_chart(bool last_slot) {
    Chart chart;
    append(chart, utc_ms(kWednesday, 17, 25), 47);  // 17:25 .. 04:55
    append(chart, utc_ms(kThursday, 8, 45), 20);    // 08:45 .. 13:30
    append(chart, utc_ms(kThursday, 17, 25), last_slot ? 47 : 46);
    append(chart, utc_ms(kMonday, 8, 45), 20);
    // Daily bars, one per trading day, each stamped at that day's first chart bar (the night
    // window's open on the evening before), so Thursday's night opens Monday's daily bar.
    add_daily(chart, utc_ms(kWednesday, 17, 25), 5000.0);
    add_daily(chart, utc_ms(kThursday, 17, 25), 5001.0);
    add_daily(chart, utc_ms(kMonday, 17, 25), 5002.0);
    return chart;
}

int index_at(const Chart& chart, std::int64_t ms) {
    for (std::size_t i = 0; i < chart.bars.size(); ++i)
        if (chart.bars[i].timestamp == ms) return static_cast<int>(i);
    return -1;
}

const std::vector<Seen>* run_row(const char* name, FourHourRequest& strategy,
                                 const Chart& chart) {
    strategy.set_syminfo_timezone("UTC");
    strategy.set_syminfo_session(kSession);
    // With futures a requested bar ends with the day's last bar, also before the usual close.
    strategy.set_syminfo_type("futures");
    if (strategy_set_native_security_feed(static_cast<pf_strategy_t>(&strategy), "D",
            reinterpret_cast<const pf_bar_t*>(chart.daily.data()),
            static_cast<int>(chart.daily.size())) != 0) {
        ++failures;
        std::printf("ROW %s FAIL \"native feed installs\" \"NOT COMPARED: refused\"\n", name);
        return nullptr;
    }
    strategy.run(chart.bars.data(), static_cast<int>(chart.bars.size()), "15", "15");
    if (!strategy.last_error().empty()) {
        ++failures;
        std::printf("ROW %s FAIL \"run succeeds\" \"%s\"\n", name, strategy.last_error().c_str());
        return nullptr;
    }
    // The daily feed dates the chart's days, as on the row this test follows.
    if (!strategy.chart_day_partition_installed()) {
        ++failures;
        std::printf("ROW %s FAIL \"daily partition built\" \"NOT COMPARED: none\"\n", name);
        return nullptr;
    }
    if (strategy.seen().size() != chart.bars.size()) {
        ++failures;
        std::printf("ROW %s FAIL \"chart bars %zu\" \"NOT COMPARED: chart bars %zu\"\n", name,
                    chart.bars.size(), strategy.seen().size());
        return nullptr;
    }
    return &strategy.seen();
}

bool check(const char* name, const Chart& chart, const std::vector<Seen>& seen, int i,
           std::int64_t open, double close) {
    if (i >= 0 && seen[static_cast<std::size_t>(i)].open == open
        && seen[static_cast<std::size_t>(i)].close == close) {
        return true;
    }
    ++failures;
    if (i < 0) {
        std::printf("ROW %s FAIL \"bar present\" \"NOT COMPARED: missing\"\n", name);
        return false;
    }
    const Seen& got = seen[static_cast<std::size_t>(i)];
    std::printf("ROW %s FAIL \"bar %d (%lld) sees open %lld close %.17g\" "
                "\"open %lld close %.17g\"\n",
                name, i, static_cast<long long>(chart.bars[static_cast<std::size_t>(i)].timestamp),
                static_cast<long long>(open), close, static_cast<long long>(got.open), got.close);
    return false;
}

}  // namespace

int main() {
    const std::int64_t second_bucket = utc_ms(kThursday, 21, 25);
    const std::int64_t last_bucket = utc_ms(kFriday, 1, 25);
    {
        const Chart chart = make_chart(false);
        FourHourRequest strategy;
        if (const auto* seen = run_row("absent_last_slot", strategy, chart)) {
            const int second_end = index_at(chart, utc_ms(kFriday, 1, 10));
            const int last_present = index_at(chart, utc_ms(kFriday, 4, 40));
            const int next_present = index_at(chart, utc_ms(kMonday, 8, 45));
            const double second_close =
                second_end < 0 ? 0.0 : chart.bars[static_cast<std::size_t>(second_end)].close;
            const double last_close =
                last_present < 0 ? 0.0 : chart.bars[static_cast<std::size_t>(last_present)].close;
            // TradingView reading of an owned two-window script, 2026-12-09: a late change.
            const bool held = check("absent_last_slot", chart, *seen, last_present,
                                    second_bucket, second_close);
            const bool late = held && check("absent_last_slot", chart, *seen, next_present,
                                            last_bucket, last_close);
            if (held && late) std::printf("ROW absent_last_slot PASS\n");
        }
    }
    {
        const Chart chart = make_chart(true);
        FourHourRequest strategy;
        if (const auto* seen = run_row("present_last_slot", strategy, chart)) {
            const int second_end = index_at(chart, utc_ms(kFriday, 1, 10));
            const int last_slot = index_at(chart, utc_ms(kFriday, 4, 55));
            const double second_close =
                second_end < 0 ? 0.0 : chart.bars[static_cast<std::size_t>(second_end)].close;
            const double slot_close =
                last_slot < 0 ? 0.0 : chart.bars[static_cast<std::size_t>(last_slot)].close;
            // TradingView reading of an owned two-window script, 2026-12-09: an on-time change.
            const bool held = check("present_last_slot", chart, *seen, last_slot - 1,
                                    second_bucket, second_close);
            const bool on_time = held && check("present_last_slot", chart, *seen, last_slot,
                                               last_bucket, slot_close);
            if (held && on_time) std::printf("ROW present_last_slot PASS\n");
        }
    }
    std::printf("test_request_240_daily_feed_last_slot: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}

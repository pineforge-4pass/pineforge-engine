#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

using namespace pineforge;

constexpr char kSplitSession[] = "1500-0500,0845-1345:23456";
constexpr char kMiddayBreakSession[] = "0930-1200,1300-1600:23456";
constexpr char kOvernightBreakSession[] = "1900-0745,0830-1320:23456";
constexpr char kSingleLegSession[] = "0930-1600";
constexpr char kLegacySplitSession[] = "1725-0500,0845-1345:23456";
constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kMonday = 1'893'974'400'000LL;  // 2030-01-07, a made-up Monday

constexpr std::int64_t stamp(int day, int hhmm) {
    return kMonday + (day * 1440 + hhmm / 100 * 60 + hhmm % 100) * kMinute;
}

Bar flat(std::int64_t timestamp) {
    return {100, 101, 99, 100, 1, timestamp};
}

void append_slots(std::vector<Bar>& bars, std::int64_t open, std::int64_t close) {
    for (auto timestamp = open; timestamp < close; timestamp += 15 * kMinute)
        bars.push_back(flat(timestamp));
}

void append_split_day(std::vector<Bar>& bars, int day) {
    append_slots(bars, stamp(day, 1500), stamp(day + 1, 500));
    append_slots(bars, stamp(day + 1, 845), stamp(day + 1, 1345));
}

void append_midday_day(std::vector<Bar>& bars, int day) {
    append_slots(bars, stamp(day, 930), stamp(day, 1200));
    append_slots(bars, stamp(day, 1300), stamp(day, 1600));
}

void append_overnight_break_day(std::vector<Bar>& bars, int day) {
    append_slots(bars, stamp(day, 1900), stamp(day + 1, 745));
    append_slots(bars, stamp(day + 1, 830), stamp(day + 1, 1320));
}

struct Seen {
    std::int64_t timestamp;
    bool first;
    bool first_regular;
    bool last;
    bool last_regular;
    bool market;
};

class FlagScript final : public source::PineStrategyHost {
public:
    FlagScript(const char* session, bool session_legs) {
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("session_legs", session_legs ? 1.0 : 0.0);
    }

    void on_source_bar(const Bar& bar) override {
        seen.push_back({bar.timestamp, session_isfirstbar_, session_isfirstbar_regular_,
                        session_islastbar_, session_islastbar_regular_, session_ismarket_});
    }

    std::vector<Seen> seen;
};

class CounterScript final : public source::PineStrategyHost {
public:
    CounterScript() {
        source::PineStrategyConfig config{};
        config.initial_capital = 100'000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 100;
        config.margin_long = 100;
        configure_pine_strategy(config);
        set_syminfo_session(kSplitSession);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("session_legs", 1.0);
    }

    void on_source_bar(const Bar& bar) override {
        if (session_isfirstbar_) counter_ = 0;
        if (counter_ >= 2) return;
        ++counter_;
        entry_times.push_back(bar.timestamp);
        strategy_entry("counter_" + std::to_string(entry_times.size()), true,
                       na<double>(), na<double>(), 1);
    }

    std::vector<std::int64_t> entry_times;

private:
    int counter_ = 0;
};

template<typename Script>
bool run_aligned(const char* row, Script& script, const std::vector<Bar>& bars) {
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.seen.size() != bars.size()) {
        std::fprintf(stderr, "ROW %s NOT COMPARED: expected status=0 error='' bars=%zu, "
                            "actual status=%d error='%s' callbacks=%zu\n",
                     row, bars.size(), script.last_run_status(), script.last_error().c_str(),
                     script.seen.size());
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (script.seen[i].timestamp == bars[i].timestamp) continue;
        std::fprintf(stderr, "ROW %s NOT COMPARED: bar %zu expected timestamp=%lld, actual=%lld\n",
                     row, i, static_cast<long long>(bars[i].timestamp),
                     static_cast<long long>(script.seen[i].timestamp));
        return false;
    }
    return true;
}

bool contains(std::initializer_list<std::int64_t> values, std::int64_t value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

bool check_flags(const char* row, const FlagScript& script,
                 std::initializer_list<std::int64_t> first,
                 std::initializer_list<std::int64_t> last) {
    for (std::size_t i = 0; i < script.seen.size(); ++i) {
        const Seen& got = script.seen[i];
        const bool expected_first = contains(first, got.timestamp);
        const bool expected_last = contains(last, got.timestamp);
        if (got.first == expected_first && got.first_regular == expected_first
            && got.last == expected_last && got.last_regular == expected_last
            && got.market) {
            continue;
        }
        std::fprintf(stderr,
                     "ROW %s FAIL: bar %zu timestamp=%lld expected first/first_regular/"
                     "last/last_regular/market=%d/%d/%d/%d/1, actual=%d/%d/%d/%d/%d\n",
                     row, i, static_cast<long long>(got.timestamp), expected_first, expected_first,
                     expected_last, expected_last, got.first, got.first_regular, got.last,
                     got.last_regular, got.market);
        return false;
    }
    std::printf("ROW %s PASS\n", row);
    return true;
}

bool split_session_flags() {
    constexpr char row[] = "split_session_flags";
    std::vector<Bar> bars;
    append_split_day(bars, 0);
    append_split_day(bars, 1);
    bars.push_back(flat(stamp(2, 1500)));
    FlagScript script(kSplitSession, true);
    if (!run_aligned(row, script, bars)) return false;
    script.seen.pop_back();
    return check_flags(row, script,
                       {stamp(0, 1500), stamp(1, 845), stamp(1, 1500),
                        stamp(2, 845)},
                       {stamp(1, 445), stamp(1, 1330), stamp(2, 445), stamp(2, 1330)});
}

bool counter_resets_per_leg() {
    constexpr char row[] = "counter_resets_per_leg";
    std::vector<Bar> bars;
    append_split_day(bars, 0);
    append_split_day(bars, 1);
    CounterScript script;
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (script.last_run_status() != 0 || !script.last_error().empty()) {
        std::fprintf(stderr,
                     "ROW %s NOT COMPARED: expected status=0 error='', "
                     "actual status=%d error='%s' entries=%zu\n",
                     row, script.last_run_status(), script.last_error().c_str(),
                     script.entry_times.size());
        return false;
    }
    const std::vector<std::int64_t> expected = {
        stamp(0, 1500), stamp(0, 1515), stamp(1, 845), stamp(1, 900),
        stamp(1, 1500), stamp(1, 1515), stamp(2, 845), stamp(2, 900),
    };
    if (script.entry_times != expected) {
        std::fprintf(stderr, "ROW %s FAIL: expected per-leg entry timestamps, actual count=%zu\n",
                     row, script.entry_times.size());
        return false;
    }
    std::printf("ROW %s PASS\n", row);
    return true;
}

bool single_leg_unchanged() {
    constexpr char row[] = "single_leg_unchanged";
    std::vector<Bar> bars;
    append_slots(bars, stamp(0, 930), stamp(0, 1600));
    append_slots(bars, stamp(1, 930), stamp(1, 1600));
    FlagScript script(kSingleLegSession, false);
    if (!run_aligned(row, script, bars)) return false;
    return check_flags(row, script, {stamp(0, 930), stamp(1, 930)},
                       {stamp(0, 1545), stamp(1, 1545)});
}

bool midday_break_is_per_day() {
    constexpr char row[] = "midday_break_is_per_day";
    std::vector<Bar> bars;
    append_midday_day(bars, 0);
    append_midday_day(bars, 1);
    FlagScript script(kMiddayBreakSession, false);
    if (!run_aligned(row, script, bars)) return false;
    return check_flags(row, script, {stamp(0, 930), stamp(1, 930)},
                       {stamp(0, 1545), stamp(1, 1545)});
}

bool overnight_break_is_per_day() {
    constexpr char row[] = "overnight_break_is_per_day";
    std::vector<Bar> bars;
    append_overnight_break_day(bars, 0);
    append_overnight_break_day(bars, 1);
    FlagScript script(kOvernightBreakSession, false);
    if (!run_aligned(row, script, bars)) return false;
    return check_flags(row, script, {stamp(0, 1900), stamp(1, 1900)},
                       {stamp(1, 1315), stamp(2, 1315)});
}

bool legacy_short_and_full_legs_unchanged() {
    constexpr char row[] = "legacy_short_and_full_legs_unchanged";

    std::vector<Bar> short_bars;
    append_slots(short_bars, stamp(1, 845), stamp(1, 1330));
    short_bars.push_back(flat(stamp(1, 1725)));
    FlagScript short_script(kLegacySplitSession, true);
    if (!run_aligned("legacy_short_day", short_script, short_bars)) return false;
    // The trailing next-session bar only gives the leg a successor; it is not compared.
    short_script.seen.pop_back();
    if (!check_flags("legacy_short_day", short_script, {stamp(1, 845)}, {})) return false;

    std::vector<Bar> full_bars;
    append_slots(full_bars, stamp(1, 845), stamp(1, 1345));
    full_bars.push_back(flat(stamp(1, 1725)));
    FlagScript full_script(kLegacySplitSession, true);
    if (!run_aligned("legacy_full_day", full_script, full_bars)) return false;
    full_script.seen.pop_back();
    if (!check_flags("legacy_full_day", full_script, {stamp(1, 845)},
                     {stamp(1, 1330)})) {
        return false;
    }

    std::vector<Bar> night_bars;
    append_slots(night_bars, stamp(0, 1725), stamp(1, 500));
    night_bars.push_back(flat(stamp(1, 1725)));
    FlagScript night_script(kLegacySplitSession, true);
    if (!run_aligned("legacy_full_night", night_script, night_bars)) return false;
    night_script.seen.pop_back();
    return check_flags("legacy_full_night", night_script, {stamp(0, 1725)},
                       {stamp(1, 455)});
}

}  // namespace

int main() {
    int failed = 0;
    // Expected by hand: all four flags are true at 15:00 and 08:45 leg opens,
    // and at 04:45 and 13:30 leg closes; every bar remains in market.
    // Cite: #1391 (measured on TradingView with owned scripts (2026-12-07): per-leg session flags on a split session)
    if (!split_session_flags()) ++failed;
    // Expected by hand: resetting at each of four leg opens permits two
    // entries in every leg, for eight entries over two complete session days.
    // Cite: #1391 (measured on TradingView with owned scripts (2026-12-07): per-leg session flags on a split session)
    if (!counter_resets_per_leg()) ++failed;
    // Controls on made-up feeds, no TradingView side: what a single-leg session
    // and a session without session_legs = "leg" do must not move.
    if (!single_leg_unchanged()) ++failed;
    if (!midday_break_is_per_day()) ++failed;
    if (!overnight_break_is_per_day()) ++failed;
    // Control, no TradingView side: the leg shapes the earlier #1391 test pins.
    if (!legacy_short_and_full_legs_unchanged()) ++failed;
    return failed == 0 ? 0 : 1;
}

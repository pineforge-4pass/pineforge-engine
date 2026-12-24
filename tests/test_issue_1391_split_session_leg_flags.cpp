#include <pineforge/native_calendar.hpp>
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
// Recorded on TradingView: the exchange session's comma splits legs, U joins them.
constexpr char kMiddayBreakSession[] = "0930-1200U1300-1600:23456";
constexpr char kOvernightBreakSession[] = "1900-0745U0830-1320:23456";
// The same hours without named days, joined by U or split by a comma.
constexpr char kJoinedNightNoDays[] = "1900-0745U0830-1320";
constexpr char kSplitNightNoDays[] = "1900-0745,0830-1320";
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
    explicit FlagScript(const char* session) {
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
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
    FlagScript script(kSplitSession);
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
    FlagScript script(kSingleLegSession);
    if (!run_aligned(row, script, bars)) return false;
    return check_flags(row, script, {stamp(0, 930), stamp(1, 930)},
                       {stamp(0, 1545), stamp(1, 1545)});
}

bool midday_break_is_per_day() {
    constexpr char row[] = "midday_break_is_per_day";
    std::vector<Bar> bars;
    append_midday_day(bars, 0);
    append_midday_day(bars, 1);
    FlagScript script(kMiddayBreakSession);
    if (!run_aligned(row, script, bars)) return false;
    return check_flags(row, script, {stamp(0, 930), stamp(1, 930)},
                       {stamp(0, 1545), stamp(1, 1545)});
}

bool overnight_break_is_per_day() {
    constexpr char row[] = "overnight_break_is_per_day";
    std::vector<Bar> bars;
    append_overnight_break_day(bars, 0);
    append_overnight_break_day(bars, 1);
    FlagScript script(kOvernightBreakSession);
    if (!run_aligned(row, script, bars)) return false;
    return check_flags(row, script, {stamp(0, 1900), stamp(1, 1900)},
                       {stamp(1, 1315), stamp(2, 1315)});
}

// Friday (Thursday's evening and Friday's day), then two days over the weekend.
std::vector<Bar> weekend_bars() {
    std::vector<Bar> bars;
    append_overnight_break_day(bars, 3);
    append_overnight_break_day(bars, 6);
    append_overnight_break_day(bars, 7);
    return bars;
}

bool sunday_evening_opens_monday() {
    constexpr char row[] = "sunday_evening_opens_monday";
    FlagScript script(kJoinedNightNoDays);
    if (!run_aligned(row, script, weekend_bars())) return false;
    return check_flags(row, script, {stamp(3, 1900), stamp(6, 1900), stamp(7, 1900)},
                       {stamp(4, 1315), stamp(7, 1315), stamp(8, 1315)});
}

bool evening_days_without_named_days() {
    constexpr char row[] = "evening_days_without_named_days";
    struct Case { const char* hours; bool friday, sunday; };
    bool ok = true;
    // With a comma the bars show which evening trades; the text alone holds both.
    for (const Case& want : {Case{kJoinedNightNoDays, false, true}, Case{kSplitNightNoDays, true, true}}) {
        const auto calendar = native_calendar::parse_session(want.hours, "UTC");
        if (!calendar) {
            std::fprintf(stderr, "ROW %s NOT COMPARED: '%s' does not parse\n", row, want.hours);
            return false;
        }
        const bool friday = native_calendar::in_session(*calendar, stamp(4, 2000));
        const bool sunday = native_calendar::in_session(*calendar, stamp(6, 2000));
        const auto evening = native_calendar::session_day_ordinal(*calendar, stamp(want.friday ? 4 : 6, 2000));
        const auto monday = native_calendar::session_day_ordinal(*calendar, stamp(7, 1000));
        if (friday == want.friday && sunday == want.sunday && evening && evening == monday) continue;
        std::fprintf(stderr, "ROW %s FAIL: '%s' expected Friday/Sunday evening=%d/%d filed under Monday, "
                             "actual=%d/%d, dates %lld and %lld\n",
                     row, want.hours, want.friday, want.sunday, friday, sunday,
                     static_cast<long long>(evening.value_or(-1)), static_cast<long long>(monday.value_or(-1)));
        ok = false;
    }
    if (ok) std::printf("ROW %s PASS\n", row);
    return ok;
}

// Whether these bars are in the market, all but those from `from` up to `until`.
bool in_market_but(const char* row, const char* hours, const std::vector<Bar>& bars, std::int64_t from,
                   std::int64_t until) {
    FlagScript script(hours);
    if (!run_aligned(row, script, bars)) return false;
    for (const Seen& got : script.seen) {
        const bool market = got.timestamp < from || got.timestamp >= until;
        if (got.market == market) continue;
        std::fprintf(stderr, "ROW %s FAIL: timestamp=%lld expected market=%d, actual=%d\n", row,
                     static_cast<long long>(got.timestamp), market, got.market);
        return false;
    }
    std::printf("ROW %s PASS\n", row);
    return true;
}

// A market that trades Monday's night on Friday's evening can have such hours, too. By them that evening is a
// Saturday's, on which nothing trades, and the bars don't show whose it is. So it is out of the market.
bool friday_evening_joined_by_u() {
    std::vector<Bar> bars;
    append_overnight_break_day(bars, 3);
    append_slots(bars, stamp(4, 1900), stamp(5, 745));
    append_slots(bars, stamp(7, 830), stamp(7, 1320));
    return in_market_but("friday_evening_joined_by_u", kJoinedNightNoDays, bars, stamp(4, 1900), stamp(7, 830));
}

// With a comma a Saturday with bars is in the market, and so is its evening up to Sunday morning. A Sunday isn't.
bool weekend_with_a_comma() {
    std::vector<Bar> bars;
    for (const int day : {3, 4, 5}) append_overnight_break_day(bars, day);
    append_slots(bars, stamp(7, 830), stamp(7, 1320));
    return in_market_but("weekend_with_a_comma", kSplitNightNoDays, bars, stamp(6, 830), stamp(7, 830));
}

class DailyScript final : public source::PineStrategyHost {
public:
    DailyScript() {
        set_syminfo_session(kJoinedNightNoDays);
        set_syminfo_timezone("UTC");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) volumes.push_back(bar.volume);
    }
    void on_source_bar(const Bar&) override {}

    std::vector<double> volumes;
};

// One unit a bar: 51 bars of the evening and 20 of the day make 71.
bool daily_request_holds_sunday_evening() {
    constexpr char row[] = "daily_request_holds_sunday_evening";
    const auto bars = weekend_bars();
    DailyScript script;
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (script.last_run_status() != 0 || !script.last_error().empty() || script.volumes.size() < 2) {
        std::fprintf(stderr, "ROW %s NOT COMPARED: status=%d error='%s' days=%zu\n",
                     row, script.last_run_status(), script.last_error().c_str(), script.volumes.size());
        return false;
    }
    for (std::size_t i = 0; i < script.volumes.size(); ++i) {
        if (script.volumes[i] == 71) continue;
        std::fprintf(stderr, "ROW %s FAIL: day %zu expected volume 71, actual %g\n", row, i, script.volumes[i]);
        return false;
    }
    std::printf("ROW %s PASS\n", row);
    return true;
}

bool legacy_short_and_full_legs_unchanged() {
    constexpr char row[] = "legacy_short_and_full_legs_unchanged";

    std::vector<Bar> short_bars;
    append_slots(short_bars, stamp(1, 845), stamp(1, 1330));
    short_bars.push_back(flat(stamp(1, 1725)));
    FlagScript short_script(kLegacySplitSession);
    if (!run_aligned("legacy_short_day", short_script, short_bars)) return false;
    // The trailing next-session bar only gives the leg a successor; it is not compared.
    short_script.seen.pop_back();
    if (!check_flags("legacy_short_day", short_script, {stamp(1, 845)}, {})) return false;

    std::vector<Bar> full_bars;
    append_slots(full_bars, stamp(1, 845), stamp(1, 1345));
    full_bars.push_back(flat(stamp(1, 1725)));
    FlagScript full_script(kLegacySplitSession);
    if (!run_aligned("legacy_full_day", full_script, full_bars)) return false;
    full_script.seen.pop_back();
    if (!check_flags("legacy_full_day", full_script, {stamp(1, 845)},
                     {stamp(1, 1330)})) {
        return false;
    }

    std::vector<Bar> night_bars;
    append_slots(night_bars, stamp(0, 1725), stamp(1, 500));
    night_bars.push_back(flat(stamp(1, 1725)));
    FlagScript night_script(kLegacySplitSession);
    if (!run_aligned("legacy_full_night", night_script, night_bars)) return false;
    night_script.seen.pop_back();
    return check_flags("legacy_full_night", night_script, {stamp(0, 1725)},
                       {stamp(1, 455)});
}

}  // namespace

int main() {
    int failed = 0;
    // The 15:00 chart prints 04:45; the 17:25 chart prints 04:55.
    // Cite: #1391 (measured on TradingView with owned scripts (2026-12-07): per-leg session flags on a split session)
    if (!split_session_flags()) ++failed;
    // Expected by hand: resetting at each of four leg opens permits two
    // entries in every leg, for eight entries over two complete session days.
    // Cite: #1391 (measured on TradingView with owned scripts (2026-12-07): per-leg session flags on a split session)
    if (!counter_resets_per_leg()) ++failed;
    // A single leg includes breaks joined by U.
    if (!single_leg_unchanged()) ++failed;
    if (!midday_break_is_per_day()) ++failed;
    if (!overnight_break_is_per_day()) ++failed;
    // Recorded on TradingView: hours joined by U that name no days open Monday on
    // Sunday evening. Each piece of trading belongs to the next trading date, so
    // split by a comma both evenings are Monday's.
    if (!sunday_evening_opens_monday()) ++failed;
    if (!evening_days_without_named_days()) ++failed;
    // Stated in our pages: such hours are out of the market on a date that they leave out (docs/pages/mtf.md).
    if (!friday_evening_joined_by_u()) ++failed;
    if (!weekend_with_a_comma()) ++failed;
    if (!daily_request_holds_sunday_evening()) ++failed;
    // Control, no TradingView side: the leg shapes the earlier #1391 test pins.
    if (!legacy_short_and_full_legs_unchanged()) ++failed;
    return failed == 0 ? 0 : 1;
}

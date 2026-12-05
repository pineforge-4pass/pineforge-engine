// request.security for a coarser timeframe on the chart's own symbol, on a
// 15-minute chart of a two-leg session (night leg 15:00-05:00 first, then the
// day leg 08:45-13:46, Asia/Taipei): how many first chart bars read na (#1299).
//
// Measured on TradingView with owned scripts (2026-12-03), a 15-minute chart
// of a TAIFEX index future whose history starts with a day leg: the first 95
// bars read na for "D" and the first 15 for "240" (lookahead off).
// 95 = the 20 bars of the first, partial day leg (that trading day began
// with the night leg before the chart), then one whole trading day (56 night
// + 20 day bars), whose close is read from its last bar, index 95. 15 = the
// first 240-minute bucket opens with the day leg at 08:45 and its close is
// read from its last bar, 12:30 (index 15).
//
// Guard, derived from the same rules: a chart that starts with a night leg
// opens both buckets at its first bar, so "D" reads na for 75 bars and "240"
// for 15, as before.
//
// The run is a PineStrategyHost with the two request sites registered the way
// generated code registers them; on each chart bar the test records whether
// the chart body sees a value (the last completed requested bar).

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
constexpr char kZone[] = "Asia/Taipei";
constexpr char kSession[] = "1500-0500,0845-1346";

int failures = 0;

std::int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// Asia/Taipei is UTC+8 all year.
std::int64_t taipei_ms(int y, int m, int d, int h, int mi) {
    return days_from_civil(y, m, d) * kDay + (h - 8) * kHour + mi * kMinute;
}

void append(std::vector<Bar>& bars, std::int64_t first, int count) {
    for (int k = 0; k < count; ++k) {
        const double value = static_cast<double>(bars.size() + 1);
        bars.push_back(Bar{value, value, value, value, 1.0, first + k * 15 * kMinute});
    }
}

class RequestHost : public pineforge::source::PineStrategyHost {
public:
    RequestHost() {
        const char* input_tf = "15";
        const char* daily = "D";
        const char* four_hours = "240";
        register_security_eval(0, daily, input_tf, false, false);
        register_security_eval(1, four_hours, input_tf, false, false);
    }
    void evaluate_security(int sec_id, const Bar&, bool is_complete) override {
        if (is_complete && (sec_id == 0 || sec_id == 1)) req_delivered_[sec_id] = true;
    }
    void on_source_bar(const Bar&) override {
        for (int site = 0; site < 2; ++site) {
            if (!req_delivered_[site]) ++req_leading_na_[site];
            else req_seen_any_[site] = true;
        }
    }
    // Chart bars before the first one that sees a value.
    int leading_na(int site) const { return req_leading_na_[site]; }
    bool delivered(int site) const { return req_seen_any_[site]; }

private:
    bool req_delivered_[2] = {false, false};
    bool req_seen_any_[2] = {false, false};
    int req_leading_na_[2] = {0, 0};
};

void row(const char* name, const std::vector<Bar>& bars, int site, int expected) {
    RequestHost host;
    host.set_syminfo_timezone(kZone);
    host.set_syminfo_session(kSession);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty()) {
        ++failures;
        std::printf("ROW %s FAIL \"run succeeds\" \"%s\"\n", name, host.last_error().c_str());
        return;
    }
    if (!host.delivered(site)) {
        ++failures;
        std::printf("ROW %s FAIL \"first na bars %d\" \"NOT COMPARED: no value on any of %zu "
                    "bars\"\n", name, expected, bars.size());
        return;
    }
    if (host.leading_na(site) != expected) {
        ++failures;
        std::printf("ROW %s FAIL \"first na bars %d\" \"first na bars %d\"\n", name, expected,
                    host.leading_na(site));
        return;
    }
    std::printf("ROW %s PASS (first na bars %d)\n", name, expected);
}

}  // namespace

int main() {
    // The measured chart: it starts with the day leg of Mon 2025-03-03.
    std::vector<Bar> day_first;
    append(day_first, taipei_ms(2025, 3, 3, 8, 45), 20);
    append(day_first, taipei_ms(2025, 3, 3, 15, 0), 56);
    append(day_first, taipei_ms(2025, 3, 4, 8, 45), 20);
    append(day_first, taipei_ms(2025, 3, 4, 15, 0), 56);
    append(day_first, taipei_ms(2025, 3, 5, 8, 45), 20);
    // Measured on TradingView with owned scripts (2026-12-03).
    row("daily_first_na_bars_day_leg_start", day_first, 0, 95);
    row("four_hour_first_na_bars_day_leg_start", day_first, 1, 15);

    // Guard: the chart starts with the night leg of Mon 2025-03-03 (derived
    // from the measured rules).
    std::vector<Bar> night_first;
    append(night_first, taipei_ms(2025, 3, 3, 15, 0), 56);
    append(night_first, taipei_ms(2025, 3, 4, 8, 45), 20);
    append(night_first, taipei_ms(2025, 3, 4, 15, 0), 56);
    append(night_first, taipei_ms(2025, 3, 5, 8, 45), 20);
    row("guard_daily_first_na_bars_night_leg_start", night_first, 0, 75);
    row("guard_four_hour_first_na_bars_night_leg_start", night_first, 1, 15);

    std::printf("test_issue_1299_first_na_bars: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}

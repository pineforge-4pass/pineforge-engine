// Synthetic session flags for a skipped leg slot with a symbol calendar (#1468).
//
// A two-window session can give a last flag when its feed skips the final slot
// of a leg. An installed calendar day can continue through a later leg, so the
// flag must be cleared on the earlier bar. A scheduled leg end and the
// calendar day's close keep their flags.
//
// Engine-only: no TradingView side.
// Every bar and calendar interval here is invented. Source-bound (includes
// pineforge/source): release profile only.

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kDay = 24 * 60 * kMinute;
const char* const kTwoLegs = "2000-0100,0310-0710:23456";
using Sessions = std::vector<std::pair<std::int64_t, std::int64_t>>;

std::int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe)
        - 719468;
}

// An instant `day` days after Monday 2030-01-07, UTC.
std::int64_t at(int day, int hour, int minute) {
    return (days_from_civil(2030, 1, 7) + day) * kDay
        + (hour * 60 + minute) * kMinute;
}

struct Reading {
    std::int64_t timestamp;
    bool islastbar;
    bool islastbar_regular;
};

class FlagHost final : public source::PineStrategyHost {
public:
    explicit FlagHost(const char* session) {
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        seen.push_back({current_bar_.timestamp, session_islastbar_, session_islastbar_regular_});
    }

    std::vector<Reading> seen;
};

struct Row {
    const char* name;
    const char* session;
    const Sessions* calendar;
    const std::vector<std::int64_t>& opens;
    std::int64_t target;
    bool last;
};

enum class Verdict { Pass, Fail, NotCompared };

Verdict check_row(const Row& row) {
    std::vector<Bar> bars;
    for (const auto timestamp : row.opens) {
        Bar b{};
        b.timestamp = timestamp;
        b.open = 4.0;
        b.high = 5.0;
        b.low = 3.0;
        b.close = 4.0;
        b.volume = 1.0;
        bars.push_back(b);
    }

    FlagHost host(row.session);
    if (row.calendar && !host.set_symbol_calendar(*row.calendar)) {
        std::printf("ROW %s NOT COMPARED: calendar accepted expected=1, actual=0\n", row.name);
        return Verdict::NotCompared;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.seen.size() != bars.size()) {
        std::printf("ROW %s NOT COMPARED: expected status=0 error='' callbacks=%zu, "
                    "actual status=%d error='%s' callbacks=%zu\n",
                    row.name, bars.size(), host.last_run_status(), host.last_error().c_str(),
                    host.seen.size());
        return Verdict::NotCompared;
    }

    const Reading* target = nullptr;
    for (std::size_t i = 0; i < row.opens.size(); ++i) {
        const auto& reading = host.seen[i];
        if (reading.timestamp != row.opens[i]) {
            std::printf("ROW %s NOT COMPARED: bar %zu expected open=%lld, actual=%lld\n",
                        row.name, i, static_cast<long long>(row.opens[i]),
                        static_cast<long long>(reading.timestamp));
            return Verdict::NotCompared;
        }
        if (reading.timestamp == row.target) target = &reading;
    }
    if (!target) {
        std::printf("ROW %s NOT COMPARED: expected open=%lld, actual=missing\n",
                    row.name, static_cast<long long>(row.target));
        return Verdict::NotCompared;
    }
    if (target->islastbar != row.last || target->islastbar_regular != row.last) {
        std::printf("ROW %s FAIL: open=%lld expected islastbar/islastbar_regular=%d/%d, "
                    "actual=%d/%d\n",
                    row.name, static_cast<long long>(row.target), row.last, row.last,
                    target->islastbar, target->islastbar_regular);
        return Verdict::Fail;
    }
    std::printf("ROW %s PASS\n", row.name);
    return Verdict::Pass;
}

}  // namespace

int main() {
    const Sessions split_calendar = {{at(9, 20, 0), at(10, 7, 10)},
                                     {at(10, 20, 0), at(14, 7, 10)},
                                     {at(14, 20, 0), at(15, 7, 10)}};
    const std::vector<std::int64_t> skipped = {
        at(9, 20, 0), at(10, 3, 10), at(10, 6, 55), at(10, 20, 0),
        at(11, 0, 15), at(11, 0, 30), at(14, 3, 10), at(14, 3, 25),
        at(14, 6, 55), at(14, 20, 0)};
    const std::vector<std::int64_t> leg_end = {
        at(10, 20, 0), at(11, 0, 30), at(11, 0, 45), at(14, 3, 10)};
    const Sessions one_window_calendar = {{at(0, 9, 0), at(0, 12, 0)},
                                          {at(1, 9, 0), at(1, 12, 0)}};
    const std::vector<std::int64_t> early_stop = {at(0, 9, 0), at(0, 9, 15), at(1, 9, 0)};
    const Row rows[] = {
        // Clear both flags before a skipped slot when the calendar day continues (#1468).
        {"R_calendar_skipped_leg", kTwoLegs, &split_calendar, skipped, at(11, 0, 30), false},
        // The bar that reaches the calendar day's close keeps both flags (#1468).
        {"K_calendar_close", kTwoLegs, &split_calendar, skipped, at(14, 6, 55), true},
        // The last bar of a leg that ends on schedule keeps both flags (#1452, #1468).
        {"L_scheduled_leg_end", kTwoLegs, &split_calendar, leg_end, at(11, 0, 45), true},
        // With no calendar, both flags still clear before the skipped slot (#1468).
        {"N_no_calendar", kTwoLegs, nullptr, skipped, at(11, 0, 30), false},
        // A one-window calendar still clears both flags before its close (#1468).
        {"O_one_window", "0900-1200", &one_window_calendar, early_stop, at(0, 9, 15), false},
    };
    bool failed = false;
    for (const Row& row : rows) {
        const auto verdict = check_row(row);
        if (verdict == Verdict::NotCompared) return 1;
        if (verdict == Verdict::Fail) failed = true;
    }
    return failed ? 1 : 0;
}

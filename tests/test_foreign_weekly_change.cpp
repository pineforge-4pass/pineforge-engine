#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

class WeeklyChange final : public source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        register_security_eval(0, "TEST:OTHER", "5", "5", false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        if (previous != 0)
            changes += tf_change(previous, bar.timestamp, "2W", syminfo_.timezone,
                                 syminfo_.session) ? '1' : '0';
        previous = bar.timestamp;
    }
    void on_source_bar(const Bar&) override {}

    // Compare consecutive daily prints, including the days between Jan 1
    // and the first Monday. An omitted print can delay a change to Tuesday.
    std::vector<std::int64_t> starts(const std::string& tf, std::int64_t before,
                                     std::int64_t through,
                                     const std::vector<std::int64_t>& gaps) const {
        std::vector<std::int64_t> result;
        auto prior = before;
        for (auto day = before + 1; day <= through; ++day) {
            if (std::find(gaps.begin(), gaps.end(), day) != gaps.end()) continue;
            if (tf_change(prior * kMsPerDay, day * kMsPerDay, tf, "UTC", "24x7"))
                result.push_back(day);
            prior = day;
        }
        return result;
    }

    std::int64_t previous = 0;
    std::string changes;
};
}  // namespace

int main() {
    // One five-minute print per Monday at 09:30 New York, including the
    // Sep 29 predecessor. The UTC hour changes when summer time ends.
    std::vector<Bar> bars;
    std::vector<std::int64_t> closes;
    for (int week = 0; week <= 8; ++week) {
        const auto date = native_calendar::native_civil_days(2025, 9, 29) + 7 * week;
        const auto open = (date * 1440 + (week < 5 ? 13 : 14) * 60 + 30) * 60'000;
        bars.push_back({1, 1, 1, 1, 1, open});
        closes.push_back(open + 5 * 60'000);
    }
    WeeklyChange host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    assert(host.set_symbol_facts("TEST:OTHER", "timezone", "America/New_York"));
    assert(host.set_symbol_facts("TEST:OTHER", "session", "0930-1600"));
    assert(host.set_symbol_feed("TEST:OTHER", "5", bars.data(), closes.data(), 9));
    host.run(bars.data(), 9, "5", "5");
    assert(host.last_error().empty());
    // Oct 6 through Nov 24: new groups on Oct 13, Oct 27, Nov 10 and Nov 24.
    // Recorded on TradingView (clock reading).
    assert(host.changes == "01010101");

    using pineforge::native_calendar::native_civil_days;
    const auto date = [](int month, int day) { return native_civil_days(2002, month, day); };
    // Recorded on TradingView (clock reading).
    const std::vector<std::int64_t> three_weeks{
        native_civil_days(2001, 12, 24), date(1, 7), date(1, 28), date(2, 19),
        date(3, 11), date(4, 1), date(4, 22), date(5, 13), date(6, 3), date(6, 24),
        date(7, 15), date(8, 5), date(8, 26), date(9, 16), date(10, 7), date(10, 28),
        date(11, 18), date(12, 9), date(12, 30), native_civil_days(2003, 1, 6)};
    assert(host.starts("3W", native_civil_days(2001, 12, 21), native_civil_days(2003, 1, 6),
                       {date(2, 18)}) == three_weeks);

    // Recorded on TradingView (clock reading).
    const std::vector<std::int64_t> four_weeks{
        native_civil_days(2001, 12, 3), native_civil_days(2001, 12, 31), date(1, 7), date(2, 4)};
    assert(host.starts("4W", native_civil_days(2001, 11, 30), date(2, 4), {}) == four_weeks);
}

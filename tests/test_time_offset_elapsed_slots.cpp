#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>

namespace {
using namespace pineforge;
constexpr auto monday = native_calendar::native_civil_days(2025, 12, 29) * 86'400'000;

class NextOpen final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar& bar) override {
        weekly = pine_time_offset(bar.timestamp, 0, "1W", "", "", -1, false);
        daily = pine_time_offset(bar.timestamp, 0, "1D", "", "", -1, false);
        // The weekly close can jump directly to Monday. A Saturday/Monday
        // mask forces the same walk to cross every unprinted second after
        // the Saturday close (20:13 or 20:14 UTC). Synthetic, not tape data.
        walked = pine_time_offset(bar.timestamp, 0, "1D", mask, "", -1, false);
    }
    const char* mask = nullptr;
    std::int64_t weekly = 0, daily = 0, walked = 0;
};

void check(int seconds_left, const char* mask) {
    NextOpen host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.mask = mask;
    const Bar bar{1, 1, 1, 1, 1, monday - seconds_left * 1000LL};
    host.run(&bar, 1, "1S", "1S");
    assert(host.last_error().empty());
    // Recorded on TradingView (clock reading).
    assert(host.weekly == monday);
    assert(host.daily == monday - 86'400'000);
    assert(host.walked == monday);
}

// Without a dated calendar or another retained input the minute walk must
// find the only traded minute of the week, in either direction.
class WeeklySlot final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar& bar) override {
        prior = pine_time_offset(bar.timestamp, 0, "", "", "", 1, false);
        next = pine_time_offset(bar.timestamp, 0, "", "", "", -1, false);
    }
    std::int64_t prior = 0, next = 0;
};

// The chart's own timeframe reads the chart's bars, with or without the number
// of its single day, week or month. This feed dates its bars at midnight, so
// the session's opening would be another time. The same bars show the same
// times where the prices inside them come from finer bars.
class OwnTimeframe final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar& bar) override {
        if (bars++) {
            assert(pine_time_offset(bar.timestamp, 0, asked, "", "", 1, false) == before);
            assert(pine_time_offset(bar.timestamp, 1, "", "", "", 0, false) == before);
            assert(bar.timestamp == after);
        }
        before = bar.timestamp;
        after = pine_time_offset(bar.timestamp, -1, asked, "", "", 0, false);
    }
    const char* asked = nullptr;
    int bars = 0;
    std::int64_t before = 0, after = 0;
};

void check_own_timeframe(const char* chart, const char* asked, const std::int64_t (&days)[3]) {
    Bar bars[3], finer[3];
    for (int i = 0; i < 3; ++i) {
        bars[i] = finer[i] = {1, 1, 1, 1, 1, days[i] * 86'400'000};
        finer[i].timestamp += 34'200'000;  // 09:30
    }
    for (const bool from_finer : {false, true}) {
        OwnTimeframe host;
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("0930-1600");
        host.asked = asked;
        if (from_finer) host.set_chart_bars(bars, 3);
        host.run(from_finer ? finer : bars, 3, from_finer ? "30" : chart, chart);
        assert(host.last_error().empty());
        assert(host.bars == 3);
        assert(host.before == bars[2].timestamp);
    }
}
}  // namespace

int main() {
    using native_calendar::native_civil_days;
    const std::int64_t dates[]{native_civil_days(2026, 1, 5), native_civil_days(2026, 1, 6), native_civil_days(2026, 1, 7)};
    const std::int64_t mondays[]{native_civil_days(2026, 1, 5), native_civil_days(2026, 1, 12), native_civil_days(2026, 1, 19)};
    const std::int64_t firsts[]{native_civil_days(2026, 4, 1), native_civil_days(2026, 5, 1), native_civil_days(2026, 6, 1)};
    // Monday, 19 January, is a holiday, so the week's bar has the date of Tuesday.
    const std::int64_t first_traded[]{native_civil_days(2026, 1, 5), native_civil_days(2026, 1, 12), native_civil_days(2026, 1, 20)};
    check_own_timeframe("D", "1D", dates);
    check_own_timeframe("1D", "D", dates);
    check_own_timeframe("W", "1W", mondays);
    check_own_timeframe("1W", "W", mondays);
    check_own_timeframe("W", "W", first_traded);
    check_own_timeframe("M", "1M", firsts);
    check_own_timeframe("1M", "M", firsts);

    WeeklySlot slot;
    slot.set_syminfo_timezone("UTC");
    slot.set_syminfo_session("0000-0001:2");
    const Bar bar{1, 1, 1, 1, 1, monday};
    slot.run(&bar, 1, "1", "1");
    assert(slot.last_error().empty());
    assert(slot.prior == monday - 7 * 86'400'000LL);
    assert(slot.next == monday + 7 * 86'400'000LL);

    check(99'973, "0000-2014:27");
    check(100'060, "0000-2013:27");
}

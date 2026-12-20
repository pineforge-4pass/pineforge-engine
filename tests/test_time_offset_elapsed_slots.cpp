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
}  // namespace

int main() {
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

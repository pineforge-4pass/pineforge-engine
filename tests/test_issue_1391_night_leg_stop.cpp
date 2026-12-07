// #1391: a stop that is live into the night leg of a split session fills on
// the night leg's open bar.
//
// The session lists a night leg and then a day leg, and the run says that its
// comma-separated ranges are separate sessions (session_legs = leg). The
// script takes a long market entry on the day leg's first regular bar when
// flat, and on the day leg's last regular bar places a stop exit at that
// bar's low. The stop is live from the next bar, the night leg's open bar.
//
// Rows:
//   gap_fills_at_night_open: the night-leg open bar opens below the stop, so
//     the exit is on that bar at its open.
//   touch_fills_at_stop: the night-leg open bar opens above the stop and its
//     low reaches it, so the exit is on that bar at the stop.
//   session_legs_off_control: the bars of the first row with
//     session_legs = day. The session day then starts at the night leg, the
//     day leg's open is not a first regular bar, and the script takes no
//     entry, so there is no exit.
//
// In every row the bar after the night-leg open bar also trades through the
// stop, so an exit one bar late shows as a different exit time.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

using namespace pineforge;

constexpr char kNightFirstSession[] = "1725-0500,0845-1345:23456";
constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
constexpr std::int64_t kMonday = 1'893'974'400'000LL;  // 2030-01-07 00:00 UTC, a made-up Monday
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// Every day-leg bar has this low, so the stop placed on the leg's last bar sits here.
constexpr double kStop = 99;

constexpr std::int64_t stamp(int day, int hhmm) {
    return kMonday + (day * 1440 + hhmm / 100 * 60 + hhmm % 100) * kMinute;
}

Bar candle(std::int64_t timestamp, double open, double high, double low, double close) {
    return {open, high, low, close, 1, timestamp};
}

void append_flat(std::vector<Bar>& bars, std::int64_t open, std::int64_t close) {
    for (auto timestamp = open; timestamp < close; timestamp += 15 * kMinute)
        bars.push_back(candle(timestamp, 100, 101, kStop, 100));
}

// A full night leg, a full day leg (entry placed at 08:45, filled at the 09:00
// open; stop placed at 13:30), then the next night leg's 17:25 open bar and
// its 17:40 bar.
std::vector<Bar> night_leg_bars(const Bar& night_open, const Bar& after) {
    std::vector<Bar> bars;
    append_flat(bars, stamp(0, 1725), stamp(1, 500));
    append_flat(bars, stamp(1, 845), stamp(1, 1345));
    bars.push_back(night_open);
    bars.push_back(after);
    return bars;
}

class NightLegStopScript final : public source::PineStrategyHost {
public:
    explicit NightLegStopScript(bool session_legs) {
        source::PineStrategyConfig config{};
        config.initial_capital = 100'000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 1;
        config.margin_long = 0;
        config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session(kNightFirstSession);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("session_legs", session_legs ? 1.0 : 0.0);
    }

    void on_source_bar(const Bar& bar) override {
        const int hour = static_cast<int>(bar.timestamp % kDay / kHour);
        const bool day_leg_first = session_isfirstbar_regular_ && hour < 12;
        const bool day_leg_last = session_islastbar_regular_ && hour >= 12 && hour < 17;
        if (day_leg_first && position_side_ == PositionSide::FLAT) strategy_entry("L", true);
        if (day_leg_last && position_side_ == PositionSide::LONG)
            strategy_exit("X", "L", kNaN, bar.low);
    }
};

// Runs one row. With expect_exit false the row expects no trade at all.
bool check_row(const char* row, bool session_legs, const Bar& night_open, const Bar& after,
               bool expect_exit, double exit_price) {
    const std::vector<Bar> bars = night_leg_bars(night_open, after);
    NightLegStopScript script(session_legs);
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (script.last_run_status() != 0 || !script.last_error().empty()) {
        std::fprintf(stderr, "ROW %s NOT COMPARED: expected status=0 error='', "
                             "actual status=%d error='%s'\n",
                     row, script.last_run_status(), script.last_error().c_str());
        return false;
    }
    if (!expect_exit) {
        if (script.trade_count() != 0) {
            const Trade trade = script.get_trade(0);
            std::fprintf(stderr, "ROW %s FAIL: expected no trade, actual count=%d, first "
                                 "entry=%lld exit=%lld\n",
                         row, script.trade_count(), static_cast<long long>(trade.entry_time),
                         static_cast<long long>(trade.exit_time));
            return false;
        }
        std::printf("ROW %s PASS\n", row);
        return true;
    }
    if (script.trade_count() != 1) {
        std::fprintf(stderr, "ROW %s FAIL: expected one trade, actual count=%d\n", row,
                     script.trade_count());
        return false;
    }
    const Trade trade = script.get_trade(0);
    if (!trade.is_long || trade.open_at_end || trade.entry_time != stamp(1, 900)
        || std::fabs(trade.entry_price - 100) > 1e-9 || trade.exit_time != night_open.timestamp
        || std::fabs(trade.exit_price - exit_price) > 1e-9) {
        std::fprintf(stderr,
                     "ROW %s FAIL: expected long entry=%lld at 100, exit=%lld at %.4f; "
                     "actual long=%d open_at_end=%d entry=%lld at %.4f, exit=%lld at %.4f\n",
                     row, static_cast<long long>(stamp(1, 900)),
                     static_cast<long long>(night_open.timestamp), exit_price, trade.is_long,
                     trade.open_at_end, static_cast<long long>(trade.entry_time),
                     trade.entry_price, static_cast<long long>(trade.exit_time),
                     trade.exit_price);
        return false;
    }
    std::printf("ROW %s PASS\n", row);
    return true;
}

}  // namespace

int main() {
    int failed = 0;
    // Expected by hand: the 17:25 bar opens at 95, below the stop at 99, so the
    // exit is on that bar at 95; 17:40 would exit at 95 too, one bar late.
    // Measured on TradingView with owned scripts (2026-12-07): on a split session the night-leg
    // open bar that gaps through a live stop fills it at its open (3 of 3).
    if (!check_row("gap_fills_at_night_open", true,
                   candle(stamp(1, 1725), 95, 96, 94, 95),
                   candle(stamp(1, 1740), 95, 96, 94, 95), true, 95)) {
        ++failed;
    }
    // Expected by hand: the 17:25 bar opens at 100 and its low of 98 reaches
    // the stop, so the exit is on that bar at 99; 17:40 would exit at its open, 97.
    // Measured on TradingView with owned scripts (2026-12-07): the night-leg open bar that only
    // touches a live stop fills it at the stop.
    if (!check_row("touch_fills_at_stop", true,
                   candle(stamp(1, 1725), 100, 100.5, 98, 99.5),
                   candle(stamp(1, 1740), 97, 98, 96, 97), true, kStop)) {
        ++failed;
    }
    // Expected by hand, engine-only: with session_legs = day the session day
    // opens at the night leg, so the 08:45 bar is not a first regular bar and
    // the script never enters.
    if (!check_row("session_legs_off_control", false,
                   candle(stamp(1, 1725), 95, 96, 94, 95),
                   candle(stamp(1, 1740), 95, 96, 94, 95), false, kNaN)) {
        ++failed;
    }
    return failed == 0 ? 0 : 1;
}

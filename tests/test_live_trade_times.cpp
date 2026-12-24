#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

// docs/pages/streaming.md: "Fed by trades, a fill of a Pine strategy has the time of a trade: the
// one at which it happens or, behind a calculation, the last one before it." "The list of trades
// and the order actions show this time." The day's last bar opens at 15:30. The market closes at
// 16:00, and an hour from the bar's opening ends at 16:30. The hours, the dates and the prices are
// made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

// On Monday, 7 January 2030, in UTC.
constexpr Stamp at(int clock, int seconds = 0) {
    const Stamp minutes = native_calendar::native_civil_days(2030, 1, 7) * 1440 + clock / 100 * 60 + clock % 100;
    return (minutes * 60 + seconds) * 1000;
}

struct Print {
    Stamp time;
    double price;
};

// The script buys on its second bar. If it trades on the close, it sells on the third one.
class Script final : public source::PineStrategyHost {
public:
    Script(bool on_close, double units) : on_close_(on_close), units_(units) {
        source::PineStrategyConfig config;
        config.initial_capital = 1015;
        config.margin_long = 50;
        config.process_orders_on_close = on_close;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
        set_syminfo_metadata("qty_step", 1);
    }

private:
    void on_source_bar(const Bar&) override {
        ++bars_;
        if (bars_ == 2) strategy_entry("A", true, none, none, units_);
        if (bars_ == 3 && on_close_) strategy_close("A");
    }

    const bool on_close_;
    const double units_;
    int bars_ = 0;
};

// The run knows the bars that open at these times. Then it gets trades, up to the close.
bool check(const char* name, Script& script, const std::vector<Stamp>& known, const std::vector<Print>& live,
           double units, const Print& in, const Print& out) {
    std::vector<Bar> history;
    for (const Stamp open : known) history.push_back({100, 100, 100, 100, 1, open});
    bool taken = script.stream_begin(history.data(), static_cast<int>(history.size()), "60", "60");
    std::uint64_t number = 0;
    for (const auto& [time, price] : live) taken = taken && script.stream_push_tick({time, ++number, price, 1});
    taken = taken && script.stream_advance_time(at(1600));
    if (!taken || script.trade_count() != 1 || script.stream_order_actions_len() != 2) {
        std::cerr << "NOT COMPARED " << name << ": expected one closed trade and two order actions, got "
                  << script.trade_count() << " and " << script.stream_order_actions_len() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    const auto trade = script.get_trade(0);
    const auto bought = script.stream_order_action_at(0), sold = script.stream_order_action_at(1);
    if (trade.qty == units && trade.entry_price == in.price && trade.exit_price == out.price
        && trade.entry_time == in.time && trade.exit_time == out.time && bought.is_entry && !sold.is_entry
        && bought.timestamp_ms == in.time && sold.timestamp_ms == out.time) return true;
    const auto clock = [](Stamp time) { return static_cast<double>(time - at(0)) / 3'600'000; };
    std::cerr << "FAIL " << name << ": expected " << units << " in at " << in.price << ", hour " << clock(in.time)
              << ", and out at " << out.price << ", hour " << clock(out.time) << "; got " << trade.qty << " in at "
              << trade.entry_price << ", hour " << clock(trade.entry_time) << ", and out at " << trade.exit_price
              << ", hour " << clock(trade.exit_time) << ", with the actions at " << clock(bought.timestamp_ms)
              << " and " << clock(sold.timestamp_ms) << '\n';
    return false;
}
}  // namespace

int main() {
    Script closes(true, 1);
    bool ok = check("in and out on the close", closes, {at(1330)},
                    {{at(1430, 5), 101}, {at(1512), 102}, {at(1530, 2), 103}, {at(1559, 58), 104}},
                    1, {at(1512), 102}, {at(1559, 58), 104});
    // At 90 the 20 units need 900 against 1015 - 200 = 815, so four are sold. The call waits for
    // the end of the bar, which has this one trade.
    Script called(false, 20);
    ok &= check("a margin call at the end of a bar", called, {at(1230), at(1330)},
                {{at(1430, 5), 100}, {at(1530, 2), 90}}, 4, {at(1430, 5), 100}, {at(1530, 2), 90});
    return ok ? 0 : 1;
}

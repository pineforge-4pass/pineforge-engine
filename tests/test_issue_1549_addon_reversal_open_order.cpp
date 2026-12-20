// An add-on entry, closes and a reversal sent on one bar, all filling at the
// next open.
//
// A position of 1 is held. On one bar the script calls, in this order: an
// add-on entry of 2 on the held side, strategy.close of the held entry and of
// the add-on id, then an entry of 2 on the other side. At that open the close
// of the held entry fills first and closes the held lot under the close's id;
// the close of the add-on id finds no lot. Then the long-side entry fills,
// then the short-side entry, each sized in call order (the reversal carries
// the position left after the add-on and the close).
//   - Held short: the zero-length lot is LONG 2, entry = the reversal, exit =
//     the add-on; the position is long 2 after that open.
//   - Held long: the zero-length lot is LONG 2, entry = the add-on, exit = the
//     reversal; the position is short 2 after that open.
// Source: TradingView, measured 2026-12-09, for these rows (held 1, add-on 2,
// reversal 2); the shape is the one of the reference rows of #1549.
//
// The bars are invented: every bar opens, closes and fills at 100.
// Fixed quantity, pyramiding 3, margin 100, no commission, no slippage.

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kStep = 900000LL;

std::int64_t at(int bar) { return kStart + bar * kStep; }

struct Scenario {
    const char* name;
    bool held_long;
    const char* held_id;
    const char* addon_id;
    const char* reversal_id;
    const char* lot_entry_id;  // the zero-length LONG 2 lot
    const char* lot_exit_id;
    double end_position;
};

class AddOnClosesReversal final : public source::PineStrategyHost {
public:
    explicit AddOnClosesReversal(const Scenario& s) : s_(s) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 3;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry(s_.held_id, s_.held_long, kNaN, kNaN, 1.0);
        if (bar == 2) {
            strategy_entry(s_.addon_id, s_.held_long, kNaN, kNaN, 2.0);
            strategy_close(s_.held_id);
            strategy_close(s_.addon_id);
            strategy_entry(s_.reversal_id, !s_.held_long, kNaN, kNaN, 2.0);
        }
        if (bar == 3) position_after_open = live_position_size();
    }

    double position_after_open = kNaN;

private:
    const Scenario& s_;
};

bool held_lot_closed_by_its_close(const Scenario& s, const Trade& trade) {
    return trade.entry_id == s.held_id
        && trade.exit_id == std::string("Close entry(s) order ") + s.held_id
        && trade.is_long == s.held_long && std::abs(trade.qty - 1.0) < 1e-9
        && trade.exit_time == at(3);
}

bool zero_length_long_lot(const Scenario& s, const Trade& trade) {
    return trade.entry_id == s.lot_entry_id && trade.exit_id == s.lot_exit_id && trade.is_long
        && std::abs(trade.qty - 2.0) < 1e-9
        && trade.entry_time == at(3) && trade.exit_time == at(3)
        && trade.entry_price == 100.0 && trade.exit_price == 100.0;
}

bool run(const Scenario& s) {
    std::vector<pineforge::Bar> bars;
    for (int bar = 0; bar < 6; ++bar) {
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, at(bar)});
    }
    AddOnClosesReversal host(s);
    host.run(bars.data(), static_cast<int>(bars.size()));

    bool held_lot = false;
    bool long_lot = false;
    for (int index = 0; index < host.trade_count(); ++index) {
        const pineforge::Trade trade = host.get_trade(index);
        held_lot = held_lot || held_lot_closed_by_its_close(s, trade);
        long_lot = long_lot || zero_length_long_lot(s, trade);
    }
    const bool position = std::abs(host.position_after_open - s.end_position) < 1e-9;
    const bool passed = host.last_error().empty() && held_lot && long_lot && position;
    if (!passed) {
        std::printf("FAIL %s: held lot closed by its close=%d, zero-length long lot %s -> %s=%d, "
                    "position after the open=%.8f (expected %.8f), error='%s'\n",
                    s.name, held_lot ? 1 : 0, s.lot_entry_id, s.lot_exit_id, long_lot ? 1 : 0,
                    host.position_after_open, s.end_position, host.last_error().c_str());
        for (int index = 0; index < host.trade_count(); ++index) {
            const pineforge::Trade trade = host.get_trade(index);
            std::printf("  %s %s %.8f -> %s %lld/%lld\n", trade.entry_id.c_str(),
                        trade.is_long ? "long" : "short", trade.qty, trade.exit_id.c_str(),
                        static_cast<long long>(trade.entry_time),
                        static_cast<long long>(trade.exit_time));
        }
    }
    return passed;
}

} // namespace

int main() {
    const Scenario scenarios[] = {
        {"held_short", false, "S1", "S2", "L", "L", "S2", 2.0},
        {"held_long", true, "L1", "L2", "S", "L2", "S", -2.0},
    };
    int failed = 0;
    for (const auto& s : scenarios) {
        if (!run(s)) ++failed;
    }
    if (failed != 0) return 1;
    std::printf("test_issue_1549_addon_reversal_open_order: passed\n");
    return 0;
}

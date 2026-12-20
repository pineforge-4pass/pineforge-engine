// #1222: one interior cycle of the four TradingView call sequences.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kBarMs = 900000LL;
constexpr int kCycle = 16;

enum class Shape { FourCalls, FourCallsMirror, SameBar, NextBar, EntryOnly };

struct ExpectedTrade {
    bool is_long;
    const char* exit_id;
    int entry_phase;
    int exit_phase;
};

struct Row {
    const char* name;
    Shape shape;
    bool pooc;
    int side_at_phase_7;
    std::vector<ExpectedTrade> trades;
    double qty_percent = 100.0;
    double commission_percent = 0.01;
    int pyramiding = 0;

    bool starts_long() const { return shape != Shape::FourCalls; }
    bool four_calls() const { return shape == Shape::FourCalls || shape == Shape::FourCallsMirror; }
};

class Strategy final : public source::PineStrategyHost {
public:
    explicit Strategy(const Row& row) : row_(row) {
        source::PineStrategyConfig cfg;
        cfg.process_orders_on_close = row.pooc;
        cfg.calc_on_order_fills = false;
        cfg.initial_capital = 10000000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        cfg.default_qty_value = row.qty_percent;
        cfg.pyramiding = row.pyramiding;
        cfg.commission_type = static_cast<int>(CommissionType::PERCENT);
        cfg.commission_value = row.commission_percent;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 0.01);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 2 * kCycle) final = live_position_size();
        if (i < kCycle || i >= 2 * kCycle) return;
        const int p = i % kCycle;
        if (p == 6) before = live_position_size();
        if (p == 7) {
            after = live_position_size();
            lots_after = physical_position().lot_count;
        }
        const bool four = row_.four_calls();
        const bool first_is_long = row_.starts_long();

        if (p == 1 && live_position_size() == 0.0) {
            enter(first_is_long);
        } else if (four && p == 6) {
            strategy_close(first_is_long ? "LONG" : "SHORT", first_is_long ? "L out" : "S out",
                           kNaN, kNaN, false, 1U);
            enter(!first_is_long);
            strategy_close(first_is_long ? "SHORT" : "LONG", first_is_long ? "S out" : "L out",
                           kNaN, kNaN, false, 2U);
            enter(first_is_long);
        } else if (four && p == 11) {
            strategy_close_all();
        } else if (!four) {
            if (p == 6) {
                if (row_.shape != Shape::EntryOnly)
                    strategy_close("LONG", "L out", kNaN, kNaN, false, 3U);
                if (row_.shape != Shape::NextBar) enter(false);
            } else if (p == 7 && row_.shape == Shape::NextBar) {
                enter(false);
            } else if (p == 11) {
                if (row_.shape != Shape::EntryOnly)
                    strategy_close("SHORT", "S out", kNaN, kNaN, false, 4U);
                if (row_.shape != Shape::NextBar) enter(true);
            } else if (p == 12 && row_.shape == Shape::NextBar) {
                enter(true);
            } else if (p == 15) {
                strategy_close_all();
            }
        }
    }

    double before = kNaN;
    double after = kNaN;
    double final = kNaN;
    std::size_t lots_after = 0;

private:
    void enter(bool is_long) {
        strategy_entry(is_long ? "LONG" : "SHORT", is_long, kNaN, kNaN, kNaN,
                       is_long ? "L in" : "S in");
    }

    const Row& row_;
};

constexpr std::int64_t at_phase(int p) {
    return kStart + (kCycle + p) * kBarMs;
}

int side(double units) { return (units > 0.0) - (units < 0.0); }

int run_row(const Row& row) {
    std::vector<Bar> bars;
    const double four_call_price = row.starts_long() ? 1000.07 : 999.93;
    // The last bar is p16 of the first cycle. There is no next p1.
    for (int i = 0; i <= 2 * kCycle; ++i) {
        const double price = row.four_calls() && i >= kCycle + 6 ? four_call_price : 1000.0;
        bars.push_back({price, price, price, price, 1000.0, kStart + i * kBarMs});
    }
    Strategy strategy(row);
    strategy.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const int before_side = row.starts_long() ? 1 : -1;
    if (!strategy.last_error().empty() || !std::isfinite(strategy.before)
        || side(strategy.before) != before_side || !std::isfinite(strategy.after)
        || !std::isfinite(strategy.final)) {
        std::cerr << "NOT COMPARED " << row.name << ": error='" << strategy.last_error()
                  << "' before=" << strategy.before << " expected side=" << before_side
                  << " after=" << strategy.after << " expected side=" << row.side_at_phase_7
                  << " final=" << strategy.final << " expected=0\n";
        return 2;
    }

    const bool compare_reversal = row.four_calls() && row.pooc;
    std::vector<Trade> signal_trades;
    bool p6_same_bar_exit = false;
    for (std::size_t i = 0; i < strategy.closed_trade_count(); ++i) {
        const Trade got = strategy.get_trade(static_cast<int>(i));
        p6_same_bar_exit |= compare_reversal && got.entry_time == at_phase(6)
            && got.exit_time == got.entry_time;
        // A slice is part of its entry, regardless of how this price path
        // differs from the longer TradingView run.
        if (got.close_cause != execution::CloseCause::Liquidation)
            signal_trades.push_back(got);
    }

    bool aligned = signal_trades.size() == row.trades.size();
    if (!aligned) {
        std::cerr << "NOT COMPARED " << row.name << ": signal trades="
                  << signal_trades.size() << " expected=" << row.trades.size() << '\n';
    } else {
        for (std::size_t i = 0; i < row.trades.size(); ++i) {
            const auto& got = signal_trades[i];
            const auto& want = row.trades[i];
            const bool same = got.is_long == want.is_long
                && got.entry_id == (want.is_long ? "LONG" : "SHORT")
                && got.exit_id == want.exit_id && got.entry_time == at_phase(want.entry_phase)
                && got.exit_time == at_phase(want.exit_phase) && !got.open_at_end;
            if (!same) {
                std::cerr << "FAIL " << row.name << " trade " << i << ": "
                          << got.entry_id << " -> " << got.exit_id
                          << " at " << got.entry_time << " -> " << got.exit_time
                          << "; expected " << (want.is_long ? "LONG" : "SHORT")
                          << " -> " << want.exit_id << " at " << at_phase(want.entry_phase)
                          << " -> " << at_phase(want.exit_phase) << '\n';
                aligned = false;
            }
        }
    }

    const bool ok = aligned && side(strategy.after) == row.side_at_phase_7 && strategy.final == 0.0
        && (!compare_reversal || (strategy.lots_after == 1U && !p6_same_bar_exit));
    std::cout << (ok ? "PASS " : "FAIL ") << row.name
              << ": p7 side=" << side(strategy.after) << " expected=" << row.side_at_phase_7
              << "; final=" << strategy.final << " expected=0";
    if (compare_reversal) {
        std::cout << "; p7 lots=" << strategy.lots_after << " expected=1"
                  << "; p6 same-bar exit=" << p6_same_bar_exit << " expected=0";
    }
    std::cout << '\n';
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Row rows[] = {
        // TradingView: short p1 to p6 = 5 bars; long p6 to p11 = 5 bars.
        // Of the four p6 calls, S out and L in fill (2); L out and the
        // second S in give 0 fills. One long at p7; two signal trades.
        {"4call-on", Shape::FourCalls, true, 1,
         // strategy.close("SHORT"), then strategy.close_all.
         {{false, "Close entry(s) order SHORT", 1, 6}, {true, "Close position order", 6, 11}}},
        {"4call-on-pyr1", Shape::FourCalls, true, 1,
         // strategy.close("SHORT"), then strategy.close_all.
         {{false, "Close entry(s) order SHORT", 1, 6}, {true, "Close position order", 6, 11}}, 100.0, 0.01, 1},
        // TradingView: long p6-1=5 bars and short p11-6=5 bars, so 2 signal trades.
        // L out and S in give 2 p6 fills; S out and the second L in give 0.
        // The one short is held at p7 and closes at p11.
        {"4call-mirror-on", Shape::FourCallsMirror, true, -1,
         // strategy.close("LONG"), then strategy.close_all.
         {{true, "Close entry(s) order LONG", 1, 6}, {false, "Close position order", 6, 11}}},
        // TradingView at 50% equity with no commission: short p6-1=5 bars
        // and long p11-6=5 bars, so 2 signal trades. S out and L in give 2 p6
        // fills; L out and the second S in give 0. The one long closes at p11.
        {"4call-q50-on", Shape::FourCalls, true, 1,
         // strategy.close("SHORT"), then strategy.close_all.
         {{false, "Close entry(s) order SHORT", 1, 6}, {true, "Close position order", 6, 11}}, 50.0, 0.0},
        // p6-1=5 long, p11-6=5 short, p15-11=4 long: 3 signal trades, short at p7.
        {"sb-on", Shape::SameBar, true, -1,
         // strategy.close("LONG"), strategy.close("SHORT"), then strategy.close_all.
         {{true, "Close entry(s) order LONG", 1, 6}, {false, "Close entry(s) order SHORT", 6, 11},
          {true, "Close position order", 11, 15}}},
        // p6-1=5 long, p11-7=4 short, p15-12=3 long: 3 signal trades, flat at p7.
        {"nb-on", Shape::NextBar, true, 0,
         // strategy.close("LONG"), strategy.close("SHORT"), then strategy.close_all.
         {{true, "Close entry(s) order LONG", 1, 6}, {false, "Close entry(s) order SHORT", 7, 11},
          {true, "Close position order", 12, 15}}},
        // p6-1=5 long, p11-6=5 short, p15-11=4 long: 3 signal trades, short at p7.
        // The opposite entry supplies each reversal's exit.
        {"eo-on", Shape::EntryOnly, true, -1,
         // strategy.close_all closed the final long.
         {{true, "SHORT", 1, 6}, {false, "LONG", 6, 11}, {true, "Close position order", 11, 15}}},
        // Next opens: p7-2=5 long, p12-7=5 short, p16-12=4 long: 3, short at p7.
        {"sb-off", Shape::SameBar, false, -1,
         // strategy.close("LONG"), strategy.close("SHORT"), then strategy.close_all.
         {{true, "Close entry(s) order LONG", 2, 7}, {false, "Close entry(s) order SHORT", 7, 12},
          {true, "Close position order", 12, 16}}},
        // Next opens: p7-2=5 long, p12-8=4 short, p16-13=3 long: 3, flat at p7.
        {"nb-off", Shape::NextBar, false, 0,
         // strategy.close("LONG"), strategy.close("SHORT"), then strategy.close_all.
         {{true, "Close entry(s) order LONG", 2, 7}, {false, "Close entry(s) order SHORT", 8, 12},
          {true, "Close position order", 13, 16}}},
        // Next opens: p7-2=5 long, p12-7=5 short, p16-12=4 long: 3, short at p7.
        // The opposite entry still supplies each reversal's exit.
        {"eo-off", Shape::EntryOnly, false, -1,
         // strategy.close_all closed the final long.
         {{true, "SHORT", 2, 7}, {false, "LONG", 7, 12}, {true, "Close position order", 12, 16}}},
        // Next opens: p7-2=5 short, p12-7=5 long. Two signal trades, long at p7.
        {"4call-off", Shape::FourCalls, false, 1,
         // strategy.close("SHORT"), then strategy.close_all.
         {{false, "Close entry(s) order SHORT", 2, 7}, {true, "Close position order", 7, 12}}},
    };
    int status = 0;
    for (const auto& row : rows) {
        const int rc = run_row(row);
        if (rc > status) status = rc;
    }
    return status;
}

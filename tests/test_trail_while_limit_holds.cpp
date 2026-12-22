// SPDX-License-Identifier: Apache-2.0
// While a risk limit holds, strategy.exit is kept but makes no order. Its trail goes on
// like any other: the path halts at the tick of its start, and there a price counts on
// its tick, a half on the tick above. The rule is recorded on TradingView with a start a
// quarter of a tick below a tick: called again after the limit, the exit sells if the
// highest price was at that tick or half a tick short of it, and does not if it stayed a
// whole tick short. It is the same for an exit asleep because a market order took the
// units of its lot. An older lot of the same call can have used the halt before it left:
// test_trail_start_after_limit.cpp has that.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t four_hours = 4 * 60 * 60'000LL;
constexpr std::int64_t first_bar = 20'000LL * 6 * four_hours; // six bars make a day

constexpr double trail_distance = 5; // how far the stop follows the best price, in ticks

enum class ExitState { Kept, Working, Asleep };

struct Row {
    const char* name;
    ExitState exit;
    double start;            // of the trail, in ticks
    double high;             // the highest price after the exit is called, in ticks
    int sold;                // the bar of the sale, 0 if the lot is held to the end
    double price;            // of the sale, in ticks
    double ticks_a_unit = 1; // 10 for a tick of 0.1
};

constexpr Row rows[] = {
    // The limit holds on bars 1 to 5. Called again on bar 6, the first of the next day, a
    // trail that has started has its stop at 107, above the market, and sells at the next open.
    {"limit, high at the tick above the start", ExitState::Kept, 111.75, 112, 7, 100},
    // expectation corrected: held -> sold on bar 7 at 100, because the high counts on its tick,
    // 112. Recorded on TradingView with other prices for a lot that is alone, as here. The lot is
    // held where an older lot of the same call has used the halt at the start and left, which
    // test_trail_start_after_limit.cpp has.
    {"limit, high half a tick below that tick", ExitState::Kept, 111.75, 111.5, 7, 100},
    {"limit, high a tick below that tick", ExitState::Kept, 111.75, 111, 0, none},
    // Derived: a start on a tick. 112 * 0.1 is one bit above the start and the high of 11.2.
    {"limit, start on a tick, high at it", ExitState::Kept, 112, 112, 7, 100},
    {"limit, start on a tick, high a tick short", ExitState::Kept, 112, 111, 0, none},
    {"limit, start on a tick of 0.1, high at it", ExitState::Kept, 112, 112, 7, 100, 10},
    // The same prices without a limit. By the tick, 111.5 is at the start. The stop at 107
    // trades on the way down.
    {"no limit, high at the start", ExitState::Working, 112, 112, 3, 107},
    {"no limit, high half a tick short", ExitState::Working, 112, 111.5, 3, 107},
    {"no limit, high a tick short", ExitState::Working, 112, 111, 0, none},
    // Asleep, the exit has no order on bar 3, but its trail starts there by the tick.
    {"no limit, asleep, high half a tick short", ExitState::Asleep, 112, 111.5, 7, 100},
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        configure_pine_strategy(config);
        set_syminfo_mintick(price(1));
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        if (row.exit == ExitState::Kept) set_pine_risk_max_intraday_filled_orders(1);
    }

    double price(double ticks) const { return ticks / row_.ticks_a_unit; }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_order("first", true, 1);
            strategy_order("late", true, 1, price(95));
        }
        // With the limit, its own order has sold this lot already.
        if (bar == 1) strategy_close("first");
        if (bar == 2 || bar == 6)
            strategy_exit("trail", "late", none, none, none, trail_distance, price(row_.start));
        // The market sale takes the lot's units, so the exit goes to sleep. The far
        // price replaces the sale, but it doesn't wake the exit.
        if (bar == 2 && row_.exit == ExitState::Asleep) {
            strategy_order("far", false, 1);
            strategy_order("far", false, 1, price(200));
        }
    }

private:
    const Row& row_;
};

bool check(const Row& row) {
    Book book(row);
    constexpr int count = 9;
    Bar bars[count];
    const double flat = book.price(100);
    for (int i = 0; i < count; ++i)
        bars[i] = {flat, flat, flat, flat, 1, first_bar + i * four_hours};
    bars[2].low = book.price(94); // the waiting order buys at 95
    bars[3].open = book.price(107); // nearer to the high, which comes before the low of 100
    bars[3].high = book.price(row.high);

    book.run(bars, count, "240", "240");
    const bool ran = !book.last_run_status() && book.last_error().empty()
        && book.script_bars_processed() == count;
    const auto first = ran && book.trade_count() ? book.get_trade(0) : Trade{};
    if (!ran || first.entry_id != "first"
        || first.exit_bar_index != (row.exit == ExitState::Kept ? 1 : 2)) {
        std::cerr << "NOT COMPARED " << row.name << ": status " << book.last_run_status()
                  << ", error '" << book.last_error() << "', bars "
                  << book.script_bars_processed() << '/' << count << ", first trade '"
                  << first.entry_id << "' closed on " << first.exit_bar_index << '\n';
        return false;
    }
    const bool sold = row.sold != 0;
    if (book.trade_count() != (sold ? 2 : 1) || book.live_position_size() != (sold ? 0 : 1)) {
        std::cerr << "FAIL " << row.name << ": expected the lot " << (sold ? "sold" : "held")
                  << ", got " << book.trade_count() << " trades and "
                  << book.live_position_size() << " held\n";
        return false;
    }
    if (!sold) return true;
    const auto got = book.get_trade(1);
    if (got.entry_id == "late" && got.exit_id == "trail" && got.entry_bar_index == 2
        && got.entry_price == book.price(95) && got.exit_bar_index == row.sold
        && got.exit_price == book.price(row.price)) return true;
    std::cerr << "FAIL " << row.name << ": expected late 2@" << book.price(95) << " -> trail "
              << row.sold << '@' << book.price(row.price) << ", got " << got.entry_id << ' '
              << got.entry_bar_index << '@' << got.entry_price << " -> " << got.exit_id << ' '
              << got.exit_bar_index << '@' << got.exit_price << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        try {
            if (!check(row)) ok = false;
        } catch (const std::exception& error) {
            std::cerr << "NOT COMPARED " << row.name << ": " << error.what() << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}

// A short sends its stop once. One margin call buys back a unit. The
// remaining two close through the stop or an admitted closing transaction.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <variant>

namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kStop = 110;
constexpr double kTrailPoints = 500;
constexpr double kCapital = 301;
constexpr double kUnits = 3;
constexpr double kCallPrice = 102;
constexpr double kGapOpen = 112;
constexpr std::int64_t kBarMs = 900'000;

enum class Turn { None, AtOpen, AtClose };

struct ExitRow {
    const char* name;
    Turn turn;
};

const ExitRow kRows[] = {
    // #1518, TradingView: one call at the open, then the stop. Expected green on the base.
    {"margin_call_then_gap", Turn::None},
    // #1518, TradingView: the refused turn at that open leaves the stop active. Expected green on the base.
    {"margin_call_and_refused_turn", Turn::AtOpen},
    // Derived on invented bars. After the call, equity is 301 - 2 + 2 = 301.
    // At 200% margin the three-unit opening needs 3 * 99 * 2 = 594.
    // expectation corrected: whole refusal -> close only, because money is short at submit.
    {"intrabar_call_then_refused_close_turn", Turn::AtClose},
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const ExitRow& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.pyramiding = 1;
        // The higher margin prices the opening out at the close.
        config.margin_long = row.turn == Turn::AtClose ? 200.0 : 100.0;
        config.margin_short = 100.0;
        config.process_orders_on_close = row.turn == Turn::AtClose;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry("S", false);
            strategy_exit("X", "S", kNaN, kStop, kTrailPoints);
        }
        if (index == 1 && row_.turn != Turn::None) {
            trades_before_turn = trade_count();
            units_before_turn = signed_position_size();
            strategy_entry("L", true);
        }
        if (index == 3) position_on_gap_bar = signed_position_size();
    }

    double position_on_gap_bar = kNaN;
    int trades_before_turn = -1;
    double units_before_turn = kNaN;

private:
    const ExitRow& row_;
};

int check_row(const ExitRow& row) {
    const bool at_close = row.turn == Turn::AtClose;
    const Bar bars[] = {
        {100, 100, 100, 100, 1.0, kBarMs},
        {100, at_close ? kCallPrice : 100, 99, 99, 1.0, 2 * kBarMs},
        {kCallPrice, kCallPrice, 99, 99, 1.0, 3 * kBarMs},
        {kGapOpen, kGapOpen, 111, 111, 1.0, 4 * kBarMs},
        {111, 111, 111, 111, 1.0, 5 * kBarMs},
    };
    Host host(row);
    if (at_close) host.fixture_retain_all_events();
    host.run(bars, 5, "15", "15");
    if (!host.last_error().empty() || std::isnan(host.position_on_gap_bar)) {
        std::fprintf(stderr, "ROW %s NOT COMPARED: expected no error and a position on the gap "
                     "bar; got error '%s', position %g\n", row.name,
                     host.last_error().c_str(), host.position_on_gap_bar);
        return 1;
    }

    if (at_close) {
        int closes = 0;
        for (const auto& event : host.native_events(0)) {
            if (!event.command) continue;
            const auto* accepted = std::get_if<native_order::AcceptedEvent>(&*event.command);
            if (!accepted || accepted->request().label != "L") continue;
            const auto* amount = std::get_if<native_order::Transact>(&accepted->request().intent);
            if (amount && amount->signed_units == kUnits - 1) ++closes;
        }
        if (host.trades_before_turn != 1 || host.units_before_turn != -(kUnits - 1)) {
            std::fprintf(stderr, "ROW %s NOT COMPARED: expected one trade and -2 units before "
                         "the turn; got %d and %g\n",
                         row.name, host.trades_before_turn, host.units_before_turn);
            return 1;
        }
        if (closes != 1) {
            std::fprintf(stderr, "ROW %s FAIL: accepted two-unit closes %d/1\n", row.name, closes);
            return 1;
        }
    }

    const int call_bar = at_close ? 1 : 2;
    const int exit_bar = at_close ? 1 : 3;
    const char* exit_id = at_close ? "L" : "X";
    const double exit_price = at_close ? bars[1].close : kGapOpen;
    const int trades = host.trade_count();
    if (trades == 2) {
        const Trade call = host.get_trade(0), exit = host.get_trade(1);
        if (!call.is_long && call.entry_id == "S" && call.exit_comment == "Margin call"
            && call.exit_bar_index == call_bar && call.qty == 1 && call.exit_price == kCallPrice
            && !exit.is_long && exit.entry_id == "S" && exit.exit_id == exit_id && exit.exit_from_bracket == !at_close
            && exit.exit_bar_index == exit_bar && exit.qty == kUnits - 1 && exit.exit_price == exit_price
            && host.position_on_gap_bar == 0) {
            std::printf("ROW %s PASS\n", row.name);
            return 0;
        }
    } else {
        std::fprintf(stderr, "ROW %s NOT COMPARED: expected two closed trades, got %d\n",
                     row.name, trades);
        return 1;
    }
    std::fprintf(stderr, "ROW %s FAIL: expected one unit called at %g on bar %d, "
                 "then %s closing two at %g on bar %d; trades=%d, position=%g (expected 0)\n",
                 row.name, kCallPrice, call_bar, exit_id, exit_price, exit_bar, trades, host.position_on_gap_bar);
    for (int i = 0; i < trades; ++i) {
        const Trade trade = host.get_trade(i);
        std::fprintf(stderr, "  trade %d: qty %g bar %d price %.4f id '%s' comment '%s'\n", i,
                     trade.qty, trade.exit_bar_index, trade.exit_price, trade.exit_id.c_str(),
                     trade.exit_comment.c_str());
    }
    return 1;
}

}  // namespace

int main() {
    int failed = 0;
    for (const ExitRow& row : kRows) failed += check_row(row);
    return failed == 0 ? 0 : 1;
}

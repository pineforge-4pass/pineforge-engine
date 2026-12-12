#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double stop = 64;
constexpr std::int64_t day = 86'400'000;

enum class Size { DefaultCash, ExplicitCash, Fixed };
enum class Call { Resting, Replace, Marketable, AtClose, Capped };
struct Row {
    const char* name;
    Size size;
    double cash, close, last_open, sold, fill_price;
    Call call = Call::Resting;
};
constexpr Row rows[]{
    // TradingView, 2026-12-11: one unit at the stop closes both longs on a touch.
    {"one unit at the stop", Size::DefaultCash, 91, 72, 72, 2, stop},
    // TradingView, 2026-12-11: zero units at the stop leave the second long on a touch.
    {"below one unit at the stop", Size::DefaultCash, 43, 72, 72, 1, stop},
    // TradingView, 2026-12-11: the lower open could buy a unit but the stop could not.
    {"gap below the stop", Size::DefaultCash, 43, 72, 38, 1, 38},
    // TradingView, 2026-12-11: the stop can buy a unit even though the close cannot.
    {"below one unit at the close", Size::DefaultCash, 69, 83, 83, 2, stop},
    // Derived from the rule (a cash-sized stop reversal is sized at the call at its stop price).
    {"explicit cash, one unit", Size::ExplicitCash, 91, 72, 72, 2, stop},
    // Derived from the rule (a cash-sized stop reversal is sized at the call at its stop price).
    {"explicit cash, zero units", Size::ExplicitCash, 43, 72, 72, 1, stop},
    // Control: one fixed unit closes both longs on a touch.
    {"fixed control", Size::Fixed, 91, 72, 72, 2, stop},
    // Derived from the rule (a replacement sizes the stop against the long at the new call).
    {"replacement before the add", Size::DefaultCash, 91, 72, 72, 2, stop, Call::Replace},
    // Derived from the rule (a money-sized stop entry is sized at its call: at its stop level, or at the signal close when the stop is marketable at the call).
    {"marketable at the call", Size::DefaultCash, 57, 53, 26, 2, 26, Call::Marketable},
    // Control: the same marketable stop can fill on the signal close.
    {"marketable at the close fill", Size::DefaultCash, 57, 53, 26, 2, 53, Call::AtClose},
    // A position cap cuts the opening at the call. The later add cannot increase the sale.
    {"capped cash before the add", Size::ExplicitCash, 271, 72, 72, 3, stop, Call::Capped},
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 8192;
        config.default_qty_type = static_cast<int>(
            row.size == Size::ExplicitCash ? QtyType::FIXED : QtyType::CASH);
        config.default_qty_value = row.size == Size::ExplicitCash ? 1 : row.cash;
        config.pyramiding = 2;
        config.process_orders_on_close = row.call == Call::AtClose;
        config.slippage = 0;
        config.commission_value = 0;
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (row_.call == Call::Capped) set_pine_risk_max_position_size(2);
        switch (pine_bar_index()) {
        case 0:
            if (row_.call == Call::Replace) strategy_entry("S", false, omitted, stop / 2);
            strategy_entry("L1", true, omitted, omitted, 1);
            break;
        case 1:
            at_call = live_position_size();
            if (row_.size == Size::DefaultCash)
                strategy_entry("S", false, omitted, stop);
            else if (row_.size == Size::ExplicitCash)
                strategy_entry("S", false, omitted, stop, row_.cash, "", "", 0,
                               static_cast<int>(QtyType::CASH));
            else
                strategy_entry("S", false, omitted, stop, 1);
            if (row_.call != Call::Marketable && row_.call != Call::AtClose)
                strategy_entry("L2", true, omitted, omitted, 1);
            break;
        case 2:
            before_touch = live_position_size();
            if (row_.call == Call::Capped)
                probe_rc = probe_fill_qty(0, stop, &would_open, &close_only, &partition);
            break;
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.request().label != "S") return;
        ++fills;
        sold = std::abs(e.closed_units) + std::abs(e.opened_units);
        fill_bar = e.interval_index();
        fill_price = e.resolved_price;
    }

    using source::PineStrategyHost::closed_trade_exit_id;
    using BacktestEngine::open_trade_entry_id;
    double at_call = omitted, before_touch = omitted;
    int fills = 0, fill_bar = -1;
    double sold = omitted, fill_price = omitted;
    int probe_rc = -1, close_only = -1, partition = -1;
    double would_open = omitted;
private:
    const Row& row_;
};

bool check(const Row& row) {
    const double c = row.close, o = row.last_open, low = std::min(o, stop) - 2;
    const bool add = row.call != Call::Marketable && row.call != Call::AtClose;
    const int fill_bar = add ? 3 : row.call == Call::AtClose ? 1 : 2;
    const double after_call_open = add ? c : o;
    const Bar bars[]{
        {c, c, c, c, 1, 4 * day},
        {c, c, c, c, 1, 5 * day},
        {after_call_open, after_call_open, after_call_open, after_call_open, 1, 6 * day},
        {o, o + 2, low, low + 1, 1, 7 * day},
    };
    Book book(row);
    book.run(bars, 4, "D", "D");
    const int closed = book.trade_count();
    const int held = add ? 2 : 1;
    const int expected_closed = std::min(held, static_cast<int>(row.sold));
    const double position = book.live_position_size(), expected_position = held - row.sold;
    std::printf("%s expected: sold=%g bar=%d price=%g position=%g closed=%d [L1>S:1%s]\n",
                row.name, row.sold, fill_bar, row.fill_price, expected_position, expected_closed,
                expected_closed == 2 ? ", L2>S:1" : "");
    std::printf("%s actual:   sold=%g bar=%d price=%g position=%g closed=%d [",
                row.name, book.sold, book.fill_bar, book.fill_price, position, closed);
    bool trades_match = closed == expected_closed;
    for (int i = 0; i < closed; ++i) {
        const auto trade = book.get_trade(i);
        const auto exit = book.closed_trade_exit_id(i);
        std::printf("%s%s>%s:%g", i ? ", " : "", trade.entry_id.c_str(), exit.c_str(), trade.qty);
        trades_match &= trade.is_long && trade.qty == 1 && trade.entry_id == (i == 0 ? "L1" : "L2")
            && exit == "S" && trade.exit_bar_index == fill_bar && trade.exit_price == row.fill_price;
    }
    std::printf("]\n");
    if (book.last_run_status() != 0 || !book.last_error().empty() || book.script_bars_processed() != 4
        || book.at_call != 1 || (add && book.before_touch != held) || book.fills != 1) {
        std::printf("NOT COMPARED %s: status=%d/0 error='%s'/'' bars=%lld/4 held=%g/1 "
                    "before fill=%g/%d stop fills=%d/1\n", row.name, book.last_run_status(),
                    book.last_error().c_str(), static_cast<long long>(book.script_bars_processed()),
                    book.at_call, add ? book.before_touch : book.at_call, held, book.fills);
        return false;
    }
    if (closed != expected_closed)
        std::printf("NOT COMPARED %s: trade list lengths differ: actual=%d expected=%d\n",
                    row.name, closed, expected_closed);
    if (row.call == Call::Capped)
        std::printf("%s pending: status=%d/0 opening=%g/1 close_only=%d/0\n",
                    row.name, book.probe_rc, book.would_open, book.close_only);
    const bool pending_match = row.call != Call::Capped ||
        (book.probe_rc == 0 && book.would_open == 1 && book.close_only == 0);
    const bool match = pending_match && book.sold == row.sold && book.fill_bar == fill_bar
        && book.fill_price == row.fill_price && position == expected_position && trades_match
        && (expected_position == 0 || book.open_trade_entry_id(0) == (expected_position > 0 ? "L2" : "S"));
    std::printf("%s %s\n", match ? "PASS" : "FAIL", row.name);
    return match;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t at(int bar) { return (bar + 1) * 900000LL; }

class StopTurn final : public source::PineStrategyHost {
public:
    explicit StopTurn(bool start_long) : start_long_(start_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 3;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_entry("A", start_long_, kNaN, kNaN, 1.0);
            strategy_exit("X", "A", kNaN, start_long_ ? 69.0 : 77.0);
            strategy_entry("B", !start_long_, kNaN, start_long_ ? 65.0 : 81.0, 1.0);
        }
        if (bar == 1) after_entry = signed_position_size();
        if (bar == 2) after_exit = signed_position_size();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label != "B") return;
        ++turn_fills;
        turn_bar = event.interval_index();
        turn_price = event.resolved_price;
        turn_units = std::abs(event.opened_units);
    }

    double after_entry = kNaN, after_exit = kNaN;
    int turn_fills = 0, turn_bar = -1;
    double turn_price = kNaN, turn_units = kNaN;

private:
    bool start_long_;
};

int failures = 0;

void expect(const char* name, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", name, field, actual, expected);
    ++failures;
}

void check(const char* name, bool start_long) {
    // Each successive range reaches just one new order on either side.
    const Bar bars[] = {
        {74, 75, 73, 74, 1, at(0)},
        {73, 74, 72, 73, 1, at(1)},
        {73, 78, 68, 73, 1, at(2)},
        {73, 82, 64, 73, 1, at(3)},
    };
    StopTurn book(start_long);
    book.run(bars, 4, "15", "15");
    if (!book.last_error().empty() || book.trade_count() != 1 || book.turn_fills != 1) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', closed trades %d "
                     "expected 1, B fills %d expected 1\n",
                     name, book.last_error().c_str(), book.trade_count(), book.turn_fills);
        ++failures;
        return;
    }

    const int before = failures;
    const Trade trade = book.get_trade(0);
    // recorded: an opposite stop entry called after a market entry in the same calculation trades its own units plus the units that entry held at the call, even when the entry's exit closed it first
    expect(name, "A opened", trade.entry_id == "A", true);
    expect(name, "A side", trade.is_long, start_long);
    expect(name, "A bar", trade.entry_bar_index, 1);
    expect(name, "A open price", trade.entry_price, 73.0);
    expect(name, "position after A", book.after_entry, start_long ? 1.0 : -1.0);
    expect(name, "X closed A", trade.exit_id == "X", true);
    expect(name, "X units", trade.qty, 1.0);
    expect(name, "X bar", trade.exit_bar_index, 2);
    expect(name, "X price", trade.exit_price, start_long ? 69.0 : 77.0);
    expect(name, "position after X", book.after_exit, 0.0);
    expect(name, "B bar", book.turn_bar, 3);
    expect(name, "B price", book.turn_price, start_long ? 65.0 : 81.0);
    expect(name, "B units", book.turn_units, 2.0);
    expect(name, "position after B", book.live_position_size(), start_long ? -2.0 : 2.0);
    std::fprintf(stderr, "%s: %s\n", name, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    check("long then sell stop", true);
    check("short then buy stop", false);
    return failures == 0 ? 0 : 1;
}

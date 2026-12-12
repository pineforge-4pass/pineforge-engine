#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <variant>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t at(int bar) { return (bar + 1) * 900000LL; }

class ExitBook final : public source::PineStrategyHost {
public:
    ExitBook(double capital, bool withdraw) : withdraw_(withdraw) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = 50.0;
        config.pyramiding = 1;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "XEX:ABQ1!");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("S", false, kNaN, kNaN, 10.0);
        if (bar == 1) strategy_exit("X", "S", kNaN, 118.0, kNaN, kNaN, kNaN, 100.0, {}, 6.0);
        if (bar == 2) {
            strategy_entry("T", true, kNaN, kNaN, 1.0);
            if (withdraw_) strategy_cancel("T");
        }
        if (bar == 3) {
            after_crossing = signed_position_size();
            if (after_crossing < 0.0) strategy_close_all();
        }
    }

    double after_crossing = kNaN;

private:
    bool withdraw_;
};

int failures = 0;

void expect(const char* name, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", name, field, actual, expected);
    ++failures;
}

void check(const char* name, double capital, bool withdraw, double expected_position) {
    const Bar bars[] = {
        {100, 101, 99, 100, 1, at(0)},
        {100, 101, 99, 100, 1, at(1)},
        {100, 108, 99, 100, 1, at(2)},
        {100, 133, 98, 101, 1, at(3)},
        {101, 102, 100, 101, 1, at(4)},
    };
    ExitBook book(capital, withdraw);
    book.run(bars, 5, "15", "15");
    if (!book.last_error().empty() || book.trade_count() == 0) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', trades %d expected at least 1\n",
                     name, book.last_error().c_str(), book.trade_count());
        ++failures;
        return;
    }
    const int before = failures;
    int exits = 0, turns = 0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.exit_id == "X") {
            ++exits;
            expect(name, "stop closed the short", trade.entry_id == "S", true);
            expect(name, "stop units", trade.qty, 6.0);
            expect(name, "stop price", trade.exit_price, 118.0);
            expect(name, "stop bar", trade.exit_bar_index, 3);
        }
        if (!withdraw && trade.entry_id == "S" && trade.exit_id == "T") {
            ++turns;
            expect(name, "short units closed by turn", trade.qty, 10.0);
            expect(name, "turn bar", trade.exit_bar_index, 3);
            expect(name, "turn at open", trade.exit_price, 100.0);
        }
    }
    expect(name, "stop fills", exits, withdraw ? 1 : 0);
    if (!withdraw) expect(name, "turn closes the short", turns, 1);
    expect(name, "position after bar 3", book.after_crossing, expected_position);
    std::fprintf(stderr, "%s: %s\n", name, failures == before ? "PASS" : "FAIL");
}

class RefusedTurn final : public source::PineStrategyHost {
public:
    explicit RefusedTurn(double stop) : stop_(stop) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = 100.0;
        config.margin_short = 50.0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "XEX:ABQ1!");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("S", false, kNaN, kNaN, 10.0);
        if (bar == 1) strategy_exit("X", "S", kNaN, stop_);
        // The new long needs 10 * 100 at submission and 10 * 101 at the open.
        if (bar == 2) strategy_entry("T", true);
        if (bar == 3) after_refusal = signed_position_size();
    }

    double after_refusal = kNaN;

private:
    double stop_;
};

void check_refusal(const char* name, double stop, double high, double later_high, int exit_bar) {
    const Bar bars[] = {
        {100, 101, 99, 100, 1, at(0)},
        {100, 101, 99, 100, 1, at(1)},
        {100, 101, 99, 100, 1, at(2)},
        {101, 102, 100, 101, 1, at(3)},
        {101, high, 100, 101, 1, at(4)},
        {101, later_high, 100, 101, 1, at(5)},
    };
    RefusedTurn book(stop);
    book.run(bars, 6, "15", "15");
    std::uint64_t turn = 0;
    bool refused = false;
    for (const auto& event : book.native_events(0)) {
        if (!event.command) continue;
        if (const auto* accepted = std::get_if<native_order::AcceptedEvent>(&*event.command)) {
            if (accepted->request().label == "T") turn = accepted->handle().incarnation;
        }
        if (const auto* rejection = std::get_if<native_order::MatchRejectedEvent>(&*event.command)) {
            if (turn && rejection->handle().incarnation == turn
                && rejection->cursor.point.interval_index == 3
                && rejection->cursor.point.path_phase == NativePathPhase::Open
                && rejection->reason == native_order::MatchRejectReason::HostPrecommit)
                refused = true;
        }
    }
    if (!book.last_error().empty() || !refused || book.after_refusal != -10.0) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', turn accepted %d expected 1, "
                     "refused at open %d expected 1, position %.17g expected -10\n",
                     name, book.last_error().c_str(), turn != 0, refused, book.after_refusal);
        ++failures;
        return;
    }

    const int before = failures;
    int exits = 0;
    double call_price = kNaN;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.entry_id == "S" && trade.exit_comment == "Margin call")
            call_price = trade.exit_price;
        if (trade.exit_id != "X") continue;
        ++exits;
        expect(name, "stop closed the short", trade.entry_id == "S", true);
        expect(name, "stop bar", trade.exit_bar_index, exit_bar);
        expect(name, "stop units", trade.qty, 6.0);
        expect(name, "stop price", trade.exit_price, exit_bar == 4 ? call_price : stop);
    }
    expect(name, "stop fills", exits, exit_bar < 0 ? 0 : 1);
    expect(name, "remaining position", book.live_position_size(), exit_bar < 0 ? -10.0 : 0.0);
    std::fprintf(stderr, "%s: %s\n", name, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    // Measured on TradingView (engine main matched the recording): the stop survives a partial margin call and a withdrawn turn.
    // v7x :35, :85, :116, :126; src/native_order.cpp:8585-8588.
    check("withdrawn after a partial liquidation", 550.0, true, 0.0);
    // Measured on TradingView (engine main matched the recording): withdrawing the turn leaves the held side's stop working.
    // v7x :35, :78, :85, :139; src/native_order.cpp:8585-8588.
    check("withdrawn with ample funds", 100000.0, true, -4.0);
    // Derived, not measured: the turn closes the short at the open before the stop level is reached.
    // v7x :85-86, :207, :227-228.
    check("filled at the next open", 100000.0, false, 1.0);

    // Measured shape, synthetic values: v7x :214, :227; src/source/pine_adapter.cpp:2380-2391.
    // Measured on TradingView (engine main matched the recording): a refused turn leaves the stop dormant.
    check_refusal("touch after refusal", 130, 131, 131, -1);
    // Measured shape, synthetic values: v7x :116, :227; src/source/pine_adapter.cpp:2956-2965.
    // Measured on TradingView (engine main matched the recording): a margin call revives the stop before its level is reached.
    check_refusal("touch after revival", 142, 138, 143, 5);
    // Measured shape, synthetic values: v7x :116, :227; src/source/pine_adapter.cpp:2977-3012.
    // Measured on TradingView (engine main matched the recording): a stop already crossed closes the rest at the call's price.
    check_refusal("past the stop at revival", 130, 138, 143, 4);
    return failures == 0 ? 0 : 1;
}

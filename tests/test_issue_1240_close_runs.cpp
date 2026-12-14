#include "l4c_native_route_guard.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_order.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

class CoofBase : public pineforge::source::L4cFixtureHost {
public:
    explicit CoofBase(bool buy = true) : buy_(buy) {
        fixture_configuration().calc_on_order_fills = true;
        fixture_configuration().initial_capital = 100'000.0;
        fixture_default_qty_type_slot() = QtyType::FIXED;
        fixture_configuration().default_qty_value = 1.0;
        fixture_configuration().pyramiding = 10;
        fixture_configuration().slippage = 0;
        fixture_configuration().commission_value = 0.0;
    }

    double signed_size() const { return live_position_size(); }
    int open_lot_count() const { return static_cast<int>(pyramid_entries_.size()); }
    std::vector<double> open_lot_prices() const {
        std::vector<double> out;
        for (const auto& lot : pyramid_entries_) out.push_back(lot.price);
        return out;
    }
    std::vector<std::string> open_lot_ids() const {
        std::vector<std::string> out;
        for (const auto& lot : pyramid_entries_) out.push_back(lot.entry_id);
        return out;
    }
    bool coof_enabled() const { return fixture_configuration().calc_on_order_fills; }

protected:
    const bool buy_;
    // Reflect the long fixture's levels about its opening price.
    double price(double level) const { return buy_ ? level : 200 - level; }
};

// The rules named below were recorded on TradingView. These prices and bars are the test's own.
void run_close_path(CoofBase& strategy) {
    const Bar bars[] = {
        {100, 102, 99, 100, 1000,   900'000},
        {100, 112, 96, 100, 1000, 1'800'000}, // 100 -> 96 -> 112 -> 100
        {120, 122, 119, 120, 1000, 2'700'000},
    };
    strategy.run(bars, 3);
    CHECK(strategy.last_error().empty());
}

enum class FillSequence {
    Open, SecondExtreme, OneReturn, TwoReturns, ImmediateExitAtClose, ReenterOnReturn, ExitOnReturn
};
using PathFill = std::pair<NativePathPhase, double>;

class CloseRunOrders final : public CoofBase {
public:
    explicit CloseRunOrders(FillSequence sequence, bool buy = true)
        : CoofBase(buy), sequence_(sequence) {}

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            if (sequence_ == FillSequence::ExitOnReturn) {
                strategy_entry("At extreme", buy_, kNaN, price(112));
                return;
            }
            strategy_entry("Open", buy_);
            if (sequence_ == FillSequence::Open || sequence_ == FillSequence::ReenterOnReturn) return;
            if (sequence_ == FillSequence::SecondExtreme) {
                strategy_order("Resting stop", buy_, 1, kNaN, price(112));
                return;
            }
            if (sequence_ == FillSequence::ImmediateExitAtClose) {
                strategy_order("AtClose", buy_, 1, price(100), price(110));
                return;
            }
            strategy_order("Rise", buy_, 1, kNaN, price(108));
            // The stop must arm before the limit can fill on the return.
            strategy_order("Return", buy_, 1, price(106), price(110));
            if (sequence_ == FillSequence::TwoReturns)
                strategy_order("Last", buy_, 1, price(104), price(110));
        } else if (bar_index_ == 1) {
            ++runs;
            // What a script can read: the position or the closed trades differ from its last calculation.
            const bool sees_fill = signed_size() != seen_size_ || trade_count() != seen_trades_;
            seen_size_ = signed_size();
            seen_trades_ = trade_count();
            if (!sees_fill) strategy_order("Close run", buy_, 1);
            else if (sequence_ == FillSequence::ReenterOnReturn) {
                if (runs == 1) strategy_exit("At extreme", "Open", price(112), kNaN);
                if (runs == 2) strategy_entry("Return", buy_, price(106));
            } else if (sequence_ == FillSequence::ExitOnReturn && runs == 1) {
                strategy_exit("Return", "At extreme", kNaN, price(106));
            } else if (sequence_ == FillSequence::ImmediateExitAtClose && seen_size_ == (buy_ ? 2 : -2)) {
                strategy_close("", "Immediate exit", kNaN, kNaN, /*immediately=*/true);
            }
        }
    }

    int runs = 0;
    // A calculation of its own, with no new fill to see, sent its order.
    bool close_order_filled = false;
    std::vector<PathFill> fills;
    // Price of each fill of the immediate close on the same bar.
    std::vector<double> immediate_exits;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 1) {
            if (event.request().comment == "Immediate exit")
                immediate_exits.push_back(event.resolved_price);
            else
                fills.emplace_back(context.coordinate.path_phase, event.resolved_price);
        }
        if (context.coordinate.interval_index == 2 && event.request().label == "Close run")
            close_order_filled = true;
    }

    FillSequence sequence_;
    double seen_size_ = 0;
    int seen_trades_ = 0;
};

void check_path_fills(CloseRunOrders& strategy, const std::vector<PathFill>& fills) {
    run_close_path(strategy);
    CHECK(strategy.fills == fills);
}

void test_one_open_fill_keeps_close_run() {
    CloseRunOrders strategy(FillSequence::Open);
    check_path_fills(strategy, {{NativePathPhase::Open, 100}});
    CHECK(strategy.runs == 2);
    CHECK(strategy.close_order_filled);
}

void test_last_fill_at_second_extreme_keeps_close_run() {
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::SecondExtreme);
    check_path_fills(strategy, {{Phase::Open, 100}, {Phase::High, 112}});
    CHECK(strategy.runs == 3);
    CHECK(strategy.close_order_filled);
}

void test_third_fill_on_return_supplies_close_run() {
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::OneReturn);
    check_path_fills(strategy, {{Phase::Open, 100}, {Phase::High, 108}, {Phase::Close, 106}});
    // Recorded on TradingView 2026-12-13 (long): a market order fills at the open, a stop on the
    // way to an extreme, then a carried stop-limit on the way to the close. The script calculates after
    // the open, where the stop's stretch ends and at the close. The stop-limit adds no calculation.
    CHECK(strategy.runs == 3);
    CHECK(!strategy.close_order_filled);
}

void test_fourth_fill_on_return_supplies_close_run() {
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::TwoReturns);
    check_path_fills(strategy, {{Phase::Open, 100}, {Phase::High, 108},
                                {Phase::Close, 106}, {Phase::Close, 104}});
    // Recorded with the same orders: a second stop-limit on the way to the close adds none either.
    CHECK(strategy.runs == 3);
    CHECK(!strategy.close_order_filled);
}

void test_immediate_exit_at_close_fill_supplies_close_run() {
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::ImmediateExitAtClose);
    check_path_fills(strategy, {{Phase::Open, 100}, {Phase::Close, 100}});
    // Recorded on TradingView 2026-12-13 (long): a carried order that fills exactly at the close
    // has no calculation of its own, the bar's closing calculation sees it. An immediate close sent there
    // fills at that close, and no calculation follows it on the bar.
    CHECK(strategy.immediate_exits == std::vector<double>{100});
    CHECK(strategy.runs == 2);
    CHECK(!strategy.close_order_filled);
}

class CloseRunBracket final : public CoofBase {
public:
    explicit CloseRunBracket(bool buy = true) : CoofBase(buy) {}

    void on_source_bar(const Bar&) override {
        if (counter_bar_ != bar_index_) {
            counter_bar_ = bar_index_;
            counter_ = 0;
        }
        ++counter_;
        if (bar_index_ == 2 && counter_ == 1) {
            prior_slots = history_.size();
            if (prior_slots) prior_runs = history_[0];
        }
        if (history_advances_new_bar()) history_.push(counter_);
        else history_.update(counter_);
        if (bar_index_ == 0) {
            strategy_entry(entry_id(), buy_);
            strategy_order("Return", buy_, 1, price(106), price(110));
        } else if (bar_index_ == 1) {
            runs = counter_;
            if (position_side_ != PositionSide::FLAT)
                strategy_exit("Exit", entry_id(), price(120), price(80), kNaN, kNaN, kNaN, 100,
                              std::to_string(counter_));
        }
    }

    int runs = 0, prior_runs = 0;
    std::size_t prior_slots = 0;

private:
    const char* entry_id() const { return buy_ ? "Long" : "Short"; }

    // The varip counter survives every fill; chart history rolls back between runs.
    int counter_bar_ = -1, counter_ = 0;
    Series<int> history_{8}, checkpoint_{8};
    void snapshot_script_state() override { checkpoint_ = history_; }
    void restore_script_state() override { history_ = checkpoint_; }
    void commit_script_state() override { checkpoint_ = history_; }
};

void test_carried_bracket_keeps_last_fill_count() {
    CloseRunBracket strategy;
    run_close_path(strategy);
    // Recorded on TradingView 2026-12-13 (long): one calculation after the fill at the open and
    // the closing one, none for a carried order that fills on the way to the close. The recorded script
    // wrote the same kind of count into its exit comments.
    CHECK(strategy.runs == 2);
    CHECK(strategy.prior_slots == 2);
    CHECK(strategy.prior_runs == 2);
    CHECK(strategy.trade_count() == 1);
    if (strategy.trade_count() == 1) {
        const auto& trade = strategy.get_trade(0);
        CHECK(trade.entry_id == "Long" && trade.entry_bar_index == 1);
        CHECK(trade.exit_id == "Exit" && trade.exit_bar_index == 2);
        CHECK(trade.exit_price == 120);
        CHECK(trade.exit_comment == "2");
    }
}

void run_short_close_path(CoofBase& strategy) {
    const Bar bars[] = {
        {100, 101, 98, 100, 1000,   900'000},
        {100, 104, 88, 100, 1000, 1'800'000}, // 100 -> 104 -> 88 -> 100
        { 80,  81, 78,  80, 1000, 2'700'000},
    };
    strategy.run(bars, 3);
    CHECK(strategy.last_error().empty());
}

void check_short_path_fills(CloseRunOrders& strategy, const std::vector<PathFill>& fills) {
    run_short_close_path(strategy);
    CHECK(strategy.fills == fills);
}

void test_short_open_fill_keeps_close_run() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    CloseRunOrders strategy(FillSequence::Open, false);
    check_short_path_fills(strategy, {{NativePathPhase::Open, 100}});
    CHECK(strategy.runs == 2);
    CHECK(strategy.close_order_filled);
}

void test_short_last_fill_at_second_extreme_keeps_close_run() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::SecondExtreme, false);
    check_short_path_fills(strategy, {{Phase::Open, 100}, {Phase::Low, 88}});
    CHECK(strategy.runs == 3);
    CHECK(strategy.close_order_filled);
}

void test_short_limit_entry_on_return_supplies_close_run() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::ReenterOnReturn, false);
    check_short_path_fills(strategy, {{Phase::Open, 100}, {Phase::Low, 88}, {Phase::Close, 94}});
    CHECK(strategy.runs == 3);
    CHECK(!strategy.close_order_filled);
}

void test_short_stop_exit_on_return_supplies_close_run() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::ExitOnReturn, false);
    check_short_path_fills(strategy, {{Phase::Low, 88}, {Phase::Close, 94}});
    CHECK(strategy.runs == 2);
    CHECK(!strategy.close_order_filled);
}

void test_short_prior_bar_stop_limit_supplies_close_run() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::OneReturn, false);
    check_short_path_fills(strategy, {{Phase::Open, 100}, {Phase::Low, 92}, {Phase::Close, 94}});
    CHECK(strategy.runs == 3);
    CHECK(!strategy.close_order_filled);
}

void test_short_prior_bar_stop_limits_supply_close_run() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::TwoReturns, false);
    check_short_path_fills(strategy, {{Phase::Open, 100}, {Phase::Low, 92},
                                      {Phase::Close, 94}, {Phase::Close, 96}});
    CHECK(strategy.runs == 3);
    CHECK(!strategy.close_order_filled);
}

void test_short_carried_bracket_keeps_last_fill_count() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    CloseRunBracket strategy(false);
    run_short_close_path(strategy);
    CHECK(strategy.runs == 2);
    CHECK(strategy.prior_slots == 2);
    CHECK(strategy.prior_runs == 2);
    CHECK(strategy.trade_count() == 1);
    if (strategy.trade_count() == 1) {
        const auto& trade = strategy.get_trade(0);
        CHECK(trade.entry_id == "Short" && trade.entry_bar_index == 1);
        CHECK(trade.exit_id == "Exit" && trade.exit_bar_index == 2);
        CHECK(trade.exit_price == 80);
        CHECK(trade.exit_comment == "2");
    }
}

void test_short_immediate_exit_at_close_fill() {
    // Derived from recorded rules 1 and 24 (side-independent); short reading pending.
    using Phase = NativePathPhase;
    CloseRunOrders strategy(FillSequence::ImmediateExitAtClose, false);
    check_short_path_fills(strategy, {{Phase::Open, 100}, {Phase::Close, 100}});
    CHECK(strategy.immediate_exits == std::vector<double>{100});
    CHECK(strategy.runs == 2);
    CHECK(!strategy.close_order_filled);
}

}  // namespace

int main() {
    test_one_open_fill_keeps_close_run();
    test_last_fill_at_second_extreme_keeps_close_run();
    test_third_fill_on_return_supplies_close_run();
    test_fourth_fill_on_return_supplies_close_run();
    test_carried_bracket_keeps_last_fill_count();
    test_immediate_exit_at_close_fill_supplies_close_run();

    test_short_open_fill_keeps_close_run();
    test_short_last_fill_at_second_extreme_keeps_close_run();
    test_short_limit_entry_on_return_supplies_close_run();
    test_short_stop_exit_on_return_supplies_close_run();
    test_short_prior_bar_stop_limit_supplies_close_run();
    test_short_prior_bar_stop_limits_supply_close_run();
    test_short_carried_bracket_keeps_last_fill_count();
    test_short_immediate_exit_at_close_fill();

    if (tests_failed == 0) {
        std::printf("test_issue_1240_close_runs PASSED (%d checks)\n", tests_passed);
        return 0;
    }
    std::printf("test_issue_1240_close_runs FAILED (%d failed, %d passed)\n",
                tests_failed, tests_passed);
    return 1;
}

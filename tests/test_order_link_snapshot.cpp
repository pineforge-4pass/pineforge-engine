// SPDX-License-Identifier: Apache-2.0
#include "../src/source/order_link_run.hpp"
#include "../src/native_execution_consumer.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

namespace pineforge::source {
struct OrderLinkTest {
    static auto save(const OrderLink& link) { return link.snapshot(); }
    static void restore(OrderLink& link, OrderLink::Snapshot saved) {
        link.restore(std::move(saved));
    }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

template<class A, class B>
void compare(const char* field, const A& actual, const B& expected, const char* result = "FAIL") {
    if (actual == expected) return;
    std::cerr << result << ' ' << field << ": got " << actual << ", expected " << expected << '\n';
    throw std::runtime_error(field);
}

auto report_fields(const Trade& t) {
    return std::tie(t.entry_id, t.exit_id, t.entry_comment, t.exit_comment, t.entry_incarnation,
                    t.entry_time, t.exit_time, t.entry_bar_index, t.exit_bar_index, t.is_long,
                    t.entry_price, t.exit_price, t.qty, t.pnl, t.pnl_pct, t.cumulative_pnl,
                    t.max_runup, t.max_drawdown, t.commission, t.entry_commission, t.exit_commission,
                    t.exit_from_bracket, t.close_cause, t.exit_intent, t.open_at_end, t.closes_before_entry);
}

struct Script final : source::PineStrategyHost {
    using PineStrategyHost::link_;

    Script() {
        source::PineStrategyConfig config{};
        config.pyramiding = 2;
        configure_pine_strategy(config);
        syminfo_.mintick = syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital;
        reset_run_state();
        link_.begin();
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            link_.most_fills_per_day(20); // Include the running fill count in the broker hash.
            strategy_entry("first", true, none, none, 6);
            break;
        case 1: strategy_entry("second", true, none, none, 8); break;
        case 2: strategy_close("first", "trim", 2); break;
        case 3: strategy_close("first"); break;
        case 4: strategy_exit("guard", "second", 80, none); break;
        case 5:
            // Withdrawing the bracket restores the projected book while the
            // first close still waits. The second close opens a short lot.
            strategy_close("second", {}, none, none, false, 1);
            strategy_cancel("guard");
            strategy_close("second", {}, none, none, false, 2);
            break;
        case 6: strategy_order("sibling", false, 3); break;
        case 7:
            strategy_order("pull", false, 1, 60);
            strategy_order("keep", false, 2, 62);
            break;
        case 8:
            strategy_cancel("pull");
            strategy_close(open_trade_entry_id(0), {}, none, none, false, 3);
            break;
        }
    }

    void step(double price) {
        bar_index_ = ++source_bar_index_;
        current_bar_ = {price, price, price, price, 1, 86'400'000LL + bar_index_ * 60'000LL};
        link_.bar({price, price, price, price, current_bar_.timestamp, bar_index_, 0},
                  [&](const source::OrderLink::Piece&, bool) {
                      on_source_bar(current_bar_);
                      ++source_callback_count_;
                  });
        update_equity_extremes();
    }

    void prefix() {
        for (double price : {48, 49, 50, 51, 47, 50, 50, 49}) step(price);
    }

    void finish() {
        step(64); // Both limits would trade here if the cancellation missed.
        link_.end();
        NativeExecutionConsumer::bound(*this).append_open_position_report_rows(
            *this, current_bar_.close, current_bar_.timestamp, bar_index_, 1);
    }

    auto check_reference() const {
        // Require a split opening and a real reversal with distinct working
        // and displayed names, so an empty or ordinary book cannot pass.
        compare("split first entry", trade_count() >= 2 && closed_trade(0).qty > 0
                && closed_trade(0).entry_incarnation == closed_trade(1).entry_incarnation
                && closed_trade(0).exit_time < closed_trade(1).exit_time, true, "NOT COMPARED");
        // rules :87,109. expectation corrected: target name -> working id
        // for the blank comment while open. The closed row names the target.
        const std::string displayed = "Close entry(s) order second";
        compare("reversal and sibling", open_trade_size(0) < 0 && open_trade_size(1) < 0
                && open_trade_entry_id(0) != displayed, true, "NOT COMPARED");
        compare("reversal key", open_trade_entry_id(0), "Close entry(s) order strategy.close_1");
        compare("reversal comment", open_trade_entry_comment(0), open_trade_entry_id(0));
        compare("cancel target and peer", waiting("pull") && waiting("keep"), true, "NOT COMPARED");
        return std::make_pair(pyramid_entries_.front().entry_incarnation, displayed);
    }

    bool waiting(const std::string& id) const {
        for (const auto& order : source_pending_view()) if (order.id == id) return true;
        return false;
    }

    void continue_run() {
        step(48);
        compare("target removed, peer retained", !waiting("pull") && waiting("keep"), true, "NOT COMPARED");
    }

    void match(const Script& reference) const {
        compare("bar", pine_bar_index(), reference.pine_bar_index());
        compare("timestamp", current_bar_.timestamp, reference.current_bar_.timestamp);
        compare("closed trades", trade_count(), reference.trade_count(), "NOT COMPARED");
        for (int i = 0; i < trade_count(); ++i) {
            compare("closed entry", closed_trade_entry_id(i), reference.closed_trade_entry_id(i));
            compare("closed exit", closed_trade_exit_id(i), reference.closed_trade_exit_id(i));
            compare("entry time", closed_trade_entry_time(i), reference.closed_trade_entry_time(i));
            compare("exit time", closed_trade_exit_time(i), reference.closed_trade_exit_time(i));
        }
        compare("lots", pyramid_entries_.size(), reference.pyramid_entries_.size(), "NOT COMPARED");
        for (int i = 0; i < static_cast<int>(pyramid_entries_.size()); ++i) {
            compare("open key", open_trade_entry_id(i), reference.open_trade_entry_id(i));
            compare("open name", open_trade_entry_comment(i), reference.open_trade_entry_comment(i));
            compare("open units", open_trade_size(i), reference.open_trade_size(i));
        }
        const auto& actual = source_pending_view();
        const auto& expected = reference.source_pending_view();
        compare("pending orders", actual.size(), expected.size(), "NOT COMPARED");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            compare("pending id", actual[i].id, expected[i].id);
            // Both explicit limits were sent at 49 on bar 7. The next
            // bar's mark of 48 must not replace the surviving order's mark.
            if (actual[i].id == "pull" || actual[i].id == "keep")
                compare("restored sizing price", actual[i].default_stop_sizing_price, 49.0);
        }
        compare("report rows", report_trade_count(), reference.report_trade_count(), "NOT COMPARED");
        for (int i = 0; i < report_trade_count(); ++i) {
            const auto row = get_report_trade(i), want = reference.get_report_trade(i);
            if (report_fields(row) != report_fields(want)) {
                std::cerr << "FAIL report row " << i << ": " << row.entry_id << " -> " << row.exit_id
                          << ", expected " << want.entry_id << " -> " << want.exit_id << '\n';
                throw std::runtime_error("report");
            }
        }
        compare("broker state", broker_state_hash(), reference.broker_state_hash());
    }
};
} // namespace

int main() try {
    Script reference;
    reference.prefix();
    const auto [opening, name] = reference.check_reference();
    const int before = reference.trade_count();
    auto saved = [] {
        Script original;
        original.prefix();
        return source::OrderLinkTest::save(original.link_);
    }();
    Script fresh;
    source::OrderLinkTest::restore(fresh.link_, std::move(saved));
    fresh.match(reference);
    reference.continue_run();
    fresh.continue_run();
    fresh.match(reference);
    reference.finish();
    compare("named close filled", reference.trade_count(), before + 1, "NOT COMPARED");
    compare("named opening", reference.get_trade(before).entry_incarnation, opening, "NOT COMPARED");
    compare("reversal name", reference.get_trade(before).entry_id, name, "NOT COMPARED");
    compare("open report rows", reference.report_trade_count() > reference.trade_count(), true, "NOT COMPARED");
    fresh.finish();
    fresh.match(reference);
    return 0;
} catch (const std::exception& error) {
    std::cerr << "order link snapshot: " << error.what() << '\n';
    return 1;
}

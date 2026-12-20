// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;
using source::OrderLink;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

OrderLink::Exit exit_for(const std::string& id, const char* parent) {
    OrderLink::Exit x{};
    x.id = id;
    x.from_entry = parent;
    x.percent = 100;
    x.qty = x.limit = x.stop = x.profit = x.loss = none;
    x.trail_price = x.trail_points = x.trail_offset = none;
    return x;
}

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    explicit Strategy(bool any = false, bool recalc = false) {
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 100'000;
        config_.pyramiding = 2;
        config_.close_entries_rule_any = any;
        config_.calc_on_order_fills = recalc;
        reset_run_state();
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    using PineStrategyHost::signed_position_size;

    void bar(int i, double high = 100, double low = 100,
             const OrderLink::Calculate& script = [](const OrderLink::Piece&, bool) {}) {
        link.bar({100, high, low, 100, 86'400'000LL + i * 60'000LL, i, 0}, script);
    }

    void trades(std::size_t expected) const {
        if (closed_trade_count() != expected) {
            std::cerr << "NOT COMPARED: expected " << expected << " trades, got "
                      << closed_trade_count() << '\n';
            throw std::runtime_error("exit trade count");
        }
    }
};

// test_delayed_exit_cancellation: both stops wait for the same opening.
void delayed_stops(bool cancel) {
    Strategy s;
    s.bar(0, 100, 100, [&](const auto&, bool) {
        s.link.entry("parent", true, none, none, 10, {}, {}, 0);
        auto near = exit_for("near", "parent");
        near.stop = 95;
        near.qty = 2;
        near.group = "near";
        s.link.exit(near);
        auto far = exit_for("far", "parent");
        far.stop = 90;
        far.qty = 3;
        far.group = "far";
        s.link.exit(far);
    });
    s.bar(1, 100, 100, [&](const auto&, bool) {
        // derived, not measured (3, 9, 16): the entry has filled by
        // this close. Both exits now belong to the ten-unit lot.
        assert(s.signed_position_size() == 10);
        if (cancel) s.link.cancel("near");
    });
    s.bar(2, 100, 94);
    // derived, not measured (1, 8, 10, 15): only "near" can be lost.
    assert(s.signed_position_size() == (cancel ? 10 : 8));
    s.bar(3, 100, 89);
    s.link.end();
    s.trades(cancel ? 1 : 2);
    if (!cancel) {
        const auto first = s.closed_trade(0);
        assert(first.exit_id == "near" && first.qty == 2);
        assert(first.exit_bar_index == 2 && first.exit_price == 95);
    }
    const auto last = s.closed_trade(cancel ? 0 : 1);
    assert(last.entry_id == "parent" && last.exit_id == "far" && last.qty == 3);
    assert(last.exit_bar_index == 3 && last.exit_price == 90);
    assert(s.signed_position_size() == (cancel ? 7 : 5));
}

// test_exit_id_scoped_erase_l4c: X names both a pending entry and two
// exit calls. Moving X/A must spare the order X and the waiting X/X.
void shared_id() {
    Strategy s(true);
    s.bar(0, 100, 100, [&](const auto&, bool) {
        s.link.entry("A", true, none, none, 2, {}, {}, 0);
        s.link.entry("X", true, 99, none, 3, {}, {}, 0);
        auto a = exit_for("X", "A");
        a.limit = 105;
        a.comment = "old";
        s.link.exit(a);
        auto x = exit_for("X", "X");
        x.limit = 110;
        x.comment = "sibling";
        s.link.exit(x);
    });
    s.bar(1, 100, 100, [&](const auto&, bool) {
        auto a = exit_for("X", "A");
        a.limit = 112;
        a.comment = "replacement";
        s.link.exit(a);
    });
    // derived, not measured (1, 5, 9, 11): the bid at 99 still opens
    // three; crossing the old 105 cannot close either lot.
    s.bar(2, 106, 98);
    s.trades(0);
    assert(s.signed_position_size() == 5);
    s.bar(3, 111);
    assert(s.signed_position_size() == 2);
    s.bar(4, 113);
    // derived, not measured (9, 11, 15): ANY reports X/X before X/A.
    s.link.end();
    s.trades(2);
    const auto x = s.closed_trade(0);
    const auto a = s.closed_trade(1);
    assert(x.entry_id == "X" && x.entry_price == 99 && x.qty == 3);
    assert(x.exit_id == "X" && x.exit_price == 110 && x.exit_comment == "sibling");
    assert(a.entry_id == "A" && a.entry_price == 100 && a.qty == 2);
    assert(a.exit_id == "X" && a.exit_price == 112 && a.exit_comment == "replacement");
    assert(s.signed_position_size() == 0);
}

// test_retirement_work_scaling: all but one unit have independent targets.
void quiet_tail() {
    constexpr int targets = 32;
    Strategy s;
    s.bar(0, 100, 100, [&](const auto&, bool) {
        s.link.entry("held", true, none, none, targets + 1, {}, {}, 0);
    });
    s.bar(1, 100, 100, [&](const auto&, bool) {
        for (int i = 0; i < targets; ++i) {
            auto x = exit_for("target-" + std::to_string(i), "held");
            x.group = x.id;
            x.qty = 1;
            x.limit = 110;
            x.stop = 90;
            s.link.exit(x);
        }
    });
    s.bar(2, 111);
    // derived, not measured (9, 10, 11, 13, 15): each limit takes one
    // at 110, removing its own stop. At zero costs each earns 110 - 100.
    // A later crossing of every old stop must leave the last unit alone.
    for (int i = 3; i < 24; ++i) {
        s.bar(i, 100, i == 3 ? 89 : 100);
        assert(s.signed_position_size() == 1);
        s.trades(targets);
        assert(s.raw_net_profit_sum() == 10 * targets);
    }
    s.bar(24, 100, 100, [&](const auto&, bool) {
        s.link.close("held", "last", none, 100, false, 1);
    });
    s.bar(25);
    // derived, not measured (3, 7, 13, 15): ties follow call order;
    // the named close adds a single zero-profit trade at the next open.
    s.link.end();
    s.trades(targets + 1);
    for (int i = 0; i < targets; ++i) {
        const auto t = s.closed_trade(i);
        assert(t.entry_id == "held" && t.exit_id == "target-" + std::to_string(i));
        assert(t.qty == 1 && t.entry_price == 100 && t.exit_price == 110 && t.pnl == 10);
        assert(t.exit_bar_index == 2);
    }
    const auto last = s.closed_trade(targets);
    assert(last.entry_id == "held" && last.qty == 1 && last.exit_comment == "last");
    assert(last.exit_bar_index == 25 && last.exit_price == 100 && last.pnl == 0);
    assert(s.signed_position_size() == 0 && s.raw_net_profit_sum() == 10 * targets);
}

// test_issue858_empty_exit_retention: the tables have no fill calculations.
// Run the same replacement with and without earlier calls on absent entries.
void absent_exits(bool earlier, bool any, bool recalc, bool half) {
    Strategy s(any, recalc);
    bool saw_fill_calculation = false;
    for (int i = 0; i <= 10; ++i) {
        s.bar(i, i == 7 ? 112 : 100, i == 5 ? 98 : 100, [&](const auto&, bool closing) {
            if (!closing) saw_fill_calculation = true;
            if (i < 4 && earlier) {
                auto absent = exit_for("absent", "held");
                absent.limit = 101;
                s.link.exit(absent);
                absent.id = "protect";
                absent.stop = 99;
                s.link.exit(absent);
            }
            if (i == 4) {
                s.link.entry("held", true, 99, none, 2, {}, {}, 0);
                auto original = exit_for("protect", "held");
                original.limit = 140;
                original.stop = 60;
                original.comment = "original";
                s.link.exit(original);
            }
            if (i == 6) {
                auto x = exit_for("protect", "held");
                x.limit = 110;
                x.stop = 90;
                x.comment = "replacement";
                if (half) x.percent = 50;
                else x.qty = 2;
                s.link.exit(x);
            }
            if (i == 9) s.link.close("held", "final", none, 100, false, 1);
        });
    }
    // derived, not measured (1, 9–11, 16): absent calls claim nothing;
    // the 99 bid gets the waiting bracket. Only its new 110 limit trades.
    assert(saw_fill_calculation == recalc);
    s.link.end();
    s.trades(half ? 2 : 1);
    const auto t = s.closed_trade(0);
    assert(t.entry_id == "held" && t.entry_price == 99 && t.entry_bar_index == 5);
    assert(t.exit_id == "protect" && t.exit_comment == "replacement");
    assert(t.exit_price == 110 && t.exit_bar_index == 7 && t.qty == (half ? 1 : 2));
    // derived, not measured (3, 7, 15): only a half plan leaves one
    // unit for the explicit close on the next open.
    if (half) {
        const auto last = s.closed_trade(1);
        assert(last.entry_id == "held" && last.entry_price == 99 && last.qty == 1);
        assert(last.exit_comment == "final" && last.exit_price == 100 && last.exit_bar_index == 10);
    }
    assert(s.signed_position_size() == 0);
}
} // namespace

int main() {
    delayed_stops(false);
    delayed_stops(true);
    shared_id();
    quiet_tail();
    for (bool any : {false, true})
        for (bool recalc : {false, true})
            for (bool half : {false, true})
                for (bool earlier : {false, true})
                    absent_exits(earlier, any, recalc, half);
}

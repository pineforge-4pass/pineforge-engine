// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace pineforge;
using source::OrderLink;
using Piece = OrderLink::Piece;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t day = 86'400'000;

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    Strategy() {
        syminfo_.mintick = syminfo_mintick_ = 0.01;
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 10'000;
        config_.calc_on_every_history_tick = true;
        reset_run_state();
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }
};

bool sale(double high, double limit, double units, std::size_t expected_open) {
    Strategy s;
    s.link.bar({100, 111, 99, 110, day, 0, 1}, [&](const Piece& point, bool closing) {
        if (point.close == 100) {
            s.link.most_loss_per_day(limit, false);
            s.link.entry("carry", true, none, none, units, {}, {}, 0);
        }
        if (!closing) return;
        OrderLink::Exit exit{};
        exit.id = "take";
        exit.from_entry = "carry";
        exit.qty = 1;
        exit.limit = 115;
        exit.percent = exit.stop = exit.profit = exit.loss = none;
        exit.trail_price = exit.trail_points = exit.trail_offset = none;
        s.link.exit(exit);
    });

    // The sale removes 10 of opening profit before the gain of 15 posts.
    // With two units, the one sold earns 5
    // since the open and the other loses 14 at the low: net loss 9.
    s.link.bar({110, high, 96, 108, 2 * day, 1, 2}, [&](const Piece& point, bool) {
        if (units == 1 && point.close == 96)
            s.link.entry("again", true, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    const auto lots = s.native_open_lots(108);
    if (s.closed_trade_count() != 1 || lots.size() != expected_open) {
        std::cerr << "NOT COMPARED high " << high << " cap " << limit << " units " << units
                  << ": expected 1 closed and " << expected_open << " open, got " << s.closed_trade_count()
                  << " and " << lots.size() << '\n';
        return false;
    }
    const auto trade = s.closed_trade(0);
    if (trade.entry_bar_index != 0 || trade.entry_price != 100 || trade.exit_bar_index != 1
        || trade.exit_id != "take" || trade.exit_price != 115 || trade.pnl != 15) {
        std::cerr << "FAIL high " << high << " cap " << limit
                  << ": expected take 100 -> 115, gain 15"
                  << "; got " << trade.exit_id << ' ' << trade.entry_price << " -> "
                  << trade.exit_price << ", gain " << trade.pnl << '\n';
        return false;
    }
    for (const auto& lot : lots) {
        const char* name = units == 1 ? "again" : "carry";
        const double price = units == 1 ? 96 : 100;
        if (lot.entry_label != name || lot.signed_units != 1 || lot.entry_price != price
            || lot.entry_bar_index != (units == 1 ? 1 : 0)) {
            std::cerr << "FAIL high " << high << " cap " << limit << ": expected one " << name
                      << " at " << price << ", got " << lot.signed_units << ' ' << lot.entry_label
                      << " at " << lot.entry_price << '\n';
            return false;
        }
    }
    return true;
}

// The same 10 of opening profit leaves the book, but the sale at 99
// leaves a loss of 11 from the open of 110.
bool flat_after_cut() {
    Strategy s;
    s.link.bar({100, 111, 99, 110, day, 0, 1}, [&](const Piece& point, bool closing) {
        if (point.close == 100) {
            s.link.most_loss_per_day(9.99, false);
            s.link.entry("carry", true, none, none, 1, {}, {}, 0);
        }
        if (closing) s.link.order("cut", false, none, 99, 1, {}, {}, 0);
    });
    s.link.bar({110, 111, 96, 108, 2 * day, 1, 2}, [&](const Piece& point, bool) {
        if (point.close == 96) s.link.entry("again", true, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    if (!s.closed_trade_count() || s.closed_trade(0).exit_id != "cut"
        || s.closed_trade(0).exit_price != 99) {
        std::cerr << "NOT COMPARED: expected cut at 99, got "
                  << (s.closed_trade_count() ? s.closed_trade(0).exit_id : "no trade")
                  << " at " << (s.closed_trade_count() ? s.closed_trade(0).exit_price : none) << '\n';
        return false;
    }
    // Rule 22: the flat loss admits the next entry. That opening
    // meets the loss limit before the price recovers.
    const auto open = s.native_open_lots(108);
    if (s.closed_trade_count() == 2 && open.empty()) {
        const auto retry = s.closed_trade(1);
        if (retry.entry_id == "again" && retry.entry_price == 96
            && retry.close_cause == execution::CloseCause::RiskLimit) return true;
        std::cerr << "FAIL expected loss close of again at entry 96, got "
                  << retry.entry_id << " at " << retry.entry_price << " closed by "
                  << retry.exit_comment << '\n';
        return false;
    }
    std::cerr << "FAIL expected two closed trades and no open lots, got "
              << s.closed_trade_count() << " closed and " << open.size() << " open\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (double high : {115.0, 116.0}) {
        // Rule 22: leaving the book flat cannot spend the loss allowance.
        ok &= sale(high, 9.99, 1, 1);
        ok &= sale(high, 10.01, 1, 1);
    }
    ok &= sale(115, 10.01, 2, 1);
    ok &= flat_after_cut();
    return ok ? 0 : 1;
}

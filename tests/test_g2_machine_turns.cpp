// SPDX-License-Identifier: Apache-2.0
// test_flip_reused_id_closed_row_debit and test_reversal_reused_id_purge_credit.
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

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    Strategy() {
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 100'000;
        config_.pyramiding = 3;
        reset_run_state();
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    using PineStrategyHost::signed_position_size;

    void enter(const std::string& id, int side, double qty) {
        link.entry(id, side > 0, none, none, qty, {}, {}, 0);
    }

    void bracket(const char* id, const std::string& from, int side) {
        OrderLink::Exit x{};
        x.id = id;
        x.from_entry = from;
        x.percent = 100;
        x.qty = x.profit = x.loss = x.trail_price = x.trail_points = x.trail_offset = none;
        x.limit = 100 + side;
        x.stop = 100 - 5 * side;
        link.exit(x);
    }
};

enum class After { Bracket, Fixed, Half, AddHalf, Cap };

void turn(int side, bool plain_order, bool reuse, After after) {
    Strategy s;
    const std::string first = reuse ? "X" : "old";
    for (int i = 0; i < 10; ++i) {
        const OrderLink::ChartBar bar{100, 102, 98, 100, 86'400'000LL + i * 60'000LL, i, 0};
        s.link.bar(bar, [&](const OrderLink::Piece&, bool) {
            if (i == 0) s.enter(first, -side, 10);
            if (i == 2) {
                // If this call survived the turn its limit would immediately
                // be marketable on the opposite side of the reused name.
                s.bracket("old guard", first, -side);
                if (plain_order) s.link.order("X", side > 0, none, none, 40, {}, {}, 0);
                else s.enter("X", side, 30);
            }
            if (i == 4) {
                // derived, not measured (4, 9, 15, 16): both calls trade
                // 40; ten retire the old lot and its guard, thirty open X.
                assert(s.signed_position_size() == side * 30);
                switch (after) {
                case After::Bracket: s.bracket("XB", "X", side); break;
                case After::Fixed: s.link.close("X", "fixed", 12, none, false, 1); break;
                case After::Half: s.link.close("X", "half", none, 50, false, 2); break;
                case After::AddHalf: s.enter("X", side, 6); break;
                case After::Cap: s.enter("A", side, 5); break;
                }
            }
            if (i == 6 && after == After::AddHalf)
                s.link.close("X", "half", none, 50, false, 2);
            if (i == 6 && after == After::Cap) s.enter("B", side, 5);
            if (i == 8 && after == After::Cap) s.enter("C", side, 5);
        });
    }
    s.link.end();

    // derived, not measured (3, 4, 15, 16): one closing row for the
    // turn, then one for the requested cut, if any.
    const auto expected = after == After::Cap ? 1u : 2u;
    if (s.closed_trade_count() != expected) {
        std::cerr << "NOT COMPARED: side=" << side << " order=" << plain_order
                  << " reuse=" << reuse << " case=" << static_cast<int>(after)
                  << " expected " << expected << " trades, got " << s.closed_trade_count() << '\n';
        throw std::runtime_error("turn trade count");
    }
    const auto old = s.closed_trade(0);
    assert(old.entry_id == first && old.is_long == (side < 0) && old.qty == 10);
    assert(old.entry_bar_index == 1 && old.exit_bar_index == 3 && old.exit_price == 100);

    if (after == After::Cap) {
        // derived, not measured (4): X, A and B occupy the three places.
        // C cannot add another five, even if X reused the retired name.
        const auto lots = s.native_open_lots(100);
        if (lots.size() != 3) {
            std::cerr << "NOT COMPARED: expected three open lots, got " << lots.size() << '\n';
            throw std::runtime_error("turn lot count");
        }
        assert(lots[0].entry_label == "X" && lots[0].signed_units == side * 30);
        assert(lots[1].entry_label == "A" && lots[1].signed_units == side * 5);
        assert(lots[2].entry_label == "B" && lots[2].signed_units == side * 5);
        assert(s.signed_position_size() == side * 40);
        return;
    }

    // derived, not measured (7, 9, 10, 15): the bracket takes 30.
    // FIFO cuts 12, 30/2 or (30+6)/2 from the oldest still-open X.
    const bool add = after == After::AddHalf;
    const bool bracket = after == After::Bracket;
    const int held = add ? 36 : 30;
    const int cut = bracket ? 30 : after == After::Fixed ? 12 : held / 2;
    const auto trade = s.closed_trade(1);
    assert(trade.entry_id == "X" && trade.is_long == (side > 0) && trade.qty == cut);
    assert(trade.entry_bar_index == 3 && trade.exit_bar_index == (add ? 7 : 5));
    assert(trade.exit_price == (bracket ? 100 + side : 100));
    if (bracket) assert(trade.exit_id == "XB");
    else assert(trade.exit_comment == (after == After::Fixed ? "fixed" : "half"));
    assert(s.signed_position_size() == side * (held - cut));
}
} // namespace

int main() {
    for (bool reuse : {false, true}) {
        for (auto after : {After::Bracket, After::Fixed, After::Half, After::AddHalf, After::Cap}) {
            turn(-1, false, reuse, after);
            turn(-1, true, reuse, after);
            turn(1, false, reuse, after);
        }
    }
}

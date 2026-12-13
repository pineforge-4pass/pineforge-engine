#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;
using source::OrderLink;
using Piece = OrderLink::Piece;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
const OrderLink::ChartBar high_first{67, 70, 59, 65, 60'000, 0, 0};
const OrderLink::ChartBar low_first{67, 75, 64, 69, 60'000, 0, 0};
const OrderLink::ChartBar next_bar{82, 84, 77, 81, 120'000, 1, 0};

int failures = 0;
const char* side;

template<class Expected, class Actual>
bool check(const char* what, Expected expected, Actual actual) {
    if (actual == expected) return true;
    ++failures;
    std::cerr << side << ' ' << what << ": expected " << expected << ", got " << actual << '\n';
    return false;
}

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    explicit Strategy(bool every_point = true) {
        syminfo_.ticker = "ZED1!";
        syminfo_.tickerid = "XEX:ZED1!";
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        config_.calc_on_every_history_tick = every_point;
        config_.varip_storage = source::PineVaripStorage::OutsideStore;
        initial_capital_ = config_.initial_capital = 10'000;
        reset_run_state();
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    using PineStrategyHost::signed_position_size;

    void enter(int direction, double limit = none) {
        link.entry("lot", direction > 0, limit, none, 1, {}, {}, 0);
    }
};

void calculations(int d) {
    const auto& bar = d > 0 ? high_first : low_first;
    for (bool enabled : {false, true}) {
        Strategy s(enabled);
        std::vector<Piece> seen;
        s.link.bar(bar, [&](const Piece& so_far, bool closing) {
            // TradingView walks the open, nearer extreme, farther extreme and close.
            check("closing calculation", !enabled || seen.size() == 3, closing);
            seen.push_back(so_far);
        });
        s.link.end();

        // Derived from the rule; the old value had no TradingView reading.
        if (!check("NOT COMPARED: calculation count", enabled ? 4u : 1u, seen.size())) continue;
        const Piece expected[]{
            {67, 67, 67, 67},
            d > 0 ? Piece{67, 70, 67, 70} : Piece{67, 67, 64, 64},
            d > 0 ? Piece{67, 70, 59, 59} : Piece{67, 75, 64, 75},
            {bar.open, bar.high, bar.low, bar.close}
        };
        for (std::size_t i = 0; i < seen.size(); ++i) {
            const auto& want = expected[enabled ? i : 3];
            check("open so far", want.open, seen[i].open);
            check("high so far", want.high, seen[i].high);
            check("low so far", want.low, seen[i].low);
            check("close so far", want.close, seen[i].close);
        }
    }
}

void market_at_high(int d) {
    Strategy s;
    int point = 0;
    s.link.bar(high_first, [&](const Piece& bar, bool) {
        ++point;
        // TradingView fills a market entry at the price of the run that sent it.
        if (point == 2) {
            s.enter(d);
            check("before leaving high", 0, s.signed_position_size());
        }
        if (point == 3) {
            check("position after high", d, s.signed_position_size());
            const auto lots = s.native_open_lots(bar.close);
            if (check("NOT COMPARED: entries at high", 1u, lots.size())) {
                check("entry price", high_first.high, lots[0].entry_price);
                check("entry bar", high_first.index, lots[0].entry_bar_index);
            }
        }
    });
    check("NOT COMPARED: market entry calculations", 4, point);
    s.link.end();
}

void close_at_low(int d) {
    Strategy s;
    int point = 0;
    s.link.bar(low_first, [&](const Piece&, bool) {
        ++point;
        if (point == 1) s.enter(d);
        // TradingView fills a close inside a history bar at the sending point.
        if (point == 2) {
            check("position at low", d, s.signed_position_size());
            s.link.close("lot", {}, none, 100, false, 1);
        }
        if (point == 3) {
            check("position after low", 0, s.signed_position_size());
            if (check("NOT COMPARED: closes at low", 1u, s.closed_trade_count())) {
                const auto trade = s.closed_trade(0);
                check("exit price", low_first.low, trade.exit_price);
                check("exit bar", low_first.index, trade.exit_bar_index);
            }
        }
    });
    check("NOT COMPARED: market close calculations", 4, point);
    s.link.end();
}

void closing_order(int d) {
    Strategy s;
    s.link.bar(high_first, [&](const Piece&, bool closing) {
        if (closing) s.enter(d);
    });
    // TradingView fills the closing run's market entry at the next open.
    check("waiting at close", 0, s.signed_position_size());
    int point = 0;
    s.link.bar(next_bar, [&](const Piece& bar, bool) {
        if (++point != 1) return;
        check("next open quote", next_bar.open, bar.close);
        check("position at next open", d, s.signed_position_size());
        const auto lots = s.native_open_lots(bar.close);
        if (check("NOT COMPARED: entries at next open", 1u, lots.size())) {
            check("next open price", next_bar.open, lots[0].entry_price);
            check("next open bar", next_bar.index, lots[0].entry_bar_index);
        }
    });
    check("NOT COMPARED: next bar calculations", 4, point);
    s.link.end();
}

void limit_at_far_extreme(int d) {
    Strategy s;
    const auto& bar = d > 0 ? high_first : low_first;
    const double limit = d > 0 ? bar.low : bar.high;
    int point = 0;
    s.link.bar(bar, [&](const Piece& so_far, bool) {
        ++point;
        if (point == 2) s.enter(d, limit);
        // Derived from the rule; the old value had no TradingView reading.
        if (point == 3) {
            check("position at far extreme", d, s.signed_position_size());
            const auto lots = s.native_open_lots(so_far.close);
            if (check("NOT COMPARED: limit entries", 1u, lots.size())) {
                check("limit price", limit, lots[0].entry_price);
                check("limit bar", bar.index, lots[0].entry_bar_index);
            }
        }
    });
    check("NOT COMPARED: limit calculations", 4, point);
    s.link.end();
}
} // namespace

int main() {
    for (int d : {1, -1}) {
        side = d > 0 ? "long" : "short";
        calculations(d);
        market_at_high(d);
        close_at_low(d);
        closing_order(d);
        limit_at_far_extreme(d);
    }
    return failures ? 1 : 0;
}

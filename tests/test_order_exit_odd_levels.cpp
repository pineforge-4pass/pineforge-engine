// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace pineforge;
using source::OrderLink;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double inf = std::numeric_limits<double>::infinity();
// The rule is recorded on TradingView; the prices here are our own.
constexpr double price = 84;
int failures = 0;

struct Strategy final : source::PineStrategyHost {
    Strategy() {
        syminfo_.tickerid = "XEX:ABC1!";
        syminfo_.mintick = syminfo_mintick_ = 2;
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 10'000;
        commission_value_ = config_.commission_value = 0;
        slippage_ = config_.slippage = 0;
        reset_run_state();
        link_.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    void play(int index, double open, double end, const OrderLink::Calculate& script) {
        const OrderLink::ChartBar bar{open, std::max(open, end), std::min(open, end), end,
                                     86'400'000LL + index * 60'000LL, index, 0};
        current_bar_.timestamp = bar.time_ms;
        link_.bar(bar, script);
    }

    void run_exit(int d, const OrderLink::Exit& call, double open, double end) {
        const double entry = price - d * 8;
        play(0, entry, entry, [&](const auto&, bool) {
            strategy_entry("lot", d > 0, none, none, 1);
        });
        play(1, entry, price, [&](const auto&, bool) { link_.exit(call); });
        play(2, open, end, [](const auto&, bool) {});
        link_.end();
    }

    template<class Send>
    void run_host(int d, Send send) {
        // The rule is recorded on TradingView; the prices here are our own.
        play(0, 64, 64, [&](const auto&, bool) {
            strategy_entry("lot", d > 0, none, none, 1);
        });
        play(1, 64, 64, [&](const auto&, bool) { send(*this); });
        play(2, 64 - d * 2, 64 - d * 12, [](const auto&, bool) {});
        link_.end();
    }

    int pending() const { return link_.standing_orders({}); }
};

OrderLink::Exit whole_exit() {
    OrderLink::Exit call{};
    call.id = "out";
    call.from_entry = "lot";
    call.percent = 100;
    call.qty = call.limit = call.stop = call.profit = call.loss = none;
    call.trail_points = call.trail_price = call.trail_offset = none;
    call.comment_profit = "limit";
    call.comment_loss = "stop";
    call.comment_trailing = "trail";
    return call;
}

void expect_fill(const char* name, int d, const OrderLink::Exit& call, double open,
                 double end, double expected, const char* leg) {
    Strategy s;
    s.run_exit(d, call, open, end);
    if (s.closed_trade_count() != 1) {
        ++failures;
        std::cerr << name << " side " << d << ": expected one close, got "
                  << s.closed_trade_count() << '\n';
        return;
    }
    const auto trade = s.closed_trade(0);
    if (trade.exit_bar_index != 2 || trade.exit_price != expected || trade.exit_comment != leg) {
        ++failures;
        std::cerr << name << " side " << d << ": expected " << leg << " at " << expected
                  << " on bar 2, got " << trade.exit_comment << " at " << trade.exit_price
                  << " on bar " << trade.exit_bar_index << '\n';
    }
}

void negative_offset(int d) {
    auto crossing = whole_exit();
    crossing.trail_price = price + d * 6;
    crossing.trail_offset = -0.25;
    expect_fill("cross start", d, crossing, price, price + d * 10, crossing.trail_price, "trail");

    auto past = whole_exit();
    past.trail_points = 2;
    past.trail_offset = std::numeric_limits<double>::lowest();
    const double open = price - d * 2;
    expect_fill("past start", d, past, open, open, open, "trail");
}

void passed_levels(int d) {
    // Gap away from the level a stop or a limit at the call price would need.
    const double up = price + d * 2;
    const double down = price - d * 10;
    auto stop = whole_exit();
    stop.stop = inf;
    expect_fill("infinite stop", d, stop, up, up, up, "stop");
    stop.limit = up + d * 2;
    expect_fill("infinite stop beside limit", d, stop, up, stop.limit, up, "stop");

    auto limit = whole_exit();
    limit.limit = inf;
    expect_fill("infinite limit", d, limit, down, down, down, "limit");
    limit.stop = down - d * 2;
    expect_fill("infinite limit beside stop", d, limit, down, limit.stop, down, "limit");

    auto profit = whole_exit();
    profit.profit = inf;
    expect_fill("infinite profit", d, profit, down, down, down, "limit");
    profit.stop = down - d * 2;
    expect_fill("infinite profit beside stop", d, profit, down, profit.stop, down, "limit");
}

void omitted_levels(int d) {
    auto stop = whole_exit();
    stop.stop = -inf;
    stop.limit = price + d * 6;
    expect_fill("absent stop", d, stop, price, price + d * 8, stop.limit, "limit");

    auto limit = whole_exit();
    limit.limit = -inf;
    limit.stop = price - d * 6;
    expect_fill("absent limit", d, limit, price, price - d * 8, limit.stop, "stop");

    auto loss = whole_exit();
    loss.loss = inf;
    loss.limit = price + d * 6;
    expect_fill("absent loss", d, loss, price, price + d * 8, loss.limit, "limit");
}

void expect_held(const char* name, int d, const OrderLink::Exit& call, int pending) {
    Strategy s;
    s.run_exit(d, call, price, price + d * 10);
    if (s.closed_trade_count() || s.live_position_size() != d || s.pending() != pending) {
        ++failures;
        std::cerr << name << " side " << d << ": expected no close and " << pending
                  << " pending, got " << s.closed_trade_count() << " closed, "
                  << s.live_position_size() << " held, " << s.pending() << " pending\n";
    }
}

void trail_levels(int d) {
    auto points = whole_exit();
    points.trail_offset = 0;
    points.trail_points = inf;
    // 1.16.0 native spec (pineforge.h strategy_pending_orders_len); no TradingView reading possible.
    expect_held("positive infinite points", d, points, 1);
    points.trail_points = -inf;
    // 1.16.0 native spec (pineforge.h strategy_pending_orders_len); no TradingView reading possible.
    expect_held("negative infinite points", d, points, 1);
    points.trail_price = price + d * 6;
    expect_fill("finite start beside absent points", d, points, price, price + d * 10,
                points.trail_price, "trail");

    auto start = whole_exit();
    start.trail_price = price + d * 6;
    // The rule is recorded on TradingView.
    // expectation corrected: 0 -> 1 close, because an absent offset counts as zero.
    expect_fill("no offset", d, start, price, price + d * 10, start.trail_price, "trail");
    const double beyond = price + d * 8;
    expect_fill("open past start", d, start, beyond, beyond, beyond, "trail");
    start.trail_offset = inf;
    expect_held("infinite offset", d, start, 1);

    // The first open is already worse. Only a trail running from the call
    // can stop three ticks from the call price instead of from that open.
    start.trail_price = inf;
    start.trail_offset = 3;
    expect_fill("infinite start", d, start, price - d * 2, price - d * 10,
                price - d * 6, "trail");
}

void offset_with_sibling(int d) {
    // The rule is recorded on TradingView; the prices here are our own.
    // Entry is four ticks behind the call. Six ticks puts the start two ahead.
    auto points = whole_exit();
    points.trail_points = 6;
    points.loss = 3;
    expect_fill("points beside loss", d, points, price, price + d * 8, price + d * 4, "trail");

    auto absolute = whole_exit();
    absolute.trail_price = price + d * 4;
    absolute.trail_offset = none;
    absolute.limit = price + d * 8;
    expect_fill("na offset beside limit", d, absolute, price, price + d * 12,
                absolute.trail_price, "trail");

    auto offset = whole_exit();
    offset.trail_offset = 1;
    offset.loss = 3;
    expect_fill("offset alone beside loss", d, offset, price, price - d * 18,
                price - d * 14, "stop");
}

void host_levels(int d) {
    // The rule is recorded on TradingView; the prices here are our own.
    const auto check = [d](const char* name, double expected, auto send) {
        Strategy s;
        s.run_host(d, send);
        if (s.closed_trade_count() == 1 && s.closed_trade(0).exit_bar_index == 2
            && s.closed_trade(0).exit_price == expected) return;
        ++failures;
        std::cerr << name << " side " << d << ": expected one close at " << expected
                  << " on bar 2, got " << s.closed_trade_count() << " closes\n";
    };
    const double open = 64 - d * 2;
    const double stop = 64 - d * 8;
    check("host positive limit", open, [](Strategy& s) {
        s.strategy_exit("out", "lot", inf, none);
    });
    check("host negative limit", stop, [=](Strategy& s) {
        s.strategy_exit("out", "lot", -inf, stop);
    });
    check("host profit", open, [](Strategy& s) {
        s.strategy_exit("out", "lot", none, none, none, none, none, 100, {}, none, {}, inf);
    });
    check("host loss", stop, [=](Strategy& s) {
        s.strategy_exit("out", "lot", none, stop, none, none, none, 100, {}, none, {}, none, inf);
    });
    check("host offset", stop, [=](Strategy& s) {
        s.strategy_exit("out", "lot", none, stop, 0, inf);
    });
    check("host trail price", 64 - d * 6, [](Strategy& s) {
        s.strategy_exit("out", "lot", none, none, none, 3, inf);
    });
}
} // namespace

int main() {
    for (int d : {1, -1}) {
        negative_offset(d);
        passed_levels(d);
        omitted_levels(d);
        trail_levels(d);
        offset_with_sibling(d);
        host_levels(d);
    }
    return failures ? 1 : 0;
}

// SPDX-License-Identifier: Apache-2.0
#include "../src/source/order_link_exit.hpp"
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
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
    explicit Strategy(double tick) {
        if (tick == 2) syminfo_.tickerid = "XEX:ABC1!";
        syminfo_.mintick = syminfo_mintick_ = tick;
        set_syminfo_metadata("pricescale", 1);
        set_syminfo_metadata("minmove", tick);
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

void expect_held(const char* name, int d, double tick, Strategy& s) {
    if (s.closed_trade_count() || s.live_position_size() != d || s.pending() != 1) {
        ++failures;
        std::cerr << name << " side " << d << " tick " << tick << ": expected no close and 1"
                  << " pending, got " << s.closed_trade_count() << " closed, "
                  << s.live_position_size() << " held, " << s.pending() << " pending\n";
    }
}

void expect_exit(const char* name, int d, double tick, const OrderLink::Exit& call, double open,
                 double end, double expected, const char* leg) {
    Strategy s(tick);
    s.run_exit(d, call, open, end);
    if (std::isnan(expected)) return expect_held(name, d, tick, s);
    if (s.closed_trade_count() != 1) {
        ++failures;
        std::cerr << name << " side " << d << " tick " << tick << ": expected one close, got "
                  << s.closed_trade_count() << '\n';
        return;
    }
    const auto trade = s.closed_trade(0);
    if (trade.exit_bar_index != 2 || trade.exit_price != expected || trade.exit_comment != leg) {
        ++failures;
        std::cerr << name << " side " << d << " tick " << tick << ": expected " << leg << " at " << expected
                  << " on bar 2, got " << trade.exit_comment << " at " << trade.exit_price
                  << " on bar " << trade.exit_bar_index << '\n';
    }
}

// Rule 12a: the machine needs both choices before it knows the lot's price.
void bracket_before_opening() {
    using order_machine::Price;
    pine::orders::ExitCall call{};
    call.limit = 108;
    call.profit = 5;
    call.stop = 94;
    call.loss = 7;
    call.trail_price = 103;
    call.trail_points = -3;
    call.trail_offset = 2;
    call.limit_text = 11;
    call.stop_text = 12;
    call.trail_text = 13;

    const auto legs = source::exit_legs(call, 0.25);
    if (legs.size() != 6) {
        ++failures;
        std::cerr << "NOT COMPARED: expected 6 exit legs, got " << legs.size() << '\n';
        return;
    }
    const auto check = [&](std::size_t index, const char* name, pine::orders::Leg expected) {
        const auto& leg = legs[index];
        if (leg.kind == expected.kind && leg.level == expected.level
            && leg.from_opening == expected.from_opening && leg.offset == expected.offset
            && leg.client_terms == expected.client_terms) return;
        ++failures;
        std::cerr << name << ": expected kind, level, relative, offset, text "
                  << expected.kind << ' ' << expected.level << ' ' << expected.from_opening
                  << ' ' << expected.offset << ' ' << expected.client_terms << ", got "
                  << leg.kind << ' ' << leg.level << ' ' << leg.from_opening
                  << ' ' << leg.offset << ' ' << leg.client_terms << '\n';
    };
    check(0, "limit", {Price::Limit, 108, false, 0, 11});
    check(1, "profit", {Price::Limit, 1.25, true, 0, 11});
    check(2, "stop", {Price::Stop, 94, false, 0, 12});
    check(3, "loss", {Price::Stop, 1.75, true, 0, 12});
    check(4, "trail price", {Price::Trail, 103, false, 0.5, 13});
    check(5, "trail points", {Price::Trail, -0.75, true, 0.5, 13});
}

void negative_offset(int d, double tick) {
    auto crossing = whole_exit();
    crossing.trail_price = price + d * 6;
    crossing.trail_offset = -0.25;
    expect_exit("cross start", d, tick, crossing, price, price + d * 10, crossing.trail_price, "trail");

    auto past = whole_exit();
    past.trail_points = 4 / tick;
    past.trail_offset = std::numeric_limits<double>::lowest();
    const double open = price - d * 2;
    expect_exit("past start", d, tick, past, open, open, open, "trail");
}

void passed_levels(int d, double tick) {
    // Gap away from the level a stop or a limit at the call price would need.
    const double up = price + d * 2;
    const double down = price - d * 10;
    auto stop = whole_exit();
    stop.stop = inf;
    const double stop_open = tick == 2 && d > 0 ? none : up;
    expect_exit("infinite stop", d, tick, stop, up, up, stop_open, "stop");
    stop.limit = up + d * 2;
    expect_exit("infinite stop beside limit", d, tick, stop, up, stop.limit,
                std::isnan(stop_open) ? stop.limit : up, std::isnan(stop_open) ? "limit" : "stop");

    auto limit = whole_exit();
    limit.limit = inf;
    const double limit_open = tick == 2 && d < 0 ? none : down;
    expect_exit("infinite limit", d, tick, limit, down, down, limit_open, "limit");
    limit.stop = down - d * 2;
    expect_exit("infinite limit beside stop", d, tick, limit, down, limit.stop,
                std::isnan(limit_open) ? limit.stop : down, std::isnan(limit_open) ? "stop" : "limit");

    auto profit = whole_exit();
    profit.profit = inf;
    expect_exit("infinite profit", d, tick, profit, down, down, down, "limit");
    profit.stop = down - d * 2;
    expect_exit("infinite profit beside stop", d, tick, profit, down, profit.stop, down, "limit");
}

void omitted_levels(int d, double tick) {
    auto stop = whole_exit();
    stop.stop = -inf;
    stop.limit = price + d * 6;
    expect_exit("negative infinite stop", d, tick, stop, price, price + d * 8,
                tick == 2 && d < 0 ? price : stop.limit, tick == 2 && d < 0 ? "stop" : "limit");

    auto limit = whole_exit();
    limit.limit = -inf;
    limit.stop = price - d * 6;
    expect_exit("negative infinite limit", d, tick, limit, price, price - d * 8,
                tick == 2 && d > 0 ? price : limit.stop, tick == 2 && d > 0 ? "limit" : "stop");

    auto loss = whole_exit();
    loss.loss = inf;
    loss.limit = price + d * 6;
    expect_exit("absent loss", d, tick, loss, price, price + d * 8, loss.limit, "limit");
}

void trail_levels(int d, double tick) {
    auto points = whole_exit();
    points.trail_offset = 0;
    points.trail_points = inf;
    // 1.16.0 native spec (pineforge.h strategy_pending_orders_len); no TradingView reading possible.
    expect_exit("positive infinite points", d, tick, points, price, price + d * 10, none, "trail");
    points.trail_points = -inf;
    // 1.16.0 native spec (pineforge.h strategy_pending_orders_len); no TradingView reading possible.
    expect_exit("negative infinite points", d, tick, points, price, price + d * 10, none, "trail");
    points.trail_price = price + d * 6;
    expect_exit("finite start beside absent points", d, tick, points, price, price + d * 10,
                points.trail_price, "trail");

    auto start = whole_exit();
    start.trail_price = price + d * 6;
    expect_exit("no offset", d, tick, start, price, price + d * 10, start.trail_price, "trail");
    const double beyond = price + d * 8;
    expect_exit("open past start", d, tick, start, beyond, beyond, beyond, "trail");
    start.trail_offset = inf;
    expect_exit("infinite offset", d, tick, start, price, price + d * 10, none, "trail");

    // The first open is already worse. Only a trail running from the call
    // can stop six price units from the call price instead of from that open.
    start.trail_price = inf;
    start.trail_offset = 6 / tick;
    expect_exit("infinite start", d, tick, start, price - d * 2, price - d * 10,
                tick == 2 && d < 0 ? none : price - d * 6, "trail");
}

void offset_with_sibling(int d, double tick) {
    // The rule is recorded on TradingView; the prices here are our own.
    // Entry is eight price units behind the call. Twelve puts the start four ahead.
    auto points = whole_exit();
    points.trail_points = 12 / tick;
    points.loss = 6 / tick;
    expect_exit("points beside loss", d, tick, points, price, price + d * 8, price + d * 4, "trail");

    auto absolute = whole_exit();
    absolute.trail_price = price + d * 4;
    absolute.trail_offset = none;
    absolute.limit = price + d * 8;
    expect_exit("na offset beside limit", d, tick, absolute, price, price + d * 12,
                absolute.trail_price, "trail");

    auto offset = whole_exit();
    offset.trail_offset = 1;
    offset.loss = 6 / tick;
    expect_exit("offset alone beside loss", d, tick, offset, price, price - d * 18,
                price - d * 14, "stop");
}

void host_levels(int d, double tick) {
    const auto check = [d, tick](const char* name, double expected, auto send) {
        Strategy s(tick);
        s.run_host(d, send);
        if (std::isnan(expected)) return expect_held(name, d, tick, s);
        if (s.closed_trade_count() == 1 && s.closed_trade(0).exit_bar_index == 2
            && s.closed_trade(0).exit_price == expected) return;
        ++failures;
        std::cerr << name << " side " << d << " tick " << tick << ": expected one close at " << expected
                  << " on bar 2, got " << s.closed_trade_count() << " closes\n";
    };
    const double open = 64 - d * 2;
    const double stop = 64 - d * 8;
    check("host positive limit", tick == 2 && d < 0 ? none : open, [](Strategy& s) {
        s.strategy_exit("out", "lot", inf, none);
    });
    check("host negative limit", tick == 2 && d > 0 ? open : stop, [=](Strategy& s) {
        s.strategy_exit("out", "lot", -inf, stop);
    });
    // Recorded on TradingView (2026-12-15): profit without a level
    // trades at the next open.
    check("host profit", open, [](Strategy& s) {
        s.strategy_exit("out", "lot", none, none, none, none, none, 100, {}, none, {}, inf);
    });
    // Recorded on TradingView (2026-12-15): a finite stop still works
    // when its loss distance has no level.
    check("host loss", stop, [=](Strategy& s) {
        s.strategy_exit("out", "lot", none, stop, none, none, none, 100, {}, none, {}, none, inf);
    });
    check("host offset", stop, [=](Strategy& s) {
        s.strategy_exit("out", "lot", none, stop, 0, inf);
    });
    check("host trail price", tick == 2 && d < 0 ? none : 64 - d * 6, [=](Strategy& s) {
        s.strategy_exit("out", "lot", none, none, none, 6 / tick, inf);
    });
    // Recorded on TradingView (2026-12-15): an unpriced stop leaves
    // the limit to trade at a better open.
    check("limit beside missing stop level", open, [=](Strategy& s) {
        s.strategy_exit("out", "lot", stop, none, none, none, none, 100, {}, none, {}, none, -inf);
    });
    // Recorded on TradingView (2026-12-15): a missing start level
    // leaves the fixed stop alone.
    check("stop beside missing start level", stop, [=](Strategy& s) {
        s.strategy_exit("out", "lot", none, stop, inf, 1);
    });
    // Recorded on TradingView (2026-12-15): an infinite profit
    // leaves a finite limit of the same leg in charge.
    check("finite limit with unpriced distance", open, [=](Strategy& s) {
        s.strategy_exit("out", "lot", stop, none, none, none, none, 100, {}, none, {}, -inf);
    });
}
} // namespace

int main() {
    bracket_before_opening();
    // Recorded on TradingView (2026-12-15): the infinite price
    // comparisons use one price unit per tick.
    // Derived from the recorded count; no TradingView reading of a tick of 2
    for (double tick : {1.0, 2.0}) {
        for (int d : {1, -1}) {
            negative_offset(d, tick);
            passed_levels(d, tick);
            omitted_levels(d, tick);
            trail_levels(d, tick);
            offset_with_sibling(d, tick);
            host_levels(d, tick);
        }
    }
    return failures ? 1 : 0;
}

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
        // A tick below one is a single step of its own scale.
        const double scale = tick < 1 ? std::round(1 / tick) : 1;
        set_syminfo_metadata("pricescale", scale);
        set_syminfo_metadata("minmove", tick * scale);
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 10'000;
        commission_value_ = config_.commission_value = 0;
        config_.slippage = 0;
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

    // Hold a lot from 3000 and call there. The next bar opens 10 against it
    // and goes on to 60. Every price is on a tick of 0.01 and of 10.
    void run_far(int d, const OrderLink::Exit& call) {
        play(0, 3000, 3000, [&](const auto&, bool) {
            strategy_entry("lot", d > 0, none, none, 1);
        });
        play(1, 3000, 3000, [&](const auto&, bool) { link_.exit(call); });
        play(2, 3000 - d * 10, 3000 - d * 60, [](const auto&, bool) {});
        link_.end();
    }

    // Hold a lot from one price and call there. The next bar goes to the other.
    void run_through(int d, const OrderLink::Exit& call, double from, double to) {
        play(0, from, from, [&](const auto&, bool) {
            strategy_entry("lot", d > 0, none, none, 1);
        });
        play(1, from, from, [&](const auto&, bool) { link_.exit(call); });
        play(2, from, to, [](const auto&, bool) {});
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

void expect_trade(const char* name, int d, double tick, Strategy& s, double expected,
                  const char* leg) {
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

void expect_exit(const char* name, int d, double tick, const OrderLink::Exit& call, double open,
                 double end, double expected, const char* leg) {
    Strategy s(tick);
    s.run_exit(d, call, open, end);
    expect_trade(name, d, tick, s, expected, leg);
}

void expect_far(const char* name, int d, double tick, const OrderLink::Exit& call,
                double expected, const char* leg) {
    Strategy s(tick);
    s.run_far(d, call);
    expect_trade(name, d, tick, s, expected, leg);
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

    // This stop lies beyond the market from the call on, so the next opening has passed it in its first round, ahead
    // of a limit that it has passed as well (recorded).
    auto beside = past;
    beside.limit = price + d * 2;
    const double gap = price + d * 4;
    expect_exit("far beyond a limit", d, tick, beside, gap, gap, gap, "trail");
    // Every whole tick counts and a part of one is dropped: an opening on the stop meets it, one a tick farther leaves
    // only the limit (recorded).
    const double farther = beside.limit + d * tick;
    for (double offset : {-2.0, -2.5}) {
        beside.trail_offset = offset / tick;
        expect_exit("on the stop", d, tick, beside, beside.limit, beside.limit, beside.limit, "trail");
        expect_exit("past the stop", d, tick, beside, farther, farther, farther, "limit");
    }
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
    // A script's trail counts whole ticks: a tick and a half stands one tick behind.
    start.trail_offset = 1.5;
    expect_exit("a tick and a half", d, tick, start, beyond, price - d * 10, beyond - d * tick, "trail");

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

// A short's trail with a start of 0 runs from the call, so its stop is the nearer one at once. A fixed stop that
// the price has passed already at the call is asked first all the same: where the next price still reaches it, the
// trade has its text, else the trail's. TradingView does this; the prices here are our own. A long's trail has a
// price of its own at the call, so there the nearer stop counts.
void zero_start_beside_passed_stop(int d, double tick) {
    auto call = whole_exit();
    call.trail_price = 0;
    call.trail_offset = 1;
    call.stop = price + d * 4;
    for (const double open : {price + d * 2, price + d * 4})
        expect_exit("passed stop, reached again", d, tick, call, open, price - d * 12, open, "stop");
    if (d > 0) return;
    expect_exit("passed stop, left behind", d, tick, call, price + d * 6, price - d * 12, price + d * 6, "trail");
    // The price hasn't passed this one at the call, so the trail's is the nearer stop, also behind both of them.
    call.stop = price - d * 4;
    expect_exit("both stops behind the opening", d, tick, call, price - d * 6, price - d * 12, price - d * 6, "trail");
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

// Below zero a level between two ticks stands on the lower one if a rising
// price reaches it, and on the upper one if a falling price does. The rule is
// recorded on TradingView; the prices here are our own.
void levels_below_zero(int d) {
    for (const double level : {-18.4, -18.6}) {
        auto limit = whole_exit(), stop = whole_exit(), trail = whole_exit();
        limit.limit = stop.stop = trail.trail_price = level;
        trail.trail_offset = 0;
        const struct { const OrderLink::Exit& call; bool rising; const char* leg; } rows[] = {
            {limit, d > 0, "limit"}, {stop, d < 0, "stop"}, {trail, d > 0, "trail"}};
        for (const auto& row : rows) {
            Strategy s(1);
            s.run_through(d, row.call, row.rising ? -30 : -8, row.rising ? -8 : -30);
            expect_trade("level below zero", d, 1, s, row.rising ? -19 : -18, row.leg);
        }
    }
}

// More price steps than a signed 64-bit count holds. The rule is recorded on
// TradingView; the prices here are our own. A tick of 0.01 is one step, a tick
// of 10 is ten. The count is held at -2^63 or at 2^63 - 1, and a level that a
// rising price reaches takes one tick more there and wraps.
void far_levels(int d, double tick) {
    const bool one_step = tick < 1;
    const double open = 3000 - d * 10;
    // Whether the next open is already past the level. Ten times 2^63 - 1
    // wraps to -10 and ten times -2^63 to 0. The steps of -1.3e19 wrap to
    // 2^64 - 1.3e19 = 5446744073709551616, and those of 1.3e19 to its negative.
    const struct {
        const char* name;
        double price;
        struct { bool one_step, ten_steps; } rising, falling;
    } rows[] = {
        {"level -4e300", -4e300, {false, true}, {false, false}},
        {"level -1.3e19", -1.3e19, {false, false}, {false, true}},
        {"level 1.3e19", 1.3e19, {true, true}, {true, false}},
        {"level 4e300", 4e300, {true, true}, {true, false}},
    };
    for (const auto& row : rows) {
        for (const bool rising : {true, false}) {
            // A rising price reaches the limit of a long lot and the stop of a short one.
            const bool limit = rising == (d > 0);
            auto call = whole_exit();
            (limit ? call.limit : call.stop) = row.price;
            const auto& side = rising ? row.rising : row.falling;
            const bool past = one_step ? side.one_step : side.ten_steps;
            expect_far(row.name, d, tick, call, past ? open : none, limit ? "limit" : "stop");
        }
    }
    // As a distance, -2e19 ticks from 3000 are held like -4e300.
    auto call = whole_exit();
    (d > 0 ? call.profit : call.loss) = -2e19;
    expect_far("distance -2e19", d, tick, call, one_step ? none : open, d > 0 ? "limit" : "stop");
}

// The rule is recorded on TradingView; the prices here are our own.
void far_trails(int d, double tick) {
    const bool one_step = tick < 1;
    const double open = 3000 - d * 10;
    // The start is past at the call, so the best price is 3000. The stop does
    // not wrap: 5e17 ticks are inside the range of the count, 1.2e18 ticks are
    // beyond it at ten steps a tick, and 2e19 always. A near stop goes on working.
    for (const double offset : {5e17, 1.2e18, 2e19}) {
        auto call = whole_exit();
        call.trail_price = 3000 - d * 100;
        call.trail_offset = offset;
        expect_far("far trail stop", d, tick, call, none, "trail");
        call.stop = 3000 - d * 50;
        expect_far("far trail stop beside a near stop", d, tick, call, call.stop, "stop");
    }

    // The count of these starts ends at -2^63 ticks. A falling price never gets
    // there. For a rising one it is past at the call, so the best price is 3000
    // and the stop one tick off. Ten times -2^63 wraps to zero, but only a start
    // of zero ticks runs from the call.
    const struct { const char* name; double price, points; } starts[] = {
        {"far start", d * 7e300, none},
        {"infinite start", d * inf, none}, // derived: it counts like a huge one
        {"far start by points", none, 3e19},
    };
    for (const auto& start : starts) {
        auto call = whole_exit();
        call.trail_price = start.price;
        call.trail_points = start.points;
        call.trail_offset = 1;
        expect_far(start.name, d, tick, call, d > 0 ? open : none, "trail");
    }

    // The other way the count is held at 2^63 - 1: past for a falling price,
    // not for a rising one. Ten times that is -10, and it is the other way round.
    auto other = whole_exit();
    other.trail_price = -d * 7e300;
    other.trail_offset = 1;
    expect_far("far start on the other side", d, tick, other, (d > 0) != one_step ? open : none,
               "trail");
}

// A machine with no account to ask, on a grid whose counts wrap.
order_machine::Machine bare(double tick, double unit) {
    namespace om = order_machine;
    return om::Machine({1, tick, 0, 0, unit}, nullptr, nullptr, om::PriceSteps{unit, 0, 0, true});
}

// It counts an infinite price as above.
void bare_machine(int d, double tick) {
    namespace om = order_machine;
    for (auto kind : {om::Price::Limit, om::Price::Stop, om::Price::Trail}) {
        for (double level : {inf, -inf}) {
            auto machine = bare(tick, 1);
            machine.start_calculation(price);
            machine.place(machine.quote({"lot", "lot"}, d > 0 ? om::Side::Buy : om::Side::Sell, 1, {}));
            machine.jump(price);
            machine.protect({{"out", "out"}, {}, QuantityIntent::all(), {{kind, level, false, 2}}});
            // One price unit per tick: the count of the largest number ends at 2^63 - 1, or
            // wraps to -2^63 where the price has to rise to the level. So plus infinity is
            // reached at once and minus infinity never is. With two units that count doubles
            // and wraps again, to 0 or -2: the price is above both. Where it has to rise it
            // is there at once, where it has to fall it never gets there.
            const bool rising = (d > 0) != (kind == om::Price::Stop);
            const bool met = tick == 2 ? rising : level > 0;
            const auto fills = machine.jump(price - d * 10);
            if (fills.size() == (met ? 1u : 0u) && machine.held() == (met ? 0 : d)) continue;
            ++failures;
            std::cerr << "bare machine kind " << kind << " at " << level << " side " << d << " tick " << tick
                      << ": expected " << met << " fills, got " << fills.size() << '\n';
        }
    }
}

// The start itself, which no fill shows: -2^63 ticks on a bare machine too, also where
// ten price steps a tick wrap that count to zero.
void bare_far_start(int d, double tick) {
    namespace om = order_machine;
    auto machine = bare(tick, std::min(tick, 1.0));
    machine.start_calculation(3000);
    machine.place(machine.quote({"lot", "lot"}, d > 0 ? om::Side::Buy : om::Side::Sell, 1, {}));
    machine.jump(3000);
    machine.protect({{"out", "out"}, {}, QuantityIntent::all(), {{om::Price::Trail, d * 7e300, false, tick}}});
    const double start = machine.lots().front().exits.front().trail.start;
    if (start == -0x1p63 * tick) return;
    ++failures;
    std::cerr << "bare far start side " << d << " tick " << tick << ": expected " << -0x1p63 * tick
              << ", got " << start << '\n';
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
            zero_start_beside_passed_stop(d, tick);
            host_levels(d, tick);
            bare_machine(d, tick);
        }
    }
    for (int d : {1, -1}) levels_below_zero(d);
    for (double tick : {0.01, 10.0}) {
        for (int d : {1, -1}) {
            far_levels(d, tick);
            far_trails(d, tick);
            bare_far_start(d, tick);
        }
    }
    return failures ? 1 : 0;
}

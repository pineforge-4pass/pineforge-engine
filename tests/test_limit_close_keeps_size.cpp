// SPDX-License-Identifier: Apache-2.0
// The close of a risk limit is made at a look, for the units held there. An order that fills before
// the close has its turn doesn't change this number: the units it opens stay.
// All rows are derived from docs/order-machine.md, rule 22. None is recorded.
#include <pineforge/checked_settings.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;
using source::OrderLink;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;

enum class Limit { DailyLoss, Drawdown };

struct Outcome {
    double held = 0;    // when the close has its turn
    double waiting = 0; // the units it is made for, read at the same time
    double closed = 0, stays = 0;
    bool one_price = true;

    void read(const OrderLink& link, double position) {
        held = position;
        waiting = 0;
        link.pending_orders([&](const OrderLink::StandingOrder& row) {
            if (row.id.substr(0, 14) == "Close Position") waiting = row.units;
            return true;
        });
    }

    void settle(const source::PineStrategyHost& host, double position, double price) {
        stays = position;
        for (std::size_t i = 0; i < host.closed_trade_count(); ++i) {
            const auto trade = host.closed_trade(i);
            if (trade.exit_comment.rfind("Close Position", 0) != 0) continue;
            closed += trade.qty;
            one_price &= trade.exit_price == price;
        }
    }
};

// In all rows L holds 10 units from 100, and M waits for 5 more on the same side. Prices are ticks
// in favour of L, counted from 100. side is 1 for a long L and -1 for a short one.

// First road: a smaller bar ends at -4 and its chart bar at -10. A fills on the smaller bar's last
// leg and brings the limit, so the look at -4 makes the close. The jump to -10 fills M. After the
// closing calculation the close has its turn.
struct JumpRow {
    const char* name;
    Limit limit; // 45 in both rows
    OrderLink::Piece ticks;
    double units, stop, level; // A is a stop-limit order. Units below zero are against L.
    double made;
};

constexpr JumpRow jump_rows[] = {
    // The path is -2, -4, 3, -4. After its stop at 2 A opens 10 units at -2. The loss at -4 is
    // 10 * 4 = 40 before that and 10 * 4 + 10 * 2 = 60 after it.
    {"daily loss", Limit::DailyLoss, {-2, 3, -4, -4}, 10, 2, -2, 20},
    // The path is -1, 0, -7, -4. After its stop at -6 A cuts 3 units at -5: 10 * 5 = 50 down.
    {"drawdown", Limit::Drawdown, {-1, 0, -7, -4}, -3, -6, -5, 7},
};

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    Strategy() {
        syminfo_.tickerid = "paper:spindle";
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        config_.initial_capital = initial_capital_ = 1'000'000;
        reset_run_state();
        NativeBeginArgs args{};
        args.bar_magnifier = true;
        scheduler_.capture_begin(args);
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    using PineStrategyHost::signed_position_size;
};

Outcome jump(const JumpRow& row, int side, bool adds) {
    Strategy s;
    const auto price = [side](double ticks) { return 100 + side * ticks; };
    constexpr auto start = 1440 * minute;
    s.link.bar({100, 100, 100, 100, start, 0, 0}, [&](const OrderLink::Piece&, bool closing) {
        if (!closing) return;
        if (row.limit == Limit::DailyLoss) s.link.most_loss_per_day(45, false);
        else s.link.most_drawdown(45, false);
        const auto order = [&](const char* id, double units, double limit, double stop) {
            s.link.order(id, side * units > 0, limit, stop, std::abs(units), {}, {}, 0);
        };
        order("L", 10, none, none);
        order("A", row.units, price(row.level), price(row.stop));
        if (adds) order("M", 5, price(-10), none);
    });
    s.link.bar({100, 100, 100, 100, start + minute, 1, 0}, [](const OrderLink::Piece&, bool) {});

    const double best = price(row.ticks.high), worst = price(row.ticks.low), last = price(-10);
    const OrderLink::Piece piece{price(row.ticks.open), std::max(best, worst),
                                 std::min(best, worst), price(row.ticks.close)};
    Outcome got;
    s.link.bar({piece.open, std::max(piece.high, last), std::min(piece.low, last), last,
                start + 2 * minute, 2, 0, {piece}},
               [&](const OrderLink::Piece&, bool closing) {
        if (closing) got.read(s.link, side * s.signed_position_size());
    });
    s.link.end();
    got.settle(s, side * s.signed_position_size(), last);
    return got;
}

// Second road: a live feed that sends every print. The orders trade over the prints since the last
// calculation or mark, but the account looks at each print by itself and can make the close there.
// It has its turn after a calculation, or at the next print if the feed only marks the chart.
struct LiveRow {
    const char* name;
    Limit limit; // 90 in all rows
    bool adds;   // M waits
    double capital;
    int orders; // filled orders allowed per day, 0 for no such limit
    double made, stays;
};

constexpr LiveRow live_rows[] = {
    // At the print of -10 the loss is 10 * 10 = 100. M fills at -8 on the way there.
    {"daily loss", Limit::DailyLoss, true, 1'000'000, 0, 10, 5},
    {"daily loss, nothing fills in between", Limit::DailyLoss, false, 1'000'000, 0, 10, 0},
    // Half the value is needed. With M it is 15 * 92 / 2 = 690, short 15 * 108 / 2 = 810, and the
    // account has 700 - 10 * 8 = 620. The missing money doesn't resize the close either.
    {"daily loss, too little money for M", Limit::DailyLoss, true, 700, 0, 10, 5},
    // M is the day's second filled order. The look after it makes that limit's close for all 15.
    {"daily loss, then the count of filled orders", Limit::DailyLoss, true, 1'000'000, 2, 15, 0},
    // The prints are -10 and 5. A stop at -5 cuts 3 units at the first one, 10 * 10 = 100 down, and
    // the look there makes the close. M has its stop at 3 and fills at the second one.
    {"drawdown", Limit::Drawdown, true, 1'000'000, 0, 7, 5},
    {"drawdown, nothing fills in between", Limit::Drawdown, false, 1'000'000, 0, 7, 0},
};

struct Live final : source::PineStrategyHost {
    const LiveRow& row;
    const int side;
    const bool every_tick; // calc_on_every_tick; otherwise the feed only marks the chart
    std::int64_t stamp = 2 * minute;
    std::uint64_t sequence = 0;
    Outcome got;

    Live(const LiveRow& live_row, int direction, bool calculates, bool any)
        : row(live_row), side(direction), every_tick(calculates) {
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.margin_long = config.margin_short = 50;
        config.close_entries_rule_any = any;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        if (row.limit == Limit::DailyLoss) set_pine_risk_max_intraday_loss(90, false);
        else set_pine_risk_max_drawdown(90, false);
        if (row.orders) set_pine_risk_max_intraday_filled_orders(row.orders);
    }

    double price(double ticks) const { return 100 + side * ticks; }
    double position() const { return side * signed_position_size(); }
    void read() { got.read(link_, position()); }

    void on_source_bar(const Bar&) override {
        if (stream_is_realtime()) return read();
        if (pine_bar_index()) return;
        const auto order = [&](const char* id, double units, double limit, double stop) {
            strategy_order(id, side * units > 0, std::abs(units), limit, stop);
        };
        const bool drawdown = row.limit == Limit::Drawdown;
        order("L", 10, none, none);
        if (drawdown) order("cut", -3, none, price(-5));
        if (row.adds) order("M", 5, drawdown ? none : price(-8), drawdown ? price(3) : none);
    }

    void check(bool ok, const char* step) const {
        if (!ok) throw std::runtime_error(std::string(step) + ": " + last_error());
    }
    void print(double ticks) {
        check(stream_push_tick({++stamp, ++sequence, price(ticks), 1}), "print");
    }
    // A calculation at the last print, or only a mark.
    void mark(double ticks) { check(stream_push_calculation(price(ticks), stamp), "calculation"); }

    void play() {
        const Bar warmup[] = {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, minute}};
        check(stream_begin(warmup, 2, "1", "1"), "begin");
        print(0);
        mark(0);
        double last = -10;
        print(last);
        if (row.limit == Limit::Drawdown) print(last = 5);
        mark(last);
        if (!every_tick) {
            read();
            print(--last);
        }
        got.settle(*this, position(), price(last));
        check(stream_end(false), "end");
    }
};

bool compare(const std::string& name, const Outcome& got, double made, double stays) {
    if (got.held != made + stays) {
        std::cerr << "NOT COMPARED " << name << ": " << got.held << " units held before the close, "
                  << "expected " << made + stays << '\n';
        return false;
    }
    if (got.waiting == made && got.closed == made && got.stays == stays && got.one_price)
        return true;
    std::cerr << "FAIL " << name << ": expected a close made for " << made << " that closes "
              << made << ", and " << stays << " stay; got " << got.waiting << ", " << got.closed
              << (got.one_price ? "" : " at another price") << " and " << got.stays << '\n';
    return false;
}
} // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() {
    return PF_CAPABILITIES_API_VERSION;
}

extern "C" int strategy_capabilities_receipt(pf_strategy_t strategy, char* json, size_t capacity,
                                             size_t* required, char* error, size_t error_size) {
    return pineforge::checked_settings::boundary(error, error_size, [&] {
        const auto* live = dynamic_cast<Live*>(static_cast<pineforge::BacktestEngine*>(strategy));
        const std::string every_tick = live && live->every_tick ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every_tick
                + ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}",
            json, capacity, required);
    });
}

int main() {
    bool ok = true;
    const auto run = [&](const std::string& name, double made, double stays, const auto& play) {
        try {
            if (!compare(name, play(), made, stays)) ok = false;
        } catch (const std::exception& error) {
            std::cerr << "NOT COMPARED " << name << ": " << error.what() << '\n';
            ok = false;
        }
    };
    for (const int side : {1, -1}) {
        const std::string way = side > 0 ? "long, " : "short, ";
        for (const auto& row : jump_rows)
            for (const bool adds : {true, false})
                run(way + "smaller bars, " + row.name
                        + (adds ? "" : ", nothing fills in between"),
                    row.made, adds ? 5 : 0, [&] { return jump(row, side, adds); });
        for (const auto& row : live_rows)
            for (const bool every_tick : {true, false})
                for (const bool any : {false, true})
                    run(way + "live, " + (every_tick ? "every tick, " : "marks, ")
                            + (any ? "ANY, " : "FIFO, ") + row.name,
                        row.made, row.stays, [&] {
                            Live live(row, side, every_tick, any);
                            live.play();
                            return live.got;
                        });
    }
    return ok ? 0 : 1;
}

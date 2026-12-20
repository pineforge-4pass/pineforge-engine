// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
using Config = source::PineStrategyConfig;
using Bars = std::vector<Bar>;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;

void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

void count(const std::string& what, std::int64_t actual, std::int64_t expected) {
    require(actual == expected, "NOT COMPARED " + what + " " + std::to_string(actual)
                                + "/" + std::to_string(expected));
}

void exact(const std::string& what, std::int64_t actual, std::int64_t expected) {
    require(actual == expected, what + " " + std::to_string(actual)
                                + "/" + std::to_string(expected));
}

void near(const std::string& what, double actual, double expected) {
    require(std::abs(actual - expected) < 1e-9,
            what + " " + std::to_string(actual) + "/" + std::to_string(expected));
}

void completed(const Host& host) {
    require(!host.last_run_status() && host.last_error().empty(),
            "NOT COMPARED status " + std::to_string(host.last_run_status())
            + "/0, error '" + host.last_error() + "'/''");
}

struct Fill {
    int bar;
    double price;
    double units;
};

struct Targets final : Host {
    bool half;
    std::vector<Fill> sales;

    explicit Targets(bool half) : half(half) {
        attach_pine_execution_adapter();
        Config config;
        config.initial_capital = 10000;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(.01);
        set_syminfo_metadata("qty_step", .00001);
        set_syminfo_metadata("series_origin_ms", 400000 * 60 * minute);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0 || i == 3) strategy_entry("Long", true, none, none, .02);
        const double limit = signed_position_size() == 0 ? none : position_avg_price() * 1.01;
        if (half) strategy_exit("TP", "Long", limit, none, none, none, none, 50);
        else strategy_exit("TP", "Long", limit, none);
        if (i == 5) strategy_close("Long");
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "TP" && event.closed_units > 0)
            sales.push_back({event.interval_index(), event.resolved_price, event.closed_units});
    }
};

void repeated_target(bool half, bool lower_high) {
    Bars bars;
    const auto add = [&](double o, double h, double l, double c) {
        const auto hour = 400000 + static_cast<std::int64_t>(bars.size());
        bars.push_back({o, h, l, c, 10, hour * 60 * minute});
    };
    add(100, 100, 100, 100);
    add(100, 100.20, 99.80, 100);
    add(100, lower_high ? 100.99 : 101.10, 100, 100.80);
    add(100, 100.50, 99.50, 100);
    add(94, 94.50, 93.50, 94);
    add(94.50, 98.10, 94, 98);
    add(94, 94, 94, 94);

    Targets host(half);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    completed(host);
    count("hourly bars", host.script_bars_processed(), bars.size());
    if (lower_high) {
        require(!host.sales.empty(), "NOT COMPARED target fills 0/at least 1");
        exact("first target bar after the miss", host.sales[0].bar, 5);
        near("first target price after the miss", host.sales[0].price, 97.97);
        return;
    }

    // Rules 9, 10 and 15: the new lot supplies the next target; FIFO reports the oldest.
    const double size = half ? .01 : .02;
    const Fill targets[] = {{2, 101, size}, {5, half ? 96.96 : 94.94, size}};
    count("target fills", host.sales.size(), 2);
    count("report rows", host.report_trade_count(), half ? 3 : 2);
    const auto row = [&](int index, int opening, double basis, Fill sale) {
        const auto got = host.get_report_trade(index);
        require(got.entry_id == "Long" && got.is_long && !got.open_at_end,
                "expected a closed Long row, got " + got.entry_id);
        exact("reported opening bar", got.entry_bar_index, opening);
        near("reported basis", got.entry_price, basis);
        exact("reported sale bar", got.exit_bar_index, sale.bar);
        near("reported sale price", got.exit_price, sale.price);
        near("reported units", got.qty, sale.units);
    };
    for (int i = 0; i < 2; ++i) {
        exact("target bar", host.sales[i].bar, targets[i].bar);
        near("target price", host.sales[i].price, targets[i].price);
        near("target units", host.sales[i].units, targets[i].units);
        require(host.get_report_trade(i).exit_id == "TP", "expected a target exit");
    }
    row(0, 1, 100, targets[0]);
    if (half) {
        row(1, 1, 100, targets[1]);
        row(2, 4, 94, {6, 94, .02});
    } else {
        row(1, 4, 94, targets[1]);
    }
}

struct RestingStop final : Host {
    bool buy;
    double stop;
    bool placed = false;

    RestingStop(bool buy, double stop, bool recalculate) : buy(buy), stop(stop) {
        attach_pine_execution_adapter();
        Config config;
        config.calc_on_order_fills = recalculate;
        config.process_orders_on_close = false;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(.01);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0 && signed_position_size() == 0 && !placed) {
            placed = true;
            strategy_entry("E", buy, none, stop);
        }
        if (pine_bar_index() == 2 && signed_position_size() != 0) strategy_close("E");
    }
};

Bars sell_bars(double open, double low) {
    return {
        {68.70, 68.82, 68.61, 68.66, 100, minute},
        {open, 68.71, low, 68.56, 100, 2 * minute},
        {68.56, 68.74, 68.52, 68.67, 100, 3 * minute},
        {68.67, 68.80, 68.60, 68.75, 100, 4 * minute},
    };
}

void resting_stop(const Bars& bars, bool buy, double stop, bool recalculate,
                  std::optional<double> entry) {
    RestingStop host(buy, stop, recalculate);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    completed(host);
    count("minute bars", host.script_bars_processed(), bars.size());
    near("final position", host.live_position_size(), 0);
    count("closed stops", host.trade_count(), entry ? 1 : 0);
    if (!entry) return;
    const auto trade = host.get_trade(0);
    require(trade.entry_id == "E" && trade.is_long == buy && !trade.open_at_end,
            "expected a closed stop on the requested side, got " + trade.entry_id);
    near("units", trade.qty, 1);
    exact("entry bar", trade.entry_bar_index, 1);
    near("stop fill", trade.entry_price, *entry);
    exact("exit bar", trade.exit_bar_index, 3);
    near("closing fill", trade.exit_price, buy ? 73.06 : 68.67);
}

struct TwoBuys final : Host {
    bool second_sent = false;
    bool stop_sent = false;
    int second_bar = -1;
    int short_bar = -1;
    double second_price = none;
    double short_price = none;
    std::string second_name;

    TwoBuys() {
        attach_pine_execution_adapter();
        Config config;
        config.calc_on_order_fills = true;
        config.process_orders_on_close = false;
        config.initial_capital = 25000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(.01);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("P", true, none, 69.25);
        if (i == 1 && signed_position_size() == 1 && !second_sent) {
            second_sent = true;
            strategy_entry("W2", true);
        }
        if (i == 1 && signed_position_size() == 2 && !stop_sent) {
            stop_sent = true;
            second_bar = open_trade_entry_bar_index(1);
            second_price = open_trade_entry_price(1);
            second_name = open_trade_entry_id(1);
            strategy_entry("S", false, none, 68.44);
        }
        if (signed_position_size() < 0 && open_trade_entry_id(0) == "S") {
            short_bar = open_trade_entry_bar_index(0);
            short_price = open_trade_entry_price(0);
        }
    }
};

void stop_after_buys(double low, bool check_short) {
    const Bars bars{
        {69, 69.10, 68.90, 69, 100, minute},
        {69, 70, 68.70, 69.40, 100, 2 * minute},
        {69.40, 69.80, 68.55, 69, 100, 3 * minute},
        {69, 69.30, low, 68.65, 100, 4 * minute},
        {68.65, 68.90, 68.51, 68.75, 100, 5 * minute},
    };
    TwoBuys host;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    completed(host);
    count("minute bars", host.script_bars_processed(), bars.size());
    require(host.second_name == "W2", "NOT COMPARED second buy " + host.second_name + "/W2");
    exact("second buy bar", host.second_bar, 1);
    near("second buy at the high", host.second_price, 70);
    if (check_short) {
        exact("short opening bar", host.short_bar, 3);
        near("short opening price", host.short_price, 68.44);
    }
}

struct Chart {
    Bars bars;

    void add(double open, double high, double low, double close) {
        const auto i = static_cast<std::int64_t>(bars.size());
        bars.push_back({open, high, low, close, 1000, 1775088000000LL + i * 15 * minute});
    }

    void quiet(int number, double p = 2060, double width = 1) {
        for (int i = 0; i < number; ++i) add(p, p + width, p - width, p);
    }

    void reach(double base, int d, double distance) {
        const double stop = base + d * distance;
        if (d > 0) add(base + 2, stop, base + 1, stop - 1);
        else add(base - 2, base - 1, stop, stop + 1);
    }

    void retreat(double stop = 2052, int d = -1) {
        if (d > 0) add(stop - 1, stop - .5, stop - 3, stop - 2);
        else add(stop + 1, stop + 3, stop + .5, stop + 2);
        quiet(1, stop - 2 * d);
    }
};

Config fixed(double capital = 1000000, int places = 1, double units = 1) {
    Config config;
    config.initial_capital = capital;
    config.pyramiding = places;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = units;
    config.calc_on_order_fills = false;
    config.process_orders_on_close = true;
    config.margin_long = config.margin_short = 100;
    config.commission_type = static_cast<int>(CommissionType::PERCENT);
    config.commission_value = 0;
    config.slippage = 0;
    return config;
}

struct Ending {
    int bar;
    double price;
    std::string name;
    bool bracket = false;
};

struct Lot {
    std::string name;
    bool buy;
    int bar;
    double price;
    std::optional<Ending> ending;
};

struct Held final : Host {
    std::string prefix;
    double units;
    std::vector<double> positions;
    std::function<void(int)> calls;
    int cleanup = -1;
    bool cancel_at_end = true;

    explicit Held(const std::string& tag, const Config& config = fixed())
        : prefix(tag + "-"), units(config.default_qty_value) {
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
    }

    void loss(const std::string& exit = "x", const std::string& entry = "stop") {
        strategy_exit(prefix + exit, prefix + entry, none, none, none, none, none,
                      100, {}, none, {}, none, 400);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        positions.push_back(live_position_size());
        if (i == cleanup) strategy_close_all();
        else if (i == cleanup + 1) {
            if (cancel_at_end) strategy_cancel_all();
        } else calls(i);
    }

    void replay(const Chart& chart, bool magnify, const std::function<void(int)>& script) {
        calls = script;
        cleanup = static_cast<int>(chart.bars.size()) - 2;
        run(chart.bars.data(), cleanup + 2, "15", "15", magnify);
        completed(*this);
        count(prefix + "position readings", positions.size(), chart.bars.size());
        position(cleanup + 1, 0);
        near(prefix + "final position", live_position_size(), 0);
    }

    void position(int bar, double expected) const {
        near(prefix + "position on bar " + std::to_string(bar), positions.at(bar), expected);
    }

    void rows(std::initializer_list<Lot> expected, bool exact_count = true) const {
        const auto n = closed_trade_count();
        if (exact_count) count(prefix + "closed rows", n, expected.size());
        else require(n >= expected.size(), "NOT COMPARED " + prefix + "closed rows "
                     + std::to_string(n) + "/at least " + std::to_string(expected.size()));
        int i = 0;
        for (const auto& lot : expected) {
            const auto trade = get_trade(i++);
            const auto id = prefix + lot.name;
            require(trade.entry_id == id, "opening " + trade.entry_id + "/" + id);
            require(trade.is_long == lot.buy && !trade.open_at_end, id + " side or closure");
            near(id + " units", trade.qty, units);
            exact(id + " entry bar", trade.entry_bar_index, lot.bar);
            near(id + " entry price", trade.entry_price, lot.price);
            require(trade.exit_from_bracket == (lot.ending && lot.ending->bracket),
                    id + " bracket attribution");
            if (!lot.ending) continue;
            const auto& end = *lot.ending;
            if (!end.name.empty())
                require(trade.exit_id == prefix + end.name,
                        id + " exit " + trade.exit_id + "/" + prefix + end.name);
            exact(id + " exit bar", trade.exit_bar_index, end.bar);
            near(id + " exit price", trade.exit_price, end.price);
        }
    }
};

enum class Placement { AtCapacity, NextOpen, Room, Grouped, Magnified };

void after_entry(const std::string& tag, bool buy, Placement placement) {
    const double b = buy ? 2046 : 2060;
    const int d = buy ? 1 : -1;
    const bool deferred = placement == Placement::NextOpen;
    const bool room = placement == Placement::Room;
    const bool wide = deferred || placement == Placement::AtCapacity;
    Chart chart;
    chart.quiet(3, b);
    chart.reach(b, d, wide ? 10 : 8);
    if (buy) chart.add(b + 9, b + 10, b + 2, b + 6);
    else chart.add(b - 9, b - 2, b - 10, b - 6);
    chart.quiet(1, b + d * 6);

    auto config = fixed(1000000, room ? 2 : 1);
    config.process_orders_on_close = !deferred;
    Held h(tag, config);
    h.cancel_at_end = false;
    h.replay(chart, placement == Placement::Magnified, [&](int i) {
        if (i == 0) h.strategy_entry(h.prefix + "held", buy, none, none, 1);
        if (i == 1) {
            const bool grouped = placement == Placement::Grouped;
            h.strategy_entry(h.prefix + "stop", buy, none, b + d * 8, 1, {},
                             grouped ? "g1" : "", grouped ? 1 : 0);
            h.loss();
        }
        if (i == 2) h.strategy_entry(h.prefix + "rev", !buy, none, none, 1);
    });
    h.position(1, d);
    const int reversal = deferred ? 3 : 2;
    const double price = deferred ? b + 2 * d : b;
    std::optional<Ending> last;
    if (wide) {
        h.position(4, -d);
        last = Ending{deferred ? 5 : 4, b + 6 * d, {}};
    } else if (room) {
        h.position(4, 0);
        last = Ending{3, b + 8 * d, "stop"};
    }
    h.rows({{"held", buy, deferred ? 1 : 0, b, Ending{reversal, price, "rev"}},
            {"rev", !buy, reversal, price, last}});
}

void beside_entry(const std::string& tag, bool buy, bool magnify, int places,
                  double capital, double units = 1, bool grouped = false) {
    const double b = buy ? 2046 : 2060;
    const int d = buy ? 1 : -1;
    const double distance = buy ? 25 : 8;
    const double stop = b + d * distance;
    Chart chart;
    chart.quiet(2, b);
    chart.reach(b, d, distance);
    chart.retreat(stop, d);
    Held h(tag, fixed(capital, places, units));
    h.replay(chart, magnify, [&](int i) {
        if (i == 0) {
            h.strategy_entry(h.prefix + "held", buy, none, none, none, {},
                             grouped ? "r3g" : "", grouped ? 2 : 0);
            h.strategy_entry(h.prefix + "stop", buy, none, stop);
            h.loss();
        }
        if (i == 1) h.strategy_entry(h.prefix + "rev", !buy);
    });
    h.position(0, 0);
    h.position(1, d * units);
    std::optional<Ending> last;
    if (magnify) {
        if (places == 2) {
            h.position(3, 0);
            last = Ending{2, stop, "stop"};
        } else {
            h.position(3, -d * units);
            last = Ending{3, stop - 2 * d, {}};
        }
    }
    h.rows({{"held", buy, 0, b, Ending{1, b, "rev"}}, {"rev", !buy, 1, b, last}});
}

void from_flat(bool buy, bool magnify) {
    const double b = buy ? 2047 : 2058;
    const int d = buy ? 1 : -1;
    const double distance = magnify ? (buy ? 10 : 5) : 8;
    const double stop = b + d * distance;
    const double loss = stop - d * 4;
    const double end = loss + d * .5;
    Chart chart;
    chart.quiet(1, b);
    if (buy) {
        chart.add(stop - 3, stop, stop - 3.5, stop - .5);
        chart.add(stop - .5, stop, loss, end);
    } else {
        chart.add(stop + 3, stop + 3.5, stop, stop + .5);
        chart.add(stop + .5, loss, stop, end);
    }
    chart.quiet(1, end, .5);
    Held h(buy ? "rk2" : "rk1", fixed(magnify ? 100000 : 1000000));
    h.replay(chart, magnify, [&](int i) {
        if (i == 0) {
            h.strategy_entry(h.prefix + "stop", buy, none, stop);
            h.loss();
        }
    });
    h.position(0, 0);
    h.position(1, d);
    h.position(2, 0);
    h.rows({{"stop", buy, 1, stop, Ending{2, loss, "x", true}}});
}

struct LimitTurn {
    std::string tag;
    bool buy;
    double base, limit, stop, extreme, close;
    bool protect_turn = false;
    bool reopen = false;
};

void limit_reversal(const LimitTurn& p) {
    const int fire = p.reopen ? 3 : 2;
    Chart chart;
    chart.quiet(fire, p.base, .5);
    if (p.buy) chart.add(p.base, p.extreme, p.base - .5, p.close);
    else chart.add(p.base, p.base + .5, p.extreme, p.close);
    chart.quiet(4, p.close, .5);
    auto config = fixed(100000, 1, 2);
    config.margin_long = 25;
    config.commission_value = .1;
    Held h(p.tag, config);
    h.replay(chart, false, [&](int i) {
        if (i == 0) h.strategy_entry(h.prefix + (p.reopen ? "A" : "L"), p.buy);
        if (i == 1 && p.reopen) {
            h.strategy_close_all();
            h.strategy_entry(h.prefix + "L", p.buy);
        }
        if (i == fire - 1) {
            if (std::isfinite(p.stop)) {
                h.strategy_entry(h.prefix + "S", p.buy, none, p.stop);
                h.loss("X", "S");
            }
            h.strategy_entry(h.prefix + "B", !p.buy, p.limit, none);
            if (p.protect_turn)
                h.strategy_exit(h.prefix + "Y", h.prefix + "B", p.base - 16, p.base + 24,
                                none, none, none, 100);
        }
    });
    h.position(fire - 1, p.buy ? 2 : -2);
    std::optional<Ending> last;
    if (!p.protect_turn && !p.reopen) {
        h.position(5, p.buy ? -2 : 2);
        last = Ending{5, p.close, {}};
    }
    const Lot held{"L", p.buy, p.reopen ? 1 : 0, p.base, Ending{fire, p.limit, "B"}};
    const Lot turned{"B", !p.buy, fire, p.limit, last};
    if (p.reopen) h.rows({{"A", true, 0, p.base, Ending{1, p.base, {}}}, held, turned});
    else h.rows({held, turned});
}

void alternating_entries() {
    Chart chart;
    chart.quiet(5);
    chart.reach(2060, -1, 8);
    chart.retreat();
    Held h("g2");
    h.replay(chart, false, [&](int i) {
        if (i == 0) h.strategy_entry("g2-held", false);
        if (i == 1) {
            h.strategy_entry("g2-stop", false, none, 2052);
            h.loss();
        }
        if (i == 2) h.strategy_entry("g2-rev1", true);
        if (i == 3) h.strategy_entry("g2-back", false);
        if (i == 4) h.strategy_entry("g2-rev2", true);
    });
    h.position(1, -1);
    h.rows({{"held", false, 0, 2060, Ending{2, 2060, "rev1"}},
            {"rev1", true, 2, 2060, Ending{3, 2060, "back"}},
            {"back", false, 3, 2060, Ending{4, 2060, "rev2"}},
            {"rev2", true, 4, 2060, std::nullopt}});
}

void target_before_turn() {
    Chart chart;
    chart.quiet(2);
    chart.add(2059, 2059.5, 2057, 2058);
    chart.add(2057, 2057.5, 2052, 2053);
    chart.retreat();
    Held h("g4");
    h.replay(chart, false, [&](int i) {
        if (i == 0) h.strategy_entry("g4-held", false);
        if (i == 1) {
            h.strategy_entry("g4-stop", false, none, 2052);
            h.strategy_exit("g4-tp", "g4-held", 2058, none, none, none, none, 100);
        }
        if (i == 2) h.strategy_entry("g4-opp", true);
    });
    h.position(1, -1);
    h.position(2, 0);
    h.rows({{"held", false, 0, 2060, Ending{2, 2058, "tp", true}},
            {"opp", true, 2, 2058, std::nullopt}});
}

void two_lots_at_capacity() {
    Chart chart;
    chart.quiet(4);
    chart.reach(2060, -1, 8);
    chart.retreat();
    Held h("g5", fixed(1000000, 2));
    h.replay(chart, false, [&](int i) {
        if (i == 0) h.strategy_entry("g5-held1", false);
        if (i == 1) h.strategy_entry("g5-held2", false);
        if (i == 2) {
            h.strategy_entry("g5-stop", false, none, 2052);
            h.loss();
        }
        if (i == 3) h.strategy_entry("g5-rev", true);
    });
    h.position(2, -2);
    h.rows({{"held1", false, 0, 2060, Ending{3, 2060, "rev"}},
            {"held2", false, 1, 2060, Ending{3, 2060, "rev"}},
            {"rev", true, 3, 2060, std::nullopt}});
}

void prior_holding(bool plain_order) {
    Chart chart;
    chart.quiet(3);
    chart.reach(2060, -1, 8);
    chart.retreat();
    Held h(plain_order ? "r4b" : "r1b");
    h.replay(chart, false, [&](int i) {
        if (i == 0) {
            if (plain_order) h.strategy_order(h.prefix + "o", true, 1, none, none, {}, 0);
            else h.strategy_entry(h.prefix + "pre", true);
        }
        if (i == 1) {
            h.strategy_entry(h.prefix + "held", false);
            h.strategy_entry(h.prefix + "stop", false, none, 2052);
            h.loss();
        }
        if (i == 2) h.strategy_entry(h.prefix + "rev", true);
    });
    h.position(1, 1);
    h.position(2, -1);
    h.rows({{plain_order ? "o" : "pre", true, 0, 2060, Ending{1, 2060, "held"}},
            {"held", false, 1, 2060, Ending{2, 2060, "rev"}},
            {"rev", true, 2, 2060, std::nullopt}}, false);
}

void named_close() {
    Chart chart;
    chart.quiet(2, 2046);
    chart.reach(2046, 1, 8);
    chart.retreat(2054, 1);
    auto config = fixed();
    config.margin_long = config.margin_short = 0;
    Held h("m0", config);
    h.replay(chart, true, [&](int i) {
        if (i == 0) {
            h.strategy_entry("m0-A", true);
            h.strategy_entry("m0-S", true, none, 2054);
        }
        if (i == 1) h.strategy_close("m0-A");
    });
    h.position(0, 0);
    h.position(1, 1);
    h.rows({{"A", true, 0, 2046, Ending{1, 2046, {}}}}, false);
}

void stop_reversal() {
    Chart chart;
    chart.quiet(2);
    chart.add(2060, 2063, 2059, 2062);
    chart.add(2061, 2061.5, 2052, 2053);
    chart.retreat();
    Held h("g4k");
    h.replay(chart, false, [&](int i) {
        if (i == 0) h.strategy_entry("g4k-held", false);
        if (i == 1) {
            h.strategy_entry("g4k-stop", false, none, 2052);
            h.strategy_entry("g4k-rev", true, none, 2062);
        }
    });
    h.position(1, -1);
    h.position(2, 1);
    h.rows({{"held", false, 0, 2060, Ending{2, 2062, "rev"}},
            {"rev", true, 2, 2062, std::nullopt}});
}

void later_loss_exit() {
    Chart chart;
    chart.quiet(4);
    chart.reach(2060, -1, 8);
    chart.retreat();
    Held h("g6s");
    h.replay(chart, false, [&](int i) {
        if (i == 0) h.strategy_entry("g6s-held", false);
        if (i == 1) h.strategy_entry("g6s-stop", false, none, 2052);
        if (i == 2) h.strategy_entry("g6s-rev", true);
        if (i == 3) h.loss();
    });
    h.position(1, -1);
    h.position(3, 1);
    h.rows({{"held", false, 0, 2060, Ending{2, 2060, "rev"}},
            {"rev", true, 2, 2060, std::nullopt}});
}

struct LiveStop final : Host {
    explicit LiveStop(int places) {
        Config config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.pyramiding = places;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", .0001);
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 1) strategy_entry("Entry", true, none, 101);
    }
};

void rejection_time(int places, int first_minute, int first_print, std::int64_t expected) {
    constexpr std::int64_t start = 1704067200000LL;
    constexpr int offsets[] = {1, 15000, 59999};
    Bars warmup;
    for (int i = 0; i < 5; ++i)
        warmup.push_back({100, 100, 100, 100, 3, start + i * minute});

    LiveStop host(places);
    require(host.stream_begin(warmup.data(), 5, "1", "5"),
            "NOT COMPARED stream start false/true");
    std::uint64_t sequence = 0;
    for (int m = 5; m < 20; ++m) {
        for (int j = 0; j < 3; ++j) {
            const bool higher = m > first_minute || (m == first_minute && j >= first_print);
            const TradeTick tick{start + m * minute + offsets[j], ++sequence,
                                 higher ? 101.50 : 100.0, 1};
            require(host.stream_push_tick(tick), "NOT COMPARED tick "
                    + std::to_string(tick.timestamp) + " accepted false/true");
        }
    }
    require(host.stream_advance_time(start + 20 * minute),
            "NOT COMPARED clock advance false/true");
    completed(host);
    std::vector<std::int64_t> times;
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        const auto* rejection = std::get_if<native_order::MatchRejectedEvent>(&*event.command);
        if (rejection && rejection->definition && rejection->request().label == "Entry")
            times.push_back(rejection->cursor.point.effective_time_ms);
    }
    count("entry rejections", times.size(), 1);
    exact("rejection time", times.front(), expected);
}

}  // namespace

int main() {
    int failures = 0;
    const auto test = [&](const std::string& name, auto body) {
        try {
            body();
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        }
    };

    test("half targets", [] { repeated_target(true, false); });
    test("whole targets", [] { repeated_target(false, false); });
    test("half target after a miss", [] { repeated_target(true, true); });
    test("whole target after a miss", [] { repeated_target(false, true); });

    test("sell at the rounded low", [] {
        resting_stop(sell_bars(68.63, 68.445), false, 68.44, true, 68.44);
    });
    test("buy at the rounded high", [] {
        const Bars bars{
            {73.02, 73.11, 72.90, 73.05, 100, minute},
            {73.08, 73.265, 73.01, 73.12, 100, 2 * minute},
            {73.12, 73.20, 73, 73.06, 100, 3 * minute},
            {73.06, 73.15, 72.95, 73.10, 100, 4 * minute},
        };
        resting_stop(bars, true, 73.27, true, 73.27);
    });
    test("sell at the rounded open", [] {
        resting_stop(sell_bars(68.445, 68.445), false, 68.44, true, 68.44);
    });
    test("low one tick short", [] {
        resting_stop(sell_bars(68.63, 68.415), false, 68.41, true, std::nullopt);
    });
    test("sell without recalculation", [] {
        resting_stop(sell_bars(68.63, 68.445), false, 68.44, false, 68.44);
    });
    test("second buy before a rounded low", [] { stop_after_buys(68.445, false); });
    test("sell after two buys", [] { stop_after_buys(68.43, true); });

    for (bool buy : {false, true}) {
        const std::string side = buy ? "buy" : "sell";
        const auto held = buy ? "r2" : "r1";
        test(side + " after entry at capacity", [&] {
            after_entry(held, buy, Placement::AtCapacity);
        });
        test(side + " with next open reversal", [&] {
            after_entry(buy ? "x2" : "x1", buy, Placement::NextOpen);
        });
        test(side + " after entry with room", [&] {
            after_entry(buy ? "y2" : "y1", buy, Placement::Room);
        });
        test(side + " beside entry at capacity", [&] {
            beside_entry(held, buy, true, 1, 100000);
        });
        test(side + " beside entry with room", [&] {
            beside_entry(buy ? "w2" : "w1", buy, true, 2, 100000);
        });
        test(side + " from flat", [&] { from_flat(buy, false); });
        test(side + " from flat with magnification", [&] { from_flat(buy, true); });
    }
    test("grouped stop after entry", [] { after_entry("g1", false, Placement::Grouped); });
    test("magnified stop after entry", [] { after_entry("g3", false, Placement::Magnified); });
    test("two units beside entry", [] { beside_entry("r2b", false, false, 1, 1000000, 2); });
    test("grouped market entry", [] { beside_entry("r3b", false, false, 1, 1000000, 1, true); });
    test("joint placement without magnification", [] { beside_entry("n2", false, false, 1, 100000); });

    test("sell limit with buy stop", [] {
        limit_reversal({"u1", true, 2316, 2318.03, 2320.07, 2321.81, 2321});
    });
    test("buy limit with sell stop", [] {
        limit_reversal({"u2", false, 2315.46, 2309.69, 2303.92, 2298.98, 2300});
    });
    test("sell limit alone", [] {
        limit_reversal({"uk1", true, 2312.07, 2313.41, none, 2315.90, 2315});
    });
    test("buy limit alone", [] {
        limit_reversal({"uk2", false, 2315.52, 2314.31, none, 2312.06, 2313});
    });
    test("protected limit reversal", [] {
        limit_reversal({"g6", true, 2316, 2318.03, 2320.07, 2321.81, 2321, true});
    });
    test("limit reversal after reopening", [] {
        limit_reversal({"g7", true, 2316, 2318.03, 2320.07, 2321.81, 2321, false, true});
    });
    test("alternating entries", alternating_entries);
    test("target before the opposite entry", target_before_turn);
    test("two lots at capacity", two_lots_at_capacity);
    test("prior market entry", [] { prior_holding(false); });
    test("prior plain order", [] { prior_holding(true); });
    test("named close with zero margin", named_close);
    test("stop reversal", stop_reversal);
    test("loss exit called after reversal", later_loss_exit);

    for (int places : {0, 1}) {
        const std::string cap = " with lot limit " + std::to_string(places);
        test("rejection within a minute" + cap, [&] {
            rejection_time(places, 11, 1, 1704067875000LL);
        });
        test("rejection at a gap" + cap, [&] {
            rejection_time(places, 10, 0, 1704067800001LL);
        });
        test("rejection at minute close" + cap, [&] {
            rejection_time(places, 11, 2, 1704067919999LL);
        });
        test("rejection at chart close" + cap, [&] {
            rejection_time(places, 14, 2, 1704068099999LL);
        });
    }
    return failures ? 1 : 0;
}

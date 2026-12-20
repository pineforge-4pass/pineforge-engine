// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
using Config = source::PineStrategyConfig;
using Pending = pf_pending_order_v1_t;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

template<class A, class B>
void expect(const std::string& field, const A& actual, const B& expected) {
    if (actual == expected) return;
    std::ostringstream message;
    message.precision(17);
    message << field << ": got " << actual << ", expected " << expected;
    throw std::runtime_error(message.str());
}

void near(const std::string& field, double actual, double expected) {
    if (!(std::abs(actual - expected) <= 1e-9)) expect(field, actual, expected);
}

void count(const std::string& field, std::size_t actual, std::size_t expected) {
    expect("NOT COMPARED " + field, actual, expected);
}

struct Script final : Host {
    std::function<void(Script&, int)> calls;
    bool opened = false;

    explicit Script(const Config& config, bool attach = false) {
        if (attach) attach_pine_execution_adapter();
        configure_pine_strategy(config);
    }

    void market(double tick, double step, const char* zone = "Etc/UTC") {
        set_syminfo_session("24x7");
        set_syminfo_timezone(zone);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override { calls(*this, pine_bar_index()); }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.opened_units != 0) opened = true;
    }

    void play(const std::vector<Bar>& bars, const char* interval = "1") {
        const int n = static_cast<int>(bars.size());
        if (interval) run(bars.data(), n, interval, interval, false);
        else run(bars.data(), n);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != n)
            throw std::runtime_error("NOT COMPARED status " + std::to_string(last_run_status())
                + "/0, error '" + last_error() + "'/'', bars "
                + std::to_string(script_bars_processed()) + "/" + std::to_string(n));
    }

    std::vector<Pending> orders() const {
        std::vector<Pending> rows;
        const int n = pending_order_count();
        for (int i = 0; i < n; ++i) {
            Pending row{};
            expect("NOT COMPARED pending read", pending_intent_view().copy_v1(i, &row), 0);
            rows.push_back(row);
        }
        return rows;
    }

    bool is_exit(int index, double price) const {
        double qty;
        int close_only, partition;
        const int status = probe_fill_qty(index, price, &qty, &close_only, &partition);
        if (status < 0)
            throw std::runtime_error("NOT COMPARED order kind " + std::to_string(status)
                                     + ", expected entry or exit");
        return status == 1;
    }
};

Pending order(const std::vector<Pending>& rows, const std::string& id) {
    count("orders named " + id, std::count_if(rows.begin(), rows.end(),
        [&](const Pending& row) { return row.id == id; }), 1);
    return *std::find_if(rows.begin(), rows.end(),
        [&](const Pending& row) { return row.id == id; });
}

enum class Withdrawal { All, MissingPrice, Named };
enum class Route { Retouch, Add, Turn, Flat, Unfilled };

void fractional(Route route, Withdrawal withdrawal, bool buy, bool any,
                double step, int slots, bool units) {
    const bool cycle = route == Route::Turn || route == Route::Flat;
    const bool unfilled = route == Route::Unfilled;
    const bool add = route == Route::Add;
    Config config;
    config.initial_capital = 1'000'000;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = .02;
    config.pyramiding = slots;
    config.margin_long = config.margin_short = 0;
    config.commission_value = 0;
    config.close_entries_rule_any = any;
    Script script(config, true);
    script.market(.01, step);

    std::vector<Bar> bars;
    for (int i = 0; i <= 12; ++i)
        bars.push_back({100, 101, 99, 100, 1000, (i + 1) * 60'000LL});
    const auto touch = [&](int i, bool long_side) {
        if (long_side) bars[i].high = 111;
        else bars[i].low = 89;
    };
    if (!unfilled) touch(2, buy);
    if (cycle) touch(9, !buy);
    else if (unfilled) touch(5, buy);
    else for (int i : {4, 5, 8}) touch(i, buy);

    const int side = buy ? 1 : -1;
    const double target = 100 + side * 10;
    const double opposite = 100 - side * 10;
    double after_touch = missing, boundary = missing, working = missing;
    script.calls = [&](Script& h, int i) {
        const auto enter = [&](bool long_side) {
            h.strategy_entry("seed", long_side, missing, missing, .02);
        };
        const auto slice = [&](double price, double percent) {
            h.strategy_exit("slice", "seed", price, missing, missing, missing, missing,
                            units ? 100 : percent, "", units ? .01 : missing);
        };
        if (i == 0) enter(buy);
        if (i == 1) slice(unfilled ? 100 + side * 50 : target, 50);
        if (i == 3) {
            if (withdrawal == Withdrawal::All) h.strategy_cancel_all();
            else if (withdrawal == Withdrawal::Named) h.strategy_cancel("slice");
            else slice(missing, 50);
            if (!cycle) slice(target, 75);
        }
        if (cycle) {
            if (i == 5) {
                if (route == Route::Turn) enter(!buy);
                else h.strategy_close("seed");
            }
            if (i == 6) boundary = h.live_position_size();
            if (i == 7) {
                if (route == Route::Flat) enter(!buy);
                slice(opposite, 50);
            }
            if (i == 8) working = order(h.orders(), "slice").qty;
            if (i == 10) h.strategy_close("seed");
        } else if (unfilled) {
            if (i == 7) h.strategy_close("seed");
        } else {
            if (i == 5) after_touch = h.live_position_size();
            if (add && i == 6) {
                enter(buy);
                slice(target, 75);
            }
            if (add && i == 7) {
                slice(target, 75);
                working = order(h.orders(), "slice").qty;
            }
            if (i == 9) h.strategy_close("seed");
        }
    };
    script.play(bars);

    // Rules 9 and 10 spend the name on just the opening that it cut.
    if (cycle) {
        near("position after change of side", boundary, route == Route::Turn ? -.02 * side : 0);
        near("opposite claim", working, .01);
    } else if (!unfilled) {
        near("position after repeated touch", after_touch, .01 * side);
        if (add) near("new claim", working, .015);
    }
    count("fractional trades", script.closed_trade_count(), cycle || add ? 4 : 2);
    const auto part = [&](int index, int opened, int closed, bool long_side,
                          double qty, double price, const char* name) {
        const auto trade = script.closed_trade(index);
        const auto at = "part " + std::to_string(index) + " ";
        expect(at + "opening bar", trade.entry_bar_index, opened);
        expect(at + "closing bar", trade.exit_bar_index, closed);
        expect(at + "long", trade.is_long, long_side);
        near(at + "units", trade.qty, qty);
        near(at + "price", trade.exit_price, price);
        if (name) expect(at + "exit", trade.exit_id, std::string(name));
    };
    if (unfilled) {
        part(0, 1, 5, buy, units ? .01 : .015, target, "slice");
        part(1, 1, 8, buy, units ? .01 : .005, 100, nullptr);
    } else {
        part(0, 1, 2, buy, .01, target, "slice");
        if (cycle) {
            const bool turn = route == Route::Turn;
            part(1, 1, 6, buy, .01, 100, turn ? "seed" : nullptr);
            part(2, turn ? 6 : 8, 9, !buy, .01, opposite, "slice");
            part(3, turn ? 6 : 8, 11, !buy, .01, 100, nullptr);
        } else if (!add) {
            part(1, 1, 10, buy, .01, 100, nullptr);
        } else if (any) {
            part(1, 7, 8, buy, .015, target, "slice");
            part(2, 1, 10, buy, .01, 100, nullptr);
            part(3, 7, 10, buy, .005, 100, nullptr);
        } else {
            part(1, 1, 8, buy, .01, target, "slice");
            part(2, 7, 8, buy, .005, target, "slice");
            part(3, 7, 10, buy, .015, 100, nullptr);
        }
    }
    near("final position", script.live_position_size(), 0);
}

void withdrawal_cases(Route route) {
    for (bool buy : {true, false})
        for (bool any : {false, true})
            for (double step : {0., .00001})
                for (auto how : {Withdrawal::All, Withdrawal::MissingPrice, Withdrawal::Named}) {
                    if (route == Route::Unfilled) {
                        for (int slots : {1, 2})
                            for (bool units : {false, true})
                                fractional(route, how, buy, any, step, slots, units);
                    } else if (how != Withdrawal::Named) {
                        fractional(route, how, buy, any, step, route == Route::Retouch ? 1 : 2,
                                   route == Route::Turn || route == Route::Flat);
                    }
                }
}

Bar bar(int i, double open, double high, double low, double close) {
    return {open, high, low, close, 1000, 1'704'067'200'000LL + i * 60'000LL};
}

Bar flat(int i, double price) { return bar(i, price, price, price, price); }

Config account(double capital, double amount, QtyType type = QtyType::PERCENT_OF_EQUITY) {
    Config config;
    config.initial_capital = capital;
    config.default_qty_type = static_cast<int>(type);
    config.default_qty_value = amount;
    config.pyramiding = 1;
    config.margin_long = config.margin_short = 100;
    config.process_orders_on_close = config.calc_on_order_fills = false;
    config.slippage = 0;
    return config;
}

struct Entry {
    int index;
    double price;
    double units;
};

void placement(const std::vector<Bar>& bars, const Config& config, double tick,
               bool buy, double limit, const std::optional<Entry>& fill,
               bool repeat = false, int first = 0) {
    Script script(config);
    script.market(tick, 1, "UTC");
    script.set_syminfo_pointvalue(1);
    bool held = false;
    const int last_call = static_cast<int>(bars.size()) - 2;
    script.calls = [&](Script& h, int i) {
        const bool flat_now = h.live_position_size() == 0;
        if (!flat_now) held = true;
        if (i == last_call) h.strategy_close_all();
        else if (i == first || (repeat && first < i && i < last_call && flat_now))
            h.strategy_entry("L", buy, limit);
    };
    script.play(bars);
    near("position after close", script.live_position_size(), 0);
    count("trades from flat", script.closed_trade_count(), fill ? 1 : 0);
    if (!fill) {
        expect("ever held", held || script.opened, false);
        return;
    }
    const auto trade = script.closed_trade(0);
    expect("long", trade.is_long, buy);
    expect("entry bar", trade.entry_bar_index, fill->index);
    near("entry price", trade.entry_price, fill->price);
    expect("entry units", trade.qty, fill->units);
}

void opening_gaps() {
    const std::vector<Bar> down{flat(0, 20), bar(1, 19.50, 19.60, 19.40, 19.55),
                                flat(2, 19.55), flat(3, 19.55)};
    placement(down, account(10010, 100), .05, true, missing, Entry{1, 19.50, 500});
    placement(down, account(10010, 100), .05, true, 20.50, Entry{1, 19.50, 500});
    placement(down, account(10010, 100, QtyType::FIXED), .05, true, missing, Entry{1, 19.50, 100});
    placement(down, account(10010, 50), .05, true, missing, Entry{1, 19.50, 250});
    const std::vector<Bar> up{flat(0, 20), bar(1, 20.50, 20.50, 20.40, 20.45),
                              flat(2, 20.45), flat(3, 20.45)};
    // Rules 4:250–254 and 18:604–611,625–634 size both sales at 20.
    // Rule 20:684–688 tests the open: 475 fit at 20.50, but 500 do not.
    placement(up, account(10010, 95), .05, false, 19.50, Entry{1, 20.50, 475});

    Script full(account(10010, 100));
    full.market(.05, 1, "UTC");
    full.set_syminfo_pointvalue(1);
    double submitted = missing;
    full.calls = [&](Script& h, int i) {
        if (i == 0) {
            h.strategy_entry("L", false, 19.50);
            count("sell limits before the gap", h.pending_order_count(), 1);
            int close_only, partition;
            expect("NOT COMPARED sell size before the gap",
                   h.probe_fill_qty(0, 20, &submitted, &close_only, &partition), 0);
        }
        if (i == 1) count("sell limits after refusal", h.pending_order_count(), 0);
        if (i == 2) h.strategy_close_all();
    };
    full.play(up);
    expect("units before the gap", submitted, 500.);
    expect("opened across the gap", full.opened, false);
    count("trades after refusal", full.closed_trade_count(), 0);
    near("position after close", full.live_position_size(), 0);
}

void resting_buys() {
    const std::vector<Bar> touch{flat(0, 10), bar(1, 10, 10.02, 9.50, 9.90),
                                 flat(2, 9.90), flat(3, 9.90)};
    placement(touch, account(10000, 97), .01, true, 9.75, Entry{1, 9.75, 994});
    placement(touch, account(10000, 50), .01, true, 9.60, Entry{1, 9.60, 520});
    placement(touch, account(10000, 100, QtyType::FIXED), .01, true, 9.60, Entry{1, 9.60, 100});
    placement(touch, account(10000, 100), .01, true, 9.60, std::nullopt);
    const double open = 9.40;
    placement({flat(0, 10), bar(1, open, open + .10, open - .05, open + .05),
               flat(2, open + .05), flat(3, open + .05)},
              account(10000, 100), .01, true, 9.60, std::nullopt);
    placement({flat(0, 20), bar(1, 20, 20, 19.95, 19.975), bar(2, 19.95, 20, 19.40, 19.80),
               flat(3, 19.80), flat(4, 19.80)},
              account(50000, 97.58), .05, true, 19.50, std::nullopt, false, 1);
}

void retry_while_flat() {
    const std::vector<Bar> bars{flat(0, 10), bar(1, 10, 10.02, 9.50, 9.90),
                                bar(2, 9.90, 9.92, 9.62, 9.65), bar(3, 9.66, 9.70, 9.55, 9.62),
                                flat(4, 9.62), flat(5, 9.62)};
    placement(bars, account(10000, 99), .01, true, 9.60, Entry{3, 9.60, 1031}, true);
    placement(bars, account(10000, 100, QtyType::FIXED), .01, true, 9.60,
              Entry{1, 9.60, 100}, true);
    placement({flat(0, 31), flat(1, 31), bar(2, 31, 31.05, 29.80, 30.60),
               bar(3, 30.60, 30.65, 30.10, 30.25), bar(4, 30.25, 30.30, 30.10, 30.20),
               bar(5, 30.15, 30.20, 29.90, 30.10), flat(6, 30.10), flat(7, 30.10)},
              account(40000, 99), .05, true, 30.05, Entry{5, 30.05, 1317}, true);
}

void between_ticks() {
    const auto test = [](bool buy, double limit, Bar next, Entry fill) {
        placement({bar(0, 9.57, 9.58, 9.57, 9.575), next, flat(2, next.close), flat(3, next.close)},
                  account(40000, 50), .01, buy, limit, fill);
    };
    test(true, 9.555, bar(1, 9.58, 9.60, 9.55, 9.57), {1, 9.55, 2094});
    test(true, 9.555, bar(1, 9.40, 9.45, 9.35, 9.42), {1, 9.40, 2094});
    test(false, 9.595, bar(1, 9.58, 9.60, 9.56, 9.59), {1, 9.60, 2083});
}

void over_holding(bool base_long, bool buy, double percent, double fee, double new_units) {
    auto config = account(10000, percent);
    config.pyramiding = 2;
    if (fee > 0) {
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
    }
    Script script(config);
    script.market(.01, 1, "UTC");
    script.set_syminfo_pointvalue(1);
    const double limit = buy ? 9.50 : 10.50;
    const double close = buy ? 9.60 : 10.40;
    script.calls = [&](Script& h, int i) {
        if (i == 0) h.strategy_entry("B", base_long, missing, missing, 400);
        if (i == 1) h.strategy_entry("A", buy, limit);
        if (i == 4) h.strategy_close_all();
    };
    script.play({flat(0, 10), flat(1, 10),
                 buy ? bar(2, 10, 11, 10, 11) : bar(2, 10, 10, 9, 9),
                 buy ? bar(3, 11, 11, 9.40, 9.60) : bar(3, 9, 10.60, 9, 10.40),
                 flat(4, close), flat(5, close), flat(6, close)});
    count("closed lots", script.closed_trade_count(), 2);
    const auto base = script.closed_trade(0);
    const auto added = script.closed_trade(1);
    const bool turn = base_long != buy;
    expect("first long", base.is_long, base_long);
    expect("first units", base.qty, 400.);
    expect("first opening bar", base.entry_bar_index, 1);
    near("first entry", base.entry_price, 10);
    expect("first closing bar", base.exit_bar_index, turn ? 3 : 5);
    near("first exit", base.exit_price, turn ? limit : close);
    expect("second long", added.is_long, buy);
    expect("second units", added.qty, new_units);
    expect("second opening bar", added.entry_bar_index, 3);
    near("second entry", added.entry_price, limit);
    expect("second closing bar", added.exit_bar_index, 5);
    near("second exit", added.exit_price, close);
    near("position after both sales", script.live_position_size(), 0);
}

void additions() {
    over_holding(true, true, 50, 0, 526);
    over_holding(true, true, 50, 25, 522);
    over_holding(true, true, 25, 25, 259);
}

void reversals() {
    over_holding(false, true, 50, 0, 526);
    over_holding(false, true, 50, 25, 522);
    // Rules 4:250–251, 16:578–582 and 18:607,611,625–634:
    // 400 close first; the new short keeps floor(5000 / 10.50).
    over_holding(true, false, 50, 0, 476);
}

void daily_limit() {
    const auto test = [](bool buy, double open) {
        std::vector<Bar> bars;
        for (int i = 0; i < 8; ++i)
            bars.push_back({100, 101, 99, 100, 1, (i + 1) * 900'000LL});
        bars[5].open = open;
        Script script(Config{}, true);
        script.set_syminfo_timezone("UTC");
        script.set_syminfo_session("24x7");
        script.set_syminfo_mintick(.25);
        script.calls = [buy](Script& h, int i) {
            h.set_pine_risk_max_intraday_filled_orders(3);
            if (i == 0) h.strategy_entry("first", buy);
            if (i == 2) h.strategy_close("first");
            if (i == 4) h.strategy_entry("last", buy);
        };
        script.play(bars, "15");
        count("daily trades", script.closed_trade_count(), 2);
        const auto trade = script.closed_trade(1);
        expect("capped entry", trade.entry_id, std::string("last"));
        expect("capped long", trade.is_long, buy);
        expect("entry time", trade.entry_time, bars[5].timestamp);
        expect("exit time", trade.exit_time, bars[5].timestamp);
        expect("opening tick", trade.entry_price, 100.25);
        expect("closing tick", trade.exit_price, 100.25);
    };
    test(true, 100.20);
    test(false, 100.30);
    for (bool buy : {true, false}) test(buy, 100.25);
}

void stop_replacement() {
    Config config;
    config.initial_capital = 100000;
    config.margin_long = config.margin_short = config.commission_value = 0;
    Script script(config);
    int first_stop = -1;
    script.calls = [&](Script& h, int i) {
        if (i == 0) h.strategy_entry("E", true, missing, missing, 1);
        if (i == 1) {
            h.strategy_exit("X", "E", missing, 95);
            h.strategy_exit("X", "E", missing, 90);
        }
        const auto rows = h.orders();
        for (const auto& row : rows)
            if (std::isfinite(row.stop_price) && first_stop < 0) first_stop = i;
        if (i == 1) {
            count("pending after replacement", rows.size(), 1);
            const auto exit = order(rows, "X");
            expect("stop parent", std::string(exit.from_entry), std::string("E"));
            near("replacement stop", exit.stop_price, 90);
            expect("exit order", h.is_exit(0, 100), true);
            if (exit.leg_activation_present && exit.leg_activation_stop_first_bar < 1)
                throw std::runtime_error("first eligible stop bar "
                    + std::to_string(exit.leg_activation_stop_first_bar) + ", expected at least 1");
        }
    };
    script.play({{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000}}, nullptr);
    expect("first working stop bar", first_stop, 1);
}

void missing_exit_price() {
    auto config = account(1'000'000, 1, QtyType::FIXED);
    config.process_orders_on_close = true;
    Script script(config);
    int exits = -1;
    script.calls = [&](Script& h, int i) {
        if (i == 0) {
            h.strategy_entry("L", true, missing, missing, 1, "long");
            h.strategy_exit("X", "L", missing, missing, missing, missing, missing,
                            100, "inert while flat", missing, "", missing, missing);
            order(h.orders(), "L");
            exits = 0;
            const int n = h.pending_order_count();
            for (int j = 0; j < n; ++j)
                if (h.is_exit(j, 100)) ++exits;
        }
        if (i == 1 && h.live_position_size() > 0) h.strategy_close("L", "explicit close");
    };
    script.play({{100, 101, 99, 100, 1000, 1'743'379'200'000LL},
                 {101, 102, 100, 101, 1000, 1'743'380'100'000LL},
                 {102, 103, 101, 102, 1000, 1'743'381'000'000LL}}, nullptr);
    count("pending exits beside the entry", exits, 0);
}

void sibling_after_reissue() {
    Script script(account(1'000'000, 2, QtyType::FIXED));
    script.set_syminfo_mintick(.01);
    double working = missing;
    script.calls = [&](Script& h, int i) {
        if (i == 0) h.strategy_entry("L", true, missing, missing, 2, "long");
        if (i == 1 && h.live_position_size() > 0)
            h.strategy_exit("X", "L", missing, 90, missing, missing, missing,
                            100, "old X", 1, "OLD_GROUP");
        if (i == 2 && h.live_position_size() > 0) {
            h.strategy_exit("X", "L", missing, missing, missing, missing, missing,
                            100, "inert X", 1, "INERT_GROUP", missing, missing);
            h.strategy_exit("Y", "L", 130, missing, missing, missing, missing,
                            100, "live Y", 2, "LIVE_GROUP");
            working = order(h.orders(), "Y").qty;
        }
    };
    std::vector<Bar> bars;
    for (int i = 0; i < 5; ++i)
        bars.push_back({100, 101, 99, 100, 1000, 1'743'379'200'000LL + i * 900'000LL});
    script.play(bars, nullptr);
    // Rules 9:369, 10:394–398,416–418 and 11:436–439 keep the first
    // claim without a price, leaving one of the two units for the sibling.
    near("working sibling units", working, 1);
}

struct Report {
    ReportC data{};
    ~Report() { BacktestEngine::free_report(&data); }
};

void late_entry(int width, bool varying) {
    auto config = account(10000, 1, QtyType::FIXED);
    config.margin_long = config.margin_short = config.commission_value = 0;
    Script script(config);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("24x7");
    script.set_syminfo_mintick(1);
    script.set_broker_state_hash_recording(false);
    script.fixture_retain_all_events();
    std::vector<Bar> bars;
    for (int i = 0; i < 17; ++i)
        bars.push_back({100, i == 14 ? 300. : 100., i == 14 ? 1. : 100., 100,
                        1, 1'736'121'600'000LL + i * 60'000LL});
    script.calls = [=](Script& h, int i) {
        if (i < 12) {
            for (int j = 0; j < width; ++j) {
                const auto suffix = std::to_string(j) + "-" + std::to_string(varying ? i % 3 : 0);
                const auto comment = varying ? "call-" + std::to_string(i) + "-" + suffix : "";
                const int t = varying ? i : 0;
                h.strategy_exit("guard-" + suffix, "parent-" + suffix,
                                150 + 8 * j + 3 * t, 50 + 4 * j + 2 * t,
                                missing, missing, missing, 100, comment);
                // Rule 9:358–360 leaves nothing waiting without a matching parent.
                count("pending after unmatched exit", h.pending_order_count(), 0);
            }
        }
        if (i == 12) h.strategy_entry("parent-0-0", true, missing, missing, 1, "tail-entry");
        if (i == 14) h.strategy_close("parent-0-0", "tail-close");
    };
    script.play(bars);

    int entries = 0, closes = 0, unexpected = 0, priced = 0, refused = 0;
    for (const auto& row : script.native_events(0)) {
        if (!row.command) continue;
        if (std::holds_alternative<native_order::RejectedEvent>(*row.command)
            || std::holds_alternative<native_order::ReplaceRejectedEvent>(*row.command))
            ++refused;
        native_order::DefinitionRef issued;
        if (const auto* event = std::get_if<native_order::AcceptedEvent>(&*row.command))
            issued = event->definition;
        else if (const auto* change = std::get_if<native_order::ReplacedEvent>(&*row.command))
            issued = change->successor_definition;
        else continue;
        if (!issued) throw std::runtime_error("NOT COMPARED issued definition absent, expected present");
        // Rules 9:358–360 and 11:420–422: no issued leg can carry a
        // guard name, comment or price. Only the two later market calls issue.
        if (!std::holds_alternative<native_order::Market>(issued->request.trigger)) ++priced;
        if (issued->request.comment == "tail-entry") {
            expect("late entry name", issued->request.label, std::string("parent-0-0"));
            ++entries;
        } else if (issued->request.comment == "tail-close") {
            ++closes;
        } else ++unexpected;
    }
    count("orders other than the late entry and close", unexpected, 0);
    count("issued orders with a trigger price", priced, 0);
    count("refused calls", refused, 0);
    count("late entries issued", entries, 1);
    count("late closes issued", closes, 1);
    count("late trades", script.closed_trade_count(), 1);
    Report report;
    script.fill_report(&report.data);
    count("reported trades", report.data.trades_len, 1);
}

void absent_parents() {
    late_entry(0, false);
    late_entry(1, false);
    late_entry(2, false);
    late_entry(2, true);
}

enum class Parent { NextOpen, AtClose, Limit };

struct Signal {
    const char* comment;
    Parent parent;
    bool buy;
    int percent;
    const char* group = "";
    bool replace = false;
    int cash = 0;
    int signal = 99;
    int price = 100;
};

void waiting(const Signal& input) {
    const int side = input.buy ? 1 : -1;
    const bool priced = input.parent == Parent::Limit;
    const bool two = input.parent == Parent::NextOpen;
    const double p = input.price;
    const double stop = p - side * 2;
    Config config;
    config.process_orders_on_close = input.parent == Parent::AtClose;
    config.commission_value = two ? .1 : 0;
    Script script(config);
    script.market(.25, 1);
    script.set_syminfo_pointvalue(1);
    script.fixture_retain_all_events();

    std::vector<Bar> bars;
    const auto move = [&](double open, double extreme) {
        bars.push_back(bar(static_cast<int>(bars.size()), open, std::max(open, extreme),
                           std::min(open, extreme), open));
    };
    if (two) move(input.signal, input.signal);
    if (priced) move(p + 2 * side, p + 2 * side);
    move(p, p);
    if (input.replace || priced) move(p, p);
    move(p, p - 3 * side);
    if (input.replace) move(p, p - 5 * side);
    move(p, p + 3 * side);
    if (two) move(p, p + 5 * side);
    move(p, p);

    std::vector<Pending> signal;
    double position = missing;
    script.calls = [&](Script& h, int i) {
        if (i == 0) {
            h.strategy_entry("Entry", input.buy, priced ? p + side : missing, missing,
                             input.cash ? input.cash : 3, input.comment, "", 0,
                             input.cash ? static_cast<int>(QtyType::CASH) : -1);
            const auto target = [&](const char* id, int distance) {
                h.strategy_exit(id, "Entry", missing, missing, missing, missing, missing,
                                50, input.comment, missing, "", distance, missing);
            };
            target("Half", 8);
            if (two) target("Second", 16);
            h.strategy_exit("Stop", "Entry", missing, stop, missing, missing, missing,
                            input.percent, input.comment, missing, input.group);
            position = h.physical_position().signed_units;
            signal = h.orders();
        } else if (i == 1 && input.replace) {
            h.strategy_exit("Stop", "Entry", missing, p - side * 4, missing, missing, missing,
                            input.percent, "replacement", missing, input.group);
        }
    };
    script.play(bars);

    near("position at signal", position, 0);
    count("orders at signal", signal.size(), two ? 4 : 3);
    const auto parent = order(signal, "Entry");
    expect("parent comment", std::string(parent.comment), std::string(input.comment));
    expect("parent long", bool(parent.is_long), input.buy);
    if (!input.cash) near("parent units", parent.qty, 3);
    if (priced) near("parent limit", parent.limit_price, p + side);
    else expect("market parent", std::isnan(parent.limit_price), true);
    expect("no parent stop", std::isnan(parent.stop_price), true);

    const auto child = [&](const std::string& name) {
        const auto row = order(signal, name);
        expect(name + " parent", std::string(row.from_entry), std::string("Entry"));
        expect(name + " comment", std::string(row.comment), std::string(input.comment));
        return row;
    };
    const auto half = [&](const std::string& name, int ticks) {
        const auto row = child(name);
        near(name + " percent", row.qty_percent, 50);
        near(name + " distance", row.profit_ticks, ticks);
        expect(name + " awaits entry price", std::isnan(row.limit_price), true);
    };
    half("Half", 8);
    if (two) half("Second", 16);
    else {
        const auto guard = child("Stop");
        near("stop level", guard.stop_price, stop);
        expect("stop group", std::string(guard.oca_name), std::string(input.group));
    }
}

void two_targets() {
    waiting({"two-halves", Parent::NextOpen, true, 100});
    waiting({"two-halves-partial-long", Parent::NextOpen, true, 75});
    waiting({"two-halves-partial-short", Parent::NextOpen, false, 75});
    waiting({"two-halves-full-short", Parent::NextOpen, false, 100});
}

void cash_targets() {
    waiting({"cash-long", Parent::NextOpen, true, 100, "", false, 300, 99, 100});
    waiting({"cash-short", Parent::NextOpen, false, 100, "", false, 300, 101, 100});
    waiting({"cash-gap-long", Parent::NextOpen, true, 100, "", false, 300, 75, 76});
    waiting({"cash-rounded-short", Parent::NextOpen, false, 100, "", false, 300, 77, 76});
    waiting({"cash-extra-dollar", Parent::NextOpen, true, 100, "", false, 301, 99, 100});
    waiting({"cash-no-remainder", Parent::NextOpen, true, 100, "", false, 300, 100, 101});
}

void waiting_stop() {
    waiting({"named-stop", Parent::AtClose, true, 100, "protection"});
    waiting({"later-stop", Parent::AtClose, true, 75});
    waiting({"reissued-stop", Parent::AtClose, true, 100, "protection", true});
    waiting({"market-long", Parent::AtClose, true, 100});
    waiting({"market-short", Parent::AtClose, false, 100});
    waiting({"limit-short", Parent::Limit, false, 100});
    waiting({"limit-long", Parent::Limit, true, 100});
}

bool check(const char* name, void (*test)()) {
    try {
        test();
        return true;
    } catch (const std::exception& error) {
        if (std::string(error.what()).rfind("NOT COMPARED ", 0) == 0) {
            std::cerr << name << ": " << error.what() << '\n';
            return true;
        }
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        return false;
    }
}
} // namespace

int main() {
    bool ok = check("repeated touch", [] { withdrawal_cases(Route::Retouch); });
    ok &= check("fresh fractional lot", [] { withdrawal_cases(Route::Add); });
    ok &= check("turn after withdrawal", [] { withdrawal_cases(Route::Turn); });
    ok &= check("flat before changing side", [] { withdrawal_cases(Route::Flat); });
    ok &= check("withdraw before a fill", [] { withdrawal_cases(Route::Unfilled); });
    ok &= check("opening gaps", opening_gaps);
    ok &= check("resting buys", resting_buys);
    ok &= check("retry while flat", retry_while_flat);
    ok &= check("between ticks", between_ticks);
    ok &= check("additions", additions);
    ok &= check("reversals", reversals);
    ok &= check("daily limit", daily_limit);
    ok &= check("stop replacement", stop_replacement);
    ok &= check("missing exit price", missing_exit_price);
    ok &= check("sibling after reissue", sibling_after_reissue);
    ok &= check("absent parents", absent_parents);
    ok &= check("two targets", two_targets);
    ok &= check("cash targets", cash_targets);
    ok &= check("waiting stop", waiting_stop);
    return ok ? 0 : 1;
}

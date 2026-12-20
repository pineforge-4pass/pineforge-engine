// SPDX-License-Identifier: Apache-2.0
#include <pineforge/compat/pine/trail_ticks.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

void count(const std::string& what, std::int64_t actual, std::int64_t expected) {
    require(actual == expected, "NOT COMPARED " + what + " " + std::to_string(actual)
                                + "/" + std::to_string(expected));
}

void completed(const Host& host, int bars) {
    require(!host.last_run_status() && host.last_error().empty(),
            "NOT COMPARED status " + std::to_string(host.last_run_status())
            + "/0, error '" + host.last_error() + "'/''");
    count("script bars", host.script_bars_processed(), bars);
}

source::PineStrategyConfig settings(double qty) {
    source::PineStrategyConfig config;
    config.initial_capital = 1'000'000;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = qty;
    config.commission_type = static_cast<int>(CommissionType::PERCENT);
    config.commission_value = 0;
    config.slippage = 0;
    config.process_orders_on_close = false;
    config.calc_on_order_fills = false;
    return config;
}

Bar bar(int i, double open, double high, double low, double close) {
    return {open, high, low, close, 1000, 1775088000000LL + i * 900000LL};
}

enum class Path { loss, profit, trail, repeat, market };

struct Plan {
    Path path;
    bool waiting = false;
    bool both = false;
    int first = 0;
};

constexpr std::array<double, 5> bases{400, 700, 1200, 800, 440};

double base(const Plan& plan, int slot) {
    return bases[(plan.first + slot) % bases.size()];
}

std::vector<Bar> series(const Plan& plan, int slots) {
    std::vector<Bar> bars;
    for (int slot = 0; slot < slots; ++slot) {
        const int i = 7 * slot;
        const double b = base(plan, slot);
        const double rest = b + (plan.path == Path::loss ? -35 : plan.path == Path::profit ? 40
                               : plan.path == Path::market ? 8 : 12);
        const auto quiet = [&](int step, double p) {
            bars.push_back(bar(i + step, p, p + 2, p - 2, p));
        };
        quiet(0, b);
        if (plan.path == Path::market) {
            bars.push_back(bar(i + 1, b + 1.3, b + 3, b + 1, b + 2));
            bars.push_back(bar(i + 2, b + 2, b + 4, b + 1, b + 3));
            bars.push_back(bar(i + 3, b + 7.6, b + 9, b + 6, rest));
        } else {
            quiet(1, b + 5);
            if (plan.path == Path::loss) {
                bars.push_back(bar(i + 2, b + 5, b + 6, b - 40, rest));
                quiet(3, rest);
            } else if (plan.path == Path::profit) {
                bars.push_back(bar(i + 2, b + 5, b + 45, b + 4, rest));
                quiet(3, rest);
            } else {
                const double high = b + (plan.path == Path::repeat ? 44 : 45);
                bars.push_back(bar(i + 2, b + 5, b + 45, b + 5, b + 45));
                bars.push_back(bar(i + 3, high, high, b + 10, rest));
            }
        }
        quiet(4, rest);
        quiet(5, rest);
        const double next = slot + 1 < slots ? base(plan, slot + 1) : rest;
        bars.push_back(bar(i + 6, rest, std::max(rest, next) + 1, std::min(rest, next) - 1, next));
    }
    return bars;
}

struct SeriesHost final : Host {
    Plan plan;

    SeriesHost(Plan plan, double tick, bool table) : plan(plan) {
        auto config = settings(1);
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(2);
        if (table) {
            const double thresholds[]{500, 1000};
            const double ticks[]{0.5, 1, 5};
            set_price_tick_table(thresholds, ticks, 2);
        }
    }

    void on_source_bar(const Bar& current) override {
        const int i = pine_bar_index();
        const int step = i % 7;
        const auto slot = std::to_string(i / 7);
        const auto entry = "e" + slot;
        const auto exit = "x" + slot;
        if (step == 0)
            strategy_entry(entry, true, none, plan.waiting ? current.close + 5 : none, 1);

        if (plan.path == Path::market) {
            if (step == 2) strategy_close_all();
        } else if (plan.path == Path::trail || plan.path == Path::repeat) {
            if (step == 1 || (step == 2 && plan.path == Path::repeat))
                strategy_exit(exit, entry, none, none, 4, 4, none, 100);
        } else if (step == (plan.waiting ? 0 : 1)) {
            const double profit = plan.both || plan.path == Path::profit ? 6 : none;
            const double loss = plan.both || plan.path == Path::loss ? 6 : none;
            strategy_exit(exit, entry, none, none, none, none, none, 100, {}, none, {}, profit, loss);
        }
    }

    double profit() const { return net_profit(); }
};

struct Grid {
    double tick, stop, limit, trail, buy, sell, money;
};

// Offsets from each base on the three constant grids. Rules 1, 12 and 13.
constexpr Grid grids[]{
    {0.5, 2, 8, 43, 1.5, 7.5, 60},
    {1, -1, 11, 41, 1, 8, 70},
    {5, -25, 35, 25, 0, 10, 100},
};

void exercise(Plan plan) {
    const int slots = plan.both ? 1 : 5;
    const auto bars = series(plan, slots);
    const bool market = plan.path == Path::market;
    const bool relative = plan.path == Path::loss || plan.path == Path::profit;
    const auto run = [&](const Grid* grid) {
        SeriesHost host(plan, grid ? grid->tick : 0.01, !grid);
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
        completed(host, 7 * slots);
        count("closed trades", host.closed_trade_count(), slots);
        double money = 0;
        for (int slot = 0; slot < slots; ++slot) {
            const auto trade = host.closed_trade(slot);
            const auto suffix = std::to_string(slot);
            const auto where = (grid ? "tick " + std::to_string(grid->tick) : "table")
                               + ", slot " + suffix;
            const auto exit = market ? "Close position order" : "x" + suffix;
            require(trade.entry_id == "e" + suffix && trade.exit_id == exit,
                    where + ": got " + trade.entry_id + "/" + trade.exit_id);
            require(trade.is_long && trade.qty == 1 && !trade.open_at_end
                    && trade.exit_from_bracket == !market, where + ": wrong lot or exit kind");
            require(trade.entry_bar_index == 7 * slot + 1, where + ": wrong entry bar");
            if (grid || !plan.waiting)
                require(trade.exit_bar_index == 7 * slot + (relative ? 2 : 3),
                        where + ": wrong exit bar");
            const double b = base(plan, slot);
            if (!market)
                require(trade.entry_price == b + 5, where + ": wrong entry price");
            if (grid) {
                const double sale = market ? grid->sell : plan.path == Path::loss ? grid->stop
                                  : plan.path == Path::profit ? grid->limit : grid->trail;
                require(trade.exit_price == b + sale, where + ": wrong exit price");
                if (market) {
                    require(trade.entry_price == b + grid->buy, where + ": wrong market price");
                    money += (trade.exit_price - trade.entry_price) * trade.qty * 2;
                }
            }
        }
        if (grid && market) {
            require(host.profit() == grid->money, "wrong net profit");
            require(money == grid->money, "wrong sum of trades");
        }
    };
    run(nullptr);
    if (!plan.both)
        for (const auto& grid : grids) run(&grid);
}

struct TrailHost final : Host {
    bool buy;
    double points, delta;
    bool rounded;
    int entered = -1;
    double start = none;
    double best = none;
    double stop = none;
    double held = none;

    TrailHost(bool buy, double points, double delta, bool rounded)
        : buy(buy), points(points), delta(delta), rounded(rounded) {
        configure_pine_strategy(settings(rounded ? 100 : 1));
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const char* id = buy ? "L" : "S";
        const double units = physical_position().signed_units;
        if (i == 0) strategy_entry(id, buy);
        if (units != 0 && entered < 0) {
            entered = i;
            const double price = std::isnan(delta) ? none : position_avg_price() + delta;
            strategy_exit(buy ? "LX" : "SX", id, none, none, points, 1, price);
        }
        if (units != 0 && entered >= 0 && i - entered >= (rounded ? 20 : 16))
            strategy_close(id, "timeout");
        if (i == (rounded ? 1 : 2)) {
            count("pending trail", pending_order_count(), 1);
            double limit = none;
            count("trail read", pending_order_effective_levels(0, &stop, &limit, &start), 0);
            best = pending_intent_view().trail_best_price();
            held = units;
        }
    }
};

void rounded_print(bool buy) {
    TrailHost host(buy, 2, none, true);
    const Bar bars[]{
        bar(0, 25, 25, 25, 25), bar(1, 25, 25, 25, 25),
        buy ? bar(2, 25, 25.019, 25, 25) : bar(2, 25, 25, 24.981, 25),
        buy ? bar(3, 25, 25.03, 25, 25) : bar(3, 25, 25, 24.97, 25),
    };
    host.run(bars, 4);
    completed(host, 4);
    require(std::isfinite(host.start), "no start price on the trail");
}

void fill_touch(bool buy, double points, double delta) {
    TrailHost host(buy, points, delta, false);
    const Bar bars[]{
        bar(0, 25, 25, 25, 25), bar(1, 25, 25, 25, 25),
        buy ? bar(2, 24.99, 25, 24.98, 24.99) : bar(2, 25.01, 25.02, 25, 25.01),
        buy ? bar(3, 25, 25.02, 25, 25) : bar(3, 25, 25, 24.98, 25),
    };
    host.run(bars, 4);
    completed(host, 4);
    require(std::floor(host.start / 0.01 + 0.5) == (buy ? 2501 : 2499),
            "start is not one tick beyond the fill");
    require(host.held == (buy ? 1 : -1) && std::isnan(host.best) && std::isnan(host.stop),
            "touching the fill started the trail");
    count("closed trades after crossing", host.closed_trade_count(), 1);
    require(host.closed_trade(0).exit_bar_index == 3 && host.live_position_size() == 0,
            "the later crossing and return did not close the lot");
}

void decimal_quantity() {
    struct Entry final : Host {
        double quantity = none;

        void on_source_bar(const Bar&) override {
            strategy_entry("fallback", true, none, none, 3124.9999995);
            count("pending entries", pending_order_count(), 1);
            pf_pending_order_v1_t order{};
            count("entry read", pending_intent_view().copy_v1(0, &order), 0);
            quantity = order.qty;
        }
    } host;
    host.configure_pine_strategy(settings(1));
    host.set_syminfo_metadata("qty_step", 1);
    const Bar input{1, 1, 1, 1, 1, 1700000040000LL};
    host.run(&input, 1, "1", "1", false);
    completed(host, 1);
    require(host.quantity == 3124, "explicit size crossed a whole step");
}

template<class Run>
bool check(const char* label, Run run) {
    try {
        run();
        std::cout << "PASS " << label << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << label << ": " << error.what() << '\n';
        return false;
    }
}
} // namespace

int main() {
    bool ok = check("stop after entry", [] { exercise({Path::loss}); });
    ok &= check("limit after entry", [] { exercise({Path::profit}); });
    ok &= check("stop with entry", [] { exercise({Path::loss, true}); });
    ok &= check("limit with entry", [] { exercise({Path::profit, true}); });
    ok &= check("both legs before a fall", [] { exercise({Path::loss, true, true, 2}); });
    ok &= check("both legs before a rise", [] { exercise({Path::profit, true, true, 2}); });
    ok &= check("trail across bands", [] { exercise({Path::trail}); });
    ok &= check("trail from the highest band", [] { exercise({Path::trail, false, false, 2}); });
    ok &= check("trail called again at the high", [] { exercise({Path::repeat}); });
    ok &= check("market round trip", [] { exercise({Path::market}); });
    ok &= check("long trail before a rounded high", [] { rounded_print(true); });
    ok &= check("short trail before a rounded low", [] { rounded_print(false); });
    ok &= check("long price just above the fill", [] {
        fill_touch(true, none, 0.004);
        fill_touch(true, none, 0.006);
    });
    ok &= check("short price just below the fill", [] {
        fill_touch(false, none, -0.004);
        fill_touch(false, none, -0.006);
    });
    ok &= check("fraction of a tick above the fill", [] { fill_touch(true, 0.4, none); });
    ok &= check("missing trail distance", [] {
        require(std::isnan(pineforge::compat::pine::trail_points_to_ticks(none, 0.01)),
                "missing distance became a tick count");
    });
    ok &= check("offset below a tick", [] {
        require(pineforge::compat::pine::trail_offset_to_ticks(0.9) == 0,
                "fractional offset became a whole tick");
    });
    ok &= check("size below a whole step", decimal_quantity);
    return ok ? 0 : 1;
}

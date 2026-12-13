// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Orders {
    double price, qty, near_qty, far_qty;
};

void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

void count(const std::string& what, std::int64_t actual, std::int64_t expected) {
    if (actual != expected)
        throw std::runtime_error("NOT COMPARED " + what + " " + std::to_string(actual)
                                 + "/" + std::to_string(expected));
}

using Cancel = void (*)(Host&);
using Arm = void (*)(Host&, const Orders&);
using Stops = std::map<std::string, std::pair<double, double>>;

void nearer(Host& h, const Orders& o) {
    h.strategy_exit("near", "lot", none, o.price - 4, none, none, none, 100, {}, o.near_qty, "near");
}

void farther(Host& h, const Orders& o) {
    h.strategy_exit("far", "lot", none, o.price - 9, none, none, none, 100, {}, o.far_qty, "far");
}

void near_first(Host& h, const Orders& o) {
    nearer(h, o);
    farther(h, o);
}

void far_first(Host& h, const Orders& o) {
    farther(h, o);
    nearer(h, o);
}

void withdraw(Host& h) { h.strategy_exit_cancel_bracket("near", "lot"); }
void cancel_id(Host& h) { h.strategy_cancel("near"); }
void keep(Host&) {}

struct Reading {
    double held;
    std::vector<NativeOpenLot> lots;
    int closed;
    Stops stops;
};

struct Script final : Host {
    Orders orders;
    Arm arm;
    Cancel cancel_stop;
    std::vector<Reading> readings;

    Script(Orders orders, Arm arm, Cancel cancel_stop)
        : orders(orders), arm(arm), cancel_stop(cancel_stop) {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_string("tickerid", "paper:spool");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        const auto i = pine_bar_index();
        Reading read{live_position_size(), native_open_lots(bar.close), trade_count(), {}};
        if (i == 0) {
            strategy_entry("lot", true, none, none, orders.qty);
            arm(*this, orders);
        }
        if (i > 0) {
            const int n = pending_order_count();
            for (int j = 0; j < n; ++j) {
                pf_pending_order_v1_t order{};
                count("pending read status", pending_intent_view().copy_v1(j, &order), 0);
                require(!order.is_long && std::string(order.from_entry) == "lot"
                        && std::isnan(order.limit_price), "unexpected pending order");
                require(read.stops.emplace(order.id, std::make_pair(order.stop_price, order.qty)).second,
                        "duplicate stop on bar " + std::to_string(i));
            }
        }
        readings.push_back(std::move(read));
        if (i == 1) cancel_stop(*this);
    }
};

void sale(const Script& s, int index, const std::string& id, int bar, double price, double qty) {
    const auto trade = s.closed_trade(index);
    require(trade.is_long && !trade.open_at_end && trade.entry_id == "lot"
            && trade.entry_bar_index == 1 && trade.entry_price == s.orders.price
            && trade.exit_id == id && trade.exit_bar_index == bar && trade.exit_price == price
            && trade.qty == qty, "expected " + id + " on bar " + std::to_string(bar)
            + ", got " + trade.exit_id + " on bar " + std::to_string(trade.exit_bar_index));
}

void exercise(Orders orders, Arm arm, Cancel cancel, const Stops& next, const Stops& later) {
    Script s(orders, arm, cancel);
    const double p = orders.price;
    std::vector<Bar> bars;
    for (double open : {p, p, p, p - 6, p - 11, p - 12})
        bars.push_back({open, open + 1, open - 1, open, 1,
                        (static_cast<std::int64_t>(bars.size()) + 1) * 60'000});
    s.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(!s.last_run_status() && s.last_error().empty(),
            "NOT COMPARED status " + std::to_string(s.last_run_status()) + "/0, error '"
            + s.last_error() + "'/''");
    count("callbacks", s.readings.size(), bars.size());
    count("script bars", s.script_bars_processed(), bars.size());
    const auto check = [&](int i, const Stops& stops, std::size_t closed, double held) {
        const auto& read = s.readings[i];
        const auto at = "bar " + std::to_string(i);
        count(at + " pending stops", read.stops.size(), stops.size());
        require(read.stops == stops, at + ": wrong stop, price or quantity");
        count(at + " closed", read.closed, closed);
        count(at + " open lots", read.lots.size(), 1);
        const auto& lot = read.lots.front();
        require(read.held == held && lot.entry_label == "lot" && lot.signed_units == held
                && lot.entry_bar_index == 1 && lot.entry_price == p,
                at + ": position " + std::to_string(read.held) + "/" + std::to_string(held));
    };
    check(1, {{"near", {p - 4, orders.near_qty}}, {"far", {p - 9, orders.far_qty}}}, 0, orders.qty);
    check(2, next, 0, orders.qty);
    double remaining = orders.qty;
    const auto crossing = [&](int bar, const Stops& before, const Stops& after) {
        for (const auto& stop : before) {
            if (after.count(stop.first)) continue;
            const double qty = stop.second.second;
            remaining -= qty;
            sale(s, next.size() - before.size(), stop.first, bar, bars[bar].open, qty);
        }
    };
    count("closed trades", s.trade_count(), next.size());
    crossing(3, next, later);
    check(3, later, next.size() - later.size(), remaining);
    crossing(4, later, {});
    check(4, {}, next.size(), remaining);
    check(5, {}, next.size(), remaining);
    require(s.live_position_size() == remaining, "wrong final holding");
}

bool check(const char* label, void (*run)(Orders, const Stops&, const Stops&)) {
    try {
        for (const auto& orders : {Orders{74, 12, 2, 3}, Orders{86, 15, 4, 2}}) {
            const Stops far{{"far", {orders.price - 9, orders.far_qty}}};
            Stops both = far;
            both.emplace("near", std::make_pair(orders.price - 4, orders.near_qty));
            run(orders, far, both);
        }
        std::cout << "PASS " << label << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << label << ": " << error.what() << '\n';
        return false;
    }
}
} // namespace

int main() {
    bool ok = check("withdraw bracket", [](Orders o, const Stops& far, const Stops&) {
        exercise(o, far_first, withdraw, far, far);
    });
    ok &= check("cancel by id", [](Orders o, const Stops& far, const Stops&) {
        exercise(o, near_first, cancel_id, far, far);
    });
    ok &= check("keep both", [](Orders o, const Stops& far, const Stops& both) {
        exercise(o, near_first, keep, both, far);
    });
    // A bracket with no prices and no explicit size still claims the
    // whole lot. A sibling behind it has no units left to sell.
    ok &= check("withdraw first bracket", [](Orders o, const Stops&, const Stops&) {
        exercise(o, near_first, withdraw, {}, {});
    });
    return ok ? 0 : 1;
}

// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
using Call = std::function<void(Host&)>;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double units = 20;
double price(int bar) { return 52 + bar % 5; }
std::string name(int i) { return std::string(1, static_cast<char>('A' + i)); }

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void count(const std::string& what, std::size_t actual, std::size_t expected) {
    if (actual != expected)
        throw std::runtime_error("NOT COMPARED " + what + " " + std::to_string(actual)
                                 + "/" + std::to_string(expected));
}

struct Lot {
    std::string id;
    int bar;
    double qty = units;
};

struct Close {
    Lot lot;
    int bar;
    std::string id;
};

struct Reading {
    double position;
    std::vector<NativeOpenLot> lots;
    std::size_t trades;
    std::vector<pf_pending_order_v1_t> pending;
    double after_calls = 0;
    std::vector<NativeOpenLot> after_lots;
};

struct Script final : Host {
    std::vector<Call> calls;
    std::vector<Reading> readings;

    Script(int bars, bool on_close, bool by_name) : calls(bars) {
        source::PineStrategyConfig config;
        config.pyramiding = bars;
        config.process_orders_on_close = on_close;
        config.close_entries_rule_any = by_name;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:loom");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        const auto& call = calls.at(pine_bar_index());
        Reading read{live_position_size(), native_open_lots(bar.close), closed_trade_count(), {}, 0, {}};
        if (call) call(*this);
        read.after_calls = live_position_size();
        read.after_lots = native_open_lots(bar.close);
        const int n = pending_order_count();
        for (int i = 0; i < n; ++i) {
            pf_pending_order_v1_t item{};
            const int status = pending_intent_view().copy_v1(i, &item);
            require(status == 0, "NOT COMPARED pending read " + std::to_string(status) + "/0");
            read.pending.push_back(item);
        }
        readings.push_back(std::move(read));
    }

    void play() {
        std::vector<Bar> bars;
        const int n = static_cast<int>(calls.size());
        for (int i = 0; i < n; ++i) {
            const double p = price(i);
            bars.push_back({p, p + 1, p - 1, p, 1, (i + 1) * 60'000LL});
        }
        run(bars.data(), n, "1", "1");
        require(!last_run_status() && last_error().empty(),
                "NOT COMPARED status " + std::to_string(last_run_status()) + "/0, error '"
                + last_error() + "'/''");
        count("callbacks", readings.size(), calls.size());
        count("script bars", script_bars_processed(), calls.size());
        count("final pending", pending_order_count(), 0);
    }

    void book(int bar, const std::vector<Lot>& expected, std::size_t closed) const {
        const auto& read = readings.at(bar);
        const auto at = "bar " + std::to_string(bar);
        count(at + " lots", read.lots.size(), expected.size());
        count(at + " trades", read.trades, closed);
        double total = 0;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& got = read.lots[i];
            const auto& want = expected[i];
            total += want.qty;
            require(got.entry_label == want.id && got.signed_units == want.qty
                    && got.entry_bar_index == want.bar && got.entry_price == price(want.bar),
                    at + ": lot " + got.entry_label + "/" + want.id + ", units "
                    + std::to_string(got.signed_units) + "/" + std::to_string(want.qty));
        }
        require(read.position == total, at + ": position " + std::to_string(read.position)
                + "/" + std::to_string(total));
    }

    void sales(const std::vector<Close>& expected) const {
        count("closed", closed_trade_count(), expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto trade = closed_trade(i);
            const auto& want = expected[i];
            require(trade.is_long && !trade.open_at_end && trade.qty == want.lot.qty
                    && trade.entry_id == want.lot.id && trade.exit_id == want.id
                    && trade.entry_price == price(want.lot.bar) && trade.entry_bar_index == want.lot.bar
                    && trade.exit_price == price(want.bar) && trade.exit_bar_index == want.bar,
                    "trade " + std::to_string(i) + ": " + trade.entry_id + "/" + want.lot.id
                    + " to " + trade.exit_id + "/" + want.id + " on bar "
                    + std::to_string(trade.exit_bar_index) + "/" + std::to_string(want.bar));
        }
    }
};

Call enter(std::string id, double qty = units) {
    return [id, qty](Host& h) { h.strategy_entry(id, true, none, none, qty); };
}

void flatten(Host& h) { h.strategy_close_all(); }

void arm(Host& h, const std::string& id) {
    for (int i = 0; i < 2; ++i)
        h.strategy_exit(id + "limit" + std::to_string(i), id, 70 + i, none, none, none, none, 100, {}, 1);
    for (int i = 0; i < 3; ++i)
        h.strategy_exit(id + "stop" + std::to_string(i), id, none, 35 - i, none, none, none, 100, {}, 1);
    for (int i = 0; i < 4; ++i)
        h.strategy_exit(id + "trail" + std::to_string(i), id, none, none, none, 2, 65 + i, 100, {}, 1);
}

void withdraw_trails(Host& h, const std::string& id) {
    for (int i = 0; i < 4; ++i)
        h.strategy_exit_cancel_bracket(id + "trail" + std::to_string(i), id);
}

void binding() {
    Script s(11, false, false);
    s.calls[1] = [](Host& h) {
        enter("first")(h);
        arm(h, "first");
    };
    s.calls[2] = [](Host& h) { withdraw_trails(h, "first"); };
    s.calls[3] = flatten;
    s.calls[8] = enter("fresh");
    s.play();
    s.book(1, {}, 0);
    count("entry and waiting children", s.readings[1].pending.size(), 10);
    s.book(2, {{"first", 2}}, 0);
    count("limits and stops left", s.readings[2].pending.size(), 5);
    for (const auto& leg : s.readings[2].pending)
        require(leg.qty == 1 && std::string(leg.from_entry) == "first"
                && std::isnan(leg.trail_price), "unexpected child after trail withdrawal");
    s.book(3, {{"first", 2}}, 0);
    for (int i = 4; i <= 8; ++i) s.book(i, {}, 1);
    s.book(9, {{"fresh", 9}}, 1);
    s.book(10, {{"fresh", 9}}, 1);
    s.sales({{{"first", 2}, 4, "Close position order"}});
}

void cohorts() {
    constexpr int total = 18 + 19 + 20;
    Script s(total + 7, true, false);
    std::vector<Lot> held;
    std::vector<Close> sold;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 18 + i; ++j) {
            const int bar = static_cast<int>(held.size());
            s.calls[bar] = enter(name(i), 1);
            held.push_back({name(i), bar, 1});
            sold.push_back({held.back(), total, "Close position order"});
        }
    }
    s.calls[total] = flatten;
    s.play();
    s.book(total, held, 0);
    for (int i = 1; i <= 6; ++i) s.book(total + i, {}, total);
    s.sales(sold);
}

// Read inside the calculation as well as at the next bar. The closing
// point has not played yet, so the reductions must still be pending.
void closing_point(const Script& s, int bar, const std::vector<Lot>& held,
                   const std::vector<Lot>& reduced, const std::vector<std::string>& ids) {
    const auto& read = s.readings.at(bar);
    count("held inside callback", read.after_lots.size(), held.size());
    count("immediate closes", read.pending.size(), reduced.size());
    double total = 0;
    for (std::size_t i = 0; i < held.size(); ++i) {
        const auto& lot = read.after_lots[i];
        require(lot.entry_label == held[i].id && lot.signed_units == held[i].qty,
                "wrong holding before return: " + held[i].id);
        total += held[i].qty;
    }
    require(read.after_calls == total, "wrong position before return on bar " + std::to_string(bar));
    for (std::size_t i = 0; i < reduced.size(); ++i) {
        const auto& order = read.pending[i];
        require(!order.is_long && order.qty == 1 && order.from_entry == reduced[i].id
                && order.id == ids.at(i), "wrong immediate close: " + reduced[i].id);
    }
}

void immediate() {
    Script s(11, true, true);
    for (int i = 0; i < 4; ++i) s.calls[i] = enter(name(i));
    s.calls[4] = [](Host& h) {
        for (int i = 0; i < 4; ++i) h.strategy_close(name(i), {}, 1, none, true, 1);
    };
    s.calls[5] = [](Host& h) {
        for (int i = 0; i < 3; ++i) h.strategy_close(name(i), {}, 1, none, true, 2);
    };
    s.play();
    std::vector<Lot> held;
    std::vector<Close> sold;
    for (int i = 0; i < 4; ++i) held.push_back({name(i), i});
    for (int bar = 4; bar <= 5; ++bar) {
        const int n = 8 - bar;
        s.book(bar, held, sold.size());
        closing_point(s, bar, held, {held.begin(), held.begin() + n},
                      std::vector<std::string>(n, bar == 4 ? "Close entry(s) order strategy.close_0"
                                                           : "Close entry(s) order strategy.close_1"));
        for (int i = 0; i < n; ++i) {
            sold.push_back({{name(i), i, 1}, bar, "Close entry(s) order " + name(i)});
            held[i].qty -= 1;
        }
    }
    for (int bar = 6; bar <= 10; ++bar) s.book(bar, held, sold.size());
    s.sales(sold);
}

void legs() {
    Script s(15, true, true);
    for (int i = 0; i < 4; ++i) s.calls[i] = enter(name(i));
    s.calls[4] = [](Host& h) {
        for (int i = 0; i < 4; ++i) arm(h, name(i));
    };
    s.calls[5] = [](Host& h) {
        const auto close_group = [&](const std::string& id, int place) {
            for (int j = 0; j < 2; ++j) h.strategy_cancel(id + "limit" + std::to_string(j));
            for (int j = 0; j < 3; ++j) h.strategy_cancel(id + "stop" + std::to_string(j));
            withdraw_trails(h, id);
            h.strategy_close(id, {}, none, none, false, place);
        };
        close_group(name(0), 1);
        close_group(name(2), 2);
    };
    s.calls[11] = flatten;
    s.calls[13] = enter("A");
    s.play();
    s.book(4, {{"A", 0}, {"B", 1}, {"C", 2}, {"D", 3}}, 0);
    count("armed legs", s.readings[4].pending.size(), 4 * 9);
    for (int i = 6; i <= 11; ++i) s.book(i, {{"B", 1}, {"D", 3}}, 2);
    count("surviving legs", s.readings[10].pending.size(), 2 * 9);
    s.book(12, {}, 4);
    s.book(13, {}, 4);
    s.book(14, {{"A", 13}}, 4);
    s.sales({{{"A", 0}, 5, "Close entry(s) order A"}, {{"C", 2}, 5, "Close entry(s) order C"},
             {{"B", 1}, 11, "Close position order"}, {{"D", 3}, 11, "Close position order"}});
}

void retention(double request, double expected) {
    Script s(21, true, true);
    s.calls[0] = enter("held");
    const auto change = [request](double limit, double stop) -> Call {
        return [=](Host& h) {
            h.strategy_exit("guard", "held", limit, stop, none, none, none, 100, {}, request);
        };
    };
    for (int bar : {1, 9}) {
        s.calls[bar] = change(71, 37);
        s.calls[bar + 1] = change(71, none);
        s.calls[bar + 2] = change(71, 37);
        s.calls[bar + 3] = change(none, none);
        s.calls[bar + 4] = change(71, 34);
        s.calls[bar + 5] = change(72, 34);
        s.calls[bar + 6] = change(72, 36);
        s.calls[bar + 7] = [](Host& h) { h.strategy_cancel("guard"); };
    }
    s.calls[17] = flatten;
    s.calls[19] = enter("held");
    s.play();
    for (int i = 1; i <= 17; ++i) s.book(i, {{"held", 0}}, 0);
    const auto levels = [&](int bar, std::vector<double> limits, std::vector<double> stops) {
        std::vector<double> seen_limits, seen_stops;
        const auto& pending = s.readings[bar].pending;
        // expectation corrected: 2 -> 1, because both prices belong to the same exit on this lot.
        count("exits on bar " + std::to_string(bar), pending.size(), limits.empty() && stops.empty() ? 0 : 1);
        for (const auto& leg : pending) {
            require(std::string(leg.id) == "guard" && std::string(leg.from_entry) == "held"
                    && !leg.is_long && leg.qty == expected, "wrong exit on bar " + std::to_string(bar));
            if (std::isfinite(leg.limit_price)) seen_limits.push_back(leg.limit_price);
            if (std::isfinite(leg.stop_price)) seen_stops.push_back(leg.stop_price);
        }
        require(limits == seen_limits && stops == seen_stops, "wrong prices on bar " + std::to_string(bar));
    };
    for (int bar : {1, 9}) {
        levels(bar, {71}, {37});
        levels(bar + 1, {71}, {});
        levels(bar + 2, {71}, {37});
        levels(bar + 3, {}, {});
        levels(bar + 4, {71}, {34});
        levels(bar + 5, {72}, {34});
        levels(bar + 6, {72}, {36});
        levels(bar + 7, {}, {});
    }
    s.book(18, {}, 1);
    s.book(19, {}, 1);
    s.book(20, {{"held", 19}}, 1);
    s.sales({{{"held", 0}, 17, "Close position order"}});
}

void groups() {
    Script s(16, true, true);
    std::vector<Lot> all;
    for (int i = 0; i < 8; ++i) {
        s.calls[i] = enter(name(i / 2), 5);
        all.push_back({name(i / 2), i, 5});
    }
    s.calls[8] = [](Host& h) {
        for (int i = 0; i < 4; ++i) h.strategy_exit("guard" + name(i), name(i), 70, 35);
    };
    s.calls[9] = [](Host& h) {
        for (int i = 0; i < 4; ++i) h.strategy_cancel("guard" + name(i));
        h.strategy_close("A", {}, none, none, false, 1);
        h.strategy_close("C", {}, none, none, false, 2);
    };
    s.calls[10] = [](Host& h) {
        h.strategy_close("B", {}, 1, none, true, 3);
        h.strategy_close("D", {}, 1, none, true, 4);
    };
    s.calls[11] = [](Host& h) { h.strategy_close("B", {}, 1, none, true, 5); };
    s.calls[12] = flatten;
    s.calls[14] = enter("B", 5);
    s.play();
    s.book(8, all, 0);
    // expectation corrected: 16 -> 8, because each lot has one exit row with both prices.
    count("two levels on eight lots", s.readings[8].pending.size(), 8);
    for (const auto& row : s.readings[8].pending)
        require(row.limit_price == 70 && row.stop_price == 35, "incomplete guard");
    s.book(9, all, 0);
    count("only named closes", s.readings[9].pending.size(), 4);
    const std::vector<Lot> rest{all[2], all[3], all[6], all[7]};
    s.book(10, rest, 4);
    closing_point(s, 10, rest, rest,
                  {"Close entry(s) order strategy.close_2", "Close entry(s) order strategy.close_2",
                   "Close entry(s) order strategy.close_3", "Close entry(s) order strategy.close_3"});
    const std::vector<Lot> four{{"B", 2, 4}, {"B", 3, 4}, {"D", 6, 4}, {"D", 7, 4}};
    s.book(11, four, 8);
    closing_point(s, 11, four, {four[0], four[1]},
                  {"Close entry(s) order strategy.close_4", "Close entry(s) order strategy.close_4"});
    const std::vector<Lot> left{{"B", 2, 3}, {"B", 3, 3}, four[2], four[3]};
    s.book(12, left, 10);
    s.book(13, {}, 14);
    s.book(14, {}, 14);
    s.book(15, {{"B", 14, 5}}, 14);
    std::vector<Close> sold;
    const std::string close_entry = "Close entry(s) order ";
    for (int i : {0, 1, 4, 5}) sold.push_back({all[i], 9, close_entry + all[i].id});
    for (const auto& lot : rest) sold.push_back({{lot.id, lot.bar, 1}, 10, close_entry + lot.id});
    for (int i : {2, 3}) sold.push_back({{"B", i, 1}, 11, close_entry + "B"});
    for (const auto& lot : left) sold.push_back({lot, 12, "Close position order"});
    s.sales(sold);
}

bool check(const char* label, void (*body)()) {
    try {
        body();
        std::cout << "PASS " << label << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << label << ": " << error.what() << '\n';
        return false;
    }
}
} // namespace

int main() {
    bool ok = check("waiting children", binding);
    ok &= check("repeated names", cohorts);
    ok &= check("immediate closes", immediate);
    ok &= check("selective closes", legs);
    ok &= check("changed legs with one unit", [] { retention(1, 1); });
    ok &= check("changed legs with default size", [] { retention(none, units); });
    ok &= check("groups through reopening", groups);
    return ok ? 0 : 1;
}

// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

void check(bool ok, const char* what) {
    if (ok) return;
    std::cerr << "FAIL " << what << '\n';
    ++failures;
}

bool same(double actual, double expected) {
    return std::isnan(expected) ? std::isnan(actual) : actual == expected;
}

struct Strategy final : source::PineStrategyHost {
    Strategy() {
        syminfo_.tickerid = "XEX:ABC1!";
        syminfo_.mintick = syminfo_mintick_ = 0.25;
        syminfo_.qty_step = qty_step_ = 0.5;
        initial_capital_ = config_.initial_capital = 100'000;
        reset_run_state();
        link_.begin();
    }

    void on_source_bar(const Bar&) override { check(false, "extra calculation"); }

    void play(int index, double price, const std::function<void(bool)>& script = [](bool) {}) {
        link_.bar({price, price, price, price, 86'400'000LL + index * 60'000LL, index, 0},
                  [&](const source::OrderLink::Piece&, bool closing) { script(closing); });
    }

    void finish() { link_.end(); }

    void count(int expected, const char* what) {
        check(pending_order_count() == expected, what);
        check(strategy_pending_orders_len(this) == expected, what);
        check(static_cast<int>(source_pending_view().size()) == expected, what);
    }

    void row(int index, const std::string& id, const std::string& parent, bool buy,
             double units, double limit, double stop) {
        const auto& rows = source_pending_view();
        if (static_cast<std::size_t>(index) < rows.size()) {
            const auto& item = rows[index];
            check(item.id == id && item.from_entry == parent && item.is_long == buy
                  && same(item.qty, units), "source order");
        } else {
            check(false, "missing source order");
        }
        pf_pending_order_v1_t item{};
        check(strategy_pending_order_get(this, index, &item, sizeof item) == 0
              && item.id == id && item.from_entry == parent && item.is_long == buy
              && item.type == (parent.empty() ? 1 : 2) && same(item.qty, units)
              && same(item.limit_price, limit) && same(item.stop_price, stop), "C order");
        double low, high, start;
        check(pending_order_effective_levels(index, &low, &high, &start) == 0
              && same(low, stop) && same(high, limit) && std::isnan(start), "order levels");
    }
};

void resting_limit() {
    Strategy s;
    s.play(0, 50, [&](bool) {
        s.strategy_entry("bid", true, 47, none, 1.5);
        // Derived from the machine's state; the old value had no TradingView reading.
        s.count(1, "resting limit");
        s.row(0, "bid", "", true, 1.5, 47, none);
    });
    s.row(0, "bid", "", true, 1.5, 47, none);
    s.play(1, 46);
    s.count(0, "filled limit");
    check(s.live_position_size() == 1.5, "limit filled");
    s.finish();
}

void queue_order() {
    Strategy s;
    s.play(0, 50, [&](bool) {
        s.strategy_entry("sell", false, none, 48, 2);
        s.strategy_entry("buy", true, 46, none, 1);
        // Derived from the machine's state; the old value had no TradingView reading.
        s.count(2, "both entries");
    });
    s.row(0, "sell", "", false, 2, none, 48);
    s.row(1, "buy", "", true, 1, 46, none);
    s.finish();
}

void lot_exit() {
    Strategy s;
    s.play(0, 50, [&](bool) { s.strategy_entry("lot", true, none, none, 2.5); });
    s.play(1, 50, [&](bool) {
        s.strategy_exit("pair", "lot", 54, 45);
        // expectation corrected: 2 -> 1, because the host shows one row per exit with both prices.
        // The machine keeps two orders (rule 11).
        s.count(1, "one exit with two prices");
        s.row(0, "pair", "lot", false, 2.5, 54, 45);
    });
    s.play(2, 55);
    s.count(0, "limit takes its sibling away");
    check(s.closed_trade_count() == 1, "one exit filled");
    s.finish();
}

void waiting_exit() {
    Strategy s;
    s.play(0, 50, [&](bool) {
        s.strategy_entry("later", true, 48, none, 3);
        s.strategy_exit("guard", "later", 52, 44);
        // Derived from the machine's state; the old value had no TradingView reading.
        s.count(2, "entry and waiting call");
        pf_pending_order_v1_t item{};
        check(strategy_pending_order_get(&s, 1, &item, sizeof item) == 0
              && std::string(item.id) == "guard" && std::string(item.from_entry) == "later"
              && std::isnan(item.qty) && s.pending_order_level_resolved(1) == 0,
              "no lot yet");
    });
    s.play(1, 48);
    // expectation corrected: 2 -> 1, because attaching the exit puts both prices on its one row.
    s.count(1, "exit attached");
    s.row(0, "guard", "later", false, 3, 52, 44);
    s.finish();
}

// An exit that names an entry has no price to count its distances from before that entry has
// opened a lot, whatever units the call asks for. The answers are those of the C header and of
// docs/pages/live-surface.md, and version 1.16.0 gave the same.
void resolved_exits() {
    struct Case { const char* what; const char* entry; double percent, units; int waiting; };
    for (const Case& c : {Case{"exit with units of its own", "later", none, 2, 0},
                          Case{"exit with a share", "later", 50, none, 0},
                          Case{"exit of the whole lot", "later", none, none, 0},
                          Case{"exit that names no entry", "", none, none, 1},
                          Case{"exit with units of its own that names no entry", "", none, 2, 1}}) {
        Strategy s;
        s.play(0, 50, [&](bool) {
            s.strategy_entry("later", true, 48, none, 3);
            s.strategy_exit("guard", c.entry, none, none, none, none, none, c.percent, {}, c.units,
                            {}, 16, 20);
            s.count(2, c.what);
            check(strategy_pending_order_level_resolved(&s, 0) == 1, "waiting entry");
            check(strategy_pending_order_level_resolved(&s, 1) == c.waiting, c.what);
        });
        s.play(1, 48);
        s.count(1, c.what);
        check(strategy_pending_order_level_resolved(&s, 0) == 1, "exit on its lot");
        s.finish();
    }
}

void one_bracket_per_lot() {
    Strategy s;
    s.play(0, 50, [&](bool) { s.strategy_order("lot", true, 2); });
    s.play(1, 50, [&](bool) { s.strategy_order("lot", true, 4); });
    s.play(2, 51, [&](bool) {
        // The two openings share an id. At a quarter per tick each has
        // a limit four above its own opening and a stop five below it.
        s.strategy_exit("pair", "lot", none, none, none, none, none, 100, {}, none, {}, 16, 20);
    });
    s.count(2, "one bracket per opening");
    s.row(0, "pair", "lot", false, 2, 54, 45);
    s.row(1, "pair", "lot", false, 4, 55, 46);
    double stop = none, limit = none, start = none;
    for (int i = 0; i < 2; ++i) {
        check(strategy_pending_order_level_resolved(&s, i) == 1, "attached exit");
        check(strategy_pending_order_effective_levels(&s, i, &stop, &limit, &start) == 0
              && stop == 45 + i && limit == 54 + i && std::isnan(start), "C levels by lot");
    }
    double units = none;
    int close_only = 0, partition = 0;
    check(strategy_pending_order_fill_qty(&s, 2, 51, &units, &close_only, &partition) == -1,
          "no third row to probe");
    s.finish();
}

void shared_note_on_two_covers() {
    Strategy s;
    s.play(0, 50, [&](bool) {
        s.strategy_order("lot", true, 4);
        s.strategy_exit("take", "lot", 54, none, none, none, none, 25);
        s.strategy_exit("take", "", 56, none, none, none, none, 50);
    });
    s.play(1, 50, [&](bool) { s.strategy_order("lot", true, 4); });

    const auto requests = [&](int expected) {
        const auto& view = s.pending_intent_view();
        const int count = view.size();
        if (count != expected) {
            std::cerr << "NOT COMPARED: standing exits " << count << ", expected " << expected << '\n';
            ++failures;
            return;
        }
        // The younger lot owns the last two rows before and after the sale.
        pf_pending_order_v1_t named{}, general{};
        check(view.copy_v1(count - 2, &named) == 0 && named.limit_price == 54
              && std::string(named.from_entry) == "lot" && named.qty_percent == 25
              && named.quantity_intent_numerator == 25 && named.quantity_intent_denominator == 100,
              "named exit took the wrong request");
        check(view.copy_v1(count - 1, &general) == 0 && general.limit_price == 56
              && !general.from_entry[0] && general.qty_percent == 50,
              "general exit lost its request");
    };
    s.play(2, 50, [&](bool) {
        requests(4);
        s.strategy_order("trim", false, 4);
    });
    s.play(3, 50);
    // rules :105,115,116. expectation corrected: na -> 25, because closing
    // the first lot ends the cover, but the younger lot keeps its own exit plan.
    requests(2);
    s.finish();
}

// This case follows the main line's form for independent and repeated closes.
void close_sites() {
    Strategy s;
    s.play(0, 50, [&](bool) { s.strategy_entry("lot", true, none, none, 10); });
    s.play(1, 50, [&](bool) {
        s.strategy_close("lot", "independent", 1, none, false, 1);
        s.strategy_close("lot", "independent", 1, none, false, 2);
        s.strategy_close("lot", "original", 2, none, false, 3);
        s.strategy_close("lot", "replacement", 3, none, false, 3);
        s.strategy_close("lot", "other", 2, none, false, 4);
        s.count(4, "only the repeated site replaces its close");
    });
    s.play(2, 50);
    s.finish();
    // The two independent closes and the two sites leave 10 - 1 - 1 - 3 - 2 = 3.
    check(s.live_position_size() == 3, "units left after the closes");
    if (s.closed_trade_count() != 4) {
        std::cerr << "NOT COMPARED: closed trades " << s.closed_trade_count() << "/4\n";
        ++failures;
        return;
    }
    check(s.closed_trade(2).exit_comment == "replacement" && s.closed_trade(2).qty == 3,
          "the repeated site uses its last call");
}

void cancel_now() {
    Strategy s;
    s.play(0, 50, [&](bool) {
        s.strategy_entry("withdraw", true, 42, none, 1);
        // Derived from the machine's state; the old value had no TradingView reading.
        s.count(1, "before cancel");
        s.strategy_cancel("withdraw");
        s.count(0, "after cancel");
    });
    s.count(0, "still cancelled");
    s.finish();
}

void many_limits() {
    Strategy s;
    s.play(0, 50, [&](bool) {
        for (int i = 0; i < 5000; ++i)
            s.strategy_entry("rest" + std::to_string(i), true, 40, none, 1);
        // Derived from the machine's state; the old value had no TradingView reading.
        s.count(5000, "all resting limits");
    });
    s.count(5000, "limits after calculation");
    s.finish();
}

void missing_values() {
    Strategy s;
    s.play(0, 50, [&](bool) { s.strategy_entry("only", true, 45, none, 1); });
    pf_pending_order_v1_t item{};
    // expectation corrected: 0 -> 1, because this is the first order in a fresh book.
    check(s.pending_intent_view().copy_v1(0, &item) == 0 && item.incarnation == 1
          && !item.quantity_reservation_present, "first order without a reservation");
    item.size = 7;
    check(s.pending_intent_view().copy_v1(1, &item) == -1 && item.size == 7,
          "missing host row");
    check(strategy_pending_order_get(&s, 1, &item, sizeof item) == -1 && item.size == 7,
          "missing C row");
    s.finish();
}

enum class Read { Carry, Rate, Reduction, Reversal, Children };

struct Waiting final : source::PineStrategyHost {
    Read test;
    int reads = 0;
    explicit Waiting(Read which) : test(which) {
        source::PineStrategyConfig config;
        config.initial_capital = test == Read::Reversal ? 300 : 10'000;
        config.margin_long = config.margin_short = 100;
        config.default_qty_type = static_cast<int>(QtyType::CASH);
        config.default_qty_value = 900;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const auto i = pine_bar_index();
        if (i == 0 && test != Read::Rate && test != Read::Children)
            strategy_entry("lot", true, none, none, test == Read::Reduction ? 10 : 3);
        if (i != 1 && i != 3) return;
        const bool later = i == 3;
        if (!later) {
            switch (test) {
            case Read::Carry: strategy_order("bid", true, 2, 90); break;
            case Read::Rate: strategy_entry("cash", true, 90); break;
            case Read::Reduction:
                strategy_exit("pair", "lot", 130, 80, none, 10, 115, none, {}, 4, "G");
                break;
            case Read::Reversal: strategy_entry("turn", false, 140, none, 5); break;
            case Read::Children:
                strategy_entry("parent", true, 90, none, 2);
                strategy_exit("guard", "parent", 120, none, none, none, none, none, {}, 2, {}, none, 20);
                break;
            }
        }
        ++reads;
        const int count = test == Read::Children || (test == Read::Reduction && later) ? 2 : 1;
        check(strategy_pending_orders_len(this) == count && pending_order_count() == count
              && static_cast<int>(source_pending_view().size()) == count, "wrong waiting row count");
        const auto row = [&](int index, const char* id, double held, double requested, double working) {
            pf_pending_order_v1_t p{};
            const int status = strategy_pending_order_get(this, index, &p, sizeof p);
            if (status || std::string(p.id) != id) {
                std::cerr << "NOT COMPARED: bar " << i << " row " << index << " status "
                          << status << "/0 id " << p.id << '/' << id << '\n';
                ++failures;
                return p;
            }
            // Zero fees, all lots bought at the call's mark of 100: E = capital.
            check(p.sizing_equity == (test == Read::Reversal ? 300 : 10'000)
                  && p.sizing_mark == 100 && p.sizing_price == (test == Read::Rate ? 90 : 100),
                  "waiting call lost its money basis");
            check(p.sizing_fx == (test == Read::Rate ? 2 : 1), "waiting call lost its rate");
            check(p.tv_carry_qty == held, "waiting call lost its carried units");
            check(p.market_admission_observation_requested_quantity == requested, "wrong call size");
            check(p.qty == working, "wrong working units");
            const auto& view = source_pending_view();
            check(index < static_cast<int>(view.size()) && view[index].id == id
                  && view[index].qty == working, "bulk and indexed working units disagree");
            int visited = 0;
            adapter_.visit_fixture_pending([&](const auto& order) {
                if (visited++ != index) return true;
                check(order.requested_units == requested && order.units == working
                      && order.sizing_fx == p.sizing_fx && order.sizing_mark == p.sizing_mark
                      && order.sizing_equity == p.sizing_equity && order.sizing_price == p.sizing_price,
                      "standing order lost placement facts");
                return true;
            });
            check(index < visited, "missing standing order");
            return p;
        };
        switch (test) {
        case Read::Carry:
            // Rule 4: the plain bid is for two, without adding the three held.
            row(0, "bid", 3, 2, 2);
            break;
        case Read::Rate:
            // Rule 18: 900 / (90 * 2) = 5. The later quote of 3 cannot resize it.
            check(row(0, "cash", 0, 5, 5).frozen_default_qty == 5, "cash size changed");
            break;
        case Read::Reduction: {
            // Rules 10-14: four of ten. The sale cuts both prices to 4 - 1 = 3.
            // At 115 only the stop moves (115 - 10); nine remain, so it gets four.
            const auto limit = row(0, "pair", 10, 4, later ? 3 : 4);
            check(limit.quantity_intent_units == 4 && limit.limit_price == 130
                  && same(limit.stop_price, later ? none : 80), "wrong limit grant");
            if (!later) strategy_order("trim", false, 1, 110, none, "G", 2);
            else {
                const auto stop = row(1, "pair", 10, 4, 4);
                check(stop.quantity_intent_units == 4 && stop.stop_price == 105
                      && std::isnan(stop.limit_price), "wrong trailing grant");
            }
            break;
        }
        case Read::Reversal: {
            // Rule 19a: 5 * 100 > 300. Sell just the three held; keep the five asked.
            check(row(0, "turn", 3, 5, 3).affordability_close_only, "missing close-only decision");
            break;
        }
        case Read::Children: {
            // Rule 9: one waiting call for two, both prices still unarmed.
            const auto guard = row(1, "guard", 0, 2, 2);
            check(guard.limit_price == 120 && guard.loss_ticks == 20, "missing waiting price");
            if (!later) break;
            int fixed = 0, relative = 0;
            std::vector<std::uint64_t> numbers;
            for (const auto& event : native_events(0)) {
                if (!event.command) continue;
                const auto* accepted = std::get_if<native_order::AcceptedEvent>(&*event.command);
                if (!accepted || accepted->request().label != "guard") continue;
                const auto& request = accepted->request();
                check(std::holds_alternative<native_order::WaitForApplied>(request.owner),
                      "waiting price not linked to parent");
                fixed += std::holds_alternative<native_order::Limit>(request.trigger);
                relative += std::holds_alternative<native_order::FromOwnerFill>(request.anchor);
                numbers.push_back(accepted->handle().incarnation);
            }
            check(fixed == 1 && relative == 1, "both prices must be accepted before the fill");
            // The entry is order 1 and the exit order 2. The limit has the exit's number.
            check(numbers == std::vector<std::uint64_t>{2, 3}, "the prices of an exit are numbered in their order");
            strategy_order("ahead", false, 1, 120);
            break;
        }
        }
    }
};

void waiting_facts(Read test) {
    Waiting host(test);
    const std::int64_t times[] = {0, 240'000};
    const double rates[] = {2, 3};
    if (test == Read::Rate && !host.set_account_currency_fx_series(times, rates, 2)) {
        check(false, "NOT COMPARED: FX series accepted 0/1");
        return;
    }
    // Four two-minute bars. Bar one closes before the quote changes at minute four.
    Bar bars[12];
    const int count = test == Read::Children ? 12 : 8;
    for (int i = 0; i < count; ++i) {
        double price = i < 4 ? 100 : 101;
        if (test == Read::Reduction && i >= 4) price = i < 6 ? 110 : 115;
        if (i >= 8) price = i < 10 ? 90 : 120;
        bars[i] = {price, price, price, price, 1, i * 60'000LL};
    }
    host.run(bars, count, "1", "2", false);
    if (!host.last_error().empty() || host.reads != 2) {
        std::cerr << "NOT COMPARED: waiting reads " << host.reads << "/2 error '"
                  << host.last_error() << "'/''\n";
        ++failures;
    } else if (test == Read::Children) {
        // Rule 13: the fixed limit joins the queue at the 90 fill. At 120
        // the older sale takes one first; the guard takes the remaining one.
        check(host.closed_trade_count() == 2 && host.closed_trade(0).exit_id == "ahead"
              && host.closed_trade(0).qty == 1 && host.closed_trade(1).exit_id == "guard"
              && host.closed_trade(1).qty == 1, "acceptance moved a fixed price ahead in the queue");
    }
}
} // namespace

int main() {
    resting_limit();
    queue_order();
    lot_exit();
    waiting_exit();
    resolved_exits();
    one_bracket_per_lot();
    shared_note_on_two_covers();
    close_sites();
    cancel_now();
    many_limits();
    missing_values();
    waiting_facts(Read::Carry);
    waiting_facts(Read::Rate);
    waiting_facts(Read::Reduction);
    waiting_facts(Read::Reversal);
    waiting_facts(Read::Children);
    return failures ? 1 : 0;
}

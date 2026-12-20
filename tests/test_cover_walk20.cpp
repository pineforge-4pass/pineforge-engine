// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1736121600000LL;
constexpr std::int64_t day = 86400000LL;
int failures = 0;

struct Check {
    std::string name;

    template<class A, class E>
    bool expect(const std::string& field, const A& actual, const E& expected,
                const char* verdict = "FAIL") const {
        if (actual == expected) return true;
        ++failures;
        std::cerr << std::setprecision(17) << name << ": " << verdict << ' ' << field
                  << " expected '" << expected << "' observed '" << actual << "'\n";
        return false;
    }
};

source::PineStrategyConfig percent(double capital, double size, double margin, int pyramiding) {
    source::PineStrategyConfig config;
    config.initial_capital = capital;
    config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    config.default_qty_value = size;
    config.margin_long = config.margin_short = margin;
    config.commission_type = static_cast<int>(CommissionType::PERCENT);
    config.commission_value = 0.0;
    config.slippage = 0;
    config.pyramiding = pyramiding;
    return config;
}

struct Script : source::PineStrategyHost {
    using Call = std::function<void(Script&)>;
    std::vector<Call> calls;
    std::vector<double> positions;

    Script(int bars, const source::PineStrategyConfig& config) : calls(bars) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(signed_position_size());
        const auto& call = calls.at(pine_bar_index());
        if (call) call(*this);
    }

    bool completed(const Check& check) const {
        return check.expect("run error", last_error(), "", "NOT COMPARED")
            && check.expect("run status", last_run_status(), 0, "NOT COMPARED")
            && check.expect("callbacks", positions.size(), calls.size(), "NOT COMPARED");
    }

    double equity() const { return current_equity(); }
};

Bar quarter_hour(int bar, double price) {
    return {price, price, price, price, 1.0, 946684800000LL + bar * 900000LL};
}

constexpr Bar quiet{100, 100.2, 99.8, 100, 1, 0};
constexpr Bar crossing{100, 105.2, 99.8, 105, 1, 0};
constexpr Bar above{105, 105.2, 104.8, 105, 1, 0};
constexpr Bar gap{160, 160.2, 159.8, 160, 1, 0};
constexpr Bar rise{160, 175, 159.8, 175, 1, 0};
constexpr Bar high{175, 175, 175, 175, 1, 0};

void daily_run(Script& book, std::vector<Bar> bars, bool magnifier, bool hash_on) {
    book.set_syminfo_timezone("UTC");
    book.set_syminfo_session("24x7");
    book.set_syminfo_mintick(0.01);
    book.set_broker_state_hash_recording(hash_on);
    std::int64_t time = start;
    for (auto& bar : bars) {
        bar.timestamp = time;
        time += day;
    }
    book.run(bars.data(), static_cast<int>(bars.size()), "1D", "",
             magnifier, 4, MagnifierDistribution::ENDPOINTS);
}

void sibling_stops(bool magnifier, bool hash_on) {
    const Check check{"sibling stops: magnifier=" + std::to_string(magnifier)
                      + " hash_on=" + std::to_string(hash_on)};
    Script book(11, percent(10000, 100, 100, 2));
    book.calls[0] = [](Script& s) { s.strategy_entry("S", false, na, na, 40); };
    book.calls[1] = [](Script& s) {
        s.strategy_exit("X", "S", na, 105, na, na, na, 100, {}, 40);
        s.strategy_entry("S", false, na, na, 40);
    };
    double held = na;
    book.calls[2] = [&](Script& s) { held = s.live_position_size(); };
    book.calls[5] = [](Script& s) {
        s.strategy_entry("L", true);
        s.strategy_close("S", "Reverse to Long");
    };
    daily_run(book, {quiet, quiet, quiet, crossing, above, above, gap, gap, rise, high, high},
              magnifier, hash_on);
    if (!book.completed(check)) return;

    // docs/order-machine.md:246,250-254,358,552-554: both shorts open before the stop is reached.
    check.expect("position on bar 2", held, -80.0);
    int calls = 0;
    for (int i = 0; i < book.trade_count(); ++i)
        if (book.get_trade(i).exit_id == "Close position order") ++calls;
    // docs/order-machine.md:358-363,394,464,529: both collected stops keep their full quantities.
    if (!check.expect("closed trades", book.trade_count(), 2, "NOT COMPARED")) return;
    for (int i = 0; i < 2; ++i) {
        const Trade trade = book.get_trade(i);
        const auto lot = "lot " + std::to_string(i + 1);
        // docs/order-machine.md:358,372,539-545: X takes each S in opening order.
        check.expect(lot + " entry", trade.entry_id, "S");
        check.expect(lot + " entry bar", trade.entry_bar_index, i + 1);
        check.expect(lot + " entry price", trade.entry_price, 100.0);
        check.expect(lot + " exit", trade.exit_id, "X");
        check.expect(lot + " units", trade.qty, 40.0);
        // docs/order-machine.md:144-147,464-466,482: the rising leg crosses both stops at 105.
        check.expect(lot + " exit bar", trade.exit_bar_index, 3);
        check.expect(lot + " exit price", trade.exit_price, 105.0);
    }
    // docs/order-machine.md:684-694,699-709: the gap refuses the buy, leaving no lot to call.
    check.expect("margin calls", calls, 0);
    check.expect("final position", book.live_position_size(), 0.0);
    // docs/order-machine.md:586-588,597: two 40-unit losses of five reduce 10000 by 400.
    check.expect("final equity", book.equity(), 9600.0);
}

void returning_short(bool magnifier, bool hash_on) {
    const Check check{"returning short: magnifier=" + std::to_string(magnifier)
                      + " hash_on=" + std::to_string(hash_on)};
    Script book(13, percent(10000, 100, 100, 2));
    book.calls[0] = [](Script& s) { s.strategy_entry("L", false, na, na, 40); };
    book.calls[1] = [](Script& s) {
        s.strategy_exit("X", "L", na, 105, na, na, na, 100, "original X", 40);
        s.strategy_entry("R", false, na, na, 40);
    };
    book.calls[5] = [](Script& s) {
        s.strategy_entry("L", false, na, na, 40);
        s.strategy_exit("X", "L", na, 105, na, na, na, 100, "same-stop reissue", 40);
    };
    book.calls[6] = [](Script& s) { s.strategy_close("R"); };
    book.calls[7] = [](Script& s) {
        s.strategy_entry("B", true);
        s.strategy_close("L", "Reverse to Long");
    };
    daily_run(book, {quiet, quiet, quiet, crossing, above, quiet, quiet, quiet,
                     gap, gap, rise, high, high}, magnifier, hash_on);
    if (!book.completed(check)) return;

    std::vector<std::string> called;
    std::vector<double> entries;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.exit_id == "Close position order") called.push_back(trade.entry_id);
        if (trade.exit_id == "X") entries.push_back(trade.entry_price);
    }
    // docs/order-machine.md:541-545,688-690,699-709: R has closed and the refused buy leaves L exposed.
    if (check.expect("margin trades", called.size(), std::size_t{1}, "NOT COMPARED"))
        check.expect("margin trade entry id", called.front(), "L");
    // docs/order-machine.md:358-363,482,552-554,763: both L entries filled at 100 before their X exits.
    if (check.expect("X trades", entries.size(), std::size_t{2}, "NOT COMPARED")) {
        check.expect("first X entry price", entries[0], 100.0);
        check.expect("second X entry price", entries[1], 100.0);
    }
}

bool play_turn(Script& book, const Check& check, double open, double held, int trades) {
    book.set_syminfo_mintick(1);
    book.set_syminfo_pointvalue(4);
    book.set_syminfo_metadata("qty_step", 1);
    const Bar bars[] = {quarter_hour(0, 100), quarter_hour(1, 100), quarter_hour(2, 100),
                        quarter_hour(3, open), quarter_hour(4, open)};
    book.run(bars, 5, "15", "15");
    return book.completed(check)
        && check.expect("position before turn", book.positions[2], held, "NOT COMPARED")
        && check.expect("closed trades", book.trade_count(), trades, "NOT COMPARED");
}

void limit_before_turn() {
    const Check check{"limit before market turn"};
    Script book(5, percent(20204, 100, 100, 1));
    book.calls[0] = [](Script& s) { s.strategy_entry("Short", false); };
    book.calls[2] = [](Script& s) {
        s.strategy_exit("Short Exit", "Short", 102, 200);
        s.strategy_entry("Long", true);
        s.strategy_exit("Long Exit", "Long", 200, 50);
    };
    if (!play_turn(book, check, 101, -50, 2)) return;

    const Trade turn = book.get_trade(0);
    // docs/order-machine.md:250-251,294-297,464-469,482: the market buy closes the whole short first.
    check.expect("trade 0 entry", turn.entry_id, "Short");
    check.expect("trade 0 side long", turn.is_long, false);
    check.expect("trade 0 exit", turn.exit_id, "Long");
    check.expect("trade 0 units", turn.qty, 50.0);
    check.expect("trade 0 exit bar", turn.exit_bar_index, 3);
    check.expect("trade 0 exit price", turn.exit_price, 101.0);

    const Trade call = book.get_trade(1);
    // docs/order-machine.md:699-709,728,768: the incoming long is short 196, less than a unit's margin.
    check.expect("trade 1 entry", call.entry_id, "Long");
    check.expect("trade 1 side long", call.is_long, true);
    check.expect("trade 1 reason", call.exit_comment, "Margin call");
    check.expect("trade 1 units", call.qty, 1.0);
    check.expect("trade 1 exit bar", call.exit_bar_index, 3);
    check.expect("trade 1 exit price", call.exit_price, 101.0);
    check.expect("long remaining", book.positions.back(), 49.0);
}

void leveraged_long_turn() {
    const Check check{"leveraged long turns short at the open"};
    Script book(5, percent(20204, 100, 50, 1));
    book.calls[0] = [](Script& s) {
        s.strategy_entry("Long", true, na, na, 90);
        s.strategy_exit("Long Exit", "Long", 200, 25);
    };
    book.calls[2] = [](Script& s) {
        s.strategy_entry("Short", false, na, na, 50);
        s.strategy_exit("Short Exit", "Short", 25, 200);
    };
    if (!play_turn(book, check, 87, 90, 1)) return;

    const Trade turn = book.get_trade(0);
    // docs/order-machine.md:210-215,250-251,482,552,699: the sell turns the whole long before the open's look.
    check.expect("trade 0 entry", turn.entry_id, "Long");
    check.expect("trade 0 side long", turn.is_long, true);
    check.expect("trade 0 exit", turn.exit_id, "Short");
    check.expect("trade 0 units", turn.qty, 90.0);
    check.expect("trade 0 exit bar", turn.exit_bar_index, 3);
    check.expect("trade 0 exit price", turn.exit_price, 87.0);
    check.expect("short remaining", book.positions.back(), -50.0);
}

void runup_before_high() {
    const Check check{"long called at the low before the high"};
    Script book(5, percent(10000.0000055, 100, 100, 1));
    book.set_syminfo_mintick(1.0);
    book.set_syminfo_metadata("qty_step", 0.000001);
    book.calls[0] = [](Script& s) { s.strategy_entry("L", true, na, na, 10000.000003); };
    book.calls[1] = [](Script& s) { s.set_pine_risk_max_cons_loss_days(1000); };
    book.calls[2] = [](Script& s) {
        // docs/order-machine.md:810-813: infinity lifts the limit; zero would stop the run.
        s.set_pine_risk_max_cons_loss_days(std::numeric_limits<double>::infinity());
    };
    book.calls[3] = [](Script& s) { s.strategy_close_all(); };
    const Bar bars[] = {{1, 1, 1, 1, 1, day},
                        {1, 4, 1, 4, 1, 2 * day},
                        {4, 8, 2, 4, 1, 3 * day},
                        {4, 4, 4, 4, 1, 4 * day},
                        {4, 4, 4, 4, 1, 5 * day}};
    book.run(bars, 5);
    if (!book.completed(check)
        || !check.expect("closed trades", book.trade_count(), 2, "NOT COMPARED")) return;

    const Trade call = book.get_trade(0);
    // docs/order-machine.md:699-709,728,768: the shortfall at 2 costs one whole unit.
    check.expect("first exit reason", call.exit_comment, "Margin call");
    check.expect("called units", call.qty, 1.0);
    check.expect("call bar", call.exit_bar_index, 2);
    check.expect("call price", call.exit_price, 2.0);
    // docs/order-machine.md:144-146,210-215,539-542: the unit exits before 8, so its best move is 4 minus 1.
    check.expect("called unit run-up", call.max_runup, 3.0);
}

struct StopBook final : Script {
    struct Fill {
        std::string id;
        int bar;
        double price, closed, opened;
    };
    std::vector<Fill> fills;

    explicit StopBook(const Call& closer) : Script(7, percent(360, 100, 100, 0)) {
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
        calls[0] = [](Script& s) { s.strategy_entry("Base", true, na, na, 3); };
        calls[2] = [](Script& s) { s.strategy_entry("Flip", false, na, 18, na); };
        calls[3] = closer;
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.push_back({e.request().label, e.interval_index(), e.resolved_price,
                         e.closed_units, e.opened_units});
    }
};

void stop_after_close(const Check& check, const Script::Call& closer, const char* id, double price) {
    StopBook book(closer);
    const auto bar = [](int i, double o, double h, double l, double c) {
        return Bar{o, h, l, c, 100, 1800000000000LL + i * 60000LL};
    };
    const Bar bars[] = {bar(0, 24, 24, 24, 24), bar(1, 24, 24, 24, 24),
                        bar(2, 24, 24, 24, 24), bar(3, 24, 24, 24, 24),
                        bar(4, 24, 25, 17, 18), bar(5, 18, 18, 18, 18), bar(6, 18, 18, 18, 18)};
    book.run(bars, 7, "1", "1");
    if (!book.completed(check)) return;

    // docs/order-machine.md:144-147,246,299,470: Base opens, the closer fills first, then Flip.
    if (!check.expect("fills", book.fills.size(), std::size_t{3}, "NOT COMPARED")) return;
    const auto& first = book.fills[0];
    const auto& close = book.fills[1];
    if (!check.expect("first fill", first.id, "Base", "NOT COMPARED")
        || !check.expect("Base units", first.opened, 3.0, "NOT COMPARED")
        || !check.expect("intervening fill", close.id, id, "NOT COMPARED")
        || !check.expect("close bar", close.bar, 4, "NOT COMPARED")
        || !check.expect("close price", close.price, price, "NOT COMPARED")
        || !check.expect("closed units", close.closed, 3.0, "NOT COMPARED")) return;

    const auto& flip = book.fills[2];
    // docs/order-machine.md:250-254,482,552,653-656,684-685: the stop keeps its three units even from flat.
    check.expect("third fill", flip.id, "Flip");
    check.expect("stop bar", flip.bar, 4);
    check.expect("stop price", flip.price, 18.0);
    check.expect("stop closed", flip.closed, 0.0);
    check.expect("stop opened", flip.opened, -3.0);
    check.expect("final position", book.live_position_size(), -3.0);
}

void carried_stop() {
    stop_after_close({"sell stop after market close"}, [](Script& s) {
        s.strategy_close("Base");
    }, "Close entry(s) order strategy.close_0", 24); // The entry close fill names the written call.
    stop_after_close({"sell stop after raw stop"}, [](Script& s) {
        s.strategy_order("Guard", false, 3, na, 21);
    }, "Guard", 21);
    stop_after_close({"sell stop after limit exit"}, [](Script& s) {
        s.strategy_exit("Guard", "Base", 25, 16);
    }, "Guard", 25);
}

void opening_over_budget(bool is_long, double open, double point_value) {
    const Check check{std::string(is_long ? "long" : "short") + " opening over budget at "
                      + std::to_string(open)};
    Script book(6, percent(100000, 99, 100, 1));
    book.set_syminfo_mintick(0.01);
    book.set_syminfo_pointvalue(point_value);
    book.set_syminfo_metadata("qty_step", 1.0);
    book.calls[0] = [is_long](Script& s) { s.strategy_entry("Entry", is_long, na, na, na); };
    book.calls[3] = [](Script& s) {
        if (s.positions.back() != 0.0) s.strategy_close_all();
    };
    const Bar bars[] = {quarter_hour(0, 100), quarter_hour(1, open), quarter_hour(2, 100),
                        quarter_hour(3, 100), quarter_hour(4, 100), quarter_hour(5, 100)};
    book.run(bars, 6, "15", "15");
    if (!book.completed(check)) return;

    // docs/order-machine.md:611,625-626,655,684-694: the next open is too dear for the frozen units.
    check.expect("position on bar 1", book.positions[1], 0.0);
    // docs/order-machine.md:305-307,324-325,688: no lot remains to close at the next open.
    check.expect("position at the bar 3 close", book.positions[3], 0.0);
    // docs/order-machine.md:688,694,699-709: neither a margin sale nor a bar 4 close trades.
    check.expect("closed trades", book.trade_count(), 0);
}

void immediate_closes(int parents, double first, double second) {
    const Check check{"immediate closes on " + std::to_string(parents) + " named lots"};
    source::PineStrategyConfig config;
    config.initial_capital = 1000000;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 1;
    config.pyramiding = parents + 1;
    config.process_orders_on_close = true;
    config.close_entries_rule_any = true;
    config.commission_value = 0;
    config.margin_long = config.margin_short = 100;
    Script book(parents + 8, config);
    book.set_syminfo_timezone("UTC");
    book.set_syminfo_session("24x7");
    book.set_syminfo_mintick(0.25);
    book.calls[0] = [parents](Script& s) {
        for (int i = 0; i < 17 + parents; ++i)
            s.strategy_order("padding-" + std::to_string(i), true, 1.0, 25.0);
    };
    for (int i = 0; i < parents; ++i) {
        book.calls[i + 1] = [i](Script& s) {
            s.strategy_entry("close-parent-" + std::to_string(i), true, na, na, 100);
        };
    }
    double inside[] = {na, na};
    for (int batch = 0; batch < 2; ++batch) {
        book.calls[parents + 1 + batch] = [parents, batch, &inside](Script& s) {
            for (int i = 0; i < parents - batch; ++i)
                s.strategy_close("close-parent-" + std::to_string(i), {}, 1.0, na, true);
            inside[batch] = s.live_position_size();
        };
    }
    std::vector<Bar> bars;
    for (int i = 0; i < parents + 8; ++i)
        bars.push_back({100, 101, 99, 100, 1, start + i * 60000LL});
    book.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (!book.completed(check)) return;

    // docs/order-machine.md:137,238,244,311-312,815: only earlier batches have filled inside the callback.
    check.expect("live size after first batch of calls", inside[0], first);
    check.expect("live size after second batch of calls", inside[1], second);
}

} // namespace

int main() {
    for (bool magnifier : {false, true}) {
        for (bool hash_on : {false, true}) {
            sibling_stops(magnifier, hash_on);
            returning_short(magnifier, hash_on);
        }
    }
    limit_before_turn();
    leveraged_long_turn();
    runup_before_high();
    carried_stop();
    for (bool is_long : {true, false}) {
        opening_over_budget(is_long, 101.05, 1.0);
        opening_over_budget(is_long, 106.0, 50.0);
    }
    immediate_closes(3, 300.0, 297.0);
    immediate_closes(4, 400.0, 396.0);
    return failures == 0 ? 0 : 1;
}

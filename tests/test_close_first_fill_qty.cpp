// Adapter probe with synthetic prices. Observe the broker's applied transaction as
// well as the lot it opened: a turn can have the right net size for the wrong reason.
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1'704'067'200'000LL;
constexpr std::int64_t interval = 900'000;
constexpr int bar_count = 7;

enum class Prefix { Flatten, Direct, CanceledFlatten, CloseAll, Split };

struct OrderSizes {
    const char* name;
    double step, base_request, turn_request;
    // Counts of tradable lots, specified independently of the engine's lot floor.
    int base_lots, turn_lots;
    bool use_default;
};

struct Fill {
    std::string id, comment;
    std::int64_t epoch;
    double working, closed, opened;
};

class Probe final : public source::PineStrategyHost {
public:
    Probe(OrderSizes sizes, bool held_long, Prefix prefix, bool retries, bool any)
        : sizes(sizes), held_long(held_long), prefix(prefix), retries(retries) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_value = sizes.base_request;
        config.close_entries_rule_any = any;
        configure_pine_strategy(config); // fixed, pyramiding=1, 100% margins, next open
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", sizes.step);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i >= 0 && i < bar_count) positions[i] = physical_position().signed_units;
        if (i == 0) strategy_entry("base", held_long, missing, missing,
                                   sizes.use_default ? missing : sizes.base_request);
        if (i == 2) {
            if (prefix == Prefix::Split) {
                strategy_close("base", "first", 2, missing, false, 1);
                strategy_close("base", "second", 3, missing, false, 2);
            } else if (prefix == Prefix::CloseAll) {
                strategy_close_all();
            } else if (prefix != Prefix::Direct) strategy_close("", "");
            if (prefix == Prefix::CanceledFlatten) strategy_cancel_all();
            strategy_entry("turn", !held_long, missing, missing,
                           sizes.use_default ? missing : sizes.turn_request);
            if (retries) {
                strategy_close("base", "c1", prefix == Prefix::Split ? 2 : missing, missing, false, 1);
                strategy_close("base", "c2", prefix == Prefix::Split ? 3 : missing, missing, false, 2);
            }
        }
        // Leave the remainder alone: a new close could wake the old exits.
        if (prefix == Prefix::CloseAll || prefix == Prefix::Split) return;
        if (i == 3) strategy_close("turn", "", missing, missing, false, 3);
        if (i == 4) strategy_close("", "end");
    }

    OrderSizes sizes;
    bool held_long;
    Prefix prefix;
    bool retries;
    std::array<double, bar_count> positions{{missing, missing, missing, missing,
                                             missing, missing, missing}};
    std::vector<Fill> fills;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.push_back({e.request().label, e.request().comment, e.interval_open_ms(), e.filled_working,
                         e.closed_units, e.opened_units});
    }
};

struct Checks {
    std::string row;
    int failures = 0;

    void number(const std::string& field, double got, double want) {
        if (got == want) return;
        std::fprintf(stderr, "FAIL %s %s: expected %.17g got %.17g\n",
                     row.c_str(), field.c_str(), want, got);
        ++failures;
    }
    void label(const std::string& field, const std::string& got, const std::string& want) {
        if (got == want) return;
        std::fprintf(stderr, "FAIL %s %s: expected '%s' got '%s'\n",
                     row.c_str(), field.c_str(), want.c_str(), got.c_str());
        ++failures;
    }
};

int check_case(const OrderSizes& sizes, bool held_long, Prefix prefix, bool retries, bool any = false) {
    const bool all = prefix == Prefix::CloseAll;
    const bool flatten = prefix == Prefix::Flatten || all;
    const bool split = prefix == Prefix::Split;
    Checks check{std::string(sizes.name) + (held_long ? "/sell" : "/buy")
        + (split ? "/split" : all ? "/close_all" : flatten ? "/flatten"
            : prefix == Prefix::Direct ? "/direct" : "/canceled")
        + (any ? "/ANY" : "/FIFO")
        + (retries ? "/two-closes" : "/no-closes")};
    std::array<Bar, bar_count> bars;
    for (int i = 0; i < bar_count; ++i) {
        const double open = 100.0 + i;
        bars[i] = {open, open + 1, open - 1, open, 1000.0, start + i * interval};
    }
    Probe host(sizes, held_long, prefix, retries, any);
    host.run(bars.data(), bar_count, "15", "15", false);
    const double base = sizes.base_lots * sizes.step, own = sizes.turn_lots * sizes.step;
    const int sign = held_long ? 1 : -1;
    if (!host.last_error().empty() || host.positions[2] != sign * base) {
        std::fprintf(stderr, "NOT COMPARED %s: error '%s'/'' held %g/%g\n",
                     check.row.c_str(), host.last_error().c_str(), host.positions[2], sign * base);
        return 1;
    }
    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 7)
    // FIFO keeps the first closes. Under ANY the retries put them to
    // sleep. The book is already short, so none gets units again.
    const bool asleep = any && retries && (all || split);
    const bool cleanup = !all && !split;
    const char* base_exit = flatten ? "Close position order" : "turn";
    const double turn_qty = flatten || split ? own : (sizes.base_lots + sizes.turn_lots) * sizes.step;
    const double after = sign * (asleep ? base - own : -own);
    std::size_t index = 0;
    const auto fill = [&](const char* id, int bar, double qty, double closed, double opened,
                          const char* comment = "") {
        const auto i = index++;
        if (i >= host.fills.size()) return;
        const auto& f = host.fills[i];
        const std::string label(id);
        check.label("fill " + std::to_string(i), f.id, id);
        check.label(label + " comment", f.comment, comment);
        check.number(label + " booked qty", f.working, qty);
        check.number(label + " closed units", f.closed, closed);
        check.number(label + " signed opened units", f.opened, opened);
        check.number(label + " fill epoch", f.epoch, bars[bar].timestamp);
    };
    fill("base", 1, base, 0, sign * base);
    // Rule 5 of docs/order-machine.md: a closed trade shows the name of its close.
    // expectation corrected for an empty name: Close position order -> strategy.close_0,
    // because the same page gives an order the id "`Close entry(s) order
    // strategy.close_<k>` for a close", and only close_all is a close of all lots.
    if (flatten && !all) fill("Close entry(s) order strategy.close_0", 3, base, base, 0);
    if (!asleep && all) fill("Close position order", 3, base, base, 0);
    if (!asleep && split) {
        fill("Close entry(s) order strategy.close_0", 3, 2, 2, 0, "first");
        fill("Close entry(s) order strategy.close_1", 3, 3, 3, 0, "second");
    }
    if (asleep) fill("turn", 3, own, own, 0);
    else fill("turn", 3, turn_qty, flatten || split ? 0 : base, -sign * own);
    if (cleanup) fill("Close entry(s) order strategy.close_2", 4, own, own, 0);
    check.number("all applied fills", host.fills.size(), index);
    const double last = cleanup ? 0 : after;
    const std::array<double, bar_count> want{{0, sign * base, sign * base, after, last, last, last}};
    for (int i = 0; i < bar_count; ++i)
        check.number("position at bar " + std::to_string(i), host.positions[i], want[i]);

    check.number("closed trades", host.closed_trade_count(), cleanup || (split && !asleep) ? 2 : 1);
    const auto trade = [&](int i, const char* entry, const char* exit, bool is_long,
                           double qty, int entry_bar, int exit_bar, const char* comment = "") {
        if (host.closed_trade_count() <= static_cast<std::size_t>(i)) return;
        const auto t = host.get_trade(i);
        const std::string label(entry);
        check.label(label + " entry ID", t.entry_id, entry);
        check.label(label + " exit ID", t.exit_id, exit);
        check.label(label + " raw exit comment", t.exit_comment, comment);
        check.number(label + " side", t.is_long, is_long);
        check.number(label + " trade qty", t.qty, qty);
        check.number(label + " entry epoch", t.entry_time, bars[entry_bar].timestamp);
        check.number(label + " exit epoch", t.exit_time, bars[exit_bar].timestamp);
        check.number(label + " entry price", t.entry_price, bars[entry_bar].open);
        check.number(label + " exit price", t.exit_price, bars[exit_bar].open);
    };
    if (asleep) trade(0, "base", "turn", held_long, own, 1, 3, "turn");
    else if (split) {
        trade(0, "base", "Close entry(s) order base", held_long, 2, 1, 3, "first");
        trade(1, "base", "Close entry(s) order base", held_long, 3, 1, 3, "second");
    } else trade(0, "base", base_exit, held_long, base, 1, 3, base_exit);
    if (cleanup) trade(1, "turn", "Close entry(s) order turn", !held_long, own, 3, 4,
                       "Close entry(s) order turn");
    std::printf("%s %s\n", check.failures ? "FAIL" : "PASS", check.row.c_str());
    return check.failures;
}

// A whole named close uses the held lot before a later full close is
// sized. The later call cannot submit another order for those units.
class ClosesOnly final : public source::PineStrategyHost {
public:
    ClosesOnly(bool held_long, bool named_first) : held_long(held_long), named_first(named_first) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.0001);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("base", held_long, missing, missing, 1.0);
        if (i == 2) {
            if (named_first) strategy_close("base", "named", missing, missing, false, 1);
            strategy_close("", "all");
            if (!named_first) strategy_close("base", "named", missing, missing, false, 1);
        }
        if (i == 4) strategy_entry("next", held_long, missing, missing, 1.0);
    }

    bool held_long, named_first;
    std::uint64_t next_order = 0;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.request().label == "next") next_order = e.handle().incarnation;
    }
};

int check_closes_only(bool held_long, bool named_first) {
    Checks check{std::string("closes-only") + (held_long ? "/sell" : "/buy")
        + (named_first ? "/named-first" : "/full-first")};
    std::array<Bar, bar_count> bars;
    for (int i = 0; i < bar_count; ++i) {
        const double open = 100.0 + i;
        bars[i] = {open, open + 1, open - 1, open, 1000.0, start + i * interval};
    }
    ClosesOnly host(held_long, named_first);
    host.run(bars.data(), bar_count, "15", "15", false);
    check.label("engine error", host.last_error(), "");
    check.number("closed trades", host.closed_trade_count(), 1);
    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 7)
    // Under FIFO the first close spends the lot in the book.
    // expectation corrected: 4 -> 3, because only the first close places an order in either order.
    check.number("order number of the next entry", static_cast<double>(host.next_order), 3);
    std::printf("%s %s\n", check.failures ? "FAIL" : "PASS", check.row.c_str());
    return check.failures;
}

// The add restores a unit in the projected book between two full closes.
// The two sites on bar 1 keep separate orders. The calls on bar 3 share one.
int check_empty_targets() {
    struct EmptyTargets final : source::PineStrategyHost {
        std::vector<std::string> keys;
        std::vector<std::string> labels;
        std::vector<std::uint64_t> tickets;

        void on_source_bar(const Bar&) override {
            const int i = pine_bar_index();
            if (i == 0 || i == 2) strategy_entry("base", true, missing, missing, 1);
            if (i == 1) {
                strategy_close("", "first", missing, missing, false, 1);
                strategy_order("add", true, 1);
                strategy_close("", "second", missing, missing, false, 2);
            } else if (i == 3) {
                strategy_close("", "third");
                strategy_order("add", true, 1);
                strategy_close("", "fourth");
            } else return;
            for (const auto& order : source::OrderLinkTest::active(link_).machine.orders())
                keys.push_back(order.terms.key);
        }
        void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                     const NativeDecisionContext&) override {
            if (!e.closed_units) return;
            labels.push_back(e.request().label);
            tickets.push_back(e.handle().incarnation);
        }
    } host;
    host.configure_pine_strategy({});
    host.set_syminfo_mintick(1);
    host.set_syminfo_metadata("qty_step", 1);
    std::array<Bar, 5> bars;
    for (int i = 0; i < 5; ++i)
        bars[i] = {100, 100, 100, 100, 1, start + i * interval};
    host.run(bars.data(), 5, "15", "15", false);
    // expectation corrected: 6 working orders -> 5, because rule 5 gives both closes without a target or a place one id, so the second corrects
    // the first.
    if (host.last_run_status() || !host.last_error().empty() || host.labels.size() != 3
        || host.closed_trade_count() != 3 || host.keys.size() != 5) {
        std::fprintf(stderr, "NOT COMPARED empty targets: status %d/0, error '%s'/'', "
                     "working %zu/5, closing fills %zu/3, trades %zu/3\n",
                     host.last_run_status(), host.last_error().c_str(), host.keys.size(),
                     host.labels.size(), host.closed_trade_count());
        return 1;
    }
    Checks check{"empty targets"};
    check.label("first key", host.keys[0], "Close entry(s) order strategy.close_0");
    check.label("intervening order", host.keys[1], "add");
    check.label("second key", host.keys[2], "Close entry(s) order strategy.close_1");
    // expectation corrected: Close position order -> strategy.close_0, as above.
    check.label("corrected close", host.keys[3], "Close entry(s) order strategy.close_0");
    check.label("next intervening order", host.keys[4], "add");
    check.number("distinct site tickets", host.tickets[0] != host.tickets[1], 1);
    const char* comments[] = {"first", "second", "fourth"};
    const char* labels[] = {"Close entry(s) order strategy.close_0",
                            "Close entry(s) order strategy.close_1",
                            "Close entry(s) order strategy.close_0"};
    for (int i = 0; i < 3; ++i) {
        check.label("fill " + std::to_string(i), host.labels[i], labels[i]);
        check.label("comment " + std::to_string(i), host.get_trade(i).exit_comment, comments[i]);
    }
    return check.failures;
}
} // namespace

int main() {
    constexpr double step = 1.0;
    constexpr int base_lots = 5, boundary = 11;
    const double base = (base_lots + 0.5) * step, edge = boundary * step;
    const OrderSizes sizes[] = {
        {"default", 0.0001, 1, 1, 10000, 10000, true},
        // Recorded on TradingView 2026-12-13 (order machine version 5, rule 4)
        // expectation corrected: 10 -> 25000 steps, because each step
        // now holds 0.0001 of the same 2.5 units.
        {"fractional-default", 0.0001, 2.5, 2.5, 25000, 25000, true},
        {"below", step, base, std::nextafter(edge, 0.0), base_lots, boundary - 1, false},
        {"exact", step, base, edge, base_lots, boundary, false},
        {"above", step, base, std::nextafter(edge, edge + step), base_lots, boundary, false},
        // Recorded on TradingView 2026-12-13 (order machine version 5, rule 4)
        // expectation corrected: 3.5 / 1.5 -> 3.625 / 1.625, because
        // both requests fit exactly on the recorded quantity grid.
        {"smaller-turn", 0.0001, 3.625, 1.625, 36250, 16250, false},
    };
    int failures = check_empty_targets();
    for (const auto& row : sizes) {
        for (bool held_long : {true, false}) {
            for (bool retries : {false, true})
                failures += check_case(row, held_long, Prefix::Flatten, retries);
            // The original side still needs closing. A genuine reversal spends
            // the held lots in addition to its own, even if a flatten was canceled.
            failures += check_case(row, held_long, Prefix::Direct, true);
            failures += check_case(row, held_long, Prefix::CanceledFlatten, true);
        }
    }
    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 4)
    // The entry trades three after a close and eight from the original
    // book, including after cancel_all restores it.
    const OrderSizes turn{"five to three", 0.0001, 5, 3, 50000, 30000, false};
    for (bool any : {false, true}) {
        failures += check_case(turn, true, Prefix::Direct, true, any);
        failures += check_case(turn, true, Prefix::CanceledFlatten, true, any);
        for (bool retries : {false, true})
            failures += check_case(turn, true, Prefix::CloseAll, retries, any);
        // Recorded on TradingView 2026-12-13 (order machine version 5, rule 10)
        failures += check_case(turn, true, Prefix::Split, true, any);
    }
    for (bool held_long : {true, false})
        for (bool named_first : {true, false}) failures += check_closes_only(held_long, named_first);
    return failures == 0 ? 0 : 1;
}

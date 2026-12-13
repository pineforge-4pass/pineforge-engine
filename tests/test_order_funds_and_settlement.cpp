#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t period = 900'000;

Bar level(double price) { return {price, price, price, price, 1, 0}; }

struct Fill {
    std::string id;
    int bar;
    double price, closed, opened;
};

class Book;
struct Row {
    using Script = void (*)(Book&, int);
    const char* name;
    double capital, fee;
    Script script;
    std::vector<Bar> bars;
    int send_bar;
    double before_send;
};

class Book final : public source::PineStrategyHost {
public:
    using source::PineStrategyHost::strategy_close;
    using source::PineStrategyHost::strategy_entry;
    using source::PineStrategyHost::strategy_exit;
    using source::PineStrategyHost::strategy_order;

    explicit Book(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.margin_long = config.margin_short = 100;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = row.fee;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
    }

    bool play() {
        auto bars = row_.bars;
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i].timestamp = (static_cast<std::int64_t>(i) + 1) * period;
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        if (last_run_status() == 0 && last_error().empty() &&
            positions.size() == bars.size() && before == row_.before_send) return true;
        std::fprintf(stderr, "%s NOT COMPARED: status %d expected 0, error '%s' expected '', "
                     "bar evaluations %zu expected %zu, send position %g expected %g\n",
                     row_.name, last_run_status(), last_error().c_str(), positions.size(),
                     bars.size(), before, row_.before_send);
        return false;
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == row_.send_bar) before = signed_position_size();
        row_.script(*this, bar);
        positions.push_back(signed_position_size());
        pending.push_back(pending_order_count());
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.interval_index(), fill.resolved_price,
                         std::abs(fill.closed_units), std::abs(fill.opened_units)});
    }

    bool expect(const char* field, double actual, double wanted) const {
        if (actual == wanted) return true;
        std::fprintf(stderr, "%s FAIL %s: %g expected %g\n", row_.name, field, actual, wanted);
        return false;
    }
    bool expect_fills(std::initializer_list<Fill> wanted) const {
        if (fills.size() != wanted.size()) {
            std::fprintf(stderr, "%s FAIL fill count: %zu expected %zu; "
                         "fill details NOT COMPARED (counts differ)\n",
                         row_.name, fills.size(), wanted.size());
            return false;
        }
        std::size_t i = 0;
        for (const auto& w : wanted) {
            const auto& f = fills[i++];
            if (f.id == w.id && f.bar == w.bar && f.price == w.price &&
                f.closed == w.closed && f.opened == w.opened) continue;
            std::fprintf(stderr, "%s FAIL fill %zu: %s bar %d price %g closed %g opened %g; "
                         "expected %s bar %d price %g closed %g opened %g\n",
                         row_.name, i, f.id.c_str(), f.bar, f.price, f.closed, f.opened,
                         w.id.c_str(), w.bar, w.price, w.closed, w.opened);
            return false;
        }
        return true;
    }

    std::vector<double> positions;
    std::vector<int> pending;
    std::vector<Fill> fills;
private:
    const Row& row_;
    double before = na;
};

// Derived from rule 19, not measured. A plain order leaving 23 short
// costs 460 at submission. Only an entry can retain the closing part.
// expectation corrected: 2 -> 1 fills for the plain order, because
// 460 exceeds the available 431, even though the stop would fit later.
bool stop_keeps_only_close() {
    const Row row{"stop_submit_closing_units", 431, 0, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("held", true, na, na, 3);
        if (i == 1) b.strategy_order("sell", false, 26, na, 18);
    }, {level(20), level(20), level(19), {19, 19, 17, 18, 1, 0}}, 1, 3};
    Book b(row);
    if (!b.play() || !b.expect("refused at submission", b.pending[1], 0)
        || !b.expect_fills({{"held", 1, 20, 0, 3}})
        || !b.expect("held after touch", b.positions.back(), 3)) return false;
    auto entry = row;
    entry.script = [](Book& book, int i) {
        if (i == 0) book.strategy_entry("held", true, na, na, 3);
        if (i == 1) book.strategy_entry("sell", false, na, 18, 23);
    };
    Book turn(entry);
    return turn.play() && turn.expect("still held before reach", turn.positions[2], 3) &&
        turn.expect_fills({{"held", 1, 20, 0, 3}, {"sell", 3, 18, 3, 0}}) &&
        turn.expect("final position", turn.positions.back(), 0);
}

// expectation corrected: 0 -> 1 working order, because 30 * 20 > 431
// refuses only the new size. Same function, kind and group: the old order
// stays (rules 19b and 5a, RULES.md:165,72).
bool stop_limit_replacement() {
    // Row::Script is a function pointer. Save the call-time row before it arms.
    static thread_local pf_pending_order_v1_t survivor;
    static thread_local int copy_status;
    copy_status = -1;
    const Row row{"stop_limit_unfunded_replacement", 431, 0, [](Book& b, int i) {
        if (i == 0 || i == 1) b.strategy_order("rest", true, i == 0 ? 2 : 30, 19, 24);
        if (i == 1) copy_status = b.pending_intent_view().copy_v1(0, &survivor);
    }, {level(20), level(20), {20, 25, 20, 24, 1, 0}, level(18)}, 1, 0};
    Book b(row);
    if (!b.play()) return false;
    if (b.pending[0] != 1) {
        std::fprintf(stderr, "%s NOT COMPARED: original working orders %d expected 1\n",
                     row.name, b.pending[0]);
        return false;
    }
    // Rules 5a and 19b (RULES.md:72,165): one original buy, 2 at stop 24 / limit 19.
    if (b.pending[1] != 1 || copy_status != 0) {
        std::fprintf(stderr, "%s NOT COMPARED: working orders after replacement %d expected 1, "
                     "copy_v1 returned %d expected 0\n", row.name, b.pending[1], copy_status);
        return false;
    }
    if (std::string_view(survivor.id) != "rest" || !survivor.is_long || survivor.qty != 2 ||
        survivor.stop_price != 24 || survivor.limit_price != 19) {
        std::fprintf(stderr, "%s FAIL survivor: %s %s %g stop %g limit %g; "
                     "expected rest buy 2 stop 24 limit 19\n", row.name, survivor.id,
                     survivor.is_long ? "buy" : "sell", survivor.qty,
                     survivor.stop_price, survivor.limit_price);
        return false;
    }
    // Rules 13 and 20 (RULES.md:124-131,170): bar 2 arms but never reaches 19.
    // expectation corrected: no fill, flat -> bar 3 opens 2 at 18 from flat, ending +2.
    return b.expect_fills({{"rest", 3, 18, 0, 2}}) &&
        b.expect("final position", b.positions.back(), 2);
}

// Derived from rules 13 and 19, not measured. The same refusal applies
// to a stop-limit. The entry's closing part must wait for the limit.
// expectation corrected: 2 -> 1 fills for the unaffordable plain order.
bool stop_limit_keeps_both_levels() {
    const Row row{"stop_limit_closing_units_wait_for_limit", 431, 0, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("held", true, na, na, 3);
        if (i == 1) b.strategy_order("sell", false, 26, 22, 18);
    }, {level(20), level(20), {20, 20, 17, 17, 1, 0}, {17, 22, 17, 22, 1, 0}}, 1, 3};
    Book b(row);
    if (!b.play() || !b.expect("refused at submission", b.pending[1], 0)
        || !b.expect_fills({{"held", 1, 20, 0, 3}})
        || !b.expect("held after limit", b.positions.back(), 3)) return false;
    auto entry = row;
    entry.script = [](Book& book, int i) {
        if (i == 0) book.strategy_entry("held", true, na, na, 3);
        if (i == 1) book.strategy_entry("sell", false, 22, 18, 23);
    };
    Book turn(entry);
    return turn.play() && turn.expect("position after activation", turn.positions[2], 3) &&
        turn.expect("waiting for limit", turn.pending[2], 1) &&
        turn.expect_fills({{"held", 1, 20, 0, 3}, {"sell", 3, 22, 3, 0}}) &&
        turn.expect("final position", turn.positions.back(), 0);
}

// Derived, not measured: the short's gain raises equity to
// 375 + 4*(30-20) = 415. Only the 20 opening units need margin.
// They cost 400 at submission and exactly 415 at the fill.
// Check the fill before any margin call reduces the new position.
bool opening_units_fit() {
    const Row row{"stop_opening_units_fit", 375, 0, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("held", false, na, na, 4);
        if (i == 2) b.strategy_order("buy", true, 24, na, 20.75);
    }, {level(30), level(30), level(20), {20, 21, 20, 21, 1, 0}}, 2, -4};
    Book b(row);
    if (!b.play()) return false;
    int buys = 0;
    for (const auto& f : b.fills) {
        if (f.id != "buy") continue;
        ++buys;
        if (!b.expect("bar", f.bar, 3) || !b.expect("price", f.price, 20.75) ||
            !b.expect("closed", f.closed, 4) || !b.expect("opened", f.opened, 20)) return false;
    }
    return b.expect("buy fills", buys, 1);
}

// Derived, not measured: the exit opens nothing, so all eight units
// close even though their value at 27 exceeds the original budget of 161.
bool closing_only_exit() {
    const Row row{"exit_has_no_opening_margin", 161, 0, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("held", true, na, na, 8);
        if (i == 1) b.strategy_exit("exit", "held", 22, na);
    }, {level(20), level(20), level(27)}, 1, 8};
    Book b(row);
    return b.play() && b.expect_fills({{"held", 1, 20, 0, 8}, {"exit", 2, 27, 8, 0}}) &&
        b.expect("flat", b.positions.back(), 0);
}

// Derived, not measured: the gap crosses all three stops at the same
// level, so they fill in submission order even across different bars.
// No market order competes with them.
bool gap_stop_queue() {
    const Row row{"three_resting_stops_at_gap", 1000, 0, [](Book& b, int i) {
        if (i == 0) {
            b.strategy_order("first", true, 1, na, 24);
            b.strategy_order("second", true, 2, na, 24);
        }
        if (i == 1) b.strategy_order("third", true, 3, na, 24);
    }, {level(20), level(20), level(25)}, 1, 0};
    Book b(row);
    return b.play() && b.expect_fills({{"first", 2, 25, 0, 1}, {"second", 2, 25, 0, 2},
                                       {"third", 2, 25, 0, 3}});
}

// Derived, not measured: resubmitting the same order uses the short's
// gain of 8, so 475 + 8 now covers the 20 opening units at 24.
bool resubmitted_stop_uses_new_funds() {
    const Row row{"resent_stop_uses_replacement_equity", 475, 0, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("held", false, na, na, 2);
        if (i == 1 || i == 2) b.strategy_order("turn", true, 22, na, 24);
    }, {level(20), level(20), level(16), level(24)}, 1, -2};
    Book b(row);
    if (!b.play()) return false;
    for (const auto& f : b.fills) if (f.id == "turn")
        return b.expect("replacement bar", f.bar, 3) && b.expect("fill price", f.price, 24) &&
            b.expect("closed", f.closed, 2) && b.expect("opened", f.opened, 20);
    return b.expect("replacement fills", 0, 1);
}

struct Check { std::string_view name; bool (*run)(); };
constexpr Check checks[] = {
    {"stop_submit_closing_units", stop_keeps_only_close},
    {"stop_limit_unfunded_replacement", stop_limit_replacement},
    {"stop_limit_closing_units_wait_for_limit", stop_limit_keeps_both_levels},
    {"stop_opening_units_fit", opening_units_fit},
    {"exit_has_no_opening_margin", closing_only_exit},
    {"three_resting_stops_at_gap", gap_stop_queue},
    {"resent_stop_uses_replacement_equity", resubmitted_stop_uses_new_funds},
};
}

int main(int argc, char** argv) {
    if (argc == 2) for (const auto& row : checks) {
        if (row.name != argv[1]) continue;
        const bool ok = row.run();
        std::fprintf(stderr, "%s %s\n", argv[1], ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    }
    std::fprintf(stderr, "NOT COMPARED: expected one registered row, got %d arguments: %s\n",
                 argc - 1, argc > 1 ? argv[1] : "(missing)");
    return 2;
}

// SPDX-License-Identifier: Apache-2.0
// Inside one calculation the book holds the lots as they would be if the
// calculation's market orders had filled already, and at one open the buys
// fill before the sells, whatever the call order. A later entry's limit on
// entries (pyramiding) counts the lots of that book.
//
// Synthetic prices on a made-up symbol: flat one-minute bars at 100, 101,
// 102, 103 and 104. First-in-first-out close rule, pyramiding 2, no fees, no
// slippage, money far above every order; the script calculates at bar closes,
// so what a calculation sends fills at the next bar's open.
//   bar 0: strategy.entry B, long 1   -> lot B, filled at bar 1's open (101)
//   bar 1: strategy.entry A, long 2   -> lot A, filled at bar 2's open (102)
//   bar 2, called in this order:
//     1. strategy.order X, sell 1     a plain sell: the oldest lot first
//     2. strategy.close B             first the lots of id B; 1 unit
//     3. strategy.entry B, long 1     the book holds one lot (A): placed
//     4. strategy.entry C, long 1     the decision checked here
// Calls play immediately (rules :75, :94, :97). After X there is no B in
// the projected book, so the close spends one A. Buying B' leaves [A 1,
// B' 1] at the cap. Only the next open sorts buys first (rules :150, :297):
// buy B', sell X (lot B), then close B'. The actual book keeps A 2.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "order_link_replay.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1'704'067'200'000LL;
constexpr std::int64_t minute = 60'000;
constexpr int bar_count = 5;

int checks = 0;
int failures = 0;

void check(bool ok, const char* expr, int line) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("  FAIL  %s:%d  %s\n", __FILE__, line, expr);
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct Fill {
    std::string comment;
    int bar = -1;
    double price = 0, opened = 0, closed = 0;
};

class Script final : public source::PineStrategyHost {
public:
    Script() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.pyramiding = 2;
        config.close_entries_rule_any = false;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
        set_syminfo_string("tickerid", "MADEUP:BUYSFIRST");
    }

    std::vector<Fill> fills;
    double held_at_calls = missing;
    int rows_before_c = -1;
    int rows_after_c = -1;
    bool called = false;

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("B", true, missing, missing, 1, "open b");
        if (i == 1) strategy_entry("A", true, missing, missing, 2, "open a");
        if (i != 2) return;
        held_at_calls = live_position_size();
        strategy_order("X", false, 1, missing, missing, "", 0, "sell x");
        // The script's one written close: site number one.
        strategy_close("B", "close b", missing, missing, false, 1ULL);
        strategy_entry("B", true, missing, missing, 1, "buy b");
        const auto& machine = source::OrderLinkTest::active(link_).machine;
        const auto& book = machine.book();
        CHECK(book.size() == 2);
        CHECK(book.size() == 2 && book.front().id == "A" && book.front().lot != 0);
        CHECK(book.size() == 2 && book.back().id == "B" && book.back().lot == 0);
        CHECK(book.size() == 2 && book.front().steps == book.back().steps);
        rows_before_c = pending_order_count();
        strategy_entry("C", true, missing, missing, 1, "buy c");
        rows_after_c = pending_order_count();
        CHECK(book.size() == 2);
        for (const auto& order : machine.orders()) CHECK(order.terms.key != "C");
        called = true;
    }

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.push_back({e.request().comment, e.interval_index(), e.resolved_price,
                         e.opened_units, e.closed_units});
    }
};

struct Expected {
    const char* comment;
    int bar;
    double price, opened, closed;
};

// Every fill of the run, in the order the rules give: opened units are signed,
// closed units are a count.
constexpr Expected expected[]{
    {"open b", 1, 101, 1, 0},
    {"open a", 2, 102, 2, 0},
    {"buy b", 3, 103, 1, 0},
    // expectation corrected: buy C -> no C fill, because the entry limit
    // is tested at the call, before the round sorts the buys (rules :84, :150).
    {"sell x", 3, 103, 0, 1},
    {"close b", 3, 103, 0, 1},
};
} // namespace

int main() {
    std::array<Bar, bar_count> bars;
    for (int i = 0; i < bar_count; ++i) {
        const double price = 100.0 + i;
        bars[i] = {price, price, price, price, 1000.0, start + i * minute};
    }
    Script script;
    script.run(bars.data(), bar_count, "1", "1");
    if (!script.last_error().empty() || !script.called) {
        std::printf("NOT COMPARED: error '%s', calls reached %d\n",
                    script.last_error().c_str(), int(script.called));
        return 1;
    }

    // Before the calls of bar 2: lot B (1) and lot A (2) are open.
    CHECK(script.held_at_calls == 3);
    // expectation corrected: +1 -> +0, because A and B fill the two
    // projected slots at C's call (rules :84, :94).
    CHECK(script.rows_before_c == 3);
    CHECK(script.rows_after_c == script.rows_before_c);

    CHECK(script.fills.size() == std::size(expected));
    for (std::size_t k = 0; k < std::size(expected); ++k) {
        const auto& want = expected[k];
        const Fill* got = k < script.fills.size() ? &script.fills[k] : nullptr;
        if (!got) std::printf("  fill %zu (%s): none\n", k, want.comment);
        else
            std::printf("  fill %zu: '%s' bar %d price %g opened %g closed %g\n", k,
                        got->comment.c_str(), got->bar, got->price, got->opened, got->closed);
        CHECK(got && got->comment == want.comment);
        CHECK(got && got->bar == want.bar);
        CHECK(got && got->price == want.price);
        CHECK(got && got->opened == want.opened);
        CHECK(got && got->closed == want.closed);
    }
    for (const auto& fill : script.fills) CHECK(fill.comment != "buy c");
    // expectation corrected: 3 -> 2, because only B' was admitted before
    // the two sells, leaving the two units of A (rules :84, :150, :191).
    CHECK(script.live_position_size() == 2);

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

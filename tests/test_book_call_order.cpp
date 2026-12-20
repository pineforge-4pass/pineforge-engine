// SPDX-License-Identifier: Apache-2.0
// Rule 6 of docs/order-machine.md: each market call changes the book at once,
// in the order the script makes the calls. At the close of bar 2 the oldest
// lot is B (1 unit), followed by A (2 units). The limit is two lots.
//   Sell X takes the oldest unit, leaving A 2.
//   Close B asks for one unit. B is gone from the book, so it takes one
//   from A, leaving A 1.
//   Buy B adds a new lot, leaving A 1 and B 1.
//   Buy C finds both places taken, so it leaves no working order.
//
// Rule 13 of docs/order-machine.md puts buys before sells at the next open.
// At bar 3's open, buy B opens one unit, then sell X and close B each
// sell one. That fill order does not decide whether C gets a place.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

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
        rows_before_c = pending_order_count();
        strategy_entry("C", true, missing, missing, 1, "buy c");
        rows_after_c = pending_order_count();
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
    // C cannot add a working order to X, the close and the new B.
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
    // FIFO charges the two sales to the original B and one unit of A.
    const auto lots = script.native_open_lots(bars.back().close);
    CHECK(lots.size() == 2);
    CHECK(lots.size() > 0 && lots[0].entry_label == "A");
    CHECK(lots.size() > 0 && lots[0].signed_units == 1);
    CHECK(lots.size() > 1 && lots[1].entry_label == "B");
    CHECK(lots.size() > 1 && lots[1].signed_units == 1);
    CHECK(script.live_position_size() == 2);

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

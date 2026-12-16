// SPDX-License-Identifier: Apache-2.0
// A written strategy.close is one order per call site. Synthetic prices on a
// made-up symbol, plain-word comments, the default first-in-first-out close
// rule. Every close goes through the written close door with a site number,
// the way generated code calls it.
//
// One site run twice in one calculation, first for A with no quantity and
// then for B with a quantity of 2 and its own comment, stands as one order
// under the site's id. Its first fill is that order's and carries the second
// comment. Two different sites on one entry stand as two orders, each under its
// own id with its own comment, and a fill carries the comment of its own site.
// A fill is matched to its order by the order's number. The closed trade shows
// the entry the call names, not the site.
//
// Only the key is pinned: no fill size, no fill order across lots and no
// remaining position.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/order_link_run.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    struct Standing {
        std::string key, comment;
        std::uint64_t number = 0;
    };
    // The standing close orders: each order's key, the comment of the call
    // that owns the order now, and the order's number.
    static std::vector<Standing> closes(const OrderLink& link) {
        const auto& run = *link.run_;
        std::vector<Standing> out;
        for (const auto& order : run.machine.orders()) {
            if (order.margin || !order.close) continue;
            out.push_back({order.terms.key, run.notes.at(run.machine.sender(order).ref).comment,
                           order.place});
        }
        return out;
    }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1'704'067'200'000LL;
constexpr std::int64_t interval = 900'000;
constexpr int bar_count = 6;
// The ids of written sites 1 and 2.
const std::string site_one = "Close entry(s) order strategy.close_0";
const std::string site_two = "Close entry(s) order strategy.close_1";

int checks = 0;
int failures = 0;
const char* scenario = "";

void check(bool ok, const char* expr, int line) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("  FAIL  [%s] %s:%d  %s\n", scenario, __FILE__, line, expr);
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct Fill {
    std::string comment;
    std::uint64_t order = 0; // the number of the order that filled
    std::size_t first_trade = 0, trades = 0;
};

enum class Shape { OneSiteTwice, TwoSites };

class Probe final : public source::PineStrategyHost {
public:
    explicit Probe(Shape shape) : shape_(shape) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.pyramiding = 2;
        config.close_entries_rule_any = false;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_string("tickerid", "MADEUP:CLOSEKEY");
    }

    std::vector<source::OrderLinkTest::Standing> standing;
    std::vector<Fill> fills;
    std::size_t fills_before_close = 0;
    bool closed = false;

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (shape_ == Shape::OneSiteTwice) {
            if (i == 0) strategy_entry("A", true, missing, missing, 1);
            if (i == 1) strategy_entry("B", true, missing, missing, 2);
            if (i == 2) {
                fills_before_close = fills.size();
                struct Call {
                    const char* id;
                    const char* comment;
                    double qty;
                };
                const Call calls[] = {{"A", "first words", missing}, {"B", "second words", 2}};
                // One written site: the same line and the same site number.
                for (const auto& call : calls)
                    strategy_close(call.id, call.comment, call.qty, missing, false, 1ULL);
                standing = source::OrderLinkTest::closes(link_);
                closed = true;
            }
            return;
        }
        if (i == 0) strategy_entry("A", true, missing, missing, 2);
        if (i == 1) {
            fills_before_close = fills.size();
            strategy_close("A", "site one words", 1, missing, false, 1ULL);
            strategy_close("A", "site two words", 1, missing, false, 2ULL);
            standing = source::OrderLinkTest::closes(link_);
            closed = true;
        }
    }

private:
    Shape shape_;

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.push_back({e.request().comment, e.handle().incarnation,
                         e.first_trade_index, e.closed_trade_count});
    }
};

void run(Probe& host) {
    std::array<Bar, bar_count> bars;
    for (int i = 0; i < bar_count; ++i) {
        const double open = 100.0 + i;
        bars[i] = {open, open + 1, open - 1, open, 1000.0, start + i * interval};
    }
    host.run(bars.data(), bar_count, "15", "15", false);
    CHECK(host.last_error().empty());
    CHECK(host.closed);
}

// Every trade a fill closes shows the entry its call names.
void check_shown_name(const Probe& host, const Fill& fill, const std::string& name) {
    CHECK(fill.trades > 0);
    for (std::size_t i = 0; i < fill.trades; ++i)
        CHECK(host.materialize_report_trade(static_cast<int>(fill.first_trade + i)).exit_id == name);
}

// Two long lots, A first and then B. One written site runs twice in one
// calculation: for A with no quantity, then for B with 2 and its own comment.
void one_site_run_twice_stands_as_one_order() {
    scenario = "one_site_run_twice_stands_as_one_order";
    Probe host(Shape::OneSiteTwice);
    run(host);
    // Both lots are open before the calls.
    CHECK(host.fills_before_close == 2);

    // One standing close order, under the site's id.
    CHECK(host.standing.size() == 1);
    if (host.standing.size() == 1) CHECK(host.standing[0].key == site_one);

    // The first fill after the calls is that order's. It carries the second
    // call's comment, and its trades show the second call's entry.
    CHECK(host.fills.size() > host.fills_before_close);
    if (host.fills.size() > host.fills_before_close) {
        const auto& first = host.fills[host.fills_before_close];
        // expectation corrected: the fill's label names the entry, so the
        // order's number ties the fill to the site.
        if (host.standing.size() == 1) CHECK(first.order == host.standing[0].number);
        CHECK(first.comment == "second words");
        check_shown_name(host, first, "Close entry(s) order B");
    }
}

// One long lot of A. Two different written sites close part of it in one
// calculation, each with its own comment.
void two_sites_stand_as_two_orders() {
    scenario = "two_sites_stand_as_two_orders";
    Probe host(Shape::TwoSites);
    run(host);
    // The lot is open before the calls.
    CHECK(host.fills_before_close == 1);

    // Two standing orders, each under its own site's id with its own comment.
    CHECK(host.standing.size() == 2);
    int one = 0, two = 0, other = 0;
    for (const auto& order : host.standing) {
        if (order.key == site_one) {
            ++one;
            CHECK(order.comment == "site one words");
        } else if (order.key == site_two) {
            ++two;
            CHECK(order.comment == "site two words");
        } else {
            ++other;
        }
    }
    CHECK(one == 1);
    CHECK(two == 1);
    CHECK(other == 0);

    // Whichever order fills, and however much, a fill belongs to one of the two
    // orders and carries the comment of that order's site. Its trades show A,
    // the entry both sites name. At least one fill keeps this from passing on
    // nothing.
    std::size_t close_fills = 0;
    for (std::size_t i = host.fills_before_close; i < host.fills.size(); ++i) {
        const auto& fill = host.fills[i];
        ++close_fills;
        // expectation corrected: the fill's label names the entry, so the
        // order's number ties the fill to the site.
        int own_orders = 0;
        for (const auto& order : host.standing) {
            if (order.number != fill.order) continue;
            ++own_orders;
            CHECK(fill.comment == order.comment);
        }
        CHECK(own_orders == 1);
        check_shown_name(host, fill, "Close entry(s) order A");
    }
    CHECK(close_fills > 0);
}

} // namespace

int main() {
    one_site_run_twice_stands_as_one_order();
    two_sites_stand_as_two_orders();
    std::printf("adapter close site key: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

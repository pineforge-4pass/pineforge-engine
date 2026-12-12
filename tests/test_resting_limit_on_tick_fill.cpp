#include "l4a_native_route_guard.hpp"
#include <pineforge/pending_order_mirror.hpp>

#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr char parent[] = "spruce";
constexpr char order[] = "larch";

Bar bar(int minute, double open, double high, double low, double close) {
    return {open, high, low, close, 100, 1736208000000LL + minute * 60000LL};
}

enum class Kind { Entry, Order, Exit, PrearmedExit, Refill, Pair, Mirror };
enum class Path { Chart, Samples, Lower };

const char* path_name(Path path) {
    return path == Path::Samples ? "samples" : path == Path::Lower ? "lower" : "chart";
}

struct Fill {
    std::string id;
    int bar;
    double price, opened, closed;
};

class Host final : public source::PineStrategyHost {
public:
    Host(Kind kind, bool buy, double limit, double tick)
        : kind_(kind), buy_(buy), limit_(limit) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = kind == Kind::Refill;
        config.pyramiding = kind == Kind::Refill ? 2 : 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0 && !placed_) {
            placed_ = true;
            switch (kind_) {
            case Kind::Entry:
            case Kind::Mirror: strategy_entry(order, buy_, limit_, none, 1); break;
            case Kind::Order: strategy_order(order, buy_, 1, limit_, none, "", 0); break;
            case Kind::Exit: strategy_entry(parent, !buy_, none, none, 1); break;
            case Kind::PrearmedExit:
                strategy_entry(parent, true, none, 105, 1);
                strategy_exit(order, parent, limit_, none);
                break;
            case Kind::Refill: strategy_entry(parent, buy_, buy_ ? 101 : 99, none, 1); break;
            case Kind::Pair:
                strategy_entry(parent, false, limit_, none, 1);
                strategy_entry(order, true, 100.10, none, 1);
                break;
            }
        }
        if (index != 1) return;
        if (kind_ == Kind::Exit) strategy_exit(order, parent, limit_, none);
        if (kind_ == Kind::Refill && !fills.empty() && !refilled) {
            const auto point = current_execution_point();
            if (point && point->quote_kind == NativeCurrentQuoteKind::ExecutionAnchor) {
                refilled = true;
                strategy_entry(order, buy_, limit_, none, 1);
            }
        }
        if (kind_ == Kind::Mirror) {
            pending = pending_order_count();
            if (pending == 1) {
                pf_pending_order_v1_t row{};
                copy_status = pending_intent_view().copy_v1(0, &row);
                if (copy_status == 0) {
                    reported_id = row.id;
                    reported_limit = row.limit_price;
                }
            }
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.push_back({e.request().label, e.interval_index(), e.resolved_price,
                         e.opened_units, e.closed_units});
    }

    std::vector<Fill> fills;
    bool refilled = false;
    int pending = -1, copy_status = -1;
    std::string reported_id;
    double reported_limit = none;

private:
    Kind kind_;
    bool buy_;
    double limit_;
    bool placed_ = false;
};

struct Row {
    const char* name;
    Kind kind;
    bool buy;
    double limit;
    std::vector<Bar> bars;
    int fill_bar;
    double fill_price;
    double tick = 0.05;
    bool samples_only = false;
};

bool check(const Row& row, Path path) {
    Host host(row.kind, row.buy, row.limit, row.tick);
    host.run(row.bars.data(), static_cast<int>(row.bars.size()), "1",
             path == Path::Lower ? "2" : "1", path != Path::Chart, 4,
             MagnifierDistribution::ENDPOINTS);
    const auto mode = path_name(path);
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        std::fprintf(stderr, "%s/%s NOT COMPARED: expected status 0 and an empty error; "
                     "got %d (%s)\n", row.name, mode, host.last_run_status(),
                     host.last_error().c_str());
        return false;
    }
    if (row.kind == Kind::Mirror) {
        if (host.pending != 1 || host.copy_status != 0 || host.reported_id != order) {
            std::fprintf(stderr, "%s/%s NOT COMPARED: expected 1 pending %s, copy status 0; "
                         "got %d, '%s', status %d\n", row.name, mode, order, host.pending,
                         host.reported_id.c_str(), host.copy_status);
            return false;
        }
        const bool ok = host.reported_limit == row.limit && host.fills.empty();
        std::printf("%s/%s %s: expected %.17g and 0 fills; got %.17g and %zu\n",
                    row.name, mode, ok ? "PASS" : "FAIL", row.limit, host.reported_limit,
                    host.fills.size());
        return ok;
    }
    const bool exit = row.kind == Kind::Exit || row.kind == Kind::PrearmedExit;
    const bool child = row.kind == Kind::Refill || exit;
    const bool pair = row.kind == Kind::Pair;
    const auto count = child || pair ? 2U : 1U;
    if (host.fills.size() != count) {
        std::fprintf(stderr, "%s/%s FAIL: expected %u fills, got %zu; details NOT COMPARED\n",
                     row.name, mode, count, host.fills.size());
        for (const auto& fill : host.fills) {
            std::fprintf(stderr, "  %s/%s: %s bar %d at %.17g\n", row.name, mode,
                         fill.id.c_str(), fill.bar, fill.price);
        }
        return false;
    }
    const auto& first = host.fills.front();
    if (child) {
        const bool refill = row.kind == Kind::Refill;
        const double seed_price = row.kind == Kind::PrearmedExit ? 105
            : refill ? (row.buy ? 101 : 99) : 100;
        const double seed_units = (refill ? row.buy : !row.buy) ? 1 : -1;
        if (first.id != parent || first.bar != 1 || first.price != seed_price
            || first.opened != seed_units || (refill && !host.refilled)) {
            std::fprintf(stderr, "%s/%s NOT COMPARED: expected %s bar 1 at %g opening %g, "
                         "refill=%d; got %s bar %d at %.17g opening %g, refill=%d\n",
                         row.name, mode, parent, seed_price, seed_units, refill, first.id.c_str(),
                         first.bar, first.price, first.opened, host.refilled);
            return false;
        }
    }
    const auto& last = host.fills.back();
    bool ok;
    if (pair) {
        // Derived from the rule that a buy limit ranks first at the open; the old value had no TradingView reading.
        // expectation corrected: -1 -> +1 opened, because the buy limit ranks first at the open.
        ok = first.id == order && last.id == parent && first.bar == row.fill_bar
            && first.price == row.fill_price && first.opened == 1 && first.closed == 0
            && last.opened == 0 && last.closed == 1;
    } else {
        ok = last.id == order && (exit ? last.closed == 1 && last.opened == 0
                                      : last.opened == (row.buy ? 1 : -1));
    }
    ok = ok && last.bar == row.fill_bar && last.price == row.fill_price;
    std::printf("%s/%s %s: expected %s%s bar %d at %.17g; got %s%s%s bar %d at %.17g "
                "(opened %g, closed %g)\n", row.name, mode, ok ? "PASS" : "FAIL",
                pair ? "larch then " : "", pair ? parent : order, row.fill_bar, row.fill_price,
                pair ? first.id.c_str() : "", pair ? " then " : "", last.id.c_str(),
                last.bar, last.price, last.opened, last.closed);
    return ok;
}
} // namespace

int main() {
    const Row rows[] = {
        // Buy 100.04 rests at 100.00. The close and next open are both 100.035 (print 100.05).
        // H equals the raw limit; H -> L crosses the working tick and books 100, not L=99.90.
        // No TradingView side: an engine-only row on both paths. Its deciding quotes (100.035,
        // and H on the raw limit 100.04) are off the 0.05 grid, and off-grid quotes have no
        // TradingView side.
        {"i1302_buy_sample_cross", Kind::Entry, true, 100.04,
         {bar(0, 101, 102, 100.03, 100.035), bar(1, 100.035, 100.04, 99.90, 100.01)}, 1, 100},
        // Sell 99.96 rests at 100.00. Close = open = 99.965 (print 99.95); L equals the raw
        // limit. L -> H crosses the working tick, so the sale brings 100, not H=100.10.
        // No TradingView side: an engine-only row on both paths. Its deciding quotes (99.965,
        // and L on the raw limit 99.96) are off the 0.05 grid, and off-grid quotes have no
        // TradingView side.
        {"i1302_sell_sample_cross", Kind::Entry, false, 99.96,
         {bar(0, 99, 99.97, 98, 99.965), bar(1, 99.965, 100.10, 99.96, 99.99)}, 1, 100},
        // Each chart bar has two minutes. The first buy fills at 101 on the way to 100.03.
        // Its refill at 100.04 rests at 100.00. Neither minute reaches it (100.03 prints
        // 100.05); it can first fill at the following chart open, 100.00, on bar 2.
        // No TradingView side: an engine-only row. The deciding minute low 100.03 is off the
        // 0.05 grid, and no capture exists on this lower (bar magnifier) path.
        {"i1360_buy_refill_waits", Kind::Refill, true, 100.04,
         {bar(0, 103, 104, 102, 103), bar(1, 103, 104, 102, 103),
          bar(2, 102, 102.2, 100.03, 101), bar(3, 101, 102, 100.5, 101),
          bar(4, 100, 101, 99, 100), bar(5, 100, 101, 99, 100)}, 2, 100},
        // The first sale fills at 99 on the way to 99.97. The refill at 99.96 needs 100.00;
        // 99.97 prints 99.95, and the second minute stays below it. Bar 2 opens at 100.00.
        // No TradingView side: an engine-only row. The deciding minute high 99.97 is off the
        // 0.05 grid, and no capture exists on this lower (bar magnifier) path.
        {"i1360_sell_refill_waits", Kind::Refill, false, 99.96,
         {bar(0, 97, 98, 96, 97), bar(1, 97, 98, 96, 97),
          bar(2, 98, 99.97, 97.8, 99), bar(3, 99, 99.5, 98, 99),
          bar(4, 100, 101, 99, 100), bar(5, 100, 101, 99, 100)}, 2, 100},
        // An on-grid buy strategy.order limit at 80 rests from bar 0; bar 1 opens above it and its
        // falling leg H 103 -> L 70 crosses it, so it fills at its own price.
        // expectation corrected: 70 -> 80, because on a synthesized path a strategy.order limit
        // priced strictly inside the bar and crossed by a later sample fills at its own level, as
        // an entry limit does, not at the crossing sample's price (the shape of
        // order_limit_buy_inside in tests/test_issue_1265_inside_bar_own_price.cpp).
        // No TradingView side for this row's own values: a boundary control on synthesized samples.
        {"boundary_order_keeps_sample_quote", Kind::Order, true, 80,
         {bar(0, 100, 101, 99, 100), bar(1, 100, 103, 70, 97)}, 1, 80,
         0.05, true},
        // An on-grid sell exit limit at 120, placed on bar 1 after its long filled at bar 1's open,
        // rests into bar 2; bar 2 opens below it and its rising leg L 99 -> H 130 crosses it, so
        // it fills at its own price.
        // expectation corrected: 130 -> 120, because on a synthesized path a strategy.exit limit
        // resting from an earlier bar, priced strictly inside the bar and crossed by a later
        // sample, fills at its own level, not at the crossing sample's price (the shape of
        // exit_limit_sell_held_inside in tests/test_issue_1265_inside_bar_own_price.cpp).
        // No TradingView side for this row's own values: a boundary control on synthesized samples.
        {"boundary_exit_keeps_sample_quote", Kind::Exit, false, 120,
         {bar(0, 100, 101, 99, 100), bar(1, 100, 102, 98, 101),
          bar(2, 101, 130, 99, 104)}, 2, 120, 0.05, true},
        // An entry limit on the same sampled shape still books its own level.
        // No TradingView side: a boundary control on synthesized samples. The limit is on the
        // grid, so this change leaves the entry's existing level booking as is.
        {"boundary_entry_keeps_level", Kind::Entry, true, 80,
         {bar(0, 100, 101, 99, 100), bar(1, 100, 103, 70, 97)}, 1, 80,
         0.05, true},
        // The rise from 98 to 110.01 crosses 103 before the buy stop opens at 105.
        // The sell exit is already executable when armed. H and C are separate samples;
        // both print 110.00, so there is no later cross of 103 to book.
        // No TradingView side: a negative control on synthesized samples. A strategy.exit limit
        // keeps its existing booking under this change; the row guards that 103 is not booked.
        {"i1265_negative_exit_armed_through", Kind::PrearmedExit, false, 103,
         {bar(0, 100, 101, 99, 100), bar(1, 100, 110.01, 98, 110), bar(2, 110, 111, 109, 110)},
         1, 110},
        // At the signal 99.97 (prints 99.95), only the buy at 100.10 is executable.
        // The earlier sell at 99.96 needs 100.00. No pair is ranked at that signal.
        // The next open reaches both at 100: larch buys one, then spruce closes it.
        // No TradingView side: an engine-only row. Its signal 99.97 is off the 0.05 grid, and
        // off-grid quotes have no TradingView side.
        {"same_point_sell_waits_for_its_tick", Kind::Pair, false, 99.96,
         {bar(0, 99.8, 100, 99.7, 99.97), bar(1, 100, 101, 99, 100)}, 1, 100},
        // The native buy threshold admits the existing binary64 product for a grid limit:
        // on H=102 -> L=99, 99.99 books exactly 9999 * 0.01, including its last bit.
        // No TradingView side: an engine-only negative. The limit is on the grid; the row pins
        // the binary64 bits it books, which no TradingView export shows.
        {"i1302_negative_on_grid_bits", Kind::Entry, true, 99.99,
         {bar(0, 101, 102, 100, 101), bar(1, 101, 102, 99, 100)}, 1, 9999 * 0.01, 0.01},
        // The first quote after placement is 99.50, better than the working buy at 100.00.
        // No TradingView side: a control. The open is below both the raw limit and the working
        // tick, so the existing open-price booking of a gap holds; this change must not move it.
        {"i1302_negative_gap_open", Kind::Entry, true, 100.03,
         {bar(0, 101, 102, 100.5, 101), bar(1, 99.5, 101, 99, 100)}, 1, 99.5},
        // Both lows exceed 100.03. The resting order still reports its operand, 100.03.
        // No TradingView side: an engine-only negative. The pending order view is an engine
        // surface; the row checks that it reports the script's operand, not the working tick.
        {"i1302_negative_pending_operand", Kind::Mirror, true, 100.03,
         {bar(0, 101, 102, 100.5, 101), bar(1, 101, 102, 100.5, 101)}, -1, none},
    };
    bool ok = true;
    for (const auto& row : rows) {
        if (row.samples_only) {
            ok &= check(row, Path::Samples);
        } else if (row.kind == Kind::Refill) {
            ok &= check(row, Path::Lower);
        } else if (row.kind == Kind::PrearmedExit) {
            ok &= check(row, Path::Samples);
        } else if (row.kind == Kind::Pair || row.kind == Kind::Mirror) {
            ok &= check(row, Path::Chart);
        } else {
            ok &= check(row, Path::Chart);
            ok &= check(row, Path::Samples);
        }
    }
    return ok ? 0 : 1;
}

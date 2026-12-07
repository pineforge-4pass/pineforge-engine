#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>

namespace {

using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();

enum class Placement { EntryThenClose, CloseThenEntry, KeepPosition, Flat };
enum class Touch { NextBar, Later, AfterOtherEntry };
enum class Order { SellStop, BuyStop, SellLimit };

struct Row {
    const char* name;
    Placement placement;
    Touch touch;
    int pyramiding;
    double opened, closed, position;
    Order order = Order::SellStop;
};

struct Fill {
    int count = 0, bar = -1;
    double opened = missing, closed = missing, after = missing, price = missing;

    void record(const native_order::ExecutionAppliedEvent& event, double position) {
        ++count;
        bar = event.interval_index();
        opened = std::abs(event.opened_units);
        closed = event.closed_units;
        after = position;
        price = event.resolved_price;
    }
};

class RestingEntry final : public source::PineStrategyHost {
public:
    explicit RestingEntry(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.pyramiding = row.pyramiding;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
    }

    void on_source_bar(const Bar&) override {
        const bool buy = row_.order == Order::BuyStop;
        const int bar = pine_bar_index();
        if (bar == 0 && row_.placement != Placement::Flat)
            strategy_entry("Seed", !buy, missing, missing, 1.0);
        if (bar == 1) {
            at_placement = live_position_size();
            if (row_.placement == Placement::CloseThenEntry) strategy_close("Seed");
            if (row_.order == Order::SellLimit)
                strategy_entry("Resting", false, 44.0, missing, 1.0);
            else
                strategy_entry("Resting", buy, missing, buy ? 44.0 : 36.0, 1.0);
            if (row_.placement == Placement::EntryThenClose) strategy_close("Seed");
        }
        if (bar == 2 && row_.touch == Touch::AfterOtherEntry) {
            at_other = live_position_size();
            strategy_entry("Other", buy, missing, buy ? 42.0 : 38.0, 1.0);
        }
    }

    Fill resting, other;
    double at_placement = missing, at_other = missing;

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "Resting") resting.record(event, live_position_size());
        if (event.request().label == "Other") other.record(event, live_position_size());
    }

private:
    const Row& row_;
};

bool check(const Row& row) {
    const bool early = row.touch == Touch::NextBar;
    const bool with_other = row.touch == Touch::AfterOtherEntry;
    const bool buy = row.order == Order::BuyStop;
    const Bar bars[] = {
        {40, 41, 39, 40, 10,   900'000},
        {40, 41, 39, 40, 10, 1'800'000},
        {40, 41, early ? 35.0 : 39.0, 40, 10, 2'700'000},
        {40, 43, 37, 40, 10, 3'600'000},
        {40, 45, 35, 40, 10, 4'500'000},
    };
    RestingEntry book(row);
    book.run(bars, 5, "15", "15");
    if (!book.last_error().empty()) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s', expected ''\n",
                     row.name, book.last_error().c_str());
        return false;
    }
    const auto equal = [&](const char* verdict, const char* field, double got, double want) {
        if (got == want) return true;
        std::fprintf(stderr, "%s: %s: %s %.17g, expected %.17g\n", row.name, verdict, field, got, want);
        return false;
    };
    const double seed = row.placement == Placement::Flat ? 0.0 : (buy ? -1.0 : 1.0);
    if (!equal("NOT COMPARED", "position at placement", book.at_placement, seed)
        || !equal("NOT COMPARED", "other fills", book.other.count, with_other ? 1 : 0)
        || !equal("NOT COMPARED", "resting fills", book.resting.count, 1)
        || !equal("NOT COMPARED", "resting fill bar", book.resting.bar, early ? 2 : 4))
        return false;
    if (with_other
        && (!equal("NOT COMPARED", "position before other order", book.at_other, 0)
            || !equal("NOT COMPARED", "other fill bar", book.other.bar, 3)
            || !equal("NOT COMPARED", "other opened", book.other.opened, 1)
            || !equal("NOT COMPARED", "position after other fill", book.other.after, buy ? 1 : -1)
            || !equal("NOT COMPARED", "other fill price", book.other.price, buy ? 42 : 38)))
        return false;

    bool ok = equal("FAIL", "resting opened", book.resting.opened, row.opened);
    ok = equal("FAIL", "resting closed", book.resting.closed, row.closed) && ok;
    ok = equal("FAIL", "position after resting fill", book.resting.after, row.position) && ok;
    ok = equal("FAIL", "resting fill price", book.resting.price, row.order == Order::SellStop ? 36 : 44) && ok;
    if (ok) std::fprintf(stderr, "%s: PASS\n", row.name);
    return ok;
}

} // namespace

int main() {
    const Row rows[] = {
        // Measured on TradingView with owned scripts (2026-12-07): the sell stop that fills
        // into its own side opens its own quantity plus the carry, the same at pyramiding 1
        // and 2.
        {"sell stop adds, pyramiding 1", Placement::EntryThenClose, Touch::AfterOtherEntry, 1, 2, 0, -3},
        {"sell stop adds, pyramiding 2", Placement::EntryThenClose, Touch::AfterOtherEntry, 2, 2, 0, -3},
        // Controls, no TradingView side: each is the engine's existing behaviour, which this
        // change keeps (each passes before and after it).
        {"sell stop reached after close", Placement::EntryThenClose, Touch::NextBar, 1, 2, 0, -2},
        {"sell stop against original long", Placement::KeepPosition, Touch::Later, 1, 1, 1, -1},
        {"sell stop from flat", Placement::Flat, Touch::Later, 1, 1, 0, -1},
        {"sell stop placed after close", Placement::CloseThenEntry, Touch::AfterOtherEntry, 1, 1, 0, -2},
        {"buy stop placed after close", Placement::CloseThenEntry, Touch::AfterOtherEntry, 1, 1, 0, 2, Order::BuyStop},
        {"sell limit placed from flat", Placement::Flat, Touch::AfterOtherEntry, 1, 1, 0, -2, Order::SellLimit},
        // Measured on TradingView with owned scripts (2026-12-07): the mirrored buy stop opens
        // its own quantity plus the carry, the same at pyramiding 1 and 2.
        {"buy stop adds, pyramiding 1", Placement::EntryThenClose, Touch::AfterOtherEntry, 1, 2, 0, 3, Order::BuyStop},
        {"buy stop adds, pyramiding 2", Placement::EntryThenClose, Touch::AfterOtherEntry, 2, 2, 0, 3, Order::BuyStop},
    };
    int failures = 0;
    for (const auto& row : rows) if (!check(row)) ++failures;
    return failures == 0 ? 0 : 1;
}

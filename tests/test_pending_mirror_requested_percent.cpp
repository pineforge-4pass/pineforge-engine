// Pending-order mirror quantity intent of a strategy.exit: the kind and the
// percentage the exit was requested with, apart from the share of the
// position it could reserve. Every case runs an owned script on invented flat
// bars; each FAIL line names the issue its case covers.
// Engine-only: no TradingView side.
#include "l8d_twin_support.hpp"

#include <cstdio>
#include <vector>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int failures = 0;
#define CHECK(issue, value) do { if (!(value)) { ++failures; std::fprintf(stderr, "FAIL #%d %d %s\n", (issue), __LINE__, #value); } } while (0)

const Bar kBars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};

enum class Shape { CLIPPED_FULL, OVER_FULL, HALF_LOT, NAMED_FULL };

class HeldExit final : public source::L4dPineHost {
public:
    explicit HeldExit(Shape shape) : shape_(shape) {
        configure_pine_strategy(fixed_config(100'000.0, 1.0, 10));
        if (shape_ == Shape::HALF_LOT) set_syminfo_metadata("qty_step", 1.0);
    }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        const double held = shape_ == Shape::HALF_LOT ? 1.0 : 4.0;
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, held);
        if (pine_bar_index() != 1) return;
        if (shape_ == Shape::CLIPPED_FULL) {
            strategy_exit("first", "E", 120.0, 90.0, missing, missing, missing, 25.0);
            strategy_exit("all", "E", 120.0, 90.0);
        }
        if (shape_ == Shape::OVER_FULL)
            strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 150.0);
        if (shape_ == Shape::HALF_LOT)
            strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 50.0);
        if (shape_ == Shape::NAMED_FULL)
            strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 100.0);
        rows = pending_rows(this);
    }
private:
    Shape shape_;
};

// #1461: an exit that names neither qty nor qty_percent asks for the whole
// position. Behind a 25 percent exit on a held 4 it can reserve only 3, and it
// is still a full exit: quantity kind 1 (all), not a 75 percent request.
void clipped_full_exit_keeps_its_kind() {
    HeldExit script(Shape::CLIPPED_FULL); script.run(kBars, 3, "1", "1");
    CHECK(1461, script.last_error().empty());
    const auto* row = find(script.rows, "all");
    CHECK(1461, row != nullptr);
    if (!row) return;
    CHECK(1461, row->qty == 3.0);
    CHECK(1461, row->quantity_intent_kind == 1U);
}

// #1462: the quantity intent reports the requested qty_percent: 50 percent of
// one lot on a one-unit step rounds to the whole lot.
void requested_percent_is_reported() {
    HeldExit over(Shape::OVER_FULL); over.run(kBars, 3, "1", "1");
    // expectation corrected: an exit of the whole 4 -> a stop, because a share above 100
    // percent is recorded on TradingView now: it stops the run with RE10025.
    CHECK(1462, over.last_error().find("It must not be above 100.") != std::string::npos);
    CHECK(1462, find(over.rows, "X") == nullptr);
    HeldExit half(Shape::HALF_LOT); half.run(kBars, 3, "1", "1");
    CHECK(1462, half.last_error().empty());
    const auto* below = find(half.rows, "X");
    CHECK(1462, below != nullptr);
    if (below) {
        CHECK(1462, below->qty == 1.0);
        CHECK(1462, below->quantity_intent_kind == 3U);
        CHECK(1462, below->quantity_intent_numerator == 50.0);
        CHECK(1462, below->quantity_intent_denominator == 100.0);
    }
}

// #1462: an exit that names 100 percent asked for a share, unlike one that
// names nothing.
void named_full_percent_is_a_share() {
    HeldExit script(Shape::NAMED_FULL); script.run(kBars, 3, "1", "1");
    CHECK(1462, script.last_error().empty());
    const auto* row = find(script.rows, "X");
    CHECK(1462, row != nullptr);
    if (!row) return;
    CHECK(1462, row->qty_percent == 100.0);
    CHECK(1462, row->quantity_intent_kind == 3U);
    CHECK(1462, row->quantity_intent_numerator == 100.0);
    CHECK(1462, row->quantity_intent_denominator == 100.0);
}
} // namespace

int main() {
    clipped_full_exit_keeps_its_kind();
    requested_percent_is_reported();
    named_full_percent_is_a_share();
    return failures == 0 ? 0 : 1;
}

// Pending-order mirror rows read each field from the order's own state: a
// staged same-bar market entry's source sequence and position side, an exit's
// own reserved units and partial request, and a targeted close's instruction
// kind. Every case runs an owned script on invented flat bars; each FAIL line
// names the issue its case covers.
// Engine-only: no TradingView side.
#include "l8d_twin_support.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int failures = 0;
#define CHECK(issue, value) do { if (!(value)) { ++failures; std::fprintf(stderr, "FAIL #%d %d %s\n", (issue), __LINE__, #value); } } while (0)

const Bar kBars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};

// #1458: a same-bar market entry is staged in the script call and submitted
// only when the call ends. It carries its own source sequence from the moment
// it is staged, so an entry cancelled by name and a fresh entry staged under
// the same id read different values.
class StagedEntrySequence final : public source::L4dPineHost {
public:
    StagedEntrySequence() {
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
    }
    std::vector<pf_pending_order_v1_t> staged, restaged;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("B", true, missing, missing, 2.0);
        staged = pending_rows(this);
        strategy_cancel("B");
        strategy_entry("B", true, missing, missing, 3.0);
        restaged = pending_rows(this);
    }
};

void staged_entry_carries_its_own_sequence() {
    StagedEntrySequence script; script.run(kBars, 3, "1", "1");
    CHECK(1458, script.last_error().empty());
    const auto* cancelled = find(script.staged, "B");
    const auto* fresh = find(script.restaged, "B");
    CHECK(1458, cancelled != nullptr && fresh != nullptr);
    if (!cancelled || !fresh) return;
    // Both rows are still staged: no native request exists for either yet.
    CHECK(1458, cancelled->incarnation == 0 && fresh->incarnation == 0);
    CHECK(1458, cancelled->created_seq != 0);
    CHECK(1458, fresh->created_seq != 0);
    CHECK(1458, cancelled->created_seq != fresh->created_seq);
}

// #1459: on a held long, an opposite market entry is staged and then issued
// again under its id; the staged reissue reports the side it was created
// under, LONG, not the FLAT default.
class HeldReissueSide final : public source::L4dPineHost {
public:
    HeldReissueSide() {
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
    }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("held", true, missing, missing, 3.0);
        if (pine_bar_index() != 1) return;
        strategy_entry("R", false, missing, missing, 2.0);
        strategy_entry("R", false, missing, missing, 5.0);
        rows = pending_rows(this);
    }
};

void held_reissue_reports_its_side() {
    HeldReissueSide script; script.run(kBars, 3, "1", "1");
    CHECK(1459, script.last_error().empty());
    const auto* row = find(script.rows, "R");
    CHECK(1459, row != nullptr);
    if (!row) return;
    CHECK(1459, row->incarnation == 0);
    CHECK(1459, row->sbmt_own_qty == 5.0);
    CHECK(1459, row->created_position_side == static_cast<std::int32_t>(PositionSide::LONG));
}

// #1460: a 25 percent exit on a held 4 reserves 1 unit of the entry's 4. The
// reservation reports the units the exit reserved itself, with the entry's
// exposure as its basis.
class QuarterExit final : public source::L4dPineHost {
public:
    QuarterExit() { configure_pine_strategy(fixed_config(100'000.0, 1.0, 10)); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 4.0);
        if (pine_bar_index() != 1) return;
        strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 25.0);
        rows = pending_rows(this);
    }
};

void exit_reports_its_own_reserved_units() {
    QuarterExit script; script.run(kBars, 3, "1", "1");
    CHECK(1460, script.last_error().empty());
    const auto* row = find(script.rows, "X");
    CHECK(1460, row != nullptr);
    if (!row) return;
    CHECK(1460, row->qty == 1.0);
    CHECK(1460, row->quantity_reservation_present == 1U);
    CHECK(1460, row->quantity_reservation_basis_units == 4.0);
    CHECK(1460, row->quantity_reservation_units == 1.0);
}

// #1463: a units exit for the whole held position is not a partial request.
// requested_partial stays 1 only for an exit that covers less than its basis.
class WholeUnitsExit final : public source::L4dPineHost {
public:
    WholeUnitsExit() { configure_pine_strategy(fixed_config(100'000.0, 1.0, 10)); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 4.0);
        if (pine_bar_index() != 1) return;
        strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 100.0, "", 4.0);
        rows = pending_rows(this);
    }
};

void whole_units_exit_is_not_partial() {
    WholeUnitsExit script; script.run(kBars, 3, "1", "1");
    CHECK(1463, script.last_error().empty());
    const auto* row = find(script.rows, "X");
    CHECK(1463, row != nullptr);
    if (!row) return;
    CHECK(1463, row->qty == 4.0);
    CHECK(1463, row->quantity_intent_kind == 2U && row->quantity_intent_units == 4.0);
    CHECK(1463, row->requested_partial == 0U);
}

// A units exit smaller than the held position is a partial request.
class PartialUnitsExit final : public source::L4dPineHost {
public:
    PartialUnitsExit() { configure_pine_strategy(fixed_config(100'000.0, 1.0, 10)); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 4.0);
        if (pine_bar_index() != 1) return;
        strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 100.0, "", 2.0);
        rows = pending_rows(this);
    }
};

void partial_units_exit_is_partial() {
    PartialUnitsExit script; script.run(kBars, 3, "1", "1");
    CHECK(1463, script.last_error().empty());
    const auto* row = find(script.rows, "X");
    CHECK(1463, row != nullptr);
    if (!row) return;
    CHECK(1463, row->qty == 2.0);
    CHECK(1463, row->quantity_intent_kind == 2U && row->quantity_intent_units == 2.0);
    CHECK(1463, row->requested_partial == 1U);
}

// #1464: strategy.close of a held entry inside the same-bar scope is staged as
// a TargetedClose instruction, which the mirror reports as kind 2; kind 1 is
// a Transaction.
class TargetedCloseKind final : public source::L4dPineHost {
public:
    TargetedCloseKind() {
        configure_pine_strategy(fixed_config(10'000.0, 1.0, 1));
        set_margin_call_enabled(false);
    }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, missing, missing, 3.0);
        if (pine_bar_index() != 1) return;
        strategy_close("L");
        rows = pending_rows(this);
    }
};

void targeted_close_reports_its_kind() {
    TargetedCloseKind script; script.run(kBars, 3, "1", "1");
    CHECK(1464, script.last_error().empty());
    const auto* row = find(script.rows, "__close__L");
    CHECK(1464, row != nullptr);
    if (!row) return;
    CHECK(1464, row->sbmt_close_qty == 3.0);
    CHECK(1464, row->pine_frozen_market_instruction_kind == 2U);
}
} // namespace

int main() {
    staged_entry_carries_its_own_sequence();
    held_reissue_reports_its_side();
    exit_reports_its_own_reserved_units();
    whole_units_exit_is_not_partial();
    partial_units_exit_is_partial();
    targeted_close_reports_its_kind();
    return failures == 0 ? 0 : 1;
}

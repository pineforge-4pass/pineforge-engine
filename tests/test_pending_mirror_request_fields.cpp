// The mirror describes current transactions, working exit prices and close
// targets. It cannot reconstruct the calls that produced them.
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

// A named cancellation frees B for a different amount in the same call.
class RestagedEntry final : public source::L4dPineHost {
public:
    RestagedEntry() {
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    std::vector<pf_pending_order_v1_t> staged, restaged;
    std::uint64_t before = 0, after = 0;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("B", true, missing, missing, 2.0);
        staged = pending_rows(this);
        before = standing_place("B");
        strategy_cancel("B");
        strategy_entry("B", true, missing, missing, 3.0);
        restaged = pending_rows(this);
        after = standing_place("B");
    }
};

void restaged_entry_reports_the_new_amount() {
    RestagedEntry script; script.run(kBars, 3, "1", "1");
    CHECK(1458, script.last_error().empty());
    const auto* cancelled = find(script.staged, "B");
    const auto* fresh = find(script.restaged, "B");
    CHECK(1458, cancelled != nullptr && fresh != nullptr);
    if (!cancelled || !fresh) return;
    CHECK(1458, script.staged.size() == 1 && script.restaged.size() == 1);
    CHECK(1458, cancelled->is_long == 1 && cancelled->qty == 2.0);
    CHECK(1458, fresh->is_long == 1 && fresh->qty == 3.0);
    CHECK(1458, cancelled->sbmt_tx_qty == cancelled->qty && fresh->sbmt_tx_qty == fresh->qty);
    // expectation corrected: 0 -> each order's ticket, read when the call placed it.
    CHECK(1458, cancelled->incarnation == script.before && fresh->incarnation == script.after);
    CHECK(1458, cancelled->created_seq == 0 && fresh->created_seq == 0);
    CHECK(1458, script.before != 0);
    CHECK(1458, script.after != 0);
    CHECK(1458, script.after > script.before);
}

// The first sell already accounts for the long. The reissue corrects
// that transaction without adding the held units again.
class HeldReissueSide final : public source::L4dPineHost {
public:
    double held = missing;
    HeldReissueSide() {
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("held", true, missing, missing, 3.0);
        if (pine_bar_index() != 1) return;
        strategy_entry("R", false, missing, missing, 2.0);
        strategy_entry("R", false, missing, missing, 5.0);
        held = live_position_size();
        rows = pending_rows(this);
    }
};

void held_reissue_reports_its_side() {
    HeldReissueSide script; script.run(kBars, 3, "1", "1");
    CHECK(1459, script.last_error().empty());
    const auto* row = find(script.rows, "R");
    CHECK(1459, row != nullptr);
    if (!row) return;
    // expectation corrected: 0 -> a live ticket, because the second sale replaced the first.
    CHECK(1459, row->incarnation != 0);
    // Derived from rule 4 (machine play): the first sale turns the book short, so the second sale needs only its own five units.
    CHECK(1459, row->is_long == 0 && row->qty == 5.0 && row->sbmt_tx_qty == row->qty);
    // Derived from rule 3 (machine play): the three units bought at the open remain held until the queued sale fills.
    CHECK(1459, script.held == 3.0);
    CHECK(1459, std::isnan(row->limit_price) && std::isnan(row->stop_price));
    // expectation corrected: NaN -> 5, the quantity requested by the second sale.
    CHECK(1459, row->sbmt_own_qty == 5.0 && row->pine_frozen_market_instruction_own_units == 5.0);
    // expectation corrected: LONG -> SHORT, because the reissue sees the first sale's projected -2.
    CHECK(1459, row->created_position_side == static_cast<std::int32_t>(PositionSide::SHORT));
}

// Each price of the bracket works for a quarter of the four units.
class QuarterExit final : public source::L4dPineHost {
public:
    double basis = missing, grant = missing;
    QuarterExit() { configure_pine_strategy(fixed_config(100'000.0, 1.0, 10)); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 4.0);
        if (pine_bar_index() != 1) return;
        strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 25.0);
        link_.standing_orders([&](const auto& order) {
            if (order.id == "X" && order.from_entry == "E") {
                basis = order.basis;
                grant = order.units;
            }
            return true;
        });
        rows = pending_rows(this);
    }
};

void exit_reports_one_grant_for_both_prices() {
    QuarterExit script; script.run(kBars, 3, "1", "1");
    CHECK(1460, script.last_error().empty());
    CHECK(1460, std::isfinite(script.basis) && std::isfinite(script.grant));
    CHECK(1460, script.basis == 4.0);
    CHECK(1460, script.grant == 1.0);
    // expectation corrected: 2 -> 1, because both prices share the quarter exit's row.
    CHECK(1460, script.rows.size() == 1);
    if (script.rows.size() != 1) return;
    const auto& row = script.rows.front();
    CHECK(1460, row.limit_price == 120.0 && row.stop_price == 90.0);
    CHECK(1460, std::strcmp(row.id, "X") == 0 && std::strcmp(row.from_entry, "E") == 0);
    CHECK(1460, row.is_long == 0 && row.qty == 1.0);
    CHECK(1460, row.qty_percent == 25.0 && row.requested_partial == 1U);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-quarter-exit filed
    CHECK(1460, row.quantity_reservation_present == 0U && row.quantity_reservation_basis_units == 0.0
                && row.quantity_reservation_units == 0.0);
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
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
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
    const auto* row = find(script.rows, "Close entry(s) order strategy.close_0");
    CHECK(1464, row != nullptr);
    if (!row) return;
    CHECK(1464, row->sbmt_close_qty == 3.0);
    CHECK(1464, row->pine_frozen_market_instruction_kind == 2U);
}
} // namespace

int main() {
    restaged_entry_reports_the_new_amount();
    held_reissue_reports_its_side();
    exit_reports_one_grant_for_both_prices();
    whole_units_exit_is_not_partial();
    partial_units_exit_is_partial();
    targeted_close_reports_its_kind();
    return failures == 0 ? 0 : 1;
}

// A29 native-route twin: quantity intent and bracket ownership use live rows.
#include "l8d_twin_support.hpp"
#include "../src/source/order_link_run.hpp"
#include <cstdio>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace pineforge::source {
struct OrderLinkTest {
    static const auto& run(const OrderLink& link) { return *link.run_; }
};
} // namespace pineforge::source

namespace {
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)

class Book final : public source::L4dPineHost {
public:
    Book() { configure_pine_strategy(fixed_config()); }
    std::vector<pf_pending_order_v1_t> rows;
    std::uint64_t entry_place = 0;
    pf_pending_order_v1_t mirror(const std::string& id) const {
        pf_pending_order_v1_t result{};
        for (std::size_t i = 0; i < rows.size(); ++i) if (id == rows[i].id) {
            result = rows[i];
            CHECK(strategy_pending_order_get(const_cast<Book*>(this),int(i),&result,sizeof(result))==0);
            return result;
        }
        return result;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("E", true, missing, 120.0, 4.0);
        strategy_exit("X", "E", missing, 90.0, missing, missing, missing, 50.0);
        rows = pending_rows(this);
        entry_place = standing_place("E");
        if (!rows.empty()) (void)mirror(rows.front().id);
    }
};

source::PineStrategyConfig legacy_book_config() {
    auto config = fixed_config(100'000.0, 4.0, 10);
    config.margin_long = config.margin_short = 0.0;
    config.close_entries_rule_any = true;
    return config;
}

// Each legacy step of the owner book is one chart bar here: the commands enter
// through on_source_bar and the rows are read from the pending mirror.
class DeferredCloseBook final : public source::L4dPineHost {
public:
    DeferredCloseBook() { configure_pine_strategy(legacy_book_config()); }
    std::vector<pf_pending_order_v1_t> rows;
    double held_before_flip = missing, held_after_flip = missing;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 2.0);
        if (pine_bar_index() == 1) {
            strategy_entry("E", false);
            strategy_close("E", "", 1.0);
            strategy_exit("X", "E", missing, 150.0, missing, missing, missing, 50.0);
            rows = pending_rows(this);
            held_before_flip = physical_position().signed_units;
        }
        if (pine_bar_index() == 2) held_after_flip = physical_position().signed_units;
    }
};

class ReplacementBook final : public source::L4dPineHost {
public:
    ReplacementBook() { configure_pine_strategy(legacy_book_config()); }
    std::vector<pf_pending_order_v1_t> first_rows, next_rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 2.0);
        if (pine_bar_index() == 1) {
            strategy_exit("X", "E", 120.0, 80.0, missing, missing, missing, 25.0);
            first_rows = pending_rows(this);
        }
        if (pine_bar_index() == 2) {
            strategy_exit("X", "E", 120.0, 80.0, missing, missing, missing, 50.0);
            next_rows = pending_rows(this);
            // The reservation belongs to each price, before any group reduction.
            // The public row reports the first working price's executable units.
            const auto& orders = source::OrderLinkTest::run(link_);
            const auto& lots = orders.machine.lots();
            CHECK(lots.size() == 1 && lots.front().id == "E");
            if (lots.size() != 1) return;
            const auto& exits = lots.front().exits;
            CHECK(exits.size() == 1 && exits.front().terms.key == "X");
            if (exits.size() != 1) return;
            const auto& work = exits.front().work;
            CHECK(work.size() == 2);
            for (const auto& leg : work) {
                // derived: one machine, not recorded
                CHECK(leg.reservation && order_machine::book_units(
                    leg.reservation->units, orders.market.step) == 1);
            }
        }
    }
};

// Ported from tests/test_pending_order_core.cpp:68.
void deferred_close_can_join_later_layer_binding() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    DeferredCloseBook b; b.run(bars, 3, "1", "1");
    CHECK(b.last_error().empty());
    CHECK(b.held_before_flip == 2.0);
    CHECK(b.held_after_flip == -4.0);
    // expectation corrected: deferred close row -> none, because the reversal
    // projects a short book and neither long exit gets working units.
    const auto* close_row = find(b.rows, "Close entry(s) order strategy.close_0");
    const auto* reversal = find(b.rows, "E");
    // derived: one machine, not recorded
    CHECK(close_row == nullptr && b.rows.size() == 1 && reversal != nullptr &&
          !reversal->is_long && reversal->qty == b.held_before_flip - b.held_after_flip);
}

// Ported from tests/test_pending_order_core.cpp:116.
void replacement_preserves_independent_quantity_and_birth() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    ReplacementBook b; b.run(bars, 3, "1", "1");
    CHECK(b.last_error().empty());
    const auto* first_row = find(b.first_rows, "X");
    const auto* next_row = find(b.next_rows, "X");
    CHECK(first_row != nullptr && next_row != nullptr);
    if (!first_row || !next_row) return;
    const auto& first = *first_row;
    const auto& next = *next_row;
    // The exit keeps its lot, but the 50% call on bar 2 replaces the 25% call on bar 1.
    CHECK(first.created_bar == 1 && next.created_bar == 2);
    // expectation corrected: 0 -> distinct tickets, because the larger grant replaces both prices.
    CHECK(first.incarnation != 0 && next.incarnation > first.incarnation);
    // The book keeps the new ticket without a link to the old one.
    CHECK(next.replaced_order_incarnation == 0 && next.replaced_exit_order_incarnation == 0);
    CHECK(next.created_seq == first.created_seq);
    // The call records its bar, but not the time of the script evaluation.
    CHECK(first.birth_timestamp == 0 && next.birth_timestamp == 0);
    // expectation corrected: unattributed -> chart, because the script placed both exits.
    CHECK(first.birth_bar == 1 && next.birth_bar == 2);
    CHECK(static_cast<OrderBirthCause>(next.birth_cause) == OrderBirthCause::ChartEvaluation);
    CHECK(next.quantity_intent_numerator == 50);
    // expectation corrected: 2 -> 0, because src/source/pine_adapter.cpp:1606
    // clears the receipt and :1634 uses the basis only to classify the request.
    // derived: no TV surface
    CHECK(next.quantity_reservation_basis_units == 0);
    // expectation corrected: mirror receipt 1 -> 0, because the placement table
    // was removed. docs/pages/live-surface.md, "The pending-order mirror":
    // quantity_reservation_present stays zero.
    // derived: no TV surface
    CHECK(next.quantity_reservation_present == 0 && next.quantity_reservation_units == 0);
    // expectation corrected: 0.5 -> 1, because the new grant is 50% of two units.
    // derived: one machine, not recorded
    CHECK(next.qty == 1);
    CHECK(first.quantity_intent_numerator == 25);
    // expectation corrected: 1 -> 0, because src/source/pine_adapter.cpp:1606
    // leaves the deprecated replacement flag clear.
    // derived: no TV surface
    CHECK(next.created_by_same_id_replacement == 0);
    CHECK(next.created_during_coof_recalc == 0);
}
} // namespace
int main() {
    deferred_close_can_join_later_layer_binding();
    replacement_preserves_independent_quantity_and_birth();
    Book book; const Bar bar = point(100, 60'000); book.run(&bar, 1);
    CHECK(book.last_error().empty());
    CHECK(book.rows.size() == 2);
    const auto* entry = find(book.rows, "E");
    CHECK(entry != nullptr);
    if (entry) {
        CHECK(entry->qty == 4.0);
        CHECK(entry->stop_price == 120.0 && entry->is_long == 1);
        CHECK(std::isnan(entry->limit_price));
        CHECK(book.entry_place != 0);
        // expectation corrected: 0 -> the ticket read when E was placed on bar 0.
        CHECK(entry->incarnation == book.entry_place && entry->created_seq == 0 && entry->created_bar == 0);
    }
    const auto* exit = find(book.rows, "X");
    CHECK(exit != nullptr);
    if (!exit) return 1;
    CHECK(std::strcmp(exit->from_entry, "E") == 0 && exit->stop_price == 90.0);
    CHECK(exit->qty_percent == 50.0 && std::isnan(exit->qty));
    // Until E fills, X has its cover number and no working price of its own.
    CHECK(exit->incarnation != 0 && exit->incarnation == exit->legs_definition_revision);
    CHECK(exit->birth_bar == 0 && !exit->created_while_in_position);
    CHECK(exit->quantity_reservation_present == 0U);
    return failures == 0 ? 0 : 1;
}

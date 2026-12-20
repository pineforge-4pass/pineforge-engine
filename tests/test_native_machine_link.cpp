// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

void numbered_calls() {
    auto setup = spec("numbered calls");
    setup.initial_capital = 1000;
    setup.quantity_grid = 1;
    setup.margin.emplace();
    setup.margin->initial_long = setup.margin->initial_short = .5;
    setup.margin->maintenance_long = setup.margin->initial_long;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(20));
    };
    // At 80 the shortage is 200 at 40 per unit. At 60 the remaining
    // fifteen need 450 against 300. Each cut spends five units.
    run(host, setup, {100, 80, 60});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].request().label == "Margin call 0");
    CHECK(fills[1].closed_units == 5 && fills[1].resolved_price == 80);
    CHECK(fills[2].request().label == "Margin call 1");
    CHECK(fills[2].closed_units == 5 && fills[2].resolved_price == 60);
}

NativeRunSpec waiting_call_setup() {
    auto setup = spec("cancel waiting call");
    setup.initial_capital = 950;
    setup.quantity_grid = 1;
    setup.margin = NativeMarginModel{0, 0, .5, .5, 4};
    return setup;
}

void cancel_before_issue() {
    auto setup = waiting_call_setup();
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        // Rule 21: the fill needs 20 * 100 / 2 = 1000 against 950.
        // The call for 4 * floor(50 / 50) = 4 waits for its turn.
        apply(h, put(h, tx(20)));
        h.cancel_all();
    };
    run(host, setup, {100, 100});
    completed(host);
    // Rule 8 spends 0. The same shortage at the closing look sends 1;
    // only this replacement trades, at the next minute's open (rule 3a).
    const auto calls = events<no::MarginCallReceipt>(host);
    if (calls.size() != 1) {
        std::fprintf(stderr, "NOT COMPARED: expected 1 margin receipt, got %zu\n", calls.size());
        ++failures;
        return;
    }
    const auto& call = calls.front().call;
    CHECK(call.units == 4 && call.bar_time_ms == T + 60000);
    CHECK(call.id == "Margin call 1");
}

void cancel_after_collection() {
    struct RankedSale final : Host {
        void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
            if (ctx.coordinate.interval_index != 1) return;
            auto sale = tx(-2, "first");
            sale.fill_priority.open = 1;
            put(*this, sale);
        }
    } host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(20));
    };
    double at_cancel = 0;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label != "first") return;
        // The opening round already collected call 0 for four. Selling
        // two leaves 18 * 50 = 900 covered; there is no new call to cancel.
        at_cancel = h.physical_position().signed_units;
        h.cancel_all();
    };
    run(host, waiting_call_setup(), {100, 100, 60});
    completed(host);
    // Rule 21 keeps the collected sale. At 60 the 18 - 4 = 14 left
    // need 420 against 950 - 14 * 40 = 390. Call 1 sells 4 * (30 / 30).
    const auto calls = events<no::MarginCallReceipt>(host);
    if (at_cancel != 18 || calls.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED: units at cancel %g/18, margin receipts %zu/2\n",
                     at_cancel, calls.size());
        ++failures;
        return;
    }
    CHECK(calls[0].call.id == "Margin call 0" && calls[0].call.units == 4);
    CHECK(calls[1].call.id == "Margin call 1" && calls[1].call.units == 4);
}

NativeRunSpec sizing_setup() {
    auto setup = spec("size at call");
    setup.quantity_grid = 1;
    setup.initial_capital = 10010;
    setup.fee_kind = NativeFeeKind::Percent;
    setup.fee_value = 1;
    return setup;
}

no::Request stop_entry() {
    return {no::Sized{no::Side::Long, no::EquityFraction{.25}}, "entry", "", no::Stop{125}};
}

void pending(const Host& h, double units) {
    const auto rows = h.native_working_requests();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().definition->request.label == "entry");
    const auto* size = std::get_if<no::RemainingProjectionUnits>(&rows.front().remaining);
    CHECK(size && size->q == units);
}

void size_at_call() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(10));
        if (h.calculations == 2) put(h, stop_entry());
        // expectation corrected: 20 -> 19, because the first fee leaves
        // 10000 and the stop reserves 1%: floor(2500 / 126.25) = 19.
        if (h.calculations == 2 || h.calculations == 3) pending(h, 19);
    };
    run(host, sizing_setup(), {100, 100, 120, 140});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().resolved_price == 140);
    CHECK(fills.back().opened_units == 19);
}

void size_at_recall() {
    Host host;
    no::RequestHandle entry{};
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(10));
        if (h.calculations == 2) entry = put(h, stop_entry());
        if (h.calculations == 3 || h.calculations == 4) {
            no::ReplaceOptions options{};
            options.keep_handle = true;
            const auto result = h.replace(entry, stop_entry(), options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced);
            CHECK(result.successor == entry);
        }
        // expectation corrected: 20, 20, 19 -> 19, 20, 19, because each call
        // divides 2500, 2550 or 2475 by 125 * 1.01 before cutting to whole units.
        if (h.calculations >= 2 && h.calculations <= 4)
            pending(h, h.calculations == 3 ? 20 : 19);
    };
    run(host, sizing_setup(), {100, 100, 120, 90, 140});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().handle() == entry);
    CHECK(fills.back().opened_units == 19);
}

void cut_only() {
    auto setup = spec("cut at call");
    setup.initial_capital = 1000;
    setup.initial_margin_fraction = .5;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(20));
        // At 80 equity is 600. The nineteen left would still need 760.
        if (h.calculations == 2) expect_placement_refusal(h, tx(-1, "cut"));
    };
    run(host, setup, {100, 80});
    completed(host);
    CHECK(host.physical_position().signed_units == 20);
}

void spent_cohort() {
    struct Book final : Host {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner))
                terms.units = 2;
            return terms;
        }
    } host;
    auto setup = spec("spent close");
    setup.quantity_grid = 1;
    no::CohortHandle roster{};
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            h.cohort_add(roster, put(h, tx(1)));
        }
        if (h.calculations == 2) {
            no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "cut", ""};
            close.owner = no::BindCohort{roster};
            put(h, close);
        }
        // Own first spends the close when the last enrolled lot goes.
        if (h.calculations == 3) {
            CHECK(h.native_working_requests().empty());
            h.cohort_add(roster, put(h, tx(1, "later")));
        }
    };
    run(host, setup, {100, 100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() >= 2);
    CHECK(fills[1].closed_units == 1 && fills[1].terminal);
    CHECK(fills.size() == 3);
    CHECK(host.native_working_requests().empty());
    CHECK(host.physical_position().signed_units == 1);
}

} // namespace

int main() {
    test("margin fills share a run counter", numbered_calls);
    test("cancel all spends an unissued call's number", cancel_before_issue);
    test("cancel all leaves a collected call its number", cancel_after_collection);
    test("a stop keeps the units bought at the call", size_at_call);
    test("a repeat call buys units again", size_at_recall);
    test("a cut must fund the remaining book", cut_only);
    test("an empty roster spends its close", spent_cohort);
    return failures == 0 ? 0 : 1;
}

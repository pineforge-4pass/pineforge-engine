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

NativeRunSpec cancel_setup() {
    auto setup = spec("cancel beside a call");
    setup.initial_capital = 950;
    setup.quantity_grid = 1;
    setup.margin = NativeMarginModel{0, 0, .5, .5, 4};
    return setup;
}

void cancel_before_the_look() {
    auto setup = cancel_setup();
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        // The fill needs 20 * 100 / 2 = 1000 against 950. The account looks behind
        // this calculation and sells 4 * 50 / 50 = 4 there. No call waits before it.
        apply(h, put(h, tx(20)));
        h.cancel_all();
    };
    run(host, setup, {100, 100});
    completed(host);
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the
    // price at which the account's look finds the shortage: ... a close".
    // expectation corrected: call 1 at the next open -> call 0 at this close,
    // because there is no waiting call that the cancel could end.
    const auto calls = events<no::MarginCallEvent>(host);
    if (calls.size() != 1) {
        std::fprintf(stderr, "NOT COMPARED: expected 1 margin receipt, got %zu\n", calls.size());
        ++failures;
        return;
    }
    const auto& call = calls.front();
    CHECK(call.units == 4 && call.bar_time_ms == T);
    CHECK(call.id == "Margin call 0");
}

void cancel_between_two_calls() {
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
        // Call 0 has sold four at the close that opened, this order two:
        // 20 - 4 - 2 = 14.
        at_cancel = h.physical_position().signed_units;
        h.cancel_all();
    };
    run(host, cancel_setup(), {100, 100, 60});
    completed(host);
    // The cancel takes no number. At 60 the 14 left need 420 against
    // 950 - 14 * 40 = 390. Call 1 sells 4 * 30 / 30.
    const auto calls = events<no::MarginCallEvent>(host);
    if (at_cancel != 14 || calls.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED: units at cancel %g/14, margin receipts %zu/2\n",
                     at_cancel, calls.size());
        ++failures;
        return;
    }
    CHECK(calls[0].id == "Margin call 0" && calls[0].units == 4);
    CHECK(calls[1].id == "Margin call 1" && calls[1].units == 4);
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
    no::Sized quarter{no::Side::Long, no::EquityFraction{.25}, no::SizeTime::AtAcceptance};
    quarter.reserve_percent_fee = true;
    return {quarter, "entry", "", no::Stop{125}};
}

// The size waits with the order. expectation corrected: its units -> none on the working row, because the
// host can still answer others at the fill (docs/pages/native-engine.md, "Sizing without a host
// override", and 1.16.0).
void pending(const Host& h) {
    const auto rows = h.native_working_requests();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().definition->request.label == "entry");
    CHECK(std::holds_alternative<no::RemainingProjectionDeferred>(rows.front().remaining));
}

void size_at_call() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(10));
        if (h.calculations == 2) put(h, stop_entry());
        if (h.calculations == 2 || h.calculations == 3) pending(h);
    };
    run(host, sizing_setup(), {100, 100, 120, 140});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().resolved_price == 140);
    // The first fee leaves 10000, and one percent of the quarter is kept back.
    // expectation corrected: 19 -> 24, because the price of the call sizes the order, not its stop:
    // floor(2500 / 1.01 / 100) (docs/pages/native-engine.md, "The sizing price", and 1.16.0).
    CHECK(fills.back().opened_units == 24);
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
        if (h.calculations >= 2 && h.calculations <= 4) pending(h);
    };
    run(host, sizing_setup(), {100, 100, 120, 90, 140});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().handle() == entry);
    // Each call sizes the order anew: 2500 / 1.01 / 100, 2550 / 1.01 / 120 and 2475 / 1.01 / 90, cut to
    // 24, 21 and 27 whole units. The last call counts.
    // expectation corrected: 19 -> 27, because the stop plays no part in the size
    // (docs/pages/native-engine.md, "The sizing price", and 1.16.0).
    CHECK(fills.back().opened_units == 27);
}

void cut_only() {
    auto setup = spec("cut at call");
    setup.initial_capital = 1000;
    setup.initial_margin_fraction = .5;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(20));
        // At 80 equity is 600. The nineteen left would still need 760.
        if (h.calculations == 2) put(h, tx(-1, "cut"));
    };
    run(host, setup, {100, 80});
    completed(host);
    // expectation corrected: 20 -> 19, because an order that only makes the
    // position smaller is never asked for money (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0).
    CHECK(host.physical_position().signed_units == 19);
}

} // namespace

int main() {
    test("margin fills share a run counter", numbered_calls);
    test("cancel all before the look ends no call", cancel_before_the_look);
    test("cancel all between two calls takes no number", cancel_between_two_calls);
    test("a stop keeps the units bought at the call", size_at_call);
    test("a repeat call buys units again", size_at_recall);
    test("a cut must fund the remaining book", cut_only);
    return failures == 0 ? 0 : 1;
}

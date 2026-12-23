// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"

using namespace r4_terms;

namespace {
using Sample = std::tuple<std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t>;

struct QuoteHost : Host {
    std::vector<Sample> calculations_at_price;
    std::vector<std::uint64_t> opening_equity;

    void observe_native_halt(double price, double fx) override {
        // Read before the margin look can replace a stale conversion rate.
        if (price == 102 || price == 104) {
            const auto& link = *NativeExecutionConsumer::bound(*this).orders_;
            opening_equity.push_back(bits(link.equity(price)));
        }
        Host::observe_native_halt(price, fx);
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& at) override {
        Host::on_native_bar(bar, at);
        const auto point = current_execution_point();
        REQUIRE(point);
        const auto& link = *NativeExecutionConsumer::bound(*this).orders_;
        const auto& state = link.state();
        CHECK(bits(state.here) == bits(point->price));
        const auto equity = bits(link.equity(point->price));
        // expectation corrected: the rate of the hook's clock -> that of the price's own moment,
        // because a step can lie between them: in a plain bar the clock stands at the bar's end.
        // Source: docs/pages/native-engine.md: "`fx` is the account rate in force at the price's
        // own moment."
        const double rate = account_currency_fx_at(at.coordinate.effective_time_ms);
        CHECK(equity == bits(marked_equity_at(point->price, rate)));
        calculations_at_price.emplace_back(bits(state.here), state.tick, equity,
                                           native_continuation_hash());
    }
};

void compare(double units, bool distant, bool stream) {
    const Bar bars[] = {{100, 101, 99, 101, 1, T},
                        {102, 103, 101, 103, 1, T + 60000},
                        {104, 106, 103, 105, 1, T + 120000}};
    const NativeFxCurve curve{{T, T + 120000}, {1, 2}};
    auto setup = spec("quiet-rate");
    setup.price_tick = 1;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    setup.calculation = NativeCalculationTrigger::EveryModeledPoint;
    QuoteHost quick, full;
    for (auto* host : {&quick, &full}) {
        auto& consumer = NativeExecutionConsumer::bound(*host);
        consumer.set_quiet_point_match(host == &quick);
        host->beginning = [=](Host& h) {
            put(h, tx(units));
            if (distant) {
                put(h, {no::Transact{1}, "bid", "", no::Limit{50}});
                put(h, {no::Transact{-1}, "ask", "", no::Limit{150}});
            }
        };
        REQUIRE(host->configure_native(setup).status == NativeSetupStatus::Applied);
        REQUIRE(host->configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
        if (stream) {
            REQUIRE(host->stream_begin(bars, 1, "1", "1"));
            REQUIRE(host->stream_push_bar(bars[1]));
            REQUIRE(host->stream_push_bar(bars[2]));
            REQUIRE(host->stream_end());
        } else {
            host->run(bars, 3);
        }
        completed(*host);
        CHECK(host->physical_position().signed_units == units);
        CHECK(host->native_working_requests().size() == (distant ? 2u : 0u));
        if (host->opening_equity.size() != 2)
            std::fprintf(stderr, "NOT COMPARED opening marks: expected 2, got %zu\n",
                         host->opening_equity.size());
        REQUIRE(host->opening_equity.size() == 2);
        CHECK(host->opening_equity[0] == bits(10000 + units * 2));
        CHECK(host->opening_equity[1] == bits(10000 + units * 8));
    }
    const auto& fast = NativeExecutionConsumer::bound(quick);
    const auto& eager = NativeExecutionConsumer::bound(full);
    REQUIRE(distant || fast.quiet_points() > 0);
    CHECK(eager.quiet_points() == 0);
    // Four points and the closing calculation in each of three bars, and one
    // calculation behind the one fill: 3 * (4 + 1) + 1 = 16.
    // expectation corrected: 12 -> 16, because native_run_spec.hpp has
    // EveryModeledPoint calculate where a bar ends and behind a fill, too.
    const auto a = quick.calculations_at_price.size();
    const auto b = full.calculations_at_price.size();
    if (a != 16 || b != 16)
        std::fprintf(stderr, "NOT COMPARED calculations: expected 16, quick %zu, full %zu\n", a, b);
    REQUIRE(a == 16 && b == 16);
    CHECK(quick.calculations_at_price == full.calculations_at_price);
}

} // namespace

int main() {
    for (double units : {1., -1.}) {
        test("quiet history", [=] { compare(units, false, false); });
        test("quiet stream", [=] { compare(units, false, true); });
        test("distant history", [=] { compare(units, true, false); });
        test("distant stream", [=] { compare(units, true, true); });
    }
    return failures ? 1 : 0;
}

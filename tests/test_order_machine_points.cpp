#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

// Equity 10000, tick 1. Before the bar (100, 104, 99, 101), replace the
// one-unit sell at 101 with two at 102, behind one already there. The
// first fill cancels the three at 103, not the two at its print.
void cancel_stops_at_the_reached_price() {
    Host host;
    no::RequestHandle first, second, later;
    std::size_t withdrawn = 0;
    host.beginning = [&](Host& h) {
        const auto old = put(h, {no::Transact{-1}, "revised", "", no::Limit{101}});
        first = put(h, {no::Transact{-1}, "first", "", no::Limit{102}});
        later = put(h, {no::Transact{-3}, "later", "", no::Limit{103}});
        const auto result = h.replace(old, {no::Transact{-2}, "revised", "", no::Limit{102}});
        REQUIRE(result.successor);
        second = *result.successor;
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == first) withdrawn = h.cancel_all();
    };
    auto settings = spec("cancel-at-crossing");
    settings.price_tick = 1;
    REQUIRE(host.configure_native(settings).status == NativeSetupStatus::Applied);
    const Bar bar{100, 104, 99, 101, 1, T};
    host.run(&bar, 1);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto cancelled = events<no::CancelledEvent>(host);
    CHECK(withdrawn == 1);
    REQUIRE(cancelled.size() == 1);
    CHECK(cancelled.front().handle() == later);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == first && fills[1].handle() == second);
    CHECK(fills[0].cursor == fills[1].cursor);
    CHECK(fills[0].resolved_price == 102 && fills[1].resolved_price == 102);
    CHECK(host.physical_position().signed_units == -3);
}

// Equity 10000, tick 1, buy one. The rise 99 -> 104 (open 100, close
// 101) first reaches stop 102.25 at tick 103. Limit 104.75 admits that
// very print; rounding the raw stop to the nearest tick would book 102.
void stop_limit_books_its_activation_tick() {
    Host host;
    host.beginning = [](Host& h) {
        put(h, {no::Transact{1}, "buy", "", no::StopLimit{102.25, 104.75}});
    };
    auto settings = spec("activation-tick");
    settings.price_tick = 1;
    settings.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    REQUIRE(host.configure_native(settings).status == NativeSetupStatus::Applied);
    const Bar bar{100, 104, 99, 101, 1, T};
    host.run(&bar, 1);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    const auto accepted = events<no::AcceptedEvent>(host);
    REQUIRE(accepted.size() == 1);
    const auto& levels = std::get<no::StopLimit>(accepted[0].request().trigger);
    CHECK(levels.stop == 103 && levels.limit == 104);
    CHECK(fills[0].resolved_price == 103);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::High);
}

} // namespace

int main() {
    test("cancel_stops_at_the_reached_price", cancel_stops_at_the_reached_price);
    test("stop_limit_books_its_activation_tick", stop_limit_books_its_activation_tick);
    return failures ? 1 : 0;
}

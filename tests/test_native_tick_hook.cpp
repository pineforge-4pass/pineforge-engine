// SPDX-License-Identifier: Apache-2.0
// A run that nobody listens to. "declare_native_tick_hook(false): on_native_tick does
// nothing, so the kernel does not call it, and the run is the run of a host whose hook is
// empty." (include/pineforge/native_host.hpp)
#include "native_current_fixture.hpp"
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_c_api.h>

#include <vector>

using namespace r4_test;

namespace {

using When = NativeCalculationTrigger;

// The prints of three minutes, three to a minute. They move by 1 and more, both ways.
constexpr double prints[] = {100, 101, 99, 102, 98, 103, 101, 100, 104};

// It buys when it holds nothing and otherwise asks 1 above the price for what it holds, so it
// trades at the market and at a price. The check number holds the context of the last call.
struct Program : Host {
    long heard = 0;
    std::vector<std::uint64_t> seen;

    explicit Program(bool listens) {
        if (!listens) declare_native_tick_hook(false);
        calculation = [this](Host&) {
            seen.push_back(native_continuation_hash());
            if (physical_position().signed_units == 0) {
                put(*this, tx(1));
                return;
            }
            auto close = reduce(1);
            close.trigger = no::Limit{current_execution_point()->price + 1};
            put(*this, close);
        };
        notification = [this](Host&, const no::ExecutionAppliedEvent&) {
            seen.push_back(native_continuation_hash());
        };
    }

    void on_native_tick(const Bar&, const NativeTickContext&) override { ++heard; }

    void play(When when) {
        auto setup = spec("print-hook");
        setup.calculation = when;
        REQUIRE(configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar before{100, 100, 100, 100, 1, T};
        REQUIRE(stream_begin(&before, 1, "1", "1"));
        std::int64_t pushed = 0;
        for (const double price : prints) {
            const std::int64_t time = T + 60000 * (1 + pushed / 3) + 1000 * (pushed % 3);
            REQUIRE(stream_push_tick({time, std::uint64_t(++pushed), price, 1}));
            seen.push_back(native_continuation_hash());
        }
        REQUIRE(stream_end(false));
        completed(*this);
        seen.push_back(native_continuation_hash());
    }
};

} // namespace

int main() {
    for (const auto when : {When::BarClose, When::EachStopWithFills, When::EachPoint})
        test("the same run without the call", [&] {
            Program empty(true), none(false);
            empty.play(when);
            none.play(when);
            CHECK(empty.heard == 9);
            CHECK(none.heard == 0);
            CHECK(!none.notified.empty() && none.notified == empty.notified);
            CHECK(none.seen == empty.seen);
        });

    test("a C program says it by the hook it leaves out", [] {
        for (const bool listens : {false, true}) {
            pf_native_callbacks_v1 table{};
            table.struct_size = sizeof table;
            table.version = PF_NATIVE_API_VERSION;
            table.on_bar = [](void*, const pf_bar_t*, const pf_native_decision_v1*) { return 0; };
            if (listens) table.on_tick = table.on_bar;
            const auto handle = strategy_native_host_create_v1(&table);
            REQUIRE(handle);
            CHECK(NativeExecutionConsumer::bound(*static_cast<BacktestEngine*>(handle)).has_tick_hook() == listens);
            strategy_native_host_free(handle);
        }
    });
    std::printf("test_native_tick_hook: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

// SPDX-License-Identifier: Apache-2.0
// A program that is asked before each trade is shown what the order would do to every lot, so each
// turn lists the lots that it would take. When the program declines, or has only asked what an order
// would do now, that list gives its room back. One price, or one calculation, needs room for one
// such list and not for a list an order.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <cstddef>
#include <cstdio>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    // The pool of the round keeps the memory that it has had, so this is the most it needed so far.
    static order_machine::storage::Usage pool(const BacktestEngine& engine) {
        return NativeExecutionConsumer::slot(engine).orders_->queue().machine.order_cache_usage().match;
    }
};
} // inline namespace engine_script_run_v23
} // namespace pineforge

namespace {
using namespace r4_test;

constexpr std::size_t lots = 1000, turns = 1000;
// One list of all these lots takes 98 kB, with the shorter ones that it has grown out of. A list for
// each turn would take 98 MB.
constexpr std::size_t most = 1024 * 1024;

struct Program : Host {
    mutable std::size_t declines = 0; // so many trades from here on
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView&) const override {
        if (!declines) return NativePrecommitVerdict::Admit;
        --declines;
        return NativePrecommitVerdict::Refuse;
    }
};

NativeRunSpec settings() {
    auto s = spec("declined-turns");
    s.initial_capital = 1e9;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    return s;
}

void open_lots(Host& h) {
    for (std::size_t i = 0; i < lots; ++i) put(h, tx(1));
}

void check_pool(const Host& h, const char* when) {
    const auto used = NativeExecutionConsumerProbe::pool(h);
    std::printf("%s: %zu bytes in the pool of the round%s\n", when, used.resident_bytes,
                used.spilled ? ", and a file" : "");
    CHECK(!used.spilled && used.resident_bytes <= most);
}

// One price reaches all these orders, and each would sell every lot. The program declines them all
// but the last. That one sells the lots that it has shown.
void declined_at_one_price() {
    Program host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) open_lots(h);
        if (h.calculations == 2) {
            REQUIRE(h.lots().size() == lots);
            check_pool(h, "before");
            for (std::size_t i = 0; i <= turns; ++i) {
                auto order = tx(-double(lots), "sells all");
                order.trigger = no::Stop{90};
                put(h, order);
            }
            host.declines = turns;
        }
        if (h.calculations == 3) check_pool(h, "1000 declined turns at one price");
    };
    run(host, settings(), {100, 100, 80});
    completed(host);
    CHECK(events<no::MatchRejectedEvent>(host).size() == turns);
    CHECK(host.lots().empty() && host.trade_count() == int(lots));
}

// A program can ask what an order would do now, as often as it likes.
void asked_in_one_calculation() {
    Program host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) open_lots(h);
        if (h.calculations != 2) return;
        REQUIRE(h.lots().size() == lots);
        const auto close = put(h, reduce(double(lots)));
        std::size_t shown = 0;
        for (std::size_t i = 0; i < turns; ++i) {
            const auto view = h.inspect_current_execution(command(close));
            shown += view.settlement_readiness == ex::Status::Applied && view.closed_row_pnl.size() == lots;
        }
        CHECK(shown == turns);
        check_pool(h, "1000 questions in one calculation");
    };
    run(host, settings(), {100, 100, 100});
    completed(host);
    CHECK(host.lots().empty() && host.trade_count() == int(lots));
}

} // namespace

int main() {
    test("declined turns at one price", declined_at_one_price);
    test("questions in one calculation", asked_in_one_calculation);
    std::printf("%s test_native_declined_turns: %d checks, %d failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}

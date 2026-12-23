// SPDX-License-Identifier: Apache-2.0
// What a fill takes from its order is worked out once, however many fills a run has.
//
// The driver counts the times it is worked out. Each run below has a number of fills
// that follows from its calls alone, and the count has to be that number, at two sizes.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <cstdio>
#include <vector>

namespace {
using namespace r4_test;

NativeRunSpec plain(NativeCloseExecution when) {
    auto s = spec("fill-worked-once", .1);
    s.close_execution = when;
    return s;
}

void play(Host& host, NativeCloseExecution when, int bars, std::size_t fills) {
    REQUIRE(host.configure_native(plain(when)).status == NativeSetupStatus::Applied);
    std::vector<Bar> tape;
    for (int i = 0; i < bars; ++i) {
        const double price = 100 + i % 7;
        tape.push_back({price, price + 1, price - 1, price, 1, T + int64_t(i) * 60000});
    }
    host.run(tape.data(), bars);
    completed(host);
    CHECK(host.notified.size() == fills);
    CHECK(NativeExecutionConsumer::bound(host).fill_work().checks == fills);
}

// Every bar closes the position and opens one on the other side. The first has
// nothing to close, and what the last one sends waits for a bar that never comes.
void turns(NativeCloseExecution when, int bars) {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations > 1) put(h, flat());
        put(h, tx(h.calculations % 2 ? 1 : -1));
    };
    const int traded = when == NativeCloseExecution::AfterCalculation ? bars : bars - 1;
    play(host, when, bars, std::size_t(2 * traded - 1));
}

// Four bars, five fills: two lots, a close of one and a half of them, a sale that
// closes the rest and opens the other side, and a close of that.
void lots(NativeCloseExecution when, int rounds) {
    Host host;
    host.calculation = [](Host& h) {
        switch (h.calculations % 4) {
        case 1: put(h, tx(2)); put(h, tx(2)); break;
        case 2: put(h, reduce(3)); break;
        case 3: put(h, tx(-2)); break;
        default: put(h, flat()); break;
        }
    };
    // The last close has no next bar to trade on.
    const int waits = when == NativeCloseExecution::AfterCalculation ? 0 : 1;
    play(host, when, 4 * rounds, std::size_t(5 * rounds - waits));
}
} // namespace

int main() {
    for (const auto when : {NativeCloseExecution::NextEligiblePoint, NativeCloseExecution::AfterCalculation})
        for (const int size : {1000, 4000}) {
            test("a turn on every bar", [=] { turns(when, size); });
            test("several lots, closed in parts", [=] { lots(when, size / 4); });
        }
    std::printf("test_native_fill_worked_once: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

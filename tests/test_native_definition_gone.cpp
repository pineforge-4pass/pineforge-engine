// SPDX-License-Identifier: Apache-2.0
// A definition that nobody holds any more is gone, whatever its run writes in its room. A
// program that kept a weak pointer to one finds nothing there, never the words of another
// order. One that a program holds stays as it was, also when the run is gone. A run has the
// room of those that it drops itself at once.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using namespace r4_test;

namespace {

constexpr int bars = 12;

double level(std::size_t call) { return 50 + 0.01 * static_cast<double>(call); }

// One order that no price reaches. On every bar it gets a new price, or it is taken back and
// sent again. `sent` sees the definition of each call.
template <class Sent>
void play(Host& host, bool moved, Sent sent) {
    const auto& core = NativeExecutionConsumer::bound(host).request_core();
    no::RequestHandle order;
    std::size_t call = 0;
    host.calculation = [&](Host& h) {
        auto request = tx(1);
        request.trigger = no::Limit{level(call)};
        if (call && moved) {
            const auto result = h.replace(order, request);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            order = *result.successor;
        } else {
            if (call) REQUIRE(h.cancel(order).status == no::CancelStatus::Cancelled);
            order = put(h, request);
        }
        REQUIRE(core.live_size() == 1);
        sent(core.live_at(0).definition);
        ++call;
    };
    auto s = spec("definition-gone");
    // The events of a bar go when it is over.
    s.event_retention = NativeEventRetention::Window;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    std::vector<Bar> prices;
    for (int i = 0; i < bars; ++i) prices.push_back({100, 100, 100, 100, 1, T + i * 60000});
    host.run(prices.data(), bars);
    completed(host);
    CHECK(call == std::size_t(bars));
}

// Behind a call only the new definition and the one before it, which this bar's event names,
// can be there.
void stays_gone(bool moved) {
    Host host;
    std::vector<std::weak_ptr<const no::RequestDefinition>> seen;
    play(host, moved, [&](const no::DefinitionRef& definition) {
        seen.push_back(definition);
        for (std::size_t i = 0; i + 2 < seen.size(); ++i) CHECK(seen[i].expired());
    });
}
void replaced() { stays_gone(true); }
void cancelled() { stays_gone(false); }

void outlives_its_run() {
    std::vector<no::DefinitionRef> held;
    {
        Host host;
        play(host, true, [&](const no::DefinitionRef& definition) { held.push_back(definition); });
    }
    REQUIRE(held.size() == std::size_t(bars));
    for (std::size_t i = 0; i < held.size(); ++i) {
        CHECK(held[i].use_count() == 1);
        CHECK(std::get<no::Limit>(held[i]->request.trigger).price == level(i));
    }
}

// The room of a definition that the run drops stands ready at once. Only one that another
// thread drops has to be fetched when the run needs room again.
void comes_back() {
    for (const bool elsewhere : {false, true}) {
        Host host;
        const auto& core = NativeExecutionConsumer::bound(host).request_core();
        std::vector<no::DefinitionRef> held;
        std::uint64_t collected = 0;
        play(host, false, [&](const no::DefinitionRef& definition) {
            // The events of the bars before have gone, so nobody else has the oldest.
            const auto drop = [&] { held.erase(held.begin()); };
            if (held.size() == 3) {
                if (elsewhere) std::thread(drop).join();
                else drop();
            }
            held.push_back(definition);
            collected = core.call_work().collected;
        });
        CHECK(elsewhere == (collected != 0));
    }
}

} // namespace

int main() {
    test("a replaced order's definition", replaced);
    test("a cancelled order's definition", cancelled);
    test("a definition that is held", outlives_its_run);
    test("the room of a definition that has gone", comes_back);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

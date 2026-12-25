// SPDX-License-Identifier: Apache-2.0
// What a program's calls cost the order machine: the orders asked and the lots looked at
// while it sends an order anew or cancels one. Beside 10 other orders and lots that is the
// same as beside 1,000.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <cstdint>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    static std::uint64_t rows_touched(const NativeExecutionConsumer& consumer) {
        return consumer.orders_->rows_touched();
    }
};
}
}

using namespace r4_test;

namespace {

no::Request priced(no::Request request, no::Trigger trigger, std::uint64_t group = 0) {
    request.trigger = trigger;
    if (group) request.group = no::Member{group};
    return request;
}

// Every lot has the exit of a trail. The program's stop and target stand in one group.
std::vector<std::uint64_t> touched(int others) {
    std::vector<std::uint64_t> counts;
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    no::RequestHandle oldest, stop, target, entry, spare;
    const auto count = [&](auto call) {
        const auto before = NativeExecutionConsumerProbe::rows_touched(consumer);
        call();
        counts.push_back(NativeExecutionConsumerProbe::rows_touched(consumer) - before);
    };
    const auto again = [&](Host& h, no::RequestHandle& order, const no::Request& request) {
        const auto result = h.replace(order, request);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        order = *result.successor;
    };
    const auto cancel = [&](Host& h, const no::RequestHandle& order) {
        REQUIRE(h.cancel(order).status == no::CancelStatus::Cancelled);
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1)
            for (int i = 0; i < others; ++i) put(h, tx(1));
        if (h.calculations == 2) {
            REQUIRE(h.lots().size() == std::size_t(others));
            put(h, priced(reduce(others, "trail"), no::Trail{40}));
            for (int i = 0; i < others; ++i) {
                const auto order = put(h, priced(tx(1), no::Limit{50}));
                if (!i) oldest = order;
            }
            stop = put(h, priced(reduce(1, "stop"), no::Stop{90}, 1));
            target = put(h, priced(reduce(1, "target"), no::Limit{110}, 1));
            entry = put(h, priced(tx(1), no::Limit{60}));
            spare = put(h, priced(tx(1), no::Limit{61}));
        }
        if (h.calculations != 3) return;
        // The first call behind a change of the lots looks at each of them.
        cancel(h, spare);
        count([&] { again(h, stop, priced(reduce(1, "stop"), no::Stop{91}, 1)); });
        count([&] { again(h, target, priced(reduce(1, "target"), no::Limit{111}, 1)); });
        count([&] { again(h, entry, priced(tx(1), no::Limit{62})); });
        count([&] { again(h, oldest, priced(tx(1), no::Limit{51})); });
        count([&] { cancel(h, target); });
        count([&] { cancel(h, entry); });
    };
    auto s = spec("replace-work");
    s.initial_capital = 1e6;
    run(host, s, {100, 100, 100, 100});
    completed(host);
    return counts;
}

void costs_the_same_in_every_book() {
    const auto few = touched(10), many = touched(1000);
    std::printf("stop, target, entry and the oldest order sent anew, target and entry cancelled:");
    for (std::size_t i = 0; i < few.size() && i < many.size(); ++i)
        std::printf(" %llu and %llu%s", (unsigned long long)few[i], (unsigned long long)many[i],
                    i + 1 < few.size() ? "," : "\n");
    CHECK(few.size() == 6 && few == many);
}

} // namespace

int main() {
    test("costs the same in every book", costs_the_same_in_every_book);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

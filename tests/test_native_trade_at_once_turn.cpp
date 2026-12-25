// SPDX-License-Identifier: Apache-2.0
// What a program trades with execute_current: "Its own order has left the queue before the
// hooks of its fill are asked, as at every turn." (docs/pages/native-engine.md) The other
// order of its group waits in the queue at that moment. The fill ends it, and a refused fill
// leaves it where it is.
#include "native_terms_fixture.hpp"

#include <cstdio>
#include <optional>
#include <string>
#include <variant>

using namespace r4_test;
using namespace r4_terms;

namespace {

bool waits(const Host& h, const no::RequestHandle& request) {
    const auto key = std::to_string(request.incarnation);
    for (const auto& order : NativeExecutionConsumer::bound(h).order_state()->orders)
        if (order.terms.key == key) return true;
    return false;
}

void trade(double side, bool closes, bool refused) {
    TermsHost host;
    no::RequestHandle now, later;
    bool trading = false;
    int asked = 0;
    const auto look = [&] {
        if (!trading) return;
        ++asked;
        CHECK(!waits(host, now));
        CHECK(waits(host, later));
    };
    host.resolver = [&](const NativeExecutionTermsFacts& facts) {
        look();
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
    };
    host.validator = [&](const NativePrecommitView&) {
        look();
        return trading && refused ? NativePrecommitVerdict::Refuse : NativePrecommitVerdict::Proceed;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        if (closes) apply(h, put(h, tx(side, "entry")));
        auto far = tx(side, "later");
        far.trigger = no::Limit{100 - side * 50};
        far.group = no::Member{1, 2, no::GroupEffect::Cancel};
        later = put(h, far);
        auto request = closes ? flat("now") : tx(side, "now");
        request.group = no::Member{1, 1, no::GroupEffect::Cancel};
        now = put(h, request);
        CHECK(waits(h, now));

        trading = true;
        const auto result = h.execute_current(command(now));
        trading = false;

        CHECK(asked == 2); // for the terms of the fill, and for the program's word on it
        CHECK(std::holds_alternative<no::MatchRejectedEvent>(result) == refused);
        CHECK(std::holds_alternative<no::ExecutionAppliedEvent>(result) == !refused);
        CHECK(!waits(h, now));
        CHECK(waits(h, later) == refused);
        CHECK(h.physical_position().signed_units == (closes == refused ? side : 0));
    };
    run(host, spec("trade-at-once-turn"), {100, 100});
    completed(host);
    CHECK(host.calculations == 2);
}

} // namespace

int main() {
    for (double side : {1.0, -1.0})
        for (bool closes : {false, true})
            for (bool refused : {false, true}) {
                const std::string label = std::string(side > 0 ? "long, " : "short, ")
                    + (closes ? "a close, " : "an opening, ") + (refused ? "refused" : "traded");
                test(label.c_str(), [&] { trade(side, closes, refused); });
            }
    std::printf("a trade at once has its turn: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

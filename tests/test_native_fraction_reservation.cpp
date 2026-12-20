// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

using namespace r4_test;

int main() {
    test("a resting share reserves only whole units on the default grid", [] {
        Host host;
        host.calculation = [](Host& h) {
            apply(h, put(h, tx(1)));
            no::Request first{no::Reduce{no::ScopeFraction{0.125000009}}, "first", "", no::Stop{90}};
            put(h, first);
            no::Request rest{no::Reduce{no::ScopeFraction{1, no::ScopeClaim::NetOfSiblings}}, "rest", ""};
            // The stop claims 12,500,000 steps. The other 87,500,000 can trade now.
            const auto sale = apply(h, put(h, rest));
            CHECK(sale.closed_units == 0.875);
            CHECK(h.physical_position().signed_units == 0.125);
        };
        run(host, spec("default grid reservation"), {100});
        completed(host);
        CHECK(host.calculations == 1);
    });
    return failures == 0 ? 0 : 1;
}

// SPDX-License-Identifier: Apache-2.0
// "A native close takes the oldest lots of its scope first." (docs/pages/native-engine.md)
//
// A trail over the whole position is an exit of each lot, so the order of the exits is
// the order of the closed rows. Where it closes a part of the position it also decides
// which lots stay. The lots leave as they were opened, however many the run has had.
// Version 1.16.0 gives the same rows for this file.
//
// Each lot of two units opens a bar after the one before and a point further on, so its
// price tells its age. Every row runs as a long and as its mirror image about 100.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace r4_test;

struct Closed { int lot; double units; };

// Opens the lots, then sends one trail after the other. 0 units are all that is left.
void play(double side, int lots, const std::vector<double>& cuts, const std::vector<Closed>& expected) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations <= lots) {
            put(h, tx(2 * side));
            return;
        }
        const auto next = static_cast<std::size_t>(h.calculations - lots - 1);
        if (next >= cuts.size()) return;
        auto close = cuts[next] ? reduce(cuts[next]) : flat();
        close.trigger = no::Trail{3};
        put(h, close);
    };
    REQUIRE(host.configure_native(spec("exit-lot-order")).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    const auto bar = [&](double open, double close) {
        bars.push_back({at(open), std::max(at(open), at(close)), std::min(at(open), at(close)), at(close), 1,
                        T + int64_t(bars.size()) * 60000});
    };
    for (int i = 1; i <= lots + 1; ++i) bar(i, i);
    // Each trail starts at an opening and trades three points behind it.
    for (std::size_t i = 0; i < cuts.size(); ++i) bar(lots + 1, lots - 4);
    host.run(bars.data(), int(bars.size()));
    completed(host);

    const auto& rows = host.rows();
    REQUIRE(rows.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        near(rows[i].entry_price, at(expected[i].lot));
        near(rows[i].qty, expected[i].units);
        near(rows[i].exit_price, at(lots - 2));
    }
    near(host.physical_position().signed_units, 0);
}

void whole(double side, int lots) {
    std::vector<Closed> expected;
    for (int lot = 1; lot <= lots; ++lot) expected.push_back({lot, 2});
    play(side, lots, {0}, expected);
}

// 5 units are the lots 1 and 2 and half of lot 3. 7 units are its other half and the
// lots 4 to 6.
void in_parts(double side) {
    std::vector<Closed> expected{{1, 2}, {2, 2}, {3, 1}, {3, 1}, {4, 2}, {5, 2}, {6, 2}};
    for (int lot = 7; lot <= 14; ++lot) expected.push_back({lot, 2});
    play(side, 14, {5, 7, 0}, expected);
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string way = side > 0 ? "long, " : "short, ";
        for (const int lots : {13, 40})
            test((way + std::to_string(lots) + " lots, whole").c_str(), [=] { whole(side, lots); });
        test((way + "14 lots, in parts").c_str(), [=] { in_parts(side); });
    }
    std::printf("test_native_exit_lot_order: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

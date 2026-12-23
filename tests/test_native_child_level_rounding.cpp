// SPDX-License-Identifier: Apache-2.0
// "HalfUp and Directional round the level once, when the child is armed. The
// ArmedEvent, the live order and the match all read that one level. Raw stores
// the plain sum. [...] A run with QuantizeFillsAndTriggers places the stored level
// like every order at a price: on the later tick."
// (docs/pages/native-engine.md)
//
// Every row reads the level in the event and in the live order, and then the
// price of the fill. Version 1.16.0 gives the same values.
//
// The tick is 0.01 and the entry fills at 100. Distances count from there in
// favour of the position: -1 is 99 beside a long position and 101 beside a short
// one. Every row runs as both.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <variant>

using namespace r4_test;

namespace {

using Rounding = no::NativeAnchorRounding;

struct Row {
    const char* name;
    no::Trigger trigger;
    double offset;
    Rounding rounding;
    // The bar after the entry.
    double open, best, worst, close;
    double stored, filled;
    NativePriceGrid grid = NativePriceGrid::None;
};

double level_of(const no::Request& request) {
    if (const auto* limit = std::get_if<no::Limit>(&request.trigger)) return limit->price;
    if (const auto* stop = std::get_if<no::Stop>(&request.trigger)) return stop->price;
    return std::get<no::Trail>(request.trigger).arm_price.value_or(NAN);
}

void play(double side, const Row& row) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const auto bar = [&](int index, double open, double best, double worst, double close) {
        return Bar{at(open), std::max(at(best), at(worst)), std::min(at(best), at(worst)), at(close), 1,
                   T + static_cast<std::int64_t>(index) * 60000};
    };
    Host host;
    no::RequestHandle child;
    std::optional<double> live;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            const auto entry = put(h, tx(side, "entry"));
            no::Request request{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""};
            request.trigger = row.trigger;
            request.owner = no::WaitForApplied{entry};
            request.anchor = no::FromOwnerFill{side * row.offset, false, row.rounding};
            child = put(h, request);
        }
        if (h.calculations != 2) return;
        for (const auto& order : h.native_working_requests())
            if (order.definition->handle == child) live = level_of(order.definition->request);
    };
    auto setup = spec("child-level-rounding");
    setup.price_tick = 0.01;
    setup.price_grid = row.grid;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {bar(0, 0, 0, 0, 0), bar(1, 0, 0, 0, 0),
                        bar(2, row.open, row.best, row.worst, row.close)};
    host.run(bars, 3);
    completed(host);

    const auto armed = events<no::ArmedEvent>(host);
    REQUIRE(armed.size() == 1 && armed[0].definition->handle == child);
    near(level_of(armed[0].definition->request), at(row.stored));
    REQUIRE(live);
    near(*live, at(row.stored));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == child);
    near(fills[1].closed_units, 1);
    near(fills[1].resolved_price, at(row.filled));
}

} // namespace

int main() {
    const Row rows[] = {
        // 1.003 is 100.3 ticks: the nearest is 100. The price turns at 1.00.
        {"a limit on the nearest tick", no::Limit{0.0}, 1.003, Rounding::HalfUp, 0, 1, 0, 0.5, 1, 1},
        {"a stop on the nearest tick", no::Stop{0.0}, -1.003, Rounding::HalfUp, 0, 0, -1, -0.5, -1, -1},
        // The trail starts at 1.00 and closes 0.50 behind it.
        {"a trail's start on the nearest tick", no::Trail{0.5}, 1.003, Rounding::HalfUp, 0, 1, 0, 0, 1, 0.5},
        // 1.007 is 100.7 ticks: the nearest is 101.
        {"a limit on the nearest tick, farther out", no::Limit{0.0}, 1.007, Rounding::HalfUp, 0, 2, 0, 0.5, 1.01, 1.01},
        // The farther tick of 100.3 is 101, on either side of the entry.
        {"a limit on the farther tick", no::Limit{0.0}, 1.003, Rounding::Directional, 0, 2, 0, 0.5, 1.01, 1.01},
        {"a stop on the farther tick", no::Stop{0.0}, -1.003, Rounding::Directional, 0, 0, -2, -0.5, -1.01, -1.01},
        // The sum stays. The run puts its levels on the grid, so the limit works at 1.01.
        {"a limit at the plain sum", no::Limit{0.0}, 1.003, Rounding::Raw, 0, 2, 0, 0.5, 1.003, 1.01,
         NativePriceGrid::QuantizeFillsAndTriggers},
    };
    for (const double side : {1., -1.}) {
        for (const auto& row : rows) {
            const std::string label = (side > 0 ? "long, " : "short, ") + std::string(row.name);
            test(label.c_str(), [&] { play(side, row); });
        }
    }
    std::printf("test_native_child_level_rounding: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

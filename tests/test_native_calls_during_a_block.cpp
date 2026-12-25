// SPDX-License-Identifier: Apache-2.0
// "While it lasts, every opening is refused with MatchRejectReason::RiskLimit"
// (docs/pages/native-engine.md, "The block"). So a call during a block is taken
// like any other, and its order is asked where it would trade.
//
// Four bars make a day. The trade opens at the open of the second bar, which
// then falls by 4: over the limit of 3, on the loss of the day as on the
// drawdown of the run. With one fill a day the trade itself reaches the limit.
// The account closes the position, and openings are blocked to the end of the
// day or, by the drawdown, of the run. Prices count from 100 in the direction
// of the trade, and every row runs from a purchase and as its mirror image.
// Version 1.16.0 trades and refuses the same.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

using Path = std::array<double, 4>;  // the open, the best, the worst, the close

constexpr Path still(double offset) { return {offset, offset, offset, offset}; }

enum class By { DayLoss, OneFill, Drawdown };

struct Call {
    enum Kind { Market, Limit, Stop, Moves };  // Moves: the limit, by a replace
    int bar;                                   // sent by the calculation at its close
    const char* label;
    double units;
    Kind kind;
    double offset;
};

struct Fill {
    std::string label;
    int bar;
    double offset;
};

struct Outcome {
    std::vector<Fill> fills;           // behind the trade and the account's close
    std::vector<std::string> refused;  // where they would have traded
    double left;                       // units held at the end
};

struct Program {
    const char* name;
    std::vector<Path> path;   // from the fourth bar on
    std::vector<Call> calls;  // besides the trade
    Outcome day_loss, one_fill, drawdown;
};

const char* const account = "__kernel_risk__";

const Program programs[] = {
    // The entry waits since before the block, and its stop is a sale of its own.
    {"the stop of a waiting entry",
     {still(-4), {-5, -4.5, -14, -14}, still(-14), still(-14), still(-14)},
     {{1, "entry", 1, Call::Limit, -10}, {3, "stop", -1, Call::Stop, -13}},
     // Bought at -10 and sold at -13. The loss of 3 is the limit, but nothing is held.
     {{{"entry", 5, -10}, {"stop", 5, -13}}, {}, 0},
     // The entry is the one fill of its day, so the account closes it there.
     // The stop would then open a position the other way.
     {{{"entry", 5, -10}, {account, 5, -10}}, {"stop"}, 0},
     {{}, {"entry", "stop"}, 0}},
    {"a market order for the next day",
     {still(-4), still(-5), still(-6), still(-7), still(-7)},
     {{4, "entry", 1, Call::Market, 0}},
     {{{"entry", 5, -5}}, {}, 1},  // -7 is 2 below -5, within the limit of 3
     {{{"entry", 5, -5}, {account, 5, -5}}, {}, 0},
     {{}, {"entry"}, 0}},
    {"an entry reached during the block",
     {{-4, -3.5, -7, -7}, still(-7), still(-7), still(-7), still(-7)},
     {{1, "entry", 1, Call::Limit, -6}},
     {{}, {"entry"}, 0},
     {{}, {"entry"}, 0},
     {{}, {"entry"}, 0}},
    {"an entry moved during the block",
     {still(-4), {-5, -4.5, -9, -9}, still(-9), still(-9), still(-9)},
     {{1, "entry", 1, Call::Limit, -10}, {3, "entry", 1, Call::Moves, -8}},
     {{{"entry", 5, -8}}, {}, 1},  // -9 is 1 below -8
     {{{"entry", 5, -8}, {account, 5, -8}}, {}, 0},
     {{}, {"entry"}, 0}},
};

void play(const Program& program, By by, double way) {
    const auto at = [way](double offset) { return 100 + way * offset; };
    auto setup = spec("calls during a block");
    setup.input_tf = setup.script_tf = "360";
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& risk = setup.risk.emplace();
    risk.action = NativeRiskAction::FlattenAndBlock;
    if (by == By::DayLoss) risk.max_intraday_loss = NativeLossLimit{3, false};
    if (by == By::OneFill) risk.max_fills_per_day = 1;
    if (by == By::Drawdown) risk.max_drawdown = NativeLossLimit{3, false};

    std::vector<Path> path{still(0), {0, 0.5, -4, -4}, still(-4)};
    path.insert(path.end(), program.path.begin(), program.path.end());
    std::vector<Bar> bars;
    for (const auto& [open, best, worst, close] : path)
        bars.push_back({at(open), std::max(at(best), at(worst)), std::min(at(best), at(worst)),
                        at(close), 1, T + static_cast<std::int64_t>(bars.size()) * 6 * 3600000});

    Host host;
    no::RequestHandle entry;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(way, "trade"));
        for (const auto& call : program.calls) {
            if (call.bar != h.calculations) continue;
            CHECK(h.native_risk_state().blocked == (call.bar > 1));
            auto request = tx(way * call.units, call.label);
            if (call.kind == Call::Stop) request.trigger = no::Stop{at(call.offset)};
            else if (call.kind != Call::Market) request.trigger = no::Limit{at(call.offset)};
            if (call.kind == Call::Moves) {
                CHECK(h.replace(entry, request).status == no::ReplaceStatus::Replaced);
                continue;
            }
            const auto sent = h.submit(request);
            CHECK(sent.status == no::SubmitStatus::Accepted);
            if (call.kind == Call::Limit && sent.handle) entry = *sent.handle;
        }
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);

    const auto& expected = by == By::DayLoss ? program.day_loss
        : by == By::OneFill ? program.one_fill : program.drawdown;
    std::vector<Fill> fills{{"trade", 2, 0}, {account, 2, by == By::OneFill ? 0.0 : -4.0}};
    fills.insert(fills.end(), expected.fills.begin(), expected.fills.end());
    const auto traded = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(traded.size() == fills.size());
    for (std::size_t i = 0; i < fills.size(); ++i) {
        CHECK(traded[i].request().label == fills[i].label);
        CHECK(traded[i].interval_index() == fills[i].bar - 1);
        near(traded[i].resolved_price, at(fills[i].offset));
    }
    std::vector<std::string> refused;
    for (const auto& row : events<no::MatchRejectedEvent>(host)) {
        CHECK(row.reason == no::MatchRejectReason::RiskLimit);
        refused.push_back(row.request().label);
    }
    CHECK(refused == expected.refused);
    near(host.physical_position().signed_units, way * expected.left);
    CHECK(host.native_working_requests().empty());
}

}  // namespace

int main() {
    for (const auto& program : programs)
        for (const auto by : {By::DayLoss, By::OneFill, By::Drawdown})
            for (const double way : {1.0, -1.0}) {
                std::string name = program.name;
                name += by == By::DayLoss ? ", loss of the day"
                    : by == By::OneFill ? ", one fill a day" : ", drawdown of the run";
                name += way > 0 ? ", long" : ", short";
                test(name.c_str(), [&] { play(program, by, way); });
            }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

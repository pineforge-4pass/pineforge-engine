// SPDX-License-Identifier: Apache-2.0
// "A discrete point — the open of the bar or of a sub-bar, a distribution
// sample, an observed print — is folded before its callbacks run, so there the
// bar closes at the cursor. A fill inside a segment (a trigger crossed between
// two path points) comes before the walk reaches the segment's destination:
// on_native_applied and OrderFill read a bar that still ends at the segment's
// origin, without the fill price. It never runs ahead of the cursor."
// (native_host.hpp, current_partial_bar.)
// A program trades on what it reads there. Every row runs from both sides, and
// the notice of a fill and the calculation behind it read the same bar.
#include "native_current_fixture.hpp"
#include <pineforge/native_c_api.h>

#include <array>
#include <functional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

// Offsets from 100 on the side of the run, so a short run reads the same.
using Prices = std::array<double, 5>; // open, best, worst, close, volume
struct Seen {
    std::string fill;
    double price;
    Prices bar;
};

struct Program : Host {
    using Step = std::function<void(Program&)>;
    explicit Program(double way) : side(way) {
        calculation = [this](Host&) {
            if (calculations == 1 && orders) orders(*this);
            if (calculations == 2 && at_close) at_close(*this);
        };
    }
    double side;
    std::vector<Seen> heard, calculated; // in the notices, in the calculations behind them
    Step orders;       // in the closing calculation of bar 1
    Step between;      // behind the first smaller bar of bar 2
    Step at_close;     // in the closing calculation of bar 2
    Step at_every_fill; // in the notice and in the calculation behind it

    double at(double offset) const { return 100 + side * offset; }
    double off(double price) const { return std::round(side * (price - 100) * 1e6) / 1e6; }
    void trade(double units, const char* label, no::Trigger trigger = no::Market{}) {
        auto request = tx(side * units, label);
        request.trigger = trigger;
        put(*this, request);
    }
    void read(std::vector<Seen>& out, const no::ExecutionAppliedEvent& fill) {
        const bool own = fill.definition->origin == no::RequestOrigin::Host;
        const auto bar = current_partial_bar();
        REQUIRE(bar);
        const double one = off(bar->high), other = off(bar->low);
        out.push_back({own ? fill.request().label : "account", off(fill.resolved_price),
                       {off(bar->open), std::max(one, other), std::min(one, other),
                        off(bar->close), bar->volume}});
        if (at_every_fill) at_every_fill(*this);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(fill, context);
        read(heard, fill);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        if (reason == NativeCalculationReason::OrderFill) read(calculated, *cause);
        else Host::on_native_recalculate(bar, context, reason, cause);
    }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext& context) override {
        if (calculations == 1 && context.sub_index == 0 && between) between(*this);
    }
};

void same(const char* where, const std::vector<Seen>& got, const std::vector<Seen>& wanted) {
    bool ok = got.size() == wanted.size();
    for (std::size_t i = 0; ok && i < got.size(); ++i)
        ok = got[i].fill == wanted[i].fill && got[i].price == wanted[i].price
            && got[i].bar == wanted[i].bar;
    CHECK(ok);
    if (ok) return;
    for (const auto& row : got)
        std::printf(" %s of %s at %g: open %g, best %g, worst %g, close %g, volume %g\n", where,
                    row.fill.c_str(), row.price, row.bar[0], row.bar[1], row.bar[2], row.bar[3],
                    row.bar[4]);
}

void check(const Program& program, const std::vector<Seen>& wanted) {
    same("notice", program.heard, wanted);
    same("calculation", program.calculated, wanted);
}

NativeRunSpec settings() {
    auto setup = spec("bar-so-far");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.calculation = NativeCalculationTrigger::BarCloseAndFills;
    return setup;
}

// Bars 1 and 3 stand still. Bar 2 goes from 0 to -7, up to 8.5 and back to 0.
void play(Program& program, NativeRunSpec setup, const std::vector<Seen>& wanted,
          const std::vector<Prices>& smaller = {},
          IntrabarPath::SampleEligibility walk = IntrabarPath::SampleEligibility::ContinuousSegments) {
    const Prices still{0, 0, 0, 0, 1};
    const auto bar = [&](const Prices& row, int minute) {
        const double one = program.at(row[1]), other = program.at(row[2]);
        return Bar{program.at(row[0]), std::max(one, other), std::min(one, other),
                   program.at(row[3]), row[4], T + int64_t(minute) * 60000};
    };
    const int minutes = smaller.empty() ? 1 : int(smaller.size());
    if (!smaller.empty()) {
        setup.input_tf = setup.script_tf = std::to_string(minutes);
        IntrabarPath::lower_tf path;
        path.tf = "1";
        path.sample_eligibility = walk;
        for (int i = 0; i < 3 * minutes; ++i)
            path.bars.push_back(bar(i / minutes == 1 ? smaller[i % minutes] : still, i));
        setup.intrabar.value = path;
    }
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar chart[]{bar(still, 0), bar({0, 8.5, -7, 0, 40}, minutes), bar(still, 2 * minutes)};
    program.run(chart, 3);
    completed(program);
    check(program, wanted);
}

template<class Test> void both_sides(Test test) {
    for (const double side : {1., -1.}) test(side);
}

// Twice on the way up and once at its very end. Neither the first fill nor the
// corner itself moves the bar.
void fills_of_one_way() {
    both_sides([](double side) {
        Program program(side);
        program.orders = [](Program& p) {
            p.trade(1, "first", no::Stop{p.at(2)});
            p.trade(1, "second", no::Stop{p.at(5)});
            p.trade(-1, "corner", no::Limit{p.at(8.5)});
        };
        play(program, settings(), {{"first", 2, {0, 0, -7, -7, 0}},
                                   {"second", 5, {0, 0, -7, -7, 0}},
                                   {"corner", 8.5, {0, 0, -7, -7, 0}}});
    });
}

// The fill at 2 reaches the run's loss limit, and the account closes the rest there.
void close_of_a_limit() {
    both_sides([](double side) {
        Program program(side);
        program.orders = [](Program& p) {
            p.trade(-100, "entry");
            p.trade(1, "part", no::Stop{p.at(2)});
        };
        auto setup = settings();
        setup.risk.emplace().max_intraday_loss = NativeLossLimit{150, false};
        setup.risk->action = NativeRiskAction::FlattenAndBlock;
        play(program, setup, {{"entry", 0, {0, 0, 0, 0, 0}},
                              {"part", 2, {0, 0, -7, -7, 0}},
                              {"account", 2, {0, 0, -7, -7, 0}}});
        near(program.physical_position().signed_units, 0);
    });
}

// The smaller bars of bar 2.
const std::vector<Prices> inside{{0, 1, -1, .5, 10}, {.5, 8.5, .5, 6, 20}, {6, 6, -7, 0, 10}};

// A smaller bar counts with its volume once it has ended. Of the running one
// only the ways already walked count.
void smaller_bars() {
    both_sides([](double side) {
        Program program(side);
        program.orders = [](Program& p) {
            p.trade(1, "up", no::Stop{p.at(2)});
            p.trade(-1, "down", no::Stop{p.at(-3)});
        };
        play(program, settings(), {{"up", 2, {0, 1, -1, .5, 10}},
                                   {"down", -3, {0, 8.5, -1, 6, 30}}}, inside);
    });
}

// An opening is a price of its own, so the bar already holds it. Its smaller
// bar has no volume yet.
void opening_of_a_smaller_bar() {
    both_sides([](double side) {
        Program program(side);
        program.between = [](Program& p) { p.trade(1, "market"); };
        play(program, settings(), {{"market", 3, {0, 3, -1, 3, 10}}},
             {{0, 1, -1, .5, 10}, {3, 8.5, 3, 6, 20}, {6, 6, -7, 0, 10}});
    });
}

// So is every sample of a run that trades at samples alone.
void samples() {
    both_sides([](double side) {
        Program program(side);
        program.orders = [](Program& p) {
            p.trade(1, "up", no::Stop{p.at(2)});
            p.trade(-1, "down", no::Stop{p.at(-3)});
        };
        // "Each retained bar is walked through its own four turning points" (native-engine.md),
        // so the two stops are met at the high of the second smaller bar and at the low of
        // the last one.
        play(program, settings(), {{"up", 8.5, {0, 8.5, -1, 8.5, 10}},
                                   {"down", -7, {0, 8.5, -7, -7, 30}}},
             inside, IntrabarPath::SampleEligibility::DistributionSamples);
    });
}

// And so is every print of a stream, with its volume.
void prints() {
    both_sides([](double side) {
        Program program(side);
        REQUIRE(program.configure_native(settings()).status == NativeSetupStatus::Applied);
        const Bar warmup{100, 100, 100, 100, 1, T - 60000};
        REQUIRE(program.stream_begin(&warmup, 1, "1", "1"));
        int64_t now = T;
        uint64_t number = 0;
        const auto print = [&](double offset, double quantity) {
            REQUIRE(program.stream_push_tick({now++, ++number, program.at(offset), quantity}));
        };
        print(0, 2);
        program.trade(1, "stop", no::Stop{program.at(2)});
        print(3, 5);
        print(8.5, 1);
        REQUIRE(program.stream_end(false));
        CHECK(program.last_error().empty());
        check(program, {{"stop", 3, {0, 3, 0, 3, 7}}});
    });
}

// The marks of a lot held before the fill end at the fill as well.
void marks_of_an_older_lot() {
    both_sides([](double side) {
        Program program(side);
        std::vector<std::array<double, 2>> marks;
        const auto read = [&marks](Program& p) {
            const auto older = p.native_open_lots(p.at(0)).at(0);
            marks.push_back({older.favorable_excursion, older.adverse_excursion});
        };
        program.orders = [](Program& p) {
            p.trade(1, "older");
            p.trade(1, "newer", no::Stop{p.at(2)});
        };
        program.at_every_fill = program.at_close = read;
        play(program, settings(), {{"older", 0, {0, 0, 0, 0, 0}},
                                   {"newer", 2, {0, 0, -7, -7, 0}}});
        // Notice and calculation of both fills, then the close of the bar.
        REQUIRE(marks.size() == 5);
        for (int i : {0, 1}) { near(marks[i][0], 0); near(marks[i][1], 0); }
        for (int i : {2, 3}) { near(marks[i][0], 2); near(marks[i][1], 7); }
        near(marks[4][0], 8.5);
        near(marks[4][1], 7);
    });
}

// The C interface answers with the same bar.
struct Door {
    explicit Door(double way) : side(way) {}
    double side;
    pf_strategy_t host = nullptr;
    int closes = 0;
    std::vector<Prices> seen; // open, high, low, close, volume

    int read() {
        pf_bar_t bar{};
        const int answer = strategy_native_partial_bar_v1(host, &bar);
        if (answer == PF_NATIVE_OK) seen.push_back({bar.open, bar.high, bar.low, bar.close, bar.volume});
        return answer;
    }
    int calculate(std::uint32_t reason) {
        if (reason == PF_NATIVE_CALC_ORDER_FILL) return read();
        if (++closes != 1) return 0;
        pf_native_request_v1 request{};
        request.struct_size = sizeof(request);
        request.version = PF_NATIVE_API_VERSION;
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = side;
        request.trigger = PF_NATIVE_TRIGGER_STOP;
        request.p1 = 100 + 2 * side;
        return strategy_native_submit_v1(host, &request, nullptr, nullptr);
    }
};

void c_interface() {
    both_sides([](double side) {
        Door door(side);
        pf_native_callbacks_v1 table{};
        table.struct_size = sizeof(table);
        table.version = PF_NATIVE_API_VERSION;
        table.user = &door;
        table.on_bar = [](void*, const pf_bar_t*, const pf_native_decision_v1*) { return 0; };
        table.on_applied = [](void* user, const pf_native_applied_v1*, const pf_native_decision_v1*) {
            return static_cast<Door*>(user)->read();
        };
        table.on_recalculate = [](void* user, const pf_bar_t*, const pf_native_decision_v1*,
                                  std::uint32_t reason, const pf_native_applied_v1*) {
            return static_cast<Door*>(user)->calculate(reason);
        };
        pf_native_run_spec_v1 setup{};
        setup.struct_size = sizeof(setup);
        setup.session_key = "bar-so-far";
        setup.run_number = 1;
        setup.input_tf = setup.script_tf = "1";
        setup.ticker = "BAR";
        setup.tickerid = "TEST:BAR";
        setup.type = "stock";
        setup.currency = "USD";
        setup.basecurrency = setup.description = setup.volumetype = setup.chart_timezone = "";
        setup.timezone = "UTC";
        setup.session = "24x7";
        setup.initial_capital = 10000;
        setup.point_value = setup.account_fx = 1;
        setup.price_tick = 0.01;
        setup.allowed_open_directions = 3;
        pf_native_run_spec_ext_v1 more{};
        more.struct_size = sizeof(more);
        more.version = PF_NATIVE_API_VERSION;
        more.present_mask = PF_NATIVE_SPEC_EXT_CALCULATION;
        more.calculation = PF_NATIVE_CALC_TRIGGER_BAR_CLOSE_AND_FILLS;
        more.max_recalculations_per_point = 4;

        door.host = strategy_native_host_create_v1(&table);
        REQUIRE(door.host);
        CHECK(strategy_configure_native_ext_v1(door.host, &setup, &more) == PF_NATIVE_OK);
        // The way of bar 2 is 0, -7, 8.5, 0 from either side.
        const double low = side > 0 ? 93 : 91.5, high = side > 0 ? 108.5 : 107;
        const pf_bar_t bars[]{{100, 100, 100, 100, 1, T}, {100, high, low, 100, 40, T + 60000},
                              {100, 100, 100, 100, 1, T + 120000}};
        CHECK(strategy_native_run_v1(door.host, bars, 3, nullptr) == PF_NATIVE_OK);
        const double corner = 100 - 7 * side;
        const Prices wanted{100, std::max(100., corner), std::min(100., corner), corner, 0};
        // Once in the notice and once in the calculation behind it.
        CHECK(door.seen == (std::vector<Prices>{wanted, wanted}));
        strategy_native_host_free(door.host);
    });
}

}  // namespace

int main() {
    test("the fills of one way", fills_of_one_way);
    test("the close of a limit on a way", close_of_a_limit);
    test("a fill in a smaller bar", smaller_bars);
    test("a fill at the opening of a smaller bar", opening_of_a_smaller_bar);
    test("a fill at a sample", samples);
    test("a fill at a print", prints);
    test("the marks of an older lot at a fill", marks_of_an_older_lot);
    test("the bar so far through the C interface", c_interface);
    std::printf("native bar so far: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}

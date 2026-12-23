// SPDX-License-Identifier: Apache-2.0
// What a trail does with a price between two ticks. "A print moves a trail's best price
// first and is then asked whether it meets the stop, each time as the grid counts it."
// "On the way of a bar a move in a trail's favour never ends the trail, with either
// rounding, neither when it starts on that way nor when another order trades there. The
// stop that a way leaves behind at its end is asked where the next one begins: at a corner
// at the corner's own price, behind a bar's close at the next opening, whose price moves the
// best price first." "A stop that `best_seed` or a replacement puts beyond the price is met
// at once, on any way." (docs/pages/native-engine.md)
//
// The tick is 1. A row counts from 100 as a long position sees it: 0.4 is 100.4 for a long
// position and 99.6 for a short one. The position is opened at 100. Version 1.16.0 trades
// at the same places and prices, but for the rows that say so.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

using Grid = NativePriceGrid;
using Rounding = NativeGridRounding;

// Where a bar trades: at its opening, on the way to its better price, on the way from there
// to the worse one, or on the way back to its close.
enum class On { Opening, Better, Worse, Close };
struct Trade { int place; double price; On on = On::Opening; }; // the number of the print, or of the bar
using Sold = std::optional<Trade>;
constexpr auto waits = std::nullopt;

struct Expected { Sold raw, near, side; }; // no grid, then levels and prints on it with HalfUp and Directional

struct Row {
    const char* name;
    std::optional<double> start;
    double ticks; // of the stop behind the best price
    std::vector<double> prints; // the first of them has the number 1, and the trail has seen 0 before
    Expected sold;
    std::optional<double> nearer = std::nullopt; // its ticks after the first of them, with its ride kept
    bool units = false; // the order names its units
};

const Row rows[] = {
    // With Directional 0.4 counts 1 for the best price, so the stop stands at 0, and 0 for
    // the stop. Elsewhere it counts once: 0.4 with the stop at -0.6, or 0 with it at -1.
    {"the print that moves the best price", {}, 1, {0.4, 3}, {waits, waits, Trade{1, 0}}},
    // The stop stands at 1 - 2. The first print counts 0 for it and the second one -1.
    {"a stop two ticks behind", {}, 2, {0.4, -0.1}, {waits, waits, Trade{2, -1}}},
    // The stop stands at 1 - 0.3, on the grid at 0. There 0.6 counts 1 with HalfUp and 0 with
    // Directional, and 0.4 counts 0.
    {"a stop less than a tick behind", {}, .3, {1, 0.6, 0.4}, {Trade{2, 0.6}, Trade{3, 0}, Trade{2, 0}}},
    // On a tick a print counts once under either word.
    {"prints on the tick", {}, 1, {1, 2}, {waits, waits, waits}},
    // The stop stands at 2 - 1. A print of 0.4 is behind it, and on the grid it counts 0.
    {"a print behind the stop", {}, 1, {2, 0.4}, {Trade{2, 0.4}, Trade{2, 0}, Trade{2, 0}}},
    // It starts at 2. Only with Directional 1.4 counts 2 for the start. The stop then stands
    // at 1, and 1.4 counts 1 for it. The others start at 3, with the stop at 2.
    {"the print that starts the trail", 2, 1, {1.4, 3}, {waits, waits, Trade{1, 1}}},
    // The print of 3 starts it, not a price on the way there. The stop stands at 3 - 1. On the
    // grid 2.4 counts 2 for it.
    {"a print beyond the start", 1.6, 1, {3, 2.4}, {waits, Trade{2, 2}, Trade{2, 2}}},
    // "A trail takes along exactly what `trail_state` tells at the call, whatever it closes."
    // Its best price stays 1.4, or 1 with HalfUp and 2 with Directional. The stop moves from two
    // ticks behind it to one: to 0.4, 0 or 1. With either word 1.2 counts 1 for it and 0.45 counts 0.
    {"a running trail brought nearer", {}, 2, {1.4, 1.2, 0.45, 0.3},
     {Trade{4, 0.3}, Trade{3, 0}, Trade{2, 1}}, 1},
    {"a running trail that names units brought nearer", {}, 2, {1.4, 1.2, 0.45, 0.3},
     {Trade{4, 0.3}, Trade{3, 0}, Trade{2, 1}}, 1, true},
};

// A bar goes from its open to the better price, then to the worse one and back to its close.
struct Path { double open, best, worst, close; };

// The trail is one tick behind. It is sent before the first bar of the row, or in the
// calculation where that bar turns back to its close.
struct Way {
    const char* name;
    bool at_the_turn;
    std::vector<Path> bars; // the first of them has the number 1
    Expected sold;
    std::optional<double> start = std::nullopt;
    std::optional<double> other = std::nullopt; // where a stop order adds a unit to the position
    bool answered = false; // the program hears of that and sends an order that never trades
    std::optional<double> seed = std::nullopt; // the best price that the trail brings along
};

// The way up ends at 3, and the way down comes to the stop at 3 - 1.
const Expected on_the_way_down{Trade{1, 2, On::Worse}, Trade{1, 2, On::Worse}, Trade{1, 2, On::Worse}};

const Way ways[] = {
    // With Directional the close of 1.4 puts the stop at 2 - 1 and counts 1 for it, but the way
    // only ends there. The next opening puts it at 4 - 1, and that bar comes down to it.
    {"the close moves it and the next bar opens beyond", true, {{0, 3, -1, 1.4}, {4, 4, 2, 2}},
     {Trade{2, 3, On::Worse}, Trade{2, 3, On::Worse}, Trade{2, 3, On::Worse}}},
    // This opening counts like the close before it. Elsewhere the stop stands at 0.4 or at 0.
    {"the close moves it and the next bar opens there", true, {{0, 3, -1, 1.4}, {1.4, 1.4, 1.4, 1.4}},
     {waits, waits, Trade{2, 1, On::Opening}}},
    // With Directional 0.4 counts 1 for the best price and 0 for the stop at 1 - 1. Elsewhere
    // the stop stands at -0.6 or at -1.
    {"an opening moves it", false, {{0, 0, 0, 0}, {0.4, 0.4, 0.4, 0.4}},
     {waits, waits, Trade{2, 0, On::Opening}}},
    // The best price is 3.4, 3 or 4. With Directional 3.4 counts 3 for the stop at 4 - 1, and the
    // way down begins there. The others are reached further down, at 2.4 and at 2.
    {"a corner moves it", false, {{0, 3.4, -1, 0}},
     {Trade{1, 2.4, On::Worse}, Trade{1, 2, On::Worse}, Trade{1, 3, On::Worse}}},
    // With Directional the price of 1.4 counts 2 for the best price and 1 for the stop at 2 - 1.
    // Version 1.16.0 sold there on the way up, right behind the other order's fill.
    {"another order trades on the way", false, {{0, 3, -1, 1}}, on_the_way_down, {}, 1.4},
    // The way halts there for the new order. Version 1.16.0 sold as in the row before.
    {"another order trades and the program answers", false, {{0, 3, -1, 1}}, on_the_way_down, {}, 1.4, true},
    // Only with Directional the close of 1.4 counts 2 and starts it. The stop stands at 1, and at
    // the next opening 1.4 counts 1 for it.
    {"a start on the way to the close", true, {{0, 3, -1, 1.4}, {1.4, 1.4, 1.4, 1.4}},
     {waits, waits, Trade{2, 1, On::Opening}}, 2},
    // The seed puts the stop at 6 - 1 as soon as the trail starts. No move of the price has brought
    // it there, and it is met at the start.
    {"a seed puts the stop beyond the start", false, {{0, 3, -1, 1}},
     {Trade{1, 2, On::Better}, Trade{1, 2, On::Better}, Trade{1, 2, On::Better}}, 2, {}, false, 6},
};

struct Program : Host {
    explicit Program(double way) : side(way) {}
    double side;
    std::function<void()> at_the_turn; // runs once, where a bar turns from its worse price

    double at(double distance) const { return 100 + side * distance; }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason, const no::ExecutionAppliedEvent*) override {
        const auto turn = side > 0 ? NativePathPhase::Low : NativePathPhase::High;
        if (reason == NativeCalculationReason::BarClose) on_native_bar(bar, context);
        else if (at_the_turn && calculations == 2 && context.coordinate.path_phase == turn)
            std::exchange(at_the_turn, {})();
    }
};

no::RequestHandle send_trail(Program& host, double ticks, std::optional<double> start,
                             std::optional<double> seed = std::nullopt, bool units = false) {
    auto close = units ? tx(-host.side, "trail") : reduce(1, "trail");
    no::Trail trail{0, std::nullopt, no::TrailTicks{ticks}};
    if (start) trail.arm_price = host.at(*start);
    if (seed) trail.best_seed = host.at(*seed);
    close.trigger = trail;
    return put(host, close);
}

NativeRunSpec setup(Grid grid, Rounding rounding) {
    auto run = spec("trail-between-ticks");
    run.price_tick = 1;
    run.price_grid = grid;
    run.grid_rounding = rounding;
    run.close_execution = NativeCloseExecution::NextEligiblePoint;
    return run;
}

Sold play(const Row& row, double side, Grid grid, Rounding rounding, bool own_minutes) {
    Program host(side);
    REQUIRE(host.configure_native(setup(grid, rounding)).status == NativeSetupStatus::Applied);
    const Bar before{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&before, 1, "1", "1"));

    no::RequestHandle trail;
    int pushed = 0;
    Sold sold;
    host.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == trail) sold = Trade{pushed - 1, side * (fill.resolved_price - 100)};
    };
    const auto print = [&](double distance) {
        const std::int64_t time = T + 60000 + pushed * (own_minutes ? 60000 : 1000);
        REQUIRE(host.stream_push_tick({time, std::uint64_t(pushed) + 1, host.at(distance), 1}));
        ++pushed;
    };

    put(host, tx(side, "position"));
    print(0);
    REQUIRE(host.physical_position().signed_units == side);
    trail = send_trail(host, row.ticks, row.start, std::nullopt, row.units);
    print(0);
    for (const double distance : row.prints) {
        print(distance);
        if (!row.nearer || pushed != 3) continue;
        const auto running = host.native_working_request(trail);
        REQUIRE(running);
        auto nearer = running->definition->request;
        std::get<no::Trail>(nearer.trigger).offset = *row.nearer; // the tick is 1
        no::ReplaceOptions options;
        options.retain_trigger_state = true;
        const auto moved = host.replace(trail, nearer, options);
        REQUIRE(moved.successor);
        trail = *moved.successor;
    }
    REQUIRE(host.stream_end(false));
    completed(host);
    near(host.physical_position().signed_units, sold ? 0 : side);
    return sold;
}

// Two trails, and a stop order sent between them. "In every round a program's orders go one at a
// time: of those that can trade there, the one that was sent first, whatever its kind, its side and
// the distance of its price." The print of 0.4 counts 1 for both best prices, which puts both stops
// at 1 - 1, and it counts 0 for the stops. The stop order stands on 1 and trades there.
void several_at_one_print(double side, bool own_minutes) {
    Program host(side);
    REQUIRE(host.configure_native(setup(Grid::QuantizeFillsAndTriggers, Rounding::Directional)).status
            == NativeSetupStatus::Applied);
    const Bar before{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&before, 1, "1", "1"));
    auto print = [&, pushed = 0](double distance) mutable {
        const std::int64_t time = T + 60000 + pushed * (own_minutes ? 60000 : 1000);
        REQUIRE(host.stream_push_tick({time, std::uint64_t(++pushed), host.at(distance), 1}));
    };

    put(host, tx(2 * side, "position"));
    print(0);
    const auto first = send_trail(host, 1, std::nullopt);
    auto stop = tx(side, "other");
    stop.trigger = no::Stop{host.at(0.4)};
    const auto other = put(host, stop);
    const auto last = send_trail(host, 1, std::nullopt);
    print(0); // both trails start here
    REQUIRE(host.physical_position().signed_units == 2 * side);
    print(0.4);
    REQUIRE(host.stream_end(false));
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    const std::pair<no::RequestHandle, double> sent[] = {{first, 0.}, {other, 1.}, {last, 0.}};
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(fills[i + 1].handle() == sent[i].first);
        near(side * (fills[i + 1].resolved_price - 100), sent[i].second);
    }
    near(host.physical_position().signed_units, side); // 2 - 1 + 1 - 1

    // The report of a stop that is met has the best price that it stands behind.
    int met = 0;
    for (const auto& row : events<no::ActivatedEvent>(host)) {
        if (row.kind != no::ActivationKind::TrailTrigger) continue;
        ++met;
        near(side * (std::get<no::TrailActive>(row.after).best_at_trigger - 100), 1);
    }
    CHECK(met == 2);
}

On part_of_bar(const no::ExecutionAppliedEvent& fill, double side) {
    switch (fill.cursor.point.path_phase) {
    case NativePathPhase::High: return side > 0 ? On::Better : On::Worse;
    case NativePathPhase::Low: return side > 0 ? On::Worse : On::Better;
    case NativePathPhase::Close: return On::Close;
    default: return On::Opening;
    }
}

Sold walk(const Way& way, double side, Grid grid, Rounding rounding) {
    Program host(side);
    no::RequestHandle trail, other;
    const auto send = [&] {
        trail = send_trail(host, 1, way.start, way.seed);
        if (!way.other) return;
        auto stop = tx(side, "other");
        stop.trigger = no::Stop{host.at(*way.other)};
        other = put(host, stop);
    };
    host.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        if (!way.answered || fill.handle() != other) return;
        auto idle = tx(side, "idle");
        idle.trigger = no::Limit{host.at(-50)};
        put(host, idle);
    };
    host.calculation = [&](Host&) {
        if (host.calculations == 1) put(host, tx(side, "position"));
        if (host.calculations == 2 && !way.at_the_turn) send();
    };
    auto run = setup(grid, rounding);
    run.path_order = side > 0 ? NativePathOrder::HighFirst : NativePathOrder::LowFirst;
    if (way.at_the_turn) {
        run.calculation = NativeCalculationTrigger::EveryModeledPoint;
        host.at_the_turn = send;
    }
    REQUIRE(host.configure_native(run).status == NativeSetupStatus::Applied);
    std::vector<Path> paths{{0, 0, 0, 0}, {0, 0, 0, 0}};
    paths.insert(paths.end(), way.bars.begin(), way.bars.end());
    std::vector<Bar> bars;
    for (const auto& path : paths) {
        const double best = host.at(path.best), worst = host.at(path.worst);
        bars.push_back({host.at(path.open), std::max(best, worst), std::min(best, worst), host.at(path.close),
                        1, T + std::int64_t(bars.size()) * 60000});
    }
    host.run(bars.data(), int(bars.size()));
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(!fills.empty());
    near(fills[0].resolved_price, 100);
    Sold sold;
    for (const auto& fill : fills)
        if (fill.handle() == trail)
            sold = Trade{fill.interval_index() - 1, side * (fill.resolved_price - 100), part_of_bar(fill, side)};
    near(host.physical_position().signed_units, side * (1 + (way.other ? 1 : 0) - (sold ? 1 : 0)));
    return sold;
}

template<class Play>
void check(const std::string& name, const Expected& expected, Play play) {
    const auto one = [&](const char* how, Grid grid, Rounding rounding, const Sold& wanted) {
        const std::string label = name + ", " + how;
        test(label.c_str(), [&] {
            const Sold sold = play(grid, rounding);
            REQUIRE(sold.has_value() == wanted.has_value());
            if (!sold) return;
            CHECK(sold->place == wanted->place);
            CHECK(sold->on == wanted->on);
            near(sold->price, wanted->price);
        });
    };
    one("no grid", Grid::None, Rounding::HalfUp, expected.raw);
    one("nearest tick", Grid::QuantizeFillsAndTriggers, Rounding::HalfUp, expected.near);
    one("directional", Grid::QuantizeFillsAndTriggers, Rounding::Directional, expected.side);
}

} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string held = side > 0 ? "long, " : "short, ";
        // A bar's first print and a later one.
        for (const bool own_minutes : {false, true}) {
            const std::string when = own_minutes ? ", each in its minute" : ", in one minute";
            for (const auto& row : rows)
                check(held + row.name + when, row.sold,
                      [&](Grid grid, Rounding rounding) { return play(row, side, grid, rounding, own_minutes); });
            const std::string several = held + "two trails and a stop order at one print" + when;
            test(several.c_str(), [&] { several_at_one_print(side, own_minutes); });
        }
        for (const auto& way : ways)
            check(held + way.name, way.sold,
                  [&](Grid grid, Rounding rounding) { return walk(way, side, grid, rounding); });
    }
    std::printf("test_native_trail_between_ticks: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

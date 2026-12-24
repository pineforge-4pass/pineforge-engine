// SPDX-License-Identifier: Apache-2.0
// Behind a bar on which nothing can trade, two prices say how far the next bars may go. While
// nobody calls, a bar that stays strictly between them is quiet as well: the driver walks none
// of its prices. A bar that comes to one of them is walked. Right behind a call no price is
// between them.
#include "native_terms_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <utility>
#include <vector>

namespace {
using namespace r4_test;
using Band = order_machine::Band;

// Behind the calculation of a bar: the two prices, how many prices the driver has kept by then
// without a walk, whether the program called, and whether a limit of the run keeps openings out.
struct Behind {
    Band band;
    std::uint64_t kept;
    bool called, blocked;
};

// A program says whether it called.
using Program = std::function<bool(Host&)>;

// It hears its inputs as well. Of such a run no bars go by together: each is asked for by itself,
// and behind each there are two prices.
struct Ordinary : Host {
    int inputs = 0; // an empty function could be taken for the engine's own
    void on_native_input(const Bar&, const NativeInputContext&) override { ++inputs; }
};

std::vector<Behind> play(const NativeRunSpec& s, const std::vector<Bar>& bars, const Program& program) {
    Ordinary host;
    std::vector<Behind> out;
    host.calculation = [&](Host& h) {
        const bool called = program(h);
        auto& driver = NativeExecutionConsumer::bound(h);
        out.push_back({driver.quiet_band(), driver.quiet_points(), called, h.native_risk_state().blocked});
    };
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    REQUIRE(out.size() == bars.size());
    return out;
}

NativeRunSpec settings() {
    auto s = spec("quiet-stretch");
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.path_order = NativePathOrder::HighFirst;
    return s;
}

// An account that has to cover this share of what it holds.
NativeRunSpec settings(double capital, double share) {
    auto s = settings();
    s.initial_capital = capital;
    s.quantity_grid = 1;
    auto& margin = s.margin.emplace();
    margin.initial_long = margin.initial_short = share;
    margin.maintenance_long = margin.maintenance_short = share;
    return s;
}

no::Request at(no::Request order, no::Trigger price) {
    order.trigger = std::move(price);
    return order;
}

// Units are bought or sold at 100 on the second bar, and `rest` is sent behind it. The third bar
// goes up to `high`. On the three bars behind that one nothing trades.
Band stands(const NativeRunSpec& s, double units, double high, const std::function<void(Host&)>& rest) {
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i)
        bars.push_back({100, i == 2 ? high : 100.0, 100, 100, 1, T + int64_t(i) * 60000});
    const auto seen = play(s, bars, [&](Host& h) {
        if (h.calculations == 1 && units) put(h, tx(units));
        if (h.calculations == 2 && rest) rest(h);
        return h.calculations < 3;
    });
    if (units) CHECK(!seen[0].band.holds(100, 100));
    if (rest) CHECK(!seen[1].band.holds(100, 100));
    CHECK(seen[5].kept - seen[2].kept == 12);
    const auto& band = seen[5].band;
    for (const int i : {3, 4})
        CHECK(seen[i].band.below == band.below && seen[i].band.above == band.above);
    return band;
}

void by_hand() {
    constexpr double widest = 1e100;
    const auto between = [](const Band& band, double below, double above) {
        if (band.below != below || band.above != above)
            std::printf(" between %.17g and %.17g\n", band.below, band.above);
        CHECK(band.below == below && band.above == above);
    };
    // Nothing is held and nothing waits.
    between(stands(settings(), 0, 100, {}), -widest, widest);
    // A purchase waits below the price and another one above it.
    between(stands(settings(), 0, 100, [](Host& h) {
        put(h, at(tx(1, "low"), no::Limit{80}));
        put(h, at(tx(1, "high"), no::Stop{130}));
    }), 80, 130);
    // A unit is held, with its stop ten behind it and its target ten ahead.
    for (const double way : {1.0, -1.0})
        between(stands(settings(), way, 100, [way](Host& h) {
            put(h, at(reduce(1, "stop"), no::Stop{100 - way * 10}));
            put(h, at(reduce(1, "target"), no::Limit{100 + way * 10}));
        }), 90, 110);
    // A trail starts at 101 and stops ten behind its best price. That is 105, and any higher
    // price moves the stop.
    between(stands(settings(), 1, 105, [](Host& h) {
        put(h, at(reduce(1, "trail"), no::Trail{10, 101}));
    }), 95, std::nextafter(105.0, 106.0));
    // 20 units with 1000 and a tenth to cover: at p there are 1000 + 20 (p - 100), and 2 p are
    // needed. Two more than that are there from 18 p = 1002 on.
    const auto bought = stands(settings(1000, .1), 20, 100, {});
    CHECK(std::abs(bought.below - 1002 / 18.0) < 1e-6 && bought.above == widest);
    // Sold, there are 1000 - 20 (p - 100), and two more than needed up to 22 p = 2998.
    const auto sold = stands(settings(1000, .1), -20, 100, {});
    CHECK(sold.below == -widest && std::abs(sold.above - 2998 / 22.0) < 1e-6);
}

// Ten units are bought at 100 on the second bar, with a capital of 1000. The next bars stand
// still at 97, 94 and 90. The run looks at what it has lost at each opening and each close.
void a_loss_limit() {
    constexpr double widest = 1e100;
    std::vector<Bar> bars;
    for (const double price : {100., 100., 97., 94., 90.})
        bars.push_back({price, price, price, price, 1, T + int64_t(bars.size()) * 60000});
    const auto held = [&](const std::function<void(NativeRiskLimits&)>& set) {
        auto s = settings();
        s.initial_capital = 1000;
        set(s.risk.emplace());
        const auto seen = play(s, bars, [](Host& h) {
            if (h.calculations == 1) put(h, tx(10));
            return h.calculations == 1;
        });
        CHECK(!seen[0].band.holds(100, 100));
        return seen;
    };
    // An edge may stand a tick of a cent farther in.
    const auto between = [](const Band& band, double below, double above) {
        const double in = band.below - below, out = above - band.above;
        const bool good = in >= 0 && in < .011 && out >= 0 && out < .011;
        if (!good) std::printf(" between %.17g and %.17g\n", band.below, band.above);
        CHECK(good);
    };
    // 100 from the highest equity. A new highest one leaves less of it, so half of what is left
    // goes to each way: at 100 there are 50, five prices. At 97 thirty are lost and 70 left:
    // 35 down, and 30 + 35 up. At 94 there are 40 left: 20 down, and 60 + 20 up. At 90 all is lost.
    const auto drawdown = held([](NativeRiskLimits& limits) { limits.max_drawdown = NativeLossLimit{100, false}; });
    between(drawdown[1].band, 95, 105);
    between(drawdown[2].band, 93.5, 103.5);
    between(drawdown[3].band, 92, 102);
    CHECK(!drawdown[3].blocked && drawdown[4].blocked);
    // Then the run is over for openings, and nothing is left to look at.
    between(drawdown[4].band, -widest, widest);
    // 50 from the first equity of the day: 95 in any case, and no edge above. At 94 it is lost.
    const auto day = held([](NativeRiskLimits& limits) { limits.max_intraday_loss = NativeLossLimit{50, false}; });
    between(day[1].band, 95, widest);
    between(day[2].band, 95, widest);
    CHECK(!day[2].blocked && day[3].blocked);
}

// A bar that goes beyond the two prices can leave a higher equity, and the limit counts from
// there. So the two prices from before it say nothing about the bar behind it.
//
// One unit is held from 100 and may lose 10. At 100 that leaves 95 and 105. The sixth bar closes
// at 108, so the limit is at 98 from there on. The seventh stays between 95 and 105, and it
// closes at 97.9, which is 10.1 below the highest.
void a_new_highest_equity() {
    Host host;
    std::vector<std::size_t> held;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        held.push_back(h.lots().size());
    };
    std::vector<Bar> bars(12, Bar{100, 100.1, 99.9, 100, 1, 0});
    bars[5] = {100, 108, 100, 108, 1, 0};
    bars[6] = {104, 104.5, 97.5, 97.9, 1, 0};
    for (std::size_t i = 0; i < bars.size(); ++i) bars[i].timestamp = T + int64_t(i) * 60000;
    auto s = settings();
    s.event_retention = NativeEventRetention::Window;
    auto& limits = s.risk.emplace();
    limits.max_drawdown = NativeLossLimit{10, false};
    limits.action = NativeRiskAction::FlattenAndBlock;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    // A close is looked at behind its calculation, so that one still has the unit.
    CHECK((held == std::vector<std::size_t>{0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0}));
    CHECK(host.native_risk_state().blocked);
    REQUIRE(host.rows().size() == 1);
    CHECK(host.rows()[0].exit_price == 97.9);
}

// While bars go by together nobody asks for each of them, and the same two prices hold. This
// program hears of its bars alone, and its run keeps every event. One unit is held from 100, with
// its stop at 90 and its target at 110. The eighth bar stays between them, the ninth comes to one.
void bars_that_go_by() {
    for (const double price : {90.0, 110.0}) {
        Host host;
        std::vector<std::size_t> held;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(1));
            if (h.calculations == 2) {
                put(h, at(reduce(1, "stop"), no::Stop{90}));
                put(h, at(reduce(1, "target"), no::Limit{110}));
            }
            held.push_back(h.lots().size());
        };
        std::vector<Bar> bars(12, Bar{100, 100, 100, 100, 1, 0});
        bars[7].low = 90.1;
        bars[7].high = 109.9;
        (price < 100 ? bars[8].low : bars[8].high) = price;
        for (std::size_t i = 0; i < bars.size(); ++i) bars[i].timestamp = T + int64_t(i) * 60000;
        REQUIRE(host.configure_native(settings()).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        CHECK((held == std::vector<std::size_t>{0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0}));
        REQUIRE(host.rows().size() == 1);
        CHECK(host.rows()[0].exit_price == price);
    }
}

// The same numbers on every machine.
struct Dice {
    std::uint64_t state;
    int operator()(int below) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<int>((state >> 33) % static_cast<unsigned>(below));
    }
};

// A bar opens where the last one closed, now and then away from it.
std::vector<Bar> walk(Dice& dice, int count) {
    std::vector<Bar> bars;
    int open = 1000; // tenths
    for (int i = 0; i < count; ++i) {
        if (!dice(20)) open += dice(41) - 20;
        const int close = open + dice(15) - 7;
        const int high = std::max(open, close) + dice(6), low = std::min(open, close) - dice(6);
        bars.push_back({open / 10.0, high / 10.0, low / 10.0, close / 10.0, 1, T + int64_t(i) * 60000});
        open = close;
    }
    return bars;
}

// Five smaller bars walk the way of each bar.
std::vector<Bar> fives(NativeRunSpec& s, std::vector<Bar> minutes) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < minutes.size(); ++i) {
        const auto& minute = minutes[i];
        if (i % 5 == 0) {
            bars.push_back(minute);
            continue;
        }
        auto& bar = bars.back();
        bar.high = std::max(bar.high, minute.high);
        bar.low = std::min(bar.low, minute.low);
        bar.close = minute.close;
    }
    s.input_tf = s.script_tf = "5";
    IntrabarPath::lower_tf path;
    path.bars = std::move(minutes);
    path.tf = "1";
    s.intrabar.value = std::move(path);
    return bars;
}

// Programs that call behind every tenth bar or so. They open at once or at a price, send a stop
// and a target or a trail for what they hold, or take back all that waits and close. Behind a
// quiet bar without a call the two prices tell what the driver does with the next one, and no
// limit of the run is reached on it. Where money can run out, or a limit can be reached, they
// may be too narrow, and nowhere else.
enum class Scarce { Nothing, Money, Losses };

void random_programs(Scarce scarce) {
    const bool money = scarce == Scarce::Money;
    long inside = 0, reached = 0, narrow = 0, blocked = 0;
    for (std::uint64_t seed = 1; seed <= 200; ++seed) {
        Dice dice{seed};
        auto s = settings();
        if (money) {
            const double capital = 500 + 100 * dice(10);
            s = settings(capital, (1 + dice(5)) / 10.0);
        }
        if (scarce == Scarce::Losses) {
            auto& limits = s.risk.emplace();
            const NativeLossLimit loss{double(3 + dice(10)), false};
            (dice(2) ? limits.max_drawdown : limits.max_intraday_loss) = loss;
            if (dice(2)) limits.action = NativeRiskAction::FlattenAndBlock;
        }
        const int parts = dice(2) ? 5 : 1;
        auto bars = walk(dice, 120 * parts);
        if (parts == 5) bars = fives(s, std::move(bars));
        const auto seen = play(s, bars, [&](Host& h) {
            if (dice(10)) return false;
            const double here = bars[std::size_t(h.calculations - 1)].close;
            const double held = h.physical_position().signed_units;
            const double way = held ? std::copysign(1.0, held) : dice(2) ? 1.0 : -1.0;
            const double units = money ? 1 + dice(10) : 1;
            const double near_by = (5 + dice(40)) / 10.0, farther = (5 + dice(60)) / 10.0;
            switch (dice(held ? 7 : 3)) {
            case 0: h.submit(tx(way * units)); break;
            case 1: h.submit(at(tx(way * units), no::Limit{here - way * near_by})); break;
            case 2: h.submit(at(tx(way * units), no::Stop{here + way * near_by})); break;
            case 3:
                h.cancel_all();
                h.submit(flat());
                break;
            case 4: h.submit(at(reduce(units), no::Trail{near_by, here + way * dice(20) / 10.0})); break;
            default:
                h.submit(at(reduce(units), no::Stop{here - way * near_by}));
                h.submit(at(reduce(units), no::Limit{here + way * farther}));
            }
            return true;
        });
        blocked += seen.back().blocked;
        const std::uint64_t all = 4 * std::uint64_t(parts);
        for (std::size_t i = 2; i < bars.size(); ++i) {
            const auto& last = seen[i - 1];
            if (last.called || last.kept - seen[i - 2].kept != all) continue;
            const bool holds = last.band.holds(bars[i].low, bars[i].high);
            const bool quiet = seen[i].kept - last.kept == all && seen[i].blocked == last.blocked;
            inside += holds;
            reached += !holds && !quiet;
            narrow += !holds && quiet;
            if (!holds || quiet) continue;
            std::printf(" seed %d bar %d from %.17g to %.17g, between %.17g and %.17g\n", int(seed), int(i),
                        bars[i].low, bars[i].high, last.band.below, last.band.above);
            CHECK(quiet);
        }
    }
    std::printf("%s: %ld bars between the two prices, %ld that reach one, %ld quiet all the same, "
                "%ld programs stopped\n", scenario, inside, reached, narrow, blocked);
    CHECK(inside > 1000 && reached > 100);
    CHECK(scarce != Scarce::Nothing || narrow == 0);
    CHECK((scarce == Scarce::Losses) == (blocked > 20));
}
} // namespace

int main() {
    test("worked out by hand", by_hand);
    test("a limit of the run", a_loss_limit);
    test("a new highest equity", a_new_highest_equity);
    test("bars that go by together", bars_that_go_by);
    test("random programs", [] { random_programs(Scarce::Nothing); });
    test("random programs with little money", [] { random_programs(Scarce::Money); });
    test("random programs with limits", [] { random_programs(Scarce::Losses); });
    return failures ? 1 : 0;
}

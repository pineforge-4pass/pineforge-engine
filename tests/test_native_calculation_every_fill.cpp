// SPDX-License-Identifier: Apache-2.0
// What a run calculates on beside a bar's close, event by event: behind each
// fill, right after its notice, where the bar closes and behind the closing
// calculation, too; once at each stop of the way that had fills; at each point
// of the way, the one where it ends included; and these joined.
// The lists of the words BarCloseAndFills and EveryModeledPoint are what version
// 1.16.0 printed for these bars and orders. A row whose list has another source
// names it. Every row runs as a long and as its mirror image.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

using Trigger = NativeCalculationTrigger;
using Reason = NativeCalculationReason;
using Heard = std::vector<std::string>;

std::string text(double value) {
    char out[32];
    std::snprintf(out, sizeof out, "%g", value + 0.0);
    return out;
}

// Every price is a distance from 100, on the side to which the program trades.
struct Program final : Host {
    double side = 1;
    Heard heard;
    std::vector<no::ExecutionAppliedEvent> fills;
    std::function<void(Program&)> at_open;                        // the hook at a bar's opening
    std::function<void(Program&, int)> at_close;                  // the number of the bar
    std::function<void(Program&, const std::string&)> after_fill; // the order that has traded
    std::function<void(Program&, double)> at_point;               // the price of the point
    std::function<void(Program&, int)> after_smaller;             // the number of the smaller bar
    int closes = 0, smaller_bars = 0;
    bool call_heard = false;

    double price(double far) const { return 100 + side * far; }
    double distance(double at) const { return side * (at - 100); }
    double held() const { return side * physical_position().signed_units; }

    no::RequestHandle buy(const char* label, no::Trigger trigger = no::Market{}, double units = 1) {
        auto request = r4_test::tx(side * units, label);
        request.trigger = std::move(trigger);
        return r4_test::put(*this, request);
    }
    no::RequestHandle leave(const char* label, no::Trigger trigger = no::Market{}) {
        auto request = r4_test::flat(label);
        request.trigger = std::move(trigger);
        return r4_test::put(*this, request);
    }

    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext& at) override {
        Host::on_native_applied(fill, at);
        heard.push_back("notice " + fill.request().label + " at " + text(distance(fill.resolved_price)));
        fills.push_back(fill);
    }
    void on_native_margin_call(const no::MarginCallEvent&) override { call_heard = true; }
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        enter();
        if (at_open) at_open(*this);
        --depth;
    }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext&) override {
        enter();
        heard.push_back("smaller bar");
        ++smaller_bars;
        if (after_smaller) after_smaller(*this, smaller_bars);
        --depth;
    }
    void on_native_recalculate(const Bar&, const NativeDecisionContext&, Reason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        enter();
        const auto point = current_execution_point();
        const double at = point ? distance(point->price) : std::numeric_limits<double>::quiet_NaN();
        const auto here = " at " + text(at) + ", " + text(held()) + " held";
        // Only a calculation for a fill has a cause: the fill that was told last.
        CHECK((reason == Reason::OrderFill) == (cause != nullptr));
        if (cause) {
            CHECK(!fills.empty() && cause->ordinal == fills.back().ordinal);
            CHECK(call_heard || cause->definition->origin != no::RequestOrigin::KernelLiquidation);
            heard.push_back("after " + cause->request().label + here);
            if (after_fill) after_fill(*this, cause->request().label);
        } else if (reason == Reason::BarClose) {
            heard.push_back("close" + here);
            ++closes;
            if (at_close) at_close(*this, closes);
        } else {
            CHECK(reason == Reason::Tick);
            heard.push_back("point" + here);
            if (at_point) at_point(*this, at);
        }
        --depth;
    }
};

struct Way { double open, best, worst, close; };
const Way still{0, 0, 0, 0};

Bar bar_of(const Program& host, const Way& way, int minute) {
    const double one = host.price(way.best), two = host.price(way.worst);
    return {host.price(way.open), std::max(one, two), std::min(one, two), host.price(way.close), 1,
            T + std::int64_t(minute) * 60000};
}

struct Print { int second; double distance; };

struct Row {
    const char* name;
    Trigger trigger;
    bool closing; // the run also trades behind a closing calculation
    std::vector<Way> ways;
    std::function<void(Program&)> set;
    Heard heard;
    std::vector<Way> smaller = {};  // of the one bar, a minute each
    std::vector<Print> prints = {}; // behind the bars, in seconds
    std::uint32_t most = 8;         // calculations at one point
    std::uint64_t dropped = 0;
    bool lets_go = false;           // of its events, and then quiet bars can go by together
};

void check_heard(const Program& host, const Heard& wanted) {
    CHECK(host.heard == wanted);
    if (host.heard == wanted) return;
    for (const auto& line : host.heard) std::printf("  heard  %s\n", line.c_str());
    for (const auto& line : wanted) std::printf("  wanted %s\n", line.c_str());
}

void drive(Program& host, NativeRunSpec setup, const Row& row) {
    setup.calculation = row.trigger;
    setup.max_recalculations_per_point = row.most;
    if (!row.closing) setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    if (row.lets_go) setup.event_retention = NativeEventRetention::Window;
    if (!row.smaller.empty()) {
        IntrabarPath::lower_tf path;
        path.tf = "1";
        for (std::size_t i = 0; i < row.smaller.size(); ++i)
            path.bars.push_back(bar_of(host, row.smaller[i], int(i)));
        setup.input_tf = setup.script_tf = std::to_string(row.smaller.size());
        setup.intrabar.value = path;
    }
    row.set(host);
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& way : row.ways) bars.push_back(bar_of(host, way, int(bars.size())));
    if (row.prints.empty()) {
        host.run(bars.data(), int(bars.size()));
        completed(host);
        return;
    }
    REQUIRE(host.stream_begin(bars.data(), int(bars.size()), setup.input_tf, setup.script_tf));
    std::uint64_t sequence = 0;
    for (const auto& print : row.prints) {
        const auto time = T + std::int64_t(bars.size()) * 60000 + std::int64_t(print.second) * 1000;
        REQUIRE(host.stream_push_tick(TradeTick{time, ++sequence, host.price(print.distance), 1}));
    }
    REQUIRE(host.stream_end(false));
    CHECK(host.last_error().empty());
}

void buys_one(Program& host) {
    host.at_close = [](Program& p, int bar) { if (bar == 1) p.buy("entry"); };
}
void buys_two(Program& host) {
    host.at_close = [](Program& p, int bar) {
        if (bar != 1) return;
        p.buy("one");
        p.buy("two");
    };
}
void buys_on_the_way(Program& host) {
    host.at_close = [](Program& p, int bar) {
        if (bar != 1) return;
        p.buy("one", no::Limit{p.price(-1)});
        p.buy("two", no::Limit{p.price(-2)});
        p.buy("three", no::Limit{p.price(-3)});
    };
}
// Sold at the turn, 3, and bought again at 1, where the bar closes.
void buys_where_the_bar_closes(Program& host) {
    buys_one(host);
    host.after_fill = [](Program& p, const std::string& label) {
        if (label == "entry") p.leave("target", no::Limit{p.price(3)});
        if (label == "target") p.buy("again", no::Limit{p.price(1)});
    };
}
// Sold at once by the calculation where the way ends, at 2.
void sells_where_the_way_ends(Program& host) {
    buys_one(host);
    host.at_point = [](Program& p, double at) { if (at == 2) apply(p, p.leave("exit")); };
}
// The entry's calculation sends the way out.
std::function<void(Program&)> with_exit(std::function<no::Trigger(const Program&)> trigger) {
    return [trigger](Program& host) {
        buys_one(host);
        host.after_fill = [trigger](Program& p, const std::string& label) {
            if (label == "entry") p.leave("exit", trigger(p));
        };
    };
}

std::vector<Row> after_fills() {
    std::vector<Row> all;
    const auto mode = Trigger::BarCloseAndFills;

    // Nothing stands behind the closing calculation but its own round.
    all.push_back({"behind the closing calculation", mode, true, {still, {0, 1, -2, -1}}, buys_one,
        {"close at 0, 0 held", "notice entry at 0", "after entry at 0, 1 held", "close at -1, 1 held"}});
    // The order sent there waits for the next opening. The limit 4 and the stop
    // -4 lie before that price, and an order trades at the opening it finds.
    // Source of the stop and of the market order: "a request born at a script
    // calculation waits for a later eligible matching point",
    // docs/pages/native-engine.md, "Close execution".
    const auto limit = [](const Program& p) -> no::Trigger { return no::Limit{p.price(4)}; };
    const auto stop = [](const Program& p) -> no::Trigger { return no::Stop{p.price(-4)}; };
    const auto market = [](const Program&) -> no::Trigger { return no::Market{}; };
    const Heard up{"close at 0, 0 held", "notice entry at 0", "after entry at 0, 1 held",
                   "notice exit at 5", "after exit at 5, 0 held", "close at 5.5, 0 held"};
    all.push_back({"a target sent there", mode, true, {still, {5, 6, 4.5, 5.5}}, with_exit(limit), up});
    all.push_back({"a market order sent there", mode, true, {still, {5, 6, 4.5, 5.5}}, with_exit(market), up});
    all.push_back({"a stop sent there", mode, true, {still, {-5, -4.5, -6, -5.5}}, with_exit(stop),
        {"close at 0, 0 held", "notice entry at 0", "after entry at 0, 1 held",
         "notice exit at -5", "after exit at -5, 0 held", "close at -5.5, 0 held"}});

    // 0, down to -2, up to 3 and back to 1, where the bar closes.
    all.push_back({"where the bar closes", mode, false, {still, {0, 3, -2, 1}}, buys_where_the_bar_closes,
        {"close at 0, 0 held", "notice entry at 0", "after entry at 0, 1 held", "notice target at 3",
         "after target at 3, 0 held", "notice again at 1", "after again at 1, 1 held", "close at 1, 1 held"}});

    all.push_back({"two orders at one opening", mode, false, {still, {0, 1, -2, -1}}, buys_two,
        {"close at 0, 0 held", "notice one at 0", "after one at 0, 1 held",
         "notice two at 0", "after two at 0, 2 held", "close at -1, 2 held"}});
    all.push_back({"three prices on one way", mode, false, {still, {0, 0.5, -4, -2}}, buys_on_the_way,
        {"close at 0, 0 held", "notice one at -1", "after one at -1, 1 held", "notice two at -2",
         "after two at -2, 2 held", "notice three at -3", "after three at -3, 3 held", "close at -2, 3 held"}});
    all.push_back({"two limits at one price of the way", mode, false, {still, {0, 0.5, -4, -2}},
        [](Program& host) {
            host.at_close = [](Program& p, int bar) {
                if (bar != 1) return;
                p.buy("one", no::Limit{p.price(-1)});
                p.buy("two", no::Limit{p.price(-1)});
            };
        },
        {"close at 0, 0 held", "notice one at -1", "after one at -1, 1 held",
         "notice two at -1", "after two at -1, 2 held", "close at -2, 2 held"}});
    // Each calculation buys one more at once until four are held. The second
    // order of the opening has its turn behind them: 4 + 1 = 5.
    all.push_back({"calculations that trade at once", mode, false, {still, {0, 1, -2, -1}},
        [](Program& host) {
            buys_two(host);
            host.after_fill = [](Program& p, const std::string&) { if (p.held() < 4) apply(p, p.buy("more")); };
        },
        {"close at 0, 0 held", "notice one at 0", "after one at 0, 1 held", "notice more at 0",
         "after more at 0, 2 held", "notice more at 0", "after more at 0, 3 held", "notice more at 0",
         "after more at 0, 4 held", "notice two at 0", "after two at 0, 5 held", "close at -1, 5 held"}});

    // The round behind the closing calculation is a point of its own. Source:
    // "bounded by max_recalculations_per_point (default 8) per matching point",
    // docs/pages/native-engine.md, "Chronology contract".
    all.push_back({"one calculation at most behind the closing one", mode, true, {still, {0, 1, -2, -1}}, buys_two,
        {"close at 0, 0 held", "notice one at 0", "after one at 0, 1 held", "notice two at 0",
         "close at -1, 2 held"}, {}, {}, 1, 1});

    // The second minute ends at 2 with the first print of the third. Its closing
    // calculation buys, and the calculation behind that fill belongs to it.
    // Source: "right after its on_native_applied", the same section.
    all.push_back({"behind the closing calculation of a minute of prints", mode, true, {still},
        [](Program& host) { host.at_close = [](Program& p, int bar) { if (bar == 2) p.buy("entry"); }; },
        {"close at 0, 0 held", "close at 2, 0 held", "notice entry at 2", "after entry at 2, 1 held"},
        {}, {{10, 0}, {20, 2}, {60, 3}}});
    return all;
}

// What a run at each point hears of a first bar that stands still.
Heard behind(Heard rest) {
    const Heard quiet{"point at 0, 0 held", "point at 0, 0 held", "point at 0, 0 held", "point at 0, 0 held",
                      "close at 0, 0 held"};
    rest.insert(rest.begin(), quiet.begin(), quiet.end());
    return rest;
}

// Three smaller bars: 0, -1, 2, 1, then 1, 0.5, 4, 3, then 3, 3.5, -2, 1.
const std::vector<Way> three{{0, 2, -1, 1}, {1, 4, 0.5, 3}, {3, 3.5, -2, 1}};

// Source of these lists: "EachStopWithFills: once at each stop of the way that
// had fills, for all of them together, those on the way to it included", "at the
// stop's price", native_run_spec.hpp. The quotes below are from the same comment.
std::vector<Row> at_stops() {
    std::vector<Row> all;
    const auto mode = Trigger::EachStopWithFills;

    all.push_back({"one for two orders at one opening", mode, false, {still, {0, 1, -2, -1}}, buys_two,
        {"close at 0, 0 held", "notice one at 0", "notice two at 0", "after two at 0, 2 held",
         "close at -1, 2 held"}});
    all.push_back({"one for three prices on one way", mode, false, {still, {0, 0.5, -4, -2}}, buys_on_the_way,
        {"close at 0, 0 held", "notice one at -1", "notice two at -2", "notice three at -3",
         "after three at -4, 3 held", "close at -2, 3 held"}});
    // "Where the bar closes, the closing calculation is the one for that stop, and
    // none follows it."
    all.push_back({"no other one where the bar closes", mode, false, {still, {0, 3, -2, 1}},
        buys_where_the_bar_closes,
        {"close at 0, 0 held", "notice entry at 0", "after entry at 0, 1 held", "notice target at 3",
         "after target at 3, 0 held", "notice again at 1", "close at 1, 1 held"}});
    all.push_back({"none behind the closing calculation", mode, true, {still, {0, 1, -2, -1}}, buys_one,
        {"close at 0, 0 held", "notice entry at 0", "close at -1, 1 held"}});
    // "What a calculation at a stop trades itself asks for no other one there."
    all.push_back({"none for what it trades itself", mode, false, {still, {0, 1, -2, -1}},
        [](Program& host) {
            buys_two(host);
            host.after_fill = [](Program& p, const std::string&) { apply(p, p.buy("more")); };
        },
        {"close at 0, 0 held", "notice one at 0", "notice two at 0", "after two at 0, 2 held",
         "notice more at 0", "close at -1, 3 held"}});
    // The hook at the opening buys at 0, and that belongs to the opening. The hook
    // behind the first smaller bar buys at 1, and that belongs to the next stop,
    // the second bar's opening: "What on_native_sub_bar trades belongs to the next
    // stop", docs/pages/native-engine.md, "Calculation timing". The last order
    // trades where the bar closes.
    all.push_back({"with smaller bars", mode, false, {{0, 4, -2, 1}},
        [](Program& host) {
            host.at_open = [](Program& p) { apply(p, p.buy("early")); };
            host.after_smaller = [](Program& p, int bar) { if (bar == 1) apply(p, p.buy("entry")); };
            host.after_fill = [](Program& p, const std::string& label) {
                if (label == "entry") p.leave("exit", no::Limit{p.price(2)});
                if (label == "exit") p.buy("again", no::Limit{p.price(0)});
                if (label == "again") p.leave("last", no::Limit{p.price(1)});
            };
        },
        {"notice early at 0", "after early at 0, 1 held", "smaller bar", "notice entry at 1",
         "after entry at 1, 2 held", "notice exit at 2", "after exit at 4, 0 held", "smaller bar",
         "notice again at 0", "after again at -2, 1 held", "notice last at 1", "smaller bar",
         "close at 1, 0 held"}, three});
    // Each print is a stop.
    all.push_back({"in a run of prints", mode, false, {still},
        [](Program& host) {
            buys_two(host);
            host.after_fill = [](Program& p, const std::string& label) {
                if (label == "two") p.leave("exit", no::Limit{p.price(4)});
            };
        },
        {"close at 0, 0 held", "notice one at 0", "notice two at 0", "after two at 0, 2 held",
         "notice exit at 4", "after exit at 4, 0 held", "close at 2, 0 held"},
        {}, {{0, 0}, {10, 1}, {20, 4}, {30, 2}, {60, 2}}});

    all.push_back({"behind each fill and at the stop", Trigger::EachFill | mode, false,
        {still, {0, 0.5, -4, -2}}, buys_on_the_way,
        {"close at 0, 0 held", "notice one at -1", "after one at -1, 1 held", "notice two at -2",
         "after two at -2, 2 held", "notice three at -3", "after three at -3, 3 held",
         "after three at -4, 3 held", "close at -2, 3 held"}});
    // "max_recalculations_per_point bounds the calculations of the fills." The two
    // behind the fills spend it, and the one for the stop is dropped.
    all.push_back({"the bound counts both", Trigger::EachFill | mode, false, {still, {0, 1, -2, -1}}, buys_two,
        {"close at 0, 0 held", "notice one at 0", "after one at 0, 1 held", "notice two at 0",
         "after two at 0, 2 held", "close at -1, 2 held"}, {}, {}, 2, 1});
    // "EachPoint: ... behind the calculations of its fills."
    all.push_back({"at the stop, then at the point", mode | Trigger::EachPoint, false,
        {still, {0, 4, -1, 1}}, buys_two,
        behind({"notice one at 0", "notice two at 0", "after two at 0, 2 held", "point at 0, 2 held",
                "point at -1, 2 held", "point at 4, 2 held", "point at 1, 2 held", "close at 1, 2 held"})});
    return all;
}

// Source of these lists: "EachPoint: once at each point of the way, the one where
// the bar ends included", native_run_spec.hpp. A fill has none of its own.
std::vector<Row> at_points() {
    std::vector<Row> all;
    const auto mode = Trigger::EachPoint;
    all.push_back({"at each point, two fills at an opening", mode, false, {still, {0, 4, -1, 1}}, buys_two,
        behind({"notice one at 0", "notice two at 0", "point at 0, 2 held", "point at -1, 2 held",
                "point at 4, 2 held", "point at 1, 2 held", "close at 1, 2 held"})});
    all.push_back({"at each point, a fill where the way ends", mode, false, {still, {0, 4, -1, 2}},
        sells_where_the_way_ends,
        behind({"notice entry at 0", "point at 0, 1 held", "point at -1, 1 held", "point at 4, 1 held",
                "point at 2, 1 held", "notice exit at 2", "close at 2, 0 held"})});
    return all;
}

// Source of these lists: "EachPointBeforeClose: the same, but at the price where the bar closes the
// closing calculation is the only one", native_run_spec.hpp. Red before: there was no such word.
std::vector<Row> before_the_close() {
    std::vector<Row> all;
    const auto mode = Trigger::EachPointBeforeClose;
    const auto nothing = [](Program&) {};
    all.push_back({"before the close, a bar without orders", mode, false, {{0, 4, -1, 1}}, nothing,
        {"point at 0, 0 held", "point at -1, 0 held", "point at 4, 0 held", "close at 1, 0 held"}});
    all.push_back({"before the close, three smaller bars", mode, false, {{0, 4, -2, 1}}, nothing,
        {"point at 0, 0 held", "point at -1, 0 held", "point at 2, 0 held", "point at 1, 0 held", "smaller bar",
         "point at 1, 0 held", "point at 0.5, 0 held", "point at 4, 0 held", "point at 3, 0 held", "smaller bar",
         "point at 3, 0 held", "point at 3.5, 0 held", "point at -2, 0 held", "smaller bar",
         "close at 1, 0 held"}, three});
    // The chart closes at 2, and the last smaller bar ends at 1.
    all.push_back({"before the close, a chart that closes elsewhere", mode, false, {{0, 4, -2, 2}}, nothing,
        {"point at 0, 0 held", "point at -1, 0 held", "point at 2, 0 held", "point at 1, 0 held", "smaller bar",
         "point at 1, 0 held", "point at 0.5, 0 held", "point at 4, 0 held", "point at 3, 0 held", "smaller bar",
         "point at 3, 0 held", "point at 3.5, 0 held", "point at -2, 0 held", "point at 1, 0 held", "smaller bar",
         "close at 2, 0 held"}, three});
    // No order waits on the way of these bars, but the calculations at its points do.
    all.push_back({"before the close, bars with a lot and no order", mode, false,
        {still, {0, 4, -1, 1}, {1, 5, 0, 2}, {2, 3, -3, 0}}, buys_one,
        {"point at 0, 0 held", "point at 0, 0 held", "point at 0, 0 held", "close at 0, 0 held",
         "notice entry at 0", "point at 0, 1 held", "point at -1, 1 held", "point at 4, 1 held", "close at 1, 1 held",
         "point at 1, 1 held", "point at 0, 1 held", "point at 5, 1 held", "close at 2, 1 held",
         "point at 2, 1 held", "point at 3, 1 held", "point at -3, 1 held", "close at 0, 1 held"},
        {}, {}, 8, 0, true});
    return all;
}

std::vector<Row> at_every_point() {
    std::vector<Row> all;
    const auto mode = Trigger::EveryModeledPoint;
    const auto nothing = [](Program&) {};

    all.push_back({"a bar without orders", mode, false, {{0, 4, -1, 1}}, nothing,
        {"point at 0, 0 held", "point at -1, 0 held", "point at 4, 0 held", "point at 1, 0 held",
         "close at 1, 0 held"}});
    // On the way from -1 to 4 the target trades at its own price. Version 1.16.0
    // took it one price later, at 4. Source: "A submitted order waits for its
    // first look: once at this price, then on the rest of the way",
    // docs/pages/native-engine.md, "Chronology contract".
    all.push_back({"a bar with a fill and its target", mode, false, {still, {0, 4, -1, 1}},
        with_exit([](const Program& p) -> no::Trigger { return no::Limit{p.price(3)}; }),
        behind({"notice entry at 0", "after entry at 0, 1 held", "point at 0, 1 held", "point at -1, 1 held",
                "notice exit at 3", "after exit at 3, 0 held", "point at 4, 0 held", "point at 1, 0 held",
                "close at 1, 0 held"})});
    all.push_back({"a bar with two fills at its opening", mode, false, {still, {0, 4, -1, 1}}, buys_two,
        behind({"notice one at 0", "after one at 0, 1 held", "notice two at 0", "after two at 0, 2 held",
                "point at 0, 2 held", "point at -1, 2 held", "point at 4, 2 held", "point at 1, 2 held",
                "close at 1, 2 held"})});
    all.push_back({"sold at once where the way ends", mode, false, {still, {0, 4, -1, 2}},
        sells_where_the_way_ends,
        behind({"notice entry at 0", "after entry at 0, 1 held", "point at 0, 1 held", "point at -1, 1 held",
                "point at 4, 1 held", "point at 2, 1 held", "notice exit at 2", "after exit at 2, 0 held",
                "close at 2, 0 held"})});

    all.push_back({"three smaller bars", mode, false, {{0, 4, -2, 1}}, nothing,
        {"point at 0, 0 held", "point at -1, 0 held", "point at 2, 0 held", "point at 1, 0 held", "smaller bar",
         "point at 1, 0 held", "point at 0.5, 0 held", "point at 4, 0 held", "point at 3, 0 held", "smaller bar",
         "point at 3, 0 held", "point at 3.5, 0 held", "point at -2, 0 held", "point at 1, 0 held", "smaller bar",
         "close at 1, 0 held"}, three});
    // The last way goes from -2 to 1 and ends at the target. At one point the
    // notice comes first, then its calculation, then the one of the point.
    // Source: the order of the steps, the same section.
    all.push_back({"a fill where the last smaller bar ends", mode, false, {{0, 4, -2, 1}},
        [](Program& host) {
            host.at_point = [](Program& p, double at) {
                if (at == 0) apply(p, p.buy("entry"));
                if (at == -2) p.leave("exit", no::Limit{p.price(1)});
            };
        },
        {"point at 0, 0 held", "notice entry at 0", "after entry at 0, 1 held", "point at -1, 1 held",
         "point at 2, 1 held", "point at 1, 1 held", "smaller bar",
         "point at 1, 1 held", "point at 0.5, 1 held", "point at 4, 1 held", "point at 3, 1 held", "smaller bar",
         "point at 3, 1 held", "point at 3.5, 1 held", "point at -2, 1 held", "notice exit at 1",
         "after exit at 1, 0 held", "point at 1, 0 held", "smaller bar", "close at 1, 0 held"}, three});

    // Four prints of one minute and the first one of the next. The print at 4
    // reaches the target exactly. Version 1.16.0 printed this list for a target
    // at 3, which that print jumps over.
    all.push_back({"a run of prints", mode, false, {still},
        with_exit([](const Program& p) -> no::Trigger { return no::Limit{p.price(4)}; }),
        behind({"notice entry at 0", "after entry at 0, 1 held", "point at 0, 1 held", "point at 1, 1 held",
                "notice exit at 4", "after exit at 4, 0 held", "point at 4, 0 held", "point at 2, 0 held",
                "close at 2, 0 held", "point at 2, 0 held"}),
        {}, {{0, 0}, {10, 1}, {20, 4}, {30, 2}, {60, 2}}});
    return all;
}

void check(const Row& row, double side) {
    Program host;
    host.side = side;
    drive(host, spec("calculation-every-fill"), row);
    check_heard(host, row.heard);
    // The run counts every calculation but the closing ones, and those it dropped.
    const auto counted = std::count_if(row.heard.begin(), row.heard.end(), [](const std::string& line) {
        return line.rfind("after ", 0) == 0 || line.rfind("point ", 0) == 0;
    });
    CHECK(host.native_recalculation_count() == std::uint64_t(counted));
    CHECK(host.native_recalculations_skipped() == row.dropped);
}

// The kernel's own order trades where the bar closes. Its fill is told and
// calculated on like any other: "right after its on_native_applied (for a margin
// call, after its on_native_margin_call as well)", docs/pages/native-engine.md,
// "Chronology contract".
void check_own_order(const Program& host, no::RequestOrigin origin, double at, double held) {
    const auto own = std::find_if(host.fills.begin(), host.fills.end(), [&](const auto& fill) {
        return fill.definition && fill.definition->origin == origin;
    });
    REQUIRE(own != host.fills.end());
    CHECK(own + 1 == host.fills.end());
    CHECK(own->cursor.point.interval_index == 1);
    const auto label = own->request().label;
    const auto notice = std::find(host.heard.begin(), host.heard.end(), "notice " + label + " at " + text(at));
    REQUIRE(notice != host.heard.end() && notice + 1 != host.heard.end());
    CHECK(notice[1] == "after " + label + " at " + text(at) + ", " + text(held) + " held");
}

// One unit bought at 0 has lost 6 where the bar closes, more than the 5 it may.
// The limits look at the open, at the closing calculation and behind a fill, so
// the low of the bar on the way there closes nothing.
void risk_limit(double side) {
    Program host;
    host.side = side;
    auto setup = spec("calculation-behind-a-limit");
    NativeRiskLimits limits;
    limits.max_drawdown = NativeLossLimit{5, false};
    limits.action = NativeRiskAction::FlattenAndBlock;
    setup.risk = limits;
    drive(host, setup, {"", Trigger::BarCloseAndFills, false, {still, {0, 1, -6, -6}}, buys_one, {}});
    check_own_order(host, no::RequestOrigin::KernelRisk, -6, 0);
}

// Twenty units need half their value. They are bought at 0, and the first
// shortage is at -1.
//   long, at 99:   980 are left and 20 x 99 / 2 = 990 needed.
//                  5 x 10 / 49.5 = 1.01, so one unit is sold.
//   short, at 101: 980 are left and 20 x 101 / 2 = 1010 needed.
//                  5 x 30 / 50.5 = 2.97, so two units are bought.
void margin_call(double side, Trigger mode, std::vector<Way> ways,
                 std::function<no::Trigger(const Program&)> entry) {
    Program host;
    host.side = side;
    auto setup = spec("calculation-behind-a-call");
    setup.initial_capital = 1000;
    setup.quantity_grid = 1;
    auto& margin = setup.margin.emplace();
    margin.initial_long = margin.initial_short = 0.5;
    margin.maintenance_long = margin.maintenance_short = 0.5;
    margin.margin_call_multiple = 5;
    drive(host, setup, {"", mode, false, std::move(ways),
        [entry](Program& p) {
            p.at_close = [entry](Program& h, int bar) { if (bar == 1) h.buy("entry", entry(h), 20); };
        }, {}});
    check_own_order(host, no::RequestOrigin::KernelLiquidation, -1, side > 0 ? 19 : 18);
}

// "A set has one number, whatever it was joined from. A number that is no set is
// refused", docs/pages/native-engine.md, "Calculation timing". The refusal says
// what to write.
static_assert((Trigger::EachFill | Trigger::EachPoint) == Trigger::EveryModeledPoint);
static_assert(Trigger::EachFill == Trigger::BarCloseAndFills);

void numbers() {
    auto setup = spec("calculation-numbers");
    setup.calculation = static_cast<Trigger>(1 | 8);
    Program joined;
    REQUIRE(joined.configure_native(setup).status == NativeSetupStatus::Applied);
    REQUIRE(joined.native_state().spec != nullptr);
    CHECK(joined.native_state().spec->calculation == Trigger::EveryModeledPoint);
    // expectation corrected: 16 -> 18 and 32, because 16 is a word now, EachPointBeforeClose
    // (native_run_spec.hpp).
    for (const std::uint32_t number : {3u, 6u, 7u, 10u, 18u, 32u}) {
        setup.calculation = static_cast<Trigger>(number);
        Program refused;
        const auto result = refused.configure_native(setup);
        CHECK(result.status == NativeSetupStatus::Failed);
        CHECK(result.validation.error == NativeRunSpecError::UnknownCalculationTrigger);
        CHECK(refused.last_error() == "native run spec rejected: calculation takes BarClose, EveryModeledPoint, "
                                      "or EachFill, EachStopWithFills, EachPoint and EachPointBeforeClose "
                                      "joined with |");
    }
}

} // namespace

int main() {
    auto all = after_fills();
    for (const auto& rows : {at_stops(), at_points(), before_the_close(), at_every_point()})
        all.insert(all.end(), rows.begin(), rows.end());
    for (double side : {1.0, -1.0}) {
        const std::string way = side > 0 ? "long, " : "short, ";
        for (const auto& row : all) test((way + row.name).c_str(), [&] { check(row, side); });
        test((way + "a reached limit where the bar closes").c_str(), [&] { risk_limit(side); });
        // Bought on the way from -3 to 1, and short of money where the bar closes.
        test((way + "a margin call where the bar closes").c_str(), [&] {
            margin_call(side, Trigger::BarCloseAndFills, {{-1, -1, -1, -1}, {-2, 1, -3, -1}},
                        [](const Program& p) -> no::Trigger { return no::Stop{p.price(0)}; });
        });
        // Bought at the opening, and short of money at the turn. The calculation
        // is the one for that stop, and its cause is the call's own fill.
        test((way + "a margin call at a turn").c_str(), [&] {
            margin_call(side, Trigger::EachStopWithFills, {still, {0, 2, -1, 1}},
                        [](const Program&) -> no::Trigger { return no::Market{}; });
        });
    }
    test("the numbers of the sets", numbers);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}

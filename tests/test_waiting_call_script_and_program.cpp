// SPDX-License-Identifier: Apache-2.0
// A program whose margin calls wait (`order_rules.account_closes_wait`) gets the calls of a script
// with the same settings, bars and orders: under the same names, in the same bars, at the same
// prices and for the same units of each lot.
//
// Half of a position's worth is required, and a call sells four times the whole steps that are
// missing (docs/order-machine.md, "The margin call"). 10,000 of money hold 100 units from 100 on.
// A stop on the way of the next bar adds 92 at 104, or for a short 90 at 96.
//
//   long:  at 99, the close of that bar     9,440 against 9,504    64 / 49.5 =  1.29...
//          at 95, the next opening          8,688 against 8,930   242 / 47.5 =  5.09...
//          at 83, on the way                6,672 against 6,972   300 / 41.5 =  7.22...
//          at 55, behind a sale of 12       3,172 against 3,520   348 / 27.5 = 12.65...
//   short: at 101, the close of that bar    9,450 against 9,595   145 / 50.5 =  2.87...
//          at 104, the next opening         8,904 against 9,464   560 / 52   = 10.76...
//          at 112, on the way               7,768 against 7,952   184 / 56   =  3.28...
//          at 122, behind a purchase of 12  6,660 against 7,198   538 / 61   =  8.81...
//
// The other rows count the same way. Red before the change: a program had no margin call at all
// with that word.
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_current_fixture.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using r4_test::Host;
using r4_test::near;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Call {
    int number, bar;
    double price, units;
};

struct Row {
    const char* name;
    double side; // 1 buys, -1 sells short
    double last; // the farthest price of the last bar
    std::vector<Call> calls;
    double step = 1, fee = 0; // the fee is one of each unit
    int slippage = 0;
    bool cancels = false;  // everything is cancelled at the close where the first call waits
    bool on_close = false; // orders trade behind the closing calculation, too
    bool rival = false;    // an order that closes twelve units is sent there, behind the cancel
};

struct Order {
    const char* id;
    double units, stop;
    std::uint64_t batch = 0; // that it names
};

// What both send at the end of a bar.
std::vector<Order> orders_at(const Row& row, int bar) {
    if (bar == 0) {
        if (row.side > 0) return {{"first", 100, none}, {"second", 92, 104}};
        return {{"first", -100, none}, {"second", -90, 96}};
    }
    if (bar == 1 && row.rival) return {{"rival", -12 * row.side, none}};
    if (bar == 3) return {{"part", -12 * row.side, none}};
    return {};
}

std::vector<Bar> bars(const Row& row) {
    const double buys[][4] = {{100, 100, 100, 100}, {100, 106, 98, 99}, {95, 97, 94, 96},
                              {96, 97, 83, 90}, {90, 91, row.last, 70}};
    const double sells[][4] = {{100, 100, 100, 100}, {100, 102, 94, 101}, {104, 105, 102, 103},
                               {103, 112, 102, 106}, {106, row.last, 105, 110}};
    std::vector<Bar> out;
    for (const auto& p : row.side > 0 ? buys : sells)
        out.push_back({p[0], p[1], p[2], p[3], 1, r4_test::T + 60000 * static_cast<std::int64_t>(out.size())});
    return out;
}

struct Script final : source::PineStrategyHost {
    explicit Script(const Row& row) : row(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.margin_long = config.margin_short = 50;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = row.fee;
        config.slippage = row.slippage;
        config.process_orders_on_close = row.on_close;
        configure_pine_strategy(config);
        set_syminfo_mintick(.01);
        set_syminfo_metadata("qty_step", row.step);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (row.cancels && bar == 1) strategy_cancel_all();
        for (const auto& order : orders_at(row, bar))
            strategy_order(order.id, order.units > 0, std::abs(order.units), none, order.stop);
    }

    const Row& row;
};

// The script's own settings. Only its margin is said in the words of a program.
NativeRunSpec settings(const Row& row, const Script& script) {
    const auto* own = script.native_state().spec;
    REQUIRE(own && own->order_rules.account_closes_wait);
    NativeRunSpec spec = *own;
    spec.identity = {"waiting-call", 1};
    spec.margin = NativeMarginModel{.5, .5, .5, .5, 4, false};
    spec.report_policy = NativeReportPolicy::HostRecorded;
    if (row.on_close) spec.close_execution = NativeCloseExecution::AfterCalculation;
    return spec;
}

// One lot of a fill. Only a stream names the order.
struct Fill {
    std::string order, lot;
    int bar;
    bool opens;
    double price, units;
};

std::vector<Fill> play(BacktestEngine& run, const std::vector<Bar>& bars) {
    REQUIRE(run.stream_begin(bars.data(), 1, "1", "1"));
    for (std::size_t i = 1; i < bars.size(); ++i) REQUIRE(run.stream_push_bar(bars[i]));
    REQUIRE(run.stream_end());
    REQUIRE(run.last_error().empty());
    std::vector<Fill> out;
    for (int i = 0; i < run.stream_order_actions_len(); ++i) {
        const auto a = run.stream_order_action_at(i);
        const auto lot = a.is_entry ? a.order_id
                                    : run.get_trade(static_cast<int>(a.closed_trade_index)).entry_id;
        out.push_back({a.order_id, lot, a.bar_index, a.is_entry, a.price, a.quantity});
    }
    return out;
}

void print(const char* who, const std::vector<Fill>& fills) {
    for (const auto& fill : fills)
        std::printf("  %s bar %d: %s %s %.12g of %s at %.12g\n", who, fill.bar, fill.order.c_str(),
                    fill.opens ? "opens" : "closes", fill.units, fill.lot.c_str(), fill.price);
}

// A call can take units of several lots.
std::vector<Call> calls(const std::vector<Fill>& fills) {
    const std::string name = "Margin call ";
    std::vector<Call> out;
    for (const auto& fill : fills) {
        if (fill.order.compare(0, name.size(), name) != 0) continue;
        const int number = std::stoi(fill.order.substr(name.size()));
        if (out.empty() || out.back().number != number) out.push_back({number, fill.bar, fill.price, 0});
        out.back().units += fill.units;
    }
    return out;
}

void expect(const std::vector<Call>& made, const std::vector<Call>& expected) {
    CHECK(made.size() == expected.size());
    for (std::size_t i = 0; i < made.size() && i < expected.size(); ++i) {
        CHECK(made[i].number == expected[i].number && made[i].bar == expected[i].bar);
        near(made[i].price, expected[i].price);
        near(made[i].units, expected[i].units);
    }
}

native_order::Request request(const Order& order) {
    auto out = r4_test::tx(order.units, order.id);
    if (!std::isnan(order.stop)) out.trigger = native_order::Stop{order.stop};
    out.batch = order.batch;
    return out;
}

// The program's orders at the end of a bar.
void send(Host& host, const Row& row) {
    const int bar = host.calculations - 1;
    if (row.cancels && bar == 1) host.cancel_all();
    for (const auto& order : orders_at(row, bar)) r4_test::put(host, request(order));
}

void compare(const Row& row) {
    const int failed = r4_test::failures;
    Script script(row);
    const auto expected = play(script, bars(row));

    Host program;
    program.calculation = [&row](Host& host) { send(host, row); };
    REQUIRE(program.configure_native(settings(row, script)).status == NativeSetupStatus::Applied);
    const auto got = play(program, bars(row));

    expect(calls(expected), row.calls);
    CHECK(got.size() == expected.size());
    for (std::size_t i = 0; i < got.size() && i < expected.size(); ++i) {
        CHECK(got[i].order == expected[i].order && got[i].lot == expected[i].lot);
        CHECK(got[i].bar == expected[i].bar && got[i].opens == expected[i].opens);
        near(got[i].price, expected[i].price);
        near(got[i].units, expected[i].units);
    }
    near(program.physical_position().signed_units, script.live_position_size());
    if (r4_test::failures == failed) return;
    print("script ", expected);
    print("program", got);
}

// A host is asked about such a call at its turn. This one takes a unit of money off the price of
// each sale and refuses the first.
struct Asked final : Host {
    mutable std::vector<std::string> questions;

    static bool of_account(const native_order::DefinitionRef& order) {
        return order->origin == native_order::RequestOrigin::KernelLiquidation;
    }
    native_order::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        const bool call = of_account(facts.definition);
        if (call) questions.push_back("price of " + facts.definition->request.label);
        return {facts.default_resolved_price - (call ? 1 : 0), std::nullopt,
                native_order::OpeningShape::Transact};
    }
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        if (!of_account(view.definition)) return NativePrecommitVerdict::Admit;
        questions.push_back(view.definition->request.label);
        return questions.size() > 2 ? NativePrecommitVerdict::Admit : NativePrecommitVerdict::Refuse;
    }
};

// The long of the first row, in a run that trades behind the closing calculation as well. The call
// at 99 is refused there, and nobody is asked again at that price. The next opening has one of its
// own: 8,672 against 9,120, 448 / 47.5 = 9.43... and four times that is 37 whole units. The price
// that the host names doesn't change them, or 38 would be sold (docs/pages/native-engine.md, "A
// margin call that waits").
void the_hosts_answers() {
    const Row row{"", 1, 55, {}};
    Asked program;
    program.calculation = [&row](Host& host) { send(host, row); };
    auto spec = r4_test::spec("waiting-call-asked");
    spec.quantity_grid = 1;
    spec.margin = NativeMarginModel{.5, .5, .5, .5, 4};
    spec.order_rules.account_closes_wait = true;
    REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
    auto first = bars(row);
    first.resize(3);
    expect(calls(play(program, first)), {{1, 2, 94, 37}});
    CHECK((program.questions == std::vector<std::string>{"price of Margin call 0", "Margin call 0",
                                                         "price of Margin call 1", "Margin call 1"}));
}

using Names = std::vector<std::string>;
using AtOpening = std::function<void(Host&, const native_order::RequestHandle& newest)>;

// A quarter of a position's worth opens it, and half of it has to be there while it is held.
NativeRunSpec waits(const char* key) {
    auto spec = r4_test::spec(key);
    spec.quantity_grid = 1;
    spec.margin = NativeMarginModel{.25, .25, .5, .5, 4};
    spec.order_rules.account_closes_wait = true;
    return spec;
}

// What trades in the last of these bars, in its turn.
Names last_bar(Host& program, const std::vector<Bar>& bars) {
    Names out;
    for (const auto& fill : play(program, bars))
        if (fill.bar + 1 == static_cast<int>(bars.size())) out.push_back(fill.order);
    return out;
}

// What trades where the third bar opens, in its turn. `sent` goes out at the close before it, behind
// a cancel that takes the first call along. The second call is made behind them.
// `act` is what the program does in its hook at that opening, ahead of the round.
Names turns(double open, const std::vector<Order>& sent, const AtOpening& act) {
    struct Program final : Host {
        std::function<void()> act;
        void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
            if (calculations == 2 && act) act();
        }
    } program;
    const Row row{"", 1, 55, {}, 1, 0, 0, true};
    native_order::RequestHandle newest;
    program.calculation = [&](Host& host) {
        send(host, row);
        if (host.calculations != 2) return;
        for (const auto& order : sent) newest = r4_test::put(host, request(order));
    };
    if (act) program.act = [&] { act(program, newest); };
    auto spec = waits("waiting-call-turn");
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
    auto first = bars(row);
    first.resize(3);
    first[2].open = first[2].high = first[2].low = first[2].close = open;
    return last_bar(program, first);
}

// "The call has its turn behind all orders that wait when the money runs short, and ahead of those
// that are sent later. So an order far from the price changes nothing for it. If the newest of them
// names its batch (`Request::batch`), the call is one of that batch and goes among its orders as one
// more of them, a buy before a sell." (docs/pages/native-engine.md, "A margin call that waits").
void behind_the_orders_that_wait() {
    const auto later = [](Host& host, const auto&) { r4_test::put(host, r4_test::tx(-12, "later")); };
    CHECK((turns(95, {}, later) == Names{"Margin call 1", "later"}));

    // The stop is met at 95, too. Red before the change: the call went ahead of the newest order, so
    // the far one, which nobody meets, said who is first.
    CHECK((turns(95, {{"stop", -12, 96}}, {}) == Names{"stop", "Margin call 1"}));
    CHECK((turns(95, {{"stop", -12, 96}, {"far", -12, 50}}, {}) == Names{"stop", "Margin call 1"}));
    // In one batch an order at market goes before a stop.
    CHECK((turns(95, {{"stop", -12, 96, 1}}, {}) == Names{"Margin call 1", "stop"}));

    // Without the newest order the call keeps its place. With a new price that order was sent later.
    const std::vector<Order> two{{"older", -12, none}, {"newest", -12, 90}};
    const auto withdraw = [](Host& host, const auto& newest) { host.cancel(newest); };
    CHECK((turns(95, two, withdraw) == Names{"older", "Margin call 1"}));
    const auto move = [](Host& host, const auto& newest) { host.replace(newest, request({"newest", -12, 96})); };
    CHECK((turns(95, two, move) == Names{"older", "Margin call 1", "newest"}));

    CHECK((turns(100, {{"rise", 1, 100}}, {}) == Names{"rise", "Margin call 1"}));
}

// An order at market that is sent on the bar's way trades behind the closing calculation. The money
// runs short at that close, and the order was sent before, so it goes first there. What the
// calculation sends comes behind both. Red before the change: the call went ahead of the others.
void among_the_orders_on_the_close() {
    const Row row{"", 1, 55, {}};
    Host program;
    program.notification = [](Host& host, const auto& fill) {
        if (fill.request().label == "second") r4_test::put(host, r4_test::tx(-12, "older"));
    };
    program.calculation = [&row](Host& host) {
        send(host, row);
        if (host.calculations == 2) r4_test::put(host, r4_test::tx(-12, "later"));
    };
    REQUIRE(program.configure_native(waits("waiting-call-on-the-close")).status == NativeSetupStatus::Applied);
    auto first = bars(row);
    first.resize(2);
    CHECK((last_bar(program, first) == Names{"second", "older", "Margin call 0", "later"}));
}

// Two still bars at 100, and one that opens at this price. 240 units that trade on the second close need
// 12,000 and have 10,000. The 2,000 are worth 40 units, and the call takes four times as many.
std::vector<Bar> then_opens(double price) {
    std::vector<Bar> out;
    for (const double at : {100., 100., price})
        out.push_back({at, at, at, at, 1, r4_test::T + 60000 * static_cast<std::int64_t>(out.size())});
    return out;
}

// The program hears of a fill before the account looks behind it, and has one more hook at that price
// behind the look. The next opening trades what the two have sent by the time at which it was sent, and
// the call between them. Red before the change: the order of the last hook got the number of the call. So
// the two were one batch, and there a buy goes before a sell, also before the account's.
void between_two_orders_at_one_price() {
    struct Program final : Host {
        double units = 0; // of the order that comes last
        void on_native_print_end(const NativeDecisionContext&) override {
            if (units != 0) r4_test::put(*this, r4_test::tx(std::exchange(units, 0), "later"));
        }
    };
    for (const double side : {1., -1.})
        for (const double units : {1., -1.}) {
            Program program;
            program.units = units;
            program.calculation = [side](Host& host) {
                if (host.calculations == 2) r4_test::put(host, r4_test::tx(240 * side, "first"));
            };
            program.notification = [side](Host& host, const auto& fill) {
                if (fill.request().label == "first") r4_test::put(host, request({"older", side, 100 + side}));
            };
            REQUIRE(program.configure_native(waits("waiting-call-between")).status == NativeSetupStatus::Applied);
            CHECK((last_bar(program, then_opens(100 + side)) == Names{"older", "Margin call 0", "later"}));
        }
}

// A child has been sent before such a call, too, while its entry still waits. Red before the change: it was
// sent right behind that entry, and the call got the very number that it has.
void behind_a_child_whose_entry_waits() {
    Host program;
    program.calculation = [](Host& host) {
        if (host.calculations != 2) return;
        r4_test::put(host, r4_test::tx(240, "first"));
        const auto entry = r4_test::put(host, request({"entry", 1, 101}));
        auto child = r4_test::reduce(1, "child");
        child.owner = native_order::WaitForApplied{entry};
        r4_test::put(host, child);
    };
    REQUIRE(program.configure_native(waits("waiting-call-child")).status == NativeSetupStatus::Applied);
    CHECK((last_bar(program, then_opens(101)) == Names{"entry", "child", "Margin call 0"}));
}

// So does a child of the very order within whose fill the money runs short. 204 units at 100 need 10,200 and
// have 10,000. The 200 are worth four units, and the call takes four times as many. Before the next look "cut"
// brings the money back, but "recovery alone leaves a waiting call intact" (docs/order-machine.md, rule 21).
// The bar behind it opens at the child's stop. Red before the change: the call went first there, because its
// entry had left the queue already, and the child hadn't come there yet.
void behind_a_child_of_the_order_that_trades() {
    Host program;
    program.calculation = [](Host& host) {
        if (host.calculations != 2) return;
        const auto entry = r4_test::put(host, r4_test::tx(204, "first"));
        r4_test::put(host, r4_test::tx(-100, "cut"));
        auto child = r4_test::reduce(40, "child");
        child.owner = native_order::WaitForApplied{entry};
        child.trigger = native_order::Stop{99};
        r4_test::put(host, child);
    };
    auto spec = waits("waiting-call-own-child");
    spec.order_rules.looks_after_each_lot = true;
    REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK((last_bar(program, then_opens(99)) == Names{"child", "Margin call 0"}));
}

// With `priced_orders_on_close` an order at a price trades behind the closing calculation, too. Of
// the two that this calculation sends the limit is met there. The call of the look behind them
// stands beside the second one, a stop far away, so the limit goes first.
void behind_a_limit_on_the_close() {
    const Row row{"", 1, 55, {}, 1, 0, 0, true};
    for (const bool priced : {false, true}) {
        Host program;
        program.calculation = [&row](Host& host) {
            send(host, row);
            if (host.calculations != 2) return;
            auto limit = r4_test::tx(-12, "limit");
            limit.trigger = native_order::Limit{98};
            r4_test::put(host, limit);
            r4_test::put(host, request({"far", -12, 50}));
        };
        auto spec = waits("waiting-call-behind-a-limit");
        spec.order_rules.priced_orders_on_close = priced;
        REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
        auto first = bars(row);
        first.resize(2);
        const auto names = last_bar(program, first);
        CHECK(names == (priced ? Names{"second", "limit", "Margin call 1"} : Names{"second", "Margin call 1"}));
    }
}

// Both of these programs end their second bar with the same orders. Each has cancelled its newest
// one there, but only one of them ahead of the look that makes the call. Then the newest one that
// waits names its batch, so the call is one of that batch, and a buy goes before a sell. Behind the
// other one, which names none, the call is a batch of its own. The next opening shows it.
// What makes two runs go on differently is in the digest of their last point. Red before the
// change: both had one digest.
void its_turn_is_in_the_digest() {
    struct Program final : Host {
        bool behind_the_look = false, filled = false;
        native_order::RequestHandle newest;

        void on_native_print_end(const NativeDecisionContext&) override {
            if (behind_the_look && std::exchange(filled, false)) cancel(newest);
        }
    };
    const Row row{"", -1, 122, {}};
    // 9,450 of money at 101 against 9,595 for 190 units: 145 / 50.5 = 2.87... and four times that is 11
    // whole units ("the shortage times `margin_call_multiple`, cut to whole steps",
    // docs/pages/native-engine.md). "more" sells as many behind that call, and the same is missing again.
    const auto end = [&row](Program& program, bool behind, const std::vector<Bar>& some) {
        program.behind_the_look = behind;
        program.calculation = [&](Host& host) {
            send(host, row);
            if (host.calculations != 2) return;
            r4_test::put(host, request({"older", -12, 98, 1}));
            program.newest = r4_test::put(host, request({"newest", -12, 50}));
            r4_test::put(host, request({"more", -11, none}));
        };
        program.notification = [&program](Host& host, const auto& fill) {
            if (fill.request().label != "more") return;
            program.filled = true;
            if (!program.behind_the_look) host.cancel(program.newest);
        };
        auto spec = waits("waiting-call-digest");
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
        return last_bar(program, some);
    };
    auto some = bars(row);
    some.resize(3);
    some[2].open = some[2].high = some[2].low = some[2].close = 97;
    Program behind, ahead;
    CHECK((end(behind, true, some) == Names{"older", "Margin call 1"}));
    CHECK((end(ahead, false, some) == Names{"Margin call 1", "older"}));

    some.resize(2);
    Program first, second;
    CHECK((end(first, true, some) == Names{"second", "Margin call 0", "more"}));
    CHECK((end(second, false, some) == Names{"second", "Margin call 0", "more"}));
    CHECK(first.broker_state_hash() != second.broker_state_hash());
}

// The third order of a day stops the run until the next one, and until then no call is made. But "every
// look at which money is missing, or at which a call found after a lot still waits, takes the next
// number, made or not" (docs/order-machine.md, rule 21). Recorded on TradingView, the prices here are
// our own.
//
// 550 of money hold eleven units at 100. "part" sells six at 80 and takes "one" first. Behind that lot
// the ten that are left need 400 and have 350, so a call is found. Behind the whole order it is five,
// 200 and 330: nothing is missing at the look that closes them for the limit, and the call there has
// the number 0. "late" buys ten at 70, which need 350 and have 330: the numbers 1 at that low, 2 at the
// close of 71 (355 against 340) and 3 behind the calculation. The next day opens at 70, and its call
// sells one whole unit for the 20 / 35 of one that are missing.
// Red before the change: that call had the number 0, for the script and for the program.
void numbers_beside_a_limit() {
    struct Limited final : source::PineStrategyHost {
        Limited() {
            source::PineStrategyConfig config;
            config.initial_capital = 550;
            config.margin_long = config.margin_short = 50;
            configure_pine_strategy(config);
            set_syminfo_mintick(1);
            set_syminfo_metadata("qty_step", 1);
            set_syminfo_session("24x7");
            set_syminfo_timezone("UTC");
            set_chart_timezone("UTC");
            set_pine_risk_max_intraday_filled_orders(3);
        }
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() == 0) {
                strategy_order("one", true, 1);
                strategy_order("ten", true, 10);
                strategy_order("late", true, 10, 70);
            }
            if (pine_bar_index() == 1) strategy_order("part", false, 6);
        }
    } script;
    const double prices[][4] = {{100, 100, 100, 100}, {100, 100, 100, 100}, {80, 80, 80, 80},
                                {80, 82, 70, 71}, {70, 70, 70, 70}};
    std::vector<Bar> some; // minutes without a gap, and the last one opens the next day
    for (const auto& p : prices)
        some.push_back({p[0], p[1], p[2], p[3], 1,
                        r4_test::T + 86'400'000 + 60000 * (static_cast<std::int64_t>(some.size()) - 4)});
    expect(calls(play(script, some)), {{4, 4, 70, 1}});

    const auto* own = script.native_state().spec;
    REQUIRE(own && own->order_rules.account_closes_wait && own->order_rules.risk_limits_stop_calls);
    NativeRunSpec spec = *own;
    spec.identity = {"waiting-call-beside-a-limit", 1};
    spec.margin = NativeMarginModel{.5, .5, .5, .5, 4, false};
    spec.report_policy = NativeReportPolicy::HostRecorded;
    auto& risk = spec.risk.emplace();
    risk.max_fills_per_day = 3;
    risk.action = NativeRiskAction::FlattenAndBlock;
    Host program;
    program.calculation = [](Host& host) {
        if (host.calculations == 1) {
            r4_test::put(host, r4_test::tx(1, "one"));
            r4_test::put(host, r4_test::tx(10, "ten"));
            auto late = r4_test::tx(10, "late");
            late.trigger = native_order::Limit{70};
            r4_test::put(host, late);
        }
        if (host.calculations == 2) r4_test::put(host, r4_test::tx(-6, "part"));
    };
    REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
    expect(calls(play(program, some)), {{4, 4, 70, 1}});
}
} // namespace

int main() {
    const std::vector<Row> rows{
        {"long", 1, 55, {{0, 1, 99, 4}, {1, 2, 95, 20}, {2, 3, 83, 28}, {3, 4, 55, 48}}},
        {"short", -1, 122, {{0, 1, 101, 8}, {1, 2, 104, 40}, {2, 3, 112, 12}, {3, 4, 122, 32}}},
        {"long, with a fee and slippage", 1, 55,
         {{0, 1, 98.99, 4}, {1, 2, 94.99, 20}, {2, 3, 82.99, 28}, {3, 4, 54.99, 52}}, 1, .1, 1},
        {"short, with a fee and slippage", -1, 146,
         {{0, 1, 101.01, 12}, {1, 2, 104.01, 24}, {2, 3, 112.01, 68}, {3, 4, 146.01, 8}}, 1, .1, 1},
        {"long, hundredths of a unit", 1, 44,
         {{0, 1, 99, 5.16}, {1, 2, 95, 15.32}, {2, 3, 83, 46.6}, {3, 4, 44, 30.84}}, .01},
        {"short, hundredths of a unit", -1, 135,
         {{0, 1, 101, 11.48}, {1, 2, 104, 28.32}, {2, 3, 112, 49.88}, {3, 4, 135, 12.32}}, .01},
        // The account looks once more behind the calculation that has cancelled the first call. The
        // second one trades at the next opening, if that isn't above its highest price: 9,440 / 94 =
        // 100.42... for the long, 9,450 / 91 = 103.84... for the short.
        {"long, cancelled at the close", 1, 55,
         {{1, 2, 95, 4}, {2, 2, 95, 20}, {3, 3, 83, 28}, {4, 4, 55, 52}}, 1, 0, 0, true},
        {"short, cancelled at the close", -1, 130, {{2, 2, 104, 76}, {3, 4, 130, 24}}, 1, 0, 0, true},
        {"long, orders on the close", 1, 55,
         {{0, 1, 99, 4}, {1, 2, 95, 20}, {2, 3, 83, 28}, {3, 4, 55, 48}}, 1, 0, 0, false, true},
        {"long, cancelled at the close, orders on the close", 1, 55,
         {{1, 1, 99, 4}, {2, 2, 95, 20}, {3, 3, 83, 28}, {4, 4, 55, 48}}, 1, 0, 0, true, true},
        // The rival is sent ahead of that second look and goes first. One on the other side would
        // make the position larger, and there is no money for it at its call.
        {"long, beside a sale", 1, 26, {{1, 2, 95, 4}, {2, 3, 83, 68}, {3, 4, 26, 20}}, 1, 0, 0,
         true, false, true},
        {"short, beside a purchase", -1, 134, {{2, 2, 104, 28}, {3, 3, 112, 48}, {4, 4, 134, 12}}, 1, 0, 0,
         true, false, true},
        {"long, beside a sale on the close", 1, 26, {{1, 1, 99, 4}, {2, 3, 83, 64}, {3, 4, 26, 88}}, 1, 0, 0,
         true, true, true},
        {"short, beside a purchase on the close", -1, 180,
         {{1, 1, 101, 8}, {2, 2, 105, 8}, {3, 3, 112, 100}, {4, 4, 180, 8}}, 1, 0, 0, true, true, true},
    };
    for (const auto& row : rows) r4_test::test(row.name, [&row] { compare(row); });
    r4_test::test("the host's answers", the_hosts_answers);
    r4_test::test("behind the orders that wait", behind_the_orders_that_wait);
    r4_test::test("among the orders on the close", among_the_orders_on_the_close);
    r4_test::test("between two orders at one price", between_two_orders_at_one_price);
    r4_test::test("behind a child whose entry waits", behind_a_child_whose_entry_waits);
    r4_test::test("behind a child of the order that trades", behind_a_child_of_the_order_that_trades);
    r4_test::test("behind a limit on the close", behind_a_limit_on_the_close);
    r4_test::test("its turn is in the digest", its_turn_is_in_the_digest);
    r4_test::test("numbers beside a limit", numbers_beside_a_limit);
    std::printf("test_waiting_call_script_and_program: %d checks, %d failures\n", r4_test::checks,
                r4_test::failures);
    return r4_test::failures ? 1 : 0;
}

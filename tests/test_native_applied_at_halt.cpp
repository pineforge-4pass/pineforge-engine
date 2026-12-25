// SPDX-License-Identifier: Apache-2.0
// Derived from the order machine's rules 2 and 3, not measured
#include "native_current_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/native_execution_consumer.hpp"

#include <iostream>

namespace {
using namespace r4_test;
using Phase = NativePathPhase;
using Trigger = NativeCalculationTrigger;
using Reason = NativeCalculationReason;

template<class A, class B>
void expect(const char* field, A got, B want) {
    if (got == want) return;
    std::cerr << "FAIL " << scenario << ' ' << field << ": got " << got
              << ", expected " << want << '\n';
    ++failures;
}

void require_count(const char* field, std::size_t got, std::size_t want) {
    if (got == want) return;
    std::cerr << "NOT COMPARED " << scenario << ' ' << field << ": got " << got
              << ", expected " << want << '\n';
    ++failures;
    throw Stop{};
}

struct Point {
    int bar;
    Phase phase;
    double price;
};

Point here(const NativeStrategyHost& host) {
    const auto point = host.current_execution_point();
    REQUIRE(point);
    const auto& at = point->decision.coordinate;
    return {at.interval_index, at.path_phase, point->price};
}

void compare(Point got, Point want) {
    expect("bar", got.bar, want.bar);
    expect("phase", static_cast<int>(got.phase), static_cast<int>(want.phase));
    expect("price", got.price, want.price);
}

const Bar path[] = {{31, 31, 31, 31, 1, T}, {31, 34, 30, 33, 1, T + 60000}};

struct SourceWalk final : source::PineStrategyHost {
    std::vector<Point> decisions;
    std::vector<double> prices;

    SourceWalk() {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_order("stop", true, 1, std::numeric_limits<double>::quiet_NaN(), 32);
        } else if (here(*this).phase != Phase::None) {
            decisions.push_back(here(*this));
            strategy_order("reply", true, 1);
        }
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        prices.push_back(event.resolved_price);
    }
};

struct Walk final : Host {
    std::vector<Point> hooks, decisions;
    std::vector<double> prices;
    double runup = -1;
    std::uint64_t last_ordinal = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        if (ctx.coordinate.interval_index == 0) put(*this, {no::Transact{1}, "stop", "", no::Stop{32}});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& ctx) override {
        hooks.push_back(here(*this));
        prices.push_back(event.resolved_price);
        CHECK(ctx.coordinate.path_phase == hooks.back().phase);
        last_ordinal = event.ordinal;
        if (event.request().label != "stop") return;
        const auto lots = native_open_lots(32);
        REQUIRE(lots.size() == 1);
        runup = lots.front().favorable_excursion;
        apply(*this, put(*this, tx(1, "reply")));
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               Reason reason, const no::ExecutionAppliedEvent* cause) override {
        if (reason == Reason::BarClose) on_native_bar(bar, ctx);
        if (reason != Reason::OrderFill) return;
        REQUIRE(cause);
        // native_host.hpp: "OrderFill comes right after each fill's on_native_applied".
        expect("its own fill", cause->ordinal, last_ordinal);
        decisions.push_back(here(*this));
    }
};

void crossing(Trigger trigger, unsigned budget) {
    Walk book;
    auto setup = spec("halt");
    setup.price_tick = 1;
    setup.calculation = trigger;
    setup.max_recalculations_per_point = budget;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    book.run(path, 2);
    REQUIRE(book.native_state().kind == NativeLifecycleKind::Completed);
    require_count("stop and reply", book.hooks.size(), 2);
    expect("stop fill", book.prices[0], 32.0);
    // native_host.hpp: "Each fill is offered once, before the next order is taken."
    // expectation corrected: the hook and its reply 34 -> 32, the run-up
    // 34 - 32 = 2 -> 0, because the high at 34 and its look are still ahead.
    compare(book.hooks[0], {1, Phase::High, 32});
    expect("run-up before look", book.runup, 0.0);
    expect("reply at once", book.prices[1], 32.0);
    // expectation corrected: 1 -> 2 calculations, given or skipped, because the
    // reply trades at once and a calculation follows each fill.
    if (trigger == Trigger::BarClose || !budget) {
        expect("fill calculations", book.decisions.size(), std::size_t{0});
        if (!budget) expect("skipped calculations", book.native_recalculations_skipped(), std::uint64_t{2});
        return;
    }
    require_count("fill calculations", book.decisions.size(), 2);
    for (const auto& decision : book.decisions) compare(book.hooks[0], decision);
    SourceWalk script;
    script.run(path, 2, "1", "1");
    REQUIRE(script.last_error().empty());
    require_count("source fills", script.prices.size(), 2);
    require_count("source fill calculation", script.decisions.size(), 1);
    // A script calculates at the next halt, and its market order trades there.
    compare(script.decisions.front(), {1, Phase::High, 34});
    expect("same stop", book.prices[0], script.prices[0]);
    expect("source reply", script.prices[1], 34.0);
}

struct Round final : Host {
    std::vector<Point> hooks;
    std::vector<double> units;
    std::vector<std::string> sequence;
    std::vector<double> looks;

    void observe_native_halt(double price, double fx) override {
        Host::observe_native_halt(price, fx);
        looks.push_back(physical_position().signed_units);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        hooks.push_back(here(*this));
        units.push_back(physical_position().signed_units);
        sequence.push_back(fill.request().label);
        REQUIRE(!looks.empty());
        // native_host.hpp: "The account's look comes after the last."
        // expectation corrected: 3 -> 0 units, because that look is still ahead.
        expect("units at last look", looks.back(), 0.0);
    }
    void on_native_print_end(const NativeDecisionContext&) override {
        sequence.push_back("end");
    }
    void check(Point at) const {
        require_count("applied events", hooks.size(), 2);
        compare(hooks[0], at);
        compare(hooks[1], at);
        // expectation corrected: 3 -> 1 units, because B hasn't traded yet.
        expect("first book", units[0], 1.0);
        expect("second book", units[1], 3.0);
        CHECK((sequence == std::vector<std::string>{"A", "B", "end"}));
    }
};

void two_buys(Host& book) {
    put(book, tx(1, "A"));
    put(book, tx(2, "B"));
}

void closing_round(bool last) {
    Round book;
    book.calculation = [&](Host& host) {
        if (host.calculations == 1) two_buys(host);
        // The second and the third follow the two fills, the fourth is the next bar's.
        if (host.calculations == 4) expect("delivered before next bar", book.hooks.size(), std::size_t{2});
    };
    auto setup = spec("closing-round");
    setup.calculation = Trigger::BarCloseAndFills;
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    book.run(path, last ? 1 : 2);
    REQUIRE(book.native_state().kind == NativeLifecycleKind::Completed);
    book.check({0, Phase::Close, 31});
    // expectation corrected: 0 -> 2, because native_run_spec.hpp has a fill behind the
    // closing calculation followed by one of its own, as version 1.16.0 had it.
    expect("closing replies", book.native_recalculation_count(), std::uint64_t{2});
}

void tick_round() {
    Round book;
    auto setup = spec("tick-round");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.calculation = Trigger::EveryModeledPoint;
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    REQUIRE(book.stream_begin(path, 1, "1", "1"));
    REQUIRE(book.stream_push_tick({T + 60000, 1, 31, 1}));
    two_buys(book);
    REQUIRE(book.stream_push_tick({T + 60001, 2, 35, 1}));
    book.check({1, Phase::None, 35});
    REQUIRE(book.stream_end(false));
    require_count("events at end", book.hooks.size(), 2);
}

struct Rows final : Host {
    void amend(std::size_t index) {
        trades_.modify(index, [](Trade& row) { row.exit_time += 1000; });
    }
};

std::uint64_t row_hash(bool read) {
    Rows book;
    book.beginning = [](Host& host) { put(host, tx(2)); };
    book.calculation = [](Host& host) { put(host, reduce(1, "one")); };
    std::size_t closes = 0;
    book.notification = [&](Host& host, const no::ExecutionAppliedEvent& event) {
        if (!event.closed_trade_count) return;
        const auto& consumer = NativeExecutionConsumer::bound(book);
        expect("final before hook", consumer.closed_rows_final(), closes);
        expect("own row", event.first_trade_index, closes);
        if (closes++ == 0) {
            // The second close trades at once, so its row is booked before its hook.
            apply(host, put(host, reduce(1, "two")));
            expect("booked before hook", book.rows().size(), std::size_t{2});
            if (read) (void)book.broker_state_hash();
        } else {
            book.amend(event.first_trade_index);
        }
    };
    run(book, spec("pending-rows"), {50});
    completed(book);
    require_count("close hooks", closes, 2);
    require_count("final rows", NativeExecutionConsumer::bound(book).closed_rows_final(), 2);
    expect("amended time", book.rows()[1].exit_time - book.rows()[0].exit_time, std::int64_t{1000});
    return book.broker_state_hash();
}
} // namespace

int main() {
    test("close-only crossing", [] { crossing(Trigger::BarClose, 8); });
    test("crossing and fill calculation", [] { crossing(Trigger::BarCloseAndFills, 8); });
    test("spent budget", [] { crossing(Trigger::BarCloseAndFills, 0); });
    test("after close", [] { closing_round(false); });
    test("last round", [] { closing_round(true); });
    test("tick round", tick_round);
    test("pending rows", [] {
        const auto read = row_hash(true);
        expect("hash after amendment", read, row_hash(false));
    });
    return failures ? 1 : 0;
}

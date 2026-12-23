// SPDX-License-Identifier: Apache-2.0
// What a run works out once, however many prices it visits. A time can't hold that, because it
// depends on the machine. So the steps are counted. A script and a C++ program play every row,
// with bars that go by and with bars whose every price is walked.
//
// step    A run takes a number apart into decimals when it starts and when an order comes: the
//         quantity step, the price tick, a size. The bars behind the last order take none apart,
//         though two lots are held that have paid a fee. The old way took the step apart at each
//         mark of the position, so at least once for each of the four prices of a bar.
// fee     No fee is written out in letters to be rounded, not even one with a half behind its
//         tenth digit. The old way wrote out every amount that it rounded: two at each fill for a
//         fee in percent, one for a fixed fee.
// lots    Between two fills a script's account goes over no lot. A program's adds its lots up for
//         the first question at a price and keeps the answer for the others there. Without a
//         question it goes over none. The old way went over all of them three times at each price.
// levels  The level of a waiting order is put on its tick when the order comes. A bar that reaches
//         none of the levels puts none there. The old way put the nearest one on each side there
//         at every price.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {
constexpr double quantity_step = .03;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

// The numbers written out while it counts, and how many of them were the quantity step.
struct Written {
    std::uint64_t numbers = 0, steps = 0;
} written;
bool counting = false;
} // namespace

// A double is taken apart into its decimals by way of its letters with an exponent, and this
// function alone writes them. The linker sends the library's calls here (--wrap, see
// tests/CMakeLists.txt).
#define PF_WRITE_OUT "_ZSt8to_charsPcS_dSt12chars_format"
std::to_chars_result write_out(char*, char*, double, std::chars_format)
    asm("__real_" PF_WRITE_OUT);
std::to_chars_result counted_write_out(char*, char*, double, std::chars_format)
    asm("__wrap_" PF_WRITE_OUT);

std::to_chars_result counted_write_out(char* first, char* last, double value,
                                       std::chars_format format) {
    if (counting) {
        ++written.numbers;
        written.steps += value == quantity_step;
    }
    return write_out(first, last, value, format);
}

namespace {
TradeWork work;   // of the run under way
double asked = 0; // all answers added up, so that no question is left out

unsigned long long count(std::uint64_t n) { return n; }

// The engine keeps the last two numbers that it has taken apart. Two new ones take their places
// here, so whoever needs an older one again has to write it out again.
void forget_numbers() {
    static double number = 1e6;
    const bool before = std::exchange(counting, false);
    for (int i = 0; i < 2; ++i)
        asked += static_cast<double>(order_action::SizeDecimal(++number).digits);
    counting = before;
}

// The words that a script and a program both have.
struct Trader {
    virtual ~Trader() = default;
    virtual void send(double units, double limit = absent) = 0; // units below zero sell
    virtual double held() = 0;
    virtual double margin_price() = 0;
    virtual double equity(double close) = 0;
};
// What a row does at a calculation. They are numbered from 1 on.
using AtCalculation = std::function<void(Trader&, int)>;

struct Given {
    bool walked = false;
    double fee = 0;
    bool percent = false;
    double tick = .25;
    bool ten_digits = false; // of a program's money. A script's always has them.
};

struct Script final : source::PineStrategyHost, Trader {
    const AtCalculation& calls;
    int sent = 0;

    Script(const Given& given, const AtCalculation& row) : calls(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        config.margin_long = config.margin_short = 25;
        config.commission_type = static_cast<int>(given.percent ? CommissionType::PERCENT
                                                                : CommissionType::CASH_PER_ORDER);
        config.commission_value = given.fee;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(given.tick);
        set_syminfo_metadata("qty_step", quantity_step);
    }
    void on_source_bar(const Bar&) override { calls(*this, pine_bar_index() + 1); }
    void send(double units, double limit) override {
        strategy_order("order " + std::to_string(++sent), units > 0, std::abs(units), limit);
    }
    double held() override { return signed_position_size(); }
    double margin_price() override { return margin_liquidation_price(); }
    double equity(double close) override { return closed_trade_equity() + open_profit(close); }
};

struct Program final : Host, Trader {
    explicit Program(const AtCalculation& row) {
        calculation = [this, &row](Host&) { row(*this, calculations); };
    }
    void send(double units, double limit) override {
        auto request = tx(units);
        if (!std::isnan(limit)) request.trigger = no::Limit{limit};
        put(*this, request);
    }
    double held() override { return physical_position().signed_units; }
    double margin_price() override { return native_liquidation_price().value_or(0); }
    double equity(double close) override { return native_marked_equity(close); }
};

struct Outcome {
    std::size_t lots = 0;
    int trades = 0;
    double fees = 0;
};

template<class Engine>
Outcome run_counted(Engine& engine, const std::vector<Bar>& bars, bool walked) {
    auto& run = NativeExecutionConsumer::bound(engine);
    run.set_quiet_point_match(!walked);
    forget_numbers();
    written = {};
    work = {};
    TradeWork::active = &work;
    counting = true;
    engine.run(bars.data(), static_cast<int>(bars.size()));
    counting = false;
    TradeWork::active = nullptr;
    const std::string error = engine.last_error();
    if (!error.empty()) std::printf("%s: %s\n", scenario, error.c_str());
    REQUIRE(error.empty());
    CHECK(!walked || !run.quiet_points());
    Outcome out;
    out.lots = engine.physical_position().lot_count;
    out.trades = engine.trade_count();
    for (int i = 0; i < out.trades; ++i) out.fees += engine.get_trade(i).commission;
    return out;
}

enum class Who { script, program };

Outcome play(Who who, const Given& given, const std::vector<Bar>& bars, const AtCalculation& row) {
    if (who == Who::script) {
        Script script(given, row);
        return run_counted(script, bars, given.walked);
    }
    Program program(row);
    auto rules = spec("visited-price", given.fee);
    if (given.percent) rules.fee_kind = NativeFeeKind::Percent;
    rules.initial_capital = 1e6;
    rules.price_tick = given.tick;
    rules.quantity_grid = quantity_step;
    rules.margin = NativeMarginModel{.25, .25, .25, .25, 1};
    rules.ten_digit_money = given.ten_digits;
    REQUIRE(program.configure_native(rules).status == NativeSetupStatus::Applied);
    const auto out = run_counted(program, bars, given.walked);
    completed(program);
    return out;
}

// Each bar opens at 100, goes to 103 and to 98, and closes at 100 and at 101 in turn. So a
// question at a close comes at another price than the one a bar before.
double close_of(int calculation) { return 100 + calculation % 2; }

std::vector<Bar> chart(int bars) {
    std::vector<Bar> out;
    for (int i = 0; i < bars; ++i)
        out.push_back({100, 103, 98, close_of(i + 1), 1, T + std::int64_t(i) * 60000});
    return out;
}

// Two lots of different sizes are held, and every calculation reads the position, the price of a
// margin call and the equity.
void step(Who who, bool walked) {
    const auto taken_apart = [&](int bars) {
        const Given given{walked, .1, true, .25, true};
        const auto out = play(who, given, chart(bars), [](Trader& trader, int i) {
            if (i == 1)
                for (const double units : {.09, .06}) trader.send(units);
            forget_numbers();
            asked += trader.margin_price() + trader.held() + trader.equity(close_of(i));
        });
        CHECK(out.lots == 2 && out.trades == 0);
        return written;
    };
    const auto few = taken_apart(100), many = taken_apart(1000);
    std::printf("%s: the step is taken apart %llu times in 100 bars and %llu in 1000, all numbers "
                "%llu and %llu; the old way took the step apart 400 and 4000 times or more\n",
                scenario, count(few.steps), count(many.steps), count(few.numbers),
                count(many.numbers));
    CHECK(few.steps > 0 && few.steps == many.steps);
    CHECK(few.numbers == many.numbers);
}

// A purchase and a sale in turn, 100 fills. First every bar has a price of its own, so every fee
// is another number. Then all stand at 123.45678905: 0.1 percent of that is 0.12345678905, and a
// half is behind its tenth digit.
void fee(Who who, bool walked) {
    static constexpr int fills = 100;
    for (const bool half : {false, true}) {
        const auto written_out = [&](double value, bool percent) {
            const Given given{walked, value, percent, half ? 1e-8 : .25, true};
            std::vector<Bar> bars;
            for (int i = 0; i < fills + 2; ++i) {
                const double price = half ? 123.45678905 : 100 + .25 * i;
                bars.push_back({price, price, price, price, 1, T + std::int64_t(i) * 60000});
            }
            const auto out = play(who, given, bars, [](Trader& trader, int i) {
                if (i <= fills) trader.send(i % 2 ? .09 : -.09);
                forget_numbers();
            });
            CHECK(out.lots == 0 && out.trades == fills / 2);
            CHECK((out.fees > 0) == (value > 0));
            return written.numbers;
        };
        const auto none = written_out(0, false);
        const auto percent = written_out(.1, true), fixed = written_out(.25, false);
        std::printf("%s, %s: %llu numbers are written out without a fee, %llu with 0.1 percent and "
                    "%llu with 0.25 for an order; the old way wrote %llu and %llu or more\n",
                    scenario, half ? "a half behind the tenth digit" : "a price for each bar",
                    count(none), count(percent), count(fixed), count(none + 2 * fills),
                    count(none + fills));
        // The step of the run is among them, so the count is not idle.
        CHECK(none > 0 && percent == none && fixed == none);
    }
}

// 50 lots are held, a margin has to be kept, and nothing trades on 200 bars.
void lots(Who who, bool walked) {
    constexpr int held = 50, first = 5, bars = 200;
    std::uint64_t before = 0;
    const auto gone_over = [&](int questions) {
        std::uint64_t behind = 0;
        const auto out = play(who, {walked}, chart(first + bars), [&](Trader& trader, int i) {
            const auto now = work.lot_looks + work.lot_sums;
            if (i == first) before = now;
            if (i == first + bars) behind = now - before;
            if (i == 1)
                for (int lot = 0; lot < held; ++lot) trader.send(.09);
            if (questions) asked += trader.margin_price() + trader.held();
            for (int n = 0; n < questions; ++n) asked += trader.equity(close_of(i));
        });
        CHECK(out.lots == held && out.trades == 0);
        return behind;
    };
    const auto none = gone_over(0), one = gone_over(1), ten = gone_over(10);
    std::printf("%s: %llu lots are gone over on %d bars without a question, %llu with one a bar "
                "and %llu with ten; the old way went over %d without one\n", scenario, count(none),
                bars, count(one), count(ten), 3 * 4 * bars * held);
    CHECK(none == 0 && ten == one);
    // The counts are not idle: a script's lots are gone over when they open, a program's when it
    // asks.
    if (who == Who::script) CHECK(one == 0 && before > 0);
    else CHECK(one > 0);
}

// 20 orders wait, half of them below the market and half above it. 500 bars reach none. Then one
// order more comes.
void levels(Who who, bool walked) {
    constexpr int orders = 20, bars = 500;
    std::uint64_t sent = 0, stood = 0, more = 0;
    const auto out = play(who, {walked}, chart(bars + 5), [&](Trader& trader, int i) {
        for (int n = 0; i == 1 && n < orders; ++n) {
            if (n % 2) trader.send(-.09, 150 + n);
            else trader.send(.09, 50 - n);
        }
        if (i == 3) sent = work.indexed;
        if (i == bars + 3) {
            stood = work.indexed - sent;
            trader.send(.09, 60);
        }
        if (i == bars + 5) more = work.indexed - sent - stood;
    });
    std::printf("%s: %llu levels are put on a tick for %d orders, %llu on %d bars behind them and "
                "%llu for one order more; the old way put %d there on those bars\n", scenario,
                count(sent), orders, count(stood), bars, count(more), 2 * 4 * bars);
    CHECK(out.lots == 0 && out.trades == 0);
    CHECK(sent >= orders && stood == 0 && more == 1);
}

void all(void (*row)(Who, bool)) {
    test("a script, bars that go by", [&] { row(Who::script, false); });
    test("a script, every price walked", [&] { row(Who::script, true); });
    test("a program, bars that go by", [&] { row(Who::program, false); });
    test("a program, every price walked", [&] { row(Who::program, true); });
}
} // namespace

int main(int argc, char** argv) {
    const std::string row = argc == 2 ? argv[1] : "";
    if (row == "step") all(step);
    else if (row == "fee") all(fee);
    else if (row == "lots") all(lots);
    else if (row == "levels") all(levels); // only a library built with assertions counts these
    else return 2;
    std::printf("test_visited_price_work %s: %d checks, %d failures\n", row.c_str(), checks,
                failures);
    return failures ? 1 : 0;
}

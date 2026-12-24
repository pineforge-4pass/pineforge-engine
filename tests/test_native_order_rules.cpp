// SPDX-License-Identifier: Apache-2.0
// The words of NativeOrderRules, one row for each: with every word on a C++ program trades like a
// script that sends the same orders, and with one word off it trades as that word's comment says.
// Each word is also a bit of its own in C, and each one counts in the identity of a run.
//
// NativeOrderRules in include/pineforge/native_run_spec.hpp
//
// The prices are made up. A tick is 1, an order has whole units, and bar 0 stands still. What is sent
// at its close comes first to bar 1. "-1 1:98 1:100" is one unit that is sold in bar 1 at 98 and bought
// back in the same bar at 100, and "-1 1:98" alone is still open at the end.
//
// Red before: there were no such words. Only a script's run had these values.
#include "../src/native_execution_consumer.hpp" // for the switch of the short ways
#include "order_rules_fixture.hpp"
#include <pineforge/checked_settings.hpp>
#include <pineforge/native_c_api.h>
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace order_rules_test;

namespace {

using Rules = NativeOrderRules;
using Word = bool Rules::*;

constexpr struct {
    Word word;
    std::uint32_t bit;
} words[]{
    {&Rules::zero_level_unseen, PF_NATIVE_ORDER_RULE_ZERO_LEVEL_UNSEEN},
    {&Rules::levels_wrap, PF_NATIVE_ORDER_RULE_LEVELS_WRAP},
    {&Rules::limit_without_slippage, PF_NATIVE_ORDER_RULE_LIMIT_WITHOUT_SLIPPAGE},
    {&Rules::limit_distance_at_opening, PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_AT_OPENING},
    {&Rules::limit_distance_with_smaller_bars, PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_WITH_SMALLER_BARS},
    {&Rules::limit_level_at_start, PF_NATIVE_ORDER_RULE_LIMIT_LEVEL_AT_START},
    {&Rules::trail_counts_call, PF_NATIVE_ORDER_RULE_TRAIL_COUNTS_CALL},
    {&Rules::zero_start_is_none, PF_NATIVE_ORDER_RULE_ZERO_START_IS_NONE},
    {&Rules::trail_meets_at_best, PF_NATIVE_ORDER_RULE_TRAIL_MEETS_AT_BEST},
    {&Rules::group_ends_other_side, PF_NATIVE_ORDER_RULE_GROUP_ENDS_OTHER_SIDE},
    {&Rules::free_side_shut, PF_NATIVE_ORDER_RULE_FREE_SIDE_SHUT},
    {&Rules::looks_after_each_lot, PF_NATIVE_ORDER_RULE_LOOKS_AFTER_EACH_LOT},
    {&Rules::account_closes_wait, PF_NATIVE_ORDER_RULE_ACCOUNT_CLOSES_WAIT},
    {&Rules::margin_call_without_level, PF_NATIVE_ORDER_RULE_MARGIN_CALL_WITHOUT_LEVEL},
    {&Rules::margin_call_whole_unit, PF_NATIVE_ORDER_RULE_MARGIN_CALL_WHOLE_UNIT},
    {&Rules::day_loss_needs_equity, PF_NATIVE_ORDER_RULE_DAY_LOSS_NEEDS_EQUITY},
    {&Rules::risk_limits_stop_calls, PF_NATIVE_ORDER_RULE_RISK_LIMITS_STOP_CALLS},
    {&Rules::money_at_call, PF_NATIVE_ORDER_RULE_MONEY_AT_CALL},
    {&Rules::limit_distance_behind_stop, PF_NATIVE_ORDER_RULE_LIMIT_DISTANCE_BEHIND_STOP},
    {&Rules::day_loss_at_each_price, PF_NATIVE_ORDER_RULE_DAY_LOSS_AT_EACH_PRICE},
    {&Rules::drawdown_behind_closes, PF_NATIVE_ORDER_RULE_DRAWDOWN_BEHIND_CLOSES},
    {&Rules::loss_days_count_open, PF_NATIVE_ORDER_RULE_LOSS_DAYS_COUNT_OPEN},
    {&Rules::market_trades_on_the_way, PF_NATIVE_ORDER_RULE_MARKET_TRADES_ON_THE_WAY},
    {&Rules::chart_open_and_close_trade, PF_NATIVE_ORDER_RULE_CHART_OPEN_AND_CLOSE_TRADE},
    {&Rules::priced_orders_on_close, PF_NATIVE_ORDER_RULE_PRICED_ORDERS_ON_CLOSE},
    {&Rules::way_on_from_distance, PF_NATIVE_ORDER_RULE_WAY_ON_FROM_DISTANCE},
    {&Rules::fills_told_at_next_price, PF_NATIVE_ORDER_RULE_FILLS_TOLD_AT_NEXT_PRICE},
};
static_assert(std::size(words) == sizeof(Rules), "a word is missing here");

// The bits of the words that are on.
std::uint32_t bits_of(const Rules& rules) {
    std::uint32_t bits = 0;
    for (const auto& [word, bit] : words) bits |= rules.*word ? bit : 0u;
    return bits;
}

int no_calculation(void*, const pf_bar_t*, const pf_native_decision_v1*) { return 0; }

void each_bit_turns_its_own_word_on() {
    pf_native_run_spec_v1 setup{};
    setup.struct_size = sizeof setup;
    setup.session_key = "order-rules";
    setup.run_number = 1;
    setup.input_tf = setup.script_tf = "1";
    setup.ticker = setup.type = setup.currency = setup.basecurrency = "";
    setup.description = setup.volumetype = setup.chart_timezone = "";
    setup.tickerid = "TEST:RULES";
    setup.timezone = "UTC";
    setup.session = "24x7";
    setup.initial_capital = 10000;
    setup.point_value = setup.account_fx = setup.price_tick = 1;
    setup.allowed_open_directions = 3;
    pf_native_callbacks_v1 callbacks{};
    callbacks.struct_size = sizeof callbacks;
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.on_bar = no_calculation;
    for (const auto& [word, bit] : words) {
        const auto handle = strategy_native_host_create_v1(&callbacks);
        REQUIRE(handle);
        pf_native_run_spec_ext_v1 more{};
        more.struct_size = sizeof more;
        more.version = PF_NATIVE_API_VERSION;
        more.present_mask = PF_NATIVE_SPEC_EXT_ORDER_RULES;
        more.order_rules = bit;
        CHECK(strategy_configure_native_ext_v1(handle, &setup, &more) == PF_NATIVE_OK);
        const auto* host = dynamic_cast<NativeStrategyHost*>(static_cast<BacktestEngine*>(handle));
        const auto* taken = host ? host->native_state().spec : nullptr;
        const auto on = taken ? bits_of(taken->order_rules) : 0u;
        if (on != bit) std::printf(" the bit %#x turns on %#x\n", unsigned(bit), unsigned(on));
        CHECK(on == bit && taken->order_rules.*word);
        strategy_native_host_free(handle);
    }
}

// A run has an identity of its own for each word that differs, from all off as from all on. The side
// without a margin counts where one side alone has one.
void each_word_counts_in_the_identity() {
    for (const bool ten_digits : {false, true}) {
        auto setup = spec("order-rules");
        setup.ten_digit_money = ten_digits;
        for (const auto& row : words) setup.order_rules.*row.word = ten_digits;
        setup.margin = NativeMarginModel{1, 0, 1, 1};
        std::set<std::uint64_t> identities{native_run_spec_digest(setup)};
        const auto turn = [&setup](Word word) { setup.order_rules.*word = !(setup.order_rules.*word); };
        for (const auto& row : words) {
            turn(row.word);
            identities.insert(native_run_spec_digest(setup));
            turn(row.word);
        }
        CHECK(identities.size() == std::size(words) + 1);

        for (const double shorts : {1., 0.}) {
            if (shorts != 0) setup.margin = NativeMarginModel{1, shorts, 1, 1};
            else setup.margin.reset();
            const auto usual = native_run_spec_digest(setup);
            turn(&Rules::free_side_shut);
            CHECK(native_run_spec_digest(setup) == usual);
        }
    }
}

void expect(const NativeStrategyHost& host, const std::string& trades, const char* who) {
    const auto got = text(host);
    if (got != trades) std::printf(" %s has \"%s\" and not \"%s\"\n", who, got.c_str(), trades.c_str());
    CHECK(got == trades);
}

// The script and the program with every word on trade as `on` says, and the program without the one
// word as `off`. Where all prices lie on ticks, the price grid of a program changes nothing. Only levels
// that count in ticks can wrap, and only there a price between two ticks counts as one of them.
//
// Neither does it matter to a program that only calculates whether it hears of its fills at once or at the
// next price. It does to an account that looks behind a fill and not within it, or whose orders don't wait.
void compare(Word word, const Setting& setting, const std::vector<Bar>& bars, const Calls& calls,
             const std::string& on, const std::string& off, bool counted_levels_alone = false) {
    Script script(setting, calls);
    run_script(script, setting, bars);
    expect(script, on, "the script");
    auto setup = taken_over(script, setting, bars);
    CHECK(setup.order_rules.*word);
    for (const auto grid : {NativePriceGrid::QuantizeFillsAndTriggers, NativePriceGrid::None}) {
        if (counted_levels_alone && grid == NativePriceGrid::None) continue;
        setup.price_grid = grid;
        for (const bool later : {true, false}) for (const bool stays : {true, false}) {
            setup.order_rules.*word = stays;
            setup.order_rules.fills_told_at_next_price = later;
            if (later && !(setup.order_rules.looks_after_each_lot && setup.order_rules.account_closes_wait)) continue;
            Program program(calls);
            run_program(program, setup, setting.own.empty() ? bars : setting.own);
            expect(program, stays ? on : off,
                   later ? stays ? "the program" : "the program without the word"
                         : stays ? "the program that hears at once" : "the same without the word");
        }
    }
}

// The script and the program with every word on trade alike.
void alike(const Setting& setting, const std::vector<Bar>& bars, const Calls& calls, const std::string& trades) {
    Script script(setting, calls);
    run_script(script, setting, bars);
    expect(script, trades, "the script");
    auto setup = taken_over(script, setting, bars);
    for (const bool later : {true, false}) {
        setup.order_rules.fills_told_at_next_price = later;
        Program program(calls);
        run_program(program, setup, bars);
        expect(program, trades, later ? "the program" : "the program that hears at once");
    }
}

// The same in a run fed by prints: behind a first bar that stands at 100, the second one comes trade by trade.
void alike_by_prints(const Setting& setting, const std::vector<double>& prints, const Calls& calls,
                     const std::string& trades) {
    const auto play = [&](NativeStrategyHost& host) {
        const auto first = minutes({still(100)});
        bool fed = host.stream_begin(first.data(), 1, "1", "1");
        std::uint64_t number = 0;
        for (const double price : prints) {
            ++number;
            fed = fed && host.stream_push_tick({T + minute + std::int64_t(number), number, price, 1});
        }
        fed = fed && host.stream_end();
        if (!fed) std::printf(" the prints: %s\n", host.last_error().c_str());
        CHECK(fed && host.last_error().empty());
    };
    Script script(setting, calls);
    play(script);
    expect(script, trades, "the script");
    Program program(calls);
    REQUIRE(program.configure_native(taken_over(script, setting, {})).status == NativeSetupStatus::Applied);
    play(program);
    expect(program, trades, "the program");
}

// The bar goes from 2 down to -3. Past the stop at 0, which it doesn't see, the first price where it
// stops is -3.
void a_level_of_zero() {
    compare(&Rules::zero_level_unseen, {}, minutes({still(2), ohlc(2, 2, -3, -2)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1, none, 0);
            },
            "-1 1:-3", "-1 1:0");
    // Now it halts at -1, where the limit buys. The stop has its turn there, behind the limit.
    compare(&Rules::zero_level_unseen, {}, minutes({still(2), ohlc(2, 2, -3, -2)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("sell", -1, none, 0);
                to.order("buy", 1, -1);
            },
            "+1 1:-1 1:-1", "-1 1:0 1:-1");
    // It ends at -1, and the last stretch of the bar begins there and stays there.
    compare(&Rules::zero_level_unseen, {}, minutes({still(2), ohlc(2, 4, -1, -1)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1, none, 0);
            },
            "-1 1:-1", "-1 1:0");
    // A limit at 0 is run past as well. At -2 the way halts for a stop that sells one, and behind that the limit
    // buys two at its own price. One covers what has been sold. The way goes on from -2, so the stop at -1 for the
    // other one has been passed and sells there. Without the word the limit buys first, and the way comes to both
    // stops.
    compare(&Rules::zero_level_unseen, {}, minutes({still(2), ohlc(2, 2, -3, -2)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.guarded("buy", 2, 0, -1);
                to.order("halt", -1, none, -2);
            },
            "-1 1:-2 1:0, +1 1:0 1:-2", "+2 1:0 1:-1, -1 1:-2");
    compare(&Rules::zero_level_unseen, {}, minutes({still(-2), ohlc(-2, 3, -2, 2)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.guarded("sell", -2, 0, 1);
                to.order("halt", 1, none, 2);
            },
            "+1 1:2 1:0, -1 1:0 1:2", "-2 1:0 1:1, +1 1:2");
    // Two such limits in one group, and the stop at -1 for the second. The first one covers what has been sold and
    // lowers the second, which buys one behind it, also at -2.
    compare(&Rules::zero_level_unseen, {}, minutes({still(2), ohlc(2, 2, -3, -2)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("first", 1, 0, none, 1, true);
                to.order("second", 2, 0, none, 1, true);
                to.exit({"exit", "second", 0, none, -1});
                to.order("halt", -1, none, -2);
            },
            "-1 1:-2 1:0, +1 1:0 1:-2", "+1 1:0 1:-1, +1 1:0 1:-2");
    // Here the stop that buys lies on the high, where the way ends. A run that calculates behind its fills does so
    // there, ahead of what the way has run past. It finds one unit and takes the limit away. With a price grid 1.5
    // counts as 2, so the way halts for the stop before the high, and the limit still has to wait. Without the word
    // it sells first, and the stop covers that.
    Setting behind_fills;
    behind_fills.config.calc_on_order_fills = true;
    compare(&Rules::zero_level_unseen, behind_fills, minutes({still(-1), ohlc(-1, 2, -2, 0)}),
            [](Sender& to, int bar) {
                if (bar == 0) {
                    to.order("limit", -1, 0);
                    to.order("stop", 1, none, 2);
                } else if (to.held() > 0) {
                    to.cancel("limit");
                }
            },
            "+1 1:2", "-1 1:0 1:2");
    // A limit that needs one extra tick waits for 0. The way ends there, and it trades at its own price.
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 1;
    compare(&Rules::zero_level_unseen, setting, minutes({still(2), ohlc(2, 3, 0, 2)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1, 1);
            },
            "+1 1:1", "+1 1:1");
    compare(&Rules::zero_level_unseen, setting, minutes({still(-2), ohlc(-2, 0, -3, -2)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1, -1);
            },
            "-1 1:-1", "-1 1:-1");
}

// The way halts at the start of a trail when it first comes there, also if the trail runs already, and what it has
// run past unseen has its turn there. The unit is sold at 0, and its trail runs from there on, one tick behind. The
// bar goes down to -1 first. That takes the stop to 0, and the way up doesn't see it. It halts at 1, the start, and
// the stop buys there. Without that halt it would buy at the high.
void a_level_of_zero_and_the_start_of_a_trail() {
    const auto with_a_trail = [](double units, double start, double ticks) {
        return [=](Sender& to, int bar) {
            if (bar != 0) return;
            to.order("entry", units);
            to.exit({"exit", "entry", 0, none, none, start, ticks});
        };
    };
    Setting setting;
    setting.config.process_orders_on_close = true;
    compare(&Rules::zero_level_unseen, setting, minutes({still(0), ohlc(0, 3, -1, 2)}), with_a_trail(-1, 1, 1),
            "-1 0:0 1:1", "-1 0:0 1:0");
    compare(&Rules::zero_level_unseen, setting, minutes({still(0), ohlc(0, 1, -3, -2)}), with_a_trail(1, -1, 1),
            "+1 0:0 1:-1", "+1 0:0 1:0");
    // A start of 0 is none, so the trail runs from its call on. The way halts at 0 all the same.
    compare(&Rules::zero_level_unseen, {}, minutes({still(-1), ohlc(-1, 2, -2, -2)}), with_a_trail(-1, 0, 2),
            "-1 1:-1 1:0", "-1 1:-1 1:0");
    // The way ends at -3, and there lie the start of a trail and a limit that buys. What has been run past sells there
    // before the run calculates, so that finds two units again and has nothing to cancel. With a price grid the way
    // halts at -2.5, which counts as -3. That is its end but for the start of the trail.
    setting = Setting{};
    setting.config.calc_on_order_fills = true;
    compare(&Rules::zero_level_unseen, setting, minutes({still(5), ohlc(5, 5, -3, -3)}),
            [&](Sender& to, int bar) {
                with_a_trail(-2, -3, 20)(to, bar);
                if (bar == 0) {
                    to.order("past", -1, none, 0);
                    to.order("cover", 1, -3);
                } else if (to.held() != -2) {
                    to.cancel("past");
                }
            },
            "-1 1:5 1:-3, -1 1:5, -1 1:-3", "-1 1:5 1:-3, -1 1:5, -1 1:0");
}

// A trail without a distance follows the fall to 0, and its stop lies there as well. Without trail_meets_at_best only
// the first price beyond trades it, and that is on the way up from 0. With zero_level_unseen that way doesn't see a
// stop at exactly 0, so it "has its turn where the way halts next" (docs/pages/native-engine.md). That is the high.
// It plays no part when the program hears of its fills.
void a_trail_that_falls_to_zero() {
    for (const bool unseen : {true, false}) for (const bool later : {true, false}) {
        auto setup = spec("falls-to-zero");
        setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars; // takes a price of 0
        setup.order_rules.zero_level_unseen = unseen;
        setup.order_rules.fills_told_at_next_price = later;
        Program program([](Sender& to, int bar) {
            if (bar != 0) return;
            to.order("entry", -1);
            to.exit({"exit", "entry", 0, none, none, 2, 0});
        });
        run_program(program, setup, minutes({still(1), ohlc(1, 3, 0, 2)}));
        expect(program, unseen ? "-1 0:1 1:3" : "-1 0:1 1:0", later ? "the program" : "the program that hears at once");
    }
}

// The whole worth is required. A hundred units short from -50 have 10,000 - 8,000 = 2,000 at 30 for 3,000.
// The missing 1,000 are the margin of 33.3 units, and four times 33 are more than there are, so all are
// called. The way to 30 hasn't seen the stop at 0 that buys ten back. Both have their turn where the bar
// goes on from there, in one round, and the call goes first (measured: "an entry's limit at 0" in
// test_order_run_past_zero.cpp). So the stop has nothing left to close and opens ten. Without the word it
// trades on the way. At 30 there are 2,300 for 2,700, and four times 13 are called.
void a_margin_call_beside_a_level_of_zero() {
    Setting setting;
    setting.config.initial_capital = 10000;
    setting.config.margin_long = setting.config.margin_short = 100;
    compare(&Rules::zero_level_unseen, setting, minutes({still(-50), ohlc(-50, 30, -53, 30)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("short", -100);
                to.order("back", 10, none, 0);
            },
            "-100 1:-50 1:30, +10 1:30", "-10 1:-50 1:0, -52 1:-50 1:30, -38 1:-50");
}

// 1e300 is more than 2^63 ticks. Wrapped round, the level is the lowest count there is, and every
// price lies above it.
void a_level_past_every_count() {
    compare(&Rules::levels_wrap, {}, minutes({still(100), still(100)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1, none, 1e300);
            },
            "+1 1:100", "", true);
}

// Two ticks of slippage: 97 + 2 = 99, and the limit at 100 allows that.
void the_slippage_of_a_limit() {
    Setting setting;
    setting.config.slippage = 2;
    compare(&Rules::limit_without_slippage, setting, minutes({still(101), still(97)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1, 100);
            },
            "+1 1:97", "+1 1:99");
}

// A bar crosses the limit, and it trades at its level, with the word and without it. As doubles 408 ticks of
// 0.2 lie a last digit above 81.6, and so do 9,907 of 0.01 above 99.07. 1,203 ticks of 0.000001 lie below
// 0.001203. That turns neither a buy nor a sell away.
void a_limit_on_a_decimal_tick() {
    constexpr struct {
        double tick, move, high, level, low;
        const char* trade;
    } rows[]{{0.2, 2, 82.4, 81.6, 80.8, "1 1:81.6"},
             {0.01, 1, 99.11, 99.07, 99.03, "1 1:99.07"},
             {0.000001, 1, 0.001207, 0.001203, 0.001199, "1 1:0.001203"}};
    for (const auto& row : rows) {
        Setting setting;
        setting.tick = row.tick;
        setting.move = row.move;
        for (const bool buy : {true, false}) {
            const double from = buy ? row.high : row.low, to_price = buy ? row.low : row.high;
            const auto trade = (buy ? "+" : "-") + std::string(row.trade);
            compare(&Rules::limit_without_slippage, setting,
                    minutes({still(from), ohlc(from, row.high, row.low, to_price)}),
                    [&](Sender& to, int bar) {
                        if (bar == 0) to.order("limit", buy ? 1 : -1, row.level);
                    },
                    trade, trade);
        }
    }
}

// With two extra ticks the limit at 100 waits for 98. The opening at 99 has reached the limit, but not
// that. The way to 97 meets 98, and there the order trades at its own price.
void the_extra_ticks_at_an_opening() {
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 2;
    compare(&Rules::limit_distance_at_opening, setting, minutes({still(101), ohlc(99, 99, 97, 98)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1, 100);
            },
            "+1 1:100", "+1 1:99");
}

// Bars of five minutes out of bars of one. The limit at 100 is touched in minute 6, which is bar 1,
// and 98 comes in minute 11, which is bar 2.
void the_extra_ticks_with_smaller_bars() {
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 2;
    setting.chart = "5";
    std::vector<Bar> bars(12, still(101));
    bars[6] = ohlc(101, 101, 100, 101);
    bars[11] = ohlc(101, 101, 97, 100);
    bars.resize(15, still(100));
    compare(&Rules::limit_distance_with_smaller_bars, setting, minutes(bars),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1, 100);
            },
            "+1 2:100", "+1 1:100");
}

// The stop sells at 98, the lowest price of the bar. The limit at 100 is sent there and waits for 98,
// so its way begins at the price that it waits for.
void a_way_that_begins_at_the_price_of_a_limit() {
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 2;
    setting.config.calc_on_order_fills = true;
    compare(&Rules::limit_level_at_start, setting, minutes({still(101), ohlc(101, 101, 98, 101)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1, none, 98);
                if (to.held() < 0) to.order("cover", 1, 100);
            },
            "-1 1:98 1:100", "-1 1:98 1:98");
    // The way of a stop-limit's limit begins where its stop is met. Here that is at 98, and the limit at
    // 96 waits for 96 + 2 = 98.
    setting.config.calc_on_order_fills = false;
    compare(&Rules::limit_level_at_start, setting, minutes({still(101), ohlc(101, 101, 97, 97)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1, 96, 98);
            },
            "-1 1:96", "-1 1:98");
}

// The trail is sent at 104, starts at 103 and stays two ticks behind. From 104 its stop is at 102. From
// 103, the first price after the call, it is at 101, and bar 2 ends at 102.
void the_price_at_the_call_of_a_trail() {
    compare(&Rules::trail_counts_call, {},
            minutes({still(100), ohlc(100, 104, 100, 104), ohlc(103, 103, 102, 102)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1);
                if (bar == 1) to.trail(103, 2);
            },
            "+1 1:100 2:102", "+1 1:100");
    // One that is sent with its entry counts the price at which its lot is booked. Bought at 100 with one tick of
    // slippage that is 101, so a stop two ticks behind lies at 99, where the bar ends, and it sells at 98. From 100
    // it would lie at 98. One tick behind, the stop lies at 100, and the opening itself meets it.
    Setting setting;
    setting.config.slippage = 1;
    const auto with_its_entry = [](double units, double ticks) {
        return [=](Sender& to, int bar) {
            if (bar != 0) return;
            to.order("entry", units);
            to.exit({"exit", "entry", 0, none, none, 100, ticks});
        };
    };
    compare(&Rules::trail_counts_call, setting, minutes({still(100), ohlc(100, 100, 99, 99)}),
            with_its_entry(1, 2), "+1 1:101 1:98", "+1 1:101");
    compare(&Rules::trail_counts_call, setting, minutes({still(100), ohlc(100, 101, 100, 101)}),
            with_its_entry(-1, 2), "-1 1:99 1:102", "-1 1:99");
    compare(&Rules::trail_counts_call, setting, minutes({still(100), ohlc(100, 102, 100, 102)}),
            with_its_entry(1, 1), "+1 1:101 1:99", "+1 1:101");
    // The trade at 94 jumps over the entry's limit, and the lot is booked at 96. The trail counts that 96, so its stop
    // lies at 95 and the same trade meets it. Had it counted the 94, it would start later and sell at 99.
    alike_by_prints({}, {100, 102, 94, 98, 110, 99},
                    [](Sender& to, int bar) {
                        if (bar != 0) return;
                        to.order("entry", 1, 96);
                        to.exit({"exit", "entry", 0, none, none, 95, 1});
                    },
                    "+1 1:96 1:94");
}

// The trail buys back a unit. With 0 as its best price its stop is at 2, and the next opening lies above
// that. Otherwise it waits for a price of 0.
void a_trail_that_starts_at_zero() {
    compare(&Rules::zero_start_is_none, {}, minutes({still(100), still(100), still(101)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1);
                if (bar == 1) to.trail(0, 2);
            },
            "-1 1:100 2:101", "-1 1:100");
    // On its way down to 0.4 a price comes to the tick of 0.
    compare(&Rules::zero_start_is_none, {}, minutes({still(100), still(100), still(101)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1);
                if (bar == 1) to.trail(0.4, 2);
            },
            "-1 1:100 2:101", "-1 1:100", true);
}

// Without a distance the stop lies at the best price: 103 at the start, and 105 at the highest price of
// the bar. Behind that one the way turns, and the first price beyond it trades.
void a_trail_without_a_distance() {
    compare(&Rules::trail_meets_at_best, {}, minutes({still(100), still(100), ohlc(100, 105, 99, 101)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1);
                if (bar == 1) to.trail(103, 0);
            },
            "+1 1:100 2:103", "+1 1:100 2:105");
    // Where such a trail starts, a limit is due. That one has its turn first, and it has no slippage.
    Setting setting;
    setting.config.slippage = 1;
    compare(&Rules::trail_meets_at_best, setting, minutes({still(100), still(100), ohlc(100, 105, 99, 101)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1);
                if (bar == 1) to.exit({"exit", "", 0, 103, none, 103, 0});
            },
            "+1 1:101 2:103", "+1 1:101 2:103");
    compare(&Rules::trail_meets_at_best, setting, minutes({still(100), still(100), ohlc(100, 101, 95, 99)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1);
                if (bar == 1) to.exit({"exit", "", 0, 97, none, 97, 0});
            },
            "-1 1:99 2:97", "-1 1:99 2:97");
}

// Prices with a tenth of a tick, in a run that counts them in ticks. The highest one is 102.6. A stop one tick behind
// it is at 101.6, and that stands on 101. The bar ends at 101.8, which counts as 102, and the next one comes to 101.
// Without the word the best price is the nearest tick, 103, and the stop at 102 trades in bar 1.
void a_best_price_between_two_ticks() {
    Setting setting;
    setting.move = 10;
    const auto behind = [](double units) {
        return [units](Sender& to, int bar) {
            if (bar != 0) return;
            to.order("entry", units);
            to.exit({"exit", "entry", 0, none, none, 100, 1});
        };
    };
    compare(&Rules::trail_meets_at_best, setting,
            minutes({still(100), ohlc(100, 102.6, 100, 101.8), ohlc(101.8, 101.8, 101.4, 101.4)}), behind(1),
            "+1 1:100 2:101", "+1 1:100 1:102", true);
    compare(&Rules::trail_meets_at_best, setting,
            minutes({still(100), ohlc(100, 100, 97.4, 98.2), ohlc(98.2, 98.6, 98.2, 98.6)}), behind(-1),
            "-1 1:100 2:99", "-1 1:100 1:98", true);
    // An opening at 100.4 counts as 100 and so comes to the start there. The trail begins with its start, not with the
    // opening, and a stop one tick behind that lies at 101. From 100.4 it would stand on 102.
    compare(&Rules::trail_meets_at_best, setting,
            minutes({still(100), ohlc(100, 102, 100, 102), ohlc(100.4, 102, 100.4, 102)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("entry", -1);
                if (bar == 1) to.exit({"exit", "entry", 0, none, none, 100, 1});
            },
            "-1 1:100 2:101", "-1 1:100 2:101", true);
    // Two trails for a unit each. The low at 97.4 counts as 97, where the second one starts. The way halts there, and
    // the first one sees that 97, too. Two ticks behind it its stop lies at 99, where the bar ends. From 97.4 it would
    // stand on 100.
    compare(&Rules::trail_meets_at_best, setting, minutes({still(100), ohlc(100, 100, 97.4, 99)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("entry", -2);
                to.exit({"near", "entry", 1, none, none, 100, 2});
                to.exit({"far", "entry", 1, none, none, 97, 20});
            },
            "-1 1:100 1:99, -1 1:100", "-1 1:100 1:99, -1 1:100", true);
    // A trail without a distance is sent at the close of 102. The opening at 100.1 takes its stop to 101, the next tick
    // up, and the low at 98.6 to 99. That is the tick of the low itself, so the stop has moved to the price there. It
    // buys where the way goes on, behind the pause at the low, and the run calculates at the high.
    setting.config.calc_on_order_fills = true;
    compare(&Rules::trail_meets_at_best, setting,
            minutes({still(100), ohlc(100, 102, 100, 102), ohlc(100.1, 103, 98.6, 103)}),
            [calculations = 0](Sender& to, int bar) mutable {
                if (bar == 0) to.order("entry", -1);
                if (bar == 1 && ++calculations == 2) to.exit({"exit", "entry", 0, none, none, 102, 0});
                if (bar == 2 && to.held() == 0) to.order("again", 1);
            },
            "-1 1:100 2:99, +1 2:103", "-1 1:100 2:99, +1 2:103", true);
}

// An opening that moves the stop of a trail to itself doesn't trade it in its own round. The stop has its
// turn where the way goes on, or at the next opening.
void a_stop_that_an_opening_moves_to_itself() {
    const auto exits_from = [](const std::string& entry, double start) {
        return Exit{"exit", entry, 0, none, none, start, 0};
    };
    // Two units are held, and the best price so far is 100. The opening at 103 trades the limit first, for one
    // of them. If the stop came first, it would take both, and the limit would open a short.
    compare(&Rules::trail_meets_at_best, {}, minutes({still(100), still(100), ohlc(103, 107, 100, 101)}),
            [&](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 2);
                if (bar != 1) return;
                to.exit(exits_from("buy", 100));
                to.order("part", -1, 102);
            },
            "+1 1:100 2:103, +1 1:100 2:103", "+1 1:100 2:103, +1 1:100 2:103");
    // An order at market and a stop of another call have their turns ahead of it as well.
    compare(&Rules::trail_meets_at_best, {}, minutes({still(100), still(100), ohlc(103, 107, 100, 101)}),
            [&](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 2);
                if (bar != 1) return;
                to.exit(exits_from("buy", 100));
                to.order("part", -1);
                to.order("more", 1, none, 102);
            },
            "+1 1:100 2:103, +1 1:100 2:103, +1 2:103", "+1 1:100 2:103, +1 1:100 2:103, +1 2:103");
    compare(&Rules::trail_meets_at_best, {}, minutes({still(100), still(100), ohlc(97, 100, 93, 99)}),
            [&](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -2);
                if (bar != 1) return;
                to.exit(exits_from("sell", 100));
                to.order("part", 1, 98);
            },
            "-1 1:100 2:97, -1 1:100 2:97", "-1 1:100 2:97, -1 1:100 2:97");

    // The opening at 102 jumps over the start at 101. The run calculates behind its fills, so the next purchase
    // comes at the first corner, at 99, and not at the opening.
    Setting setting;
    setting.config.calc_on_order_fills = true;
    compare(&Rules::trail_meets_at_best, setting, minutes({still(100), still(100), ohlc(102, 106, 99, 103)}),
            [&](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1);
                if (bar == 1) to.exit(exits_from("buy", 101));
                if (bar == 2 && to.held() == 0) to.order("again", 1);
            },
            "+1 1:100 2:102, +1 2:99", "+1 1:100 2:102, +1 2:99");
    // Sent at the close of 100, the stop lies there already when the next bar opens at 100. That is a price like
    // any other for it, and the run calculates there.
    compare(&Rules::trail_meets_at_best, setting, minutes({still(100), still(100), ohlc(100, 104, 97, 101)}),
            [&, calculations = 0](Sender& to, int bar) mutable {
                if (bar == 0) to.order("buy", 1);
                if (bar == 1 && ++calculations == 2) to.exit(exits_from("buy", 100));
                if (bar == 2 && to.held() == 0) to.order("again", 1);
            },
            "+1 1:100 2:100, +1 2:100", "+1 1:100 2:100, +1 2:97");

    // Bars of five minutes. Bar 2 closes at 104, and its minutes at 100. Bar 3 opens at 102.
    const Calls calls = [&](Sender& to, int bar) {
        if (bar == 0) to.order("buy", 1);
        if (bar == 1) to.exit(exits_from("buy", 103));
    };
    setting = Setting{};
    setting.chart = "5";
    setting.own = minutes({still(100), still(100), ohlc(100, 104, 100, 104), still(102)}, 5);
    std::vector<Bar> bars(15, still(100));
    bars.resize(20, still(102));
    compare(&Rules::trail_meets_at_best, setting, minutes(bars), calls, "+1 1:100 3:102", "+1 1:100 3:102");
    // Bar 2 opens at 104, and its first minute at 101.
    setting.own = minutes({still(100), still(100), ohlc(104, 104, 101, 101), still(101)}, 5);
    bars.assign(10, still(100));
    bars.resize(20, still(101));
    compare(&Rules::trail_meets_at_best, setting, minutes(bars), calls, "+1 1:100 2:101", "+1 1:100 2:101");
}

// Two stops on one tick. Three units are held from 100. One of them is under a trail that was sent first, and the
// other two have a stop. That of the trail comes into being where the trail starts, and anew at each tick it moves
// to, so it goes behind the one that stood there before.
void a_stop_that_moves_goes_behind() {
    // The trail starts at 101. Two ticks behind that its stop lies at 99.
    const Calls at_its_start = [](Sender& to, int bar) {
        if (bar != 0) return;
        to.order("entry", 3);
        to.exit({"one", "entry", 1, none, none, 101, 2});
        to.exit({"two", "entry", 2, none, 99});
    };
    const auto up_and_down = minutes({still(100), ohlc(100, 101, 98, 98)});
    compare(&Rules::trail_meets_at_best, {}, up_and_down, at_its_start,
            "+2 1:100 1:99, +1 1:100 1:99", "+1 1:100 1:99, +2 1:100 1:99");
    compare(&Rules::trail_meets_at_best, {}, minutes({still(100), ohlc(100, 102, 99, 102)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("entry", -3);
                to.exit({"one", "entry", 1, none, none, 99, 2});
                to.exit({"two", "entry", 2, none, 101});
            },
            "-2 1:100 1:101, -1 1:100 1:101", "-1 1:100 1:101, -2 1:100 1:101");
    // It runs from 100 on, three ticks behind. The other stop is sent at the close of bar 1, and then the high of 103
    // moves the first one to 100, too.
    compare(&Rules::trail_meets_at_best, {},
            minutes({still(100), ohlc(100, 101, 100, 101), ohlc(101, 103, 98, 98)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("entry", 3);
                if (bar == 0) to.exit({"one", "entry", 1, none, none, 100, 3});
                if (bar == 1) to.exit({"two", "entry", 2, none, 100});
            },
            "+2 1:100 2:100, +1 1:100 2:100", "+1 1:100 2:100, +2 1:100 2:100");
    // Here bar 1 goes to 103 itself, and nothing else has a turn on its way. The first stop has its new place at 100
    // before the calculation at the close sends the other one there.
    compare(&Rules::trail_meets_at_best, {},
            minutes({still(100), ohlc(100, 103, 100, 103), ohlc(103, 103, 98, 98)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("entry", 3);
                if (bar == 0) to.exit({"one", "entry", 1, none, none, 100, 3});
                if (bar == 1) to.exit({"two", "entry", 2, none, 100});
            },
            "+1 1:100 2:100, +2 1:100 2:100", "+1 1:100 2:100, +2 1:100 2:100");
    // On its tick a stop keeps its place, also when the best price goes on. From 101 it lies at 99, and from 101.4 at
    // 99.4, which is 99 as well. The other one has come between the two.
    Setting setting;
    setting.move = 10;
    compare(&Rules::trail_meets_at_best, setting,
            minutes({still(100), ohlc(100, 101, 100, 101), ohlc(101, 101.4, 98, 98)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("entry", 3);
                if (bar == 0) to.exit({"one", "entry", 1, none, none, 100, 2});
                if (bar == 1) to.exit({"two", "entry", 2, none, 99});
            },
            "+1 1:100 2:99, +2 1:100 2:99", "+1 1:100 2:99, +2 1:100 2:99", true);
    // One price can move several stops to one tick. Then the trail that was sent first goes first. Here that is the
    // one that only starts at 101. The other one runs from 100 on.
    compare(&Rules::trail_meets_at_best, {}, up_and_down,
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("entry", 3);
                to.exit({"one", "entry", 1, none, none, 101, 2});
                to.exit({"two", "entry", 2, none, none, 100, 2});
            },
            "+1 1:100 1:99, +2 1:100 1:99", "+1 1:100 1:99, +2 1:100 1:99");
    // It is the first one also if it has got another distance since. That call, at the close of bar 2, puts its stop at
    // 102, behind the one that stands there. In bar 3 the high of 110 moves both to 107.
    compare(&Rules::trail_meets_at_best, {},
            minutes({still(100), still(100), ohlc(100, 105, 100, 105), ohlc(105, 110, 104, 104)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("entry", 3);
                if (bar == 1) to.exit({"one", "entry", 1, none, none, 100, 2});
                if (bar == 1) to.exit({"two", "entry", 2, none, none, 100, 3});
                if (bar == 2) to.exit({"one", "entry", 1, none, none, 100, 3});
            },
            "+1 1:100 3:107, +2 1:100 3:107", "+2 1:100 3:107, +1 1:100 3:107");
    // Of two lots the trail that began first goes first, whichever was sent first: the limit at 99 sells at the opening
    // of bar 1, at 100, and the stop at 99 on the way. Bar 2 opens at 94, beyond the start of both trails, and without
    // a distance they buy there. Each exit closes the lot of its own order. docs/order-machine.md, rule 12e: "Look in
    // the order the trails began", and each of these began with its lot. Red before: the two units went first.
    Setting by_name;
    by_name.config.close_entries_rule_any = true;
    compare(&Rules::trail_meets_at_best, by_name, minutes({still(100), ohlc(100, 100, 98, 98), still(94)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("late", -2, none, 99);
                to.exit({"one", "late", 0, none, none, 95, 0});
                to.order("early", -3, 99);
                to.exit({"two", "early", 0, none, none, 95, 0});
            },
            "-3 1:100 2:94, -2 1:99 2:94", "-3 1:100, -2 1:99");
    // The exit of the older lot is called at the close of bar 1. There the trail of the younger one has begun already,
    // and so that goes first.
    compare(&Rules::trail_meets_at_best, by_name, minutes({still(100), ohlc(100, 100, 98, 98), still(94)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("late", -2, none, 99);
                if (bar == 0) to.exit({"one", "late", 0, none, none, 95, 0});
                if (bar == 0) to.order("early", -3, 99);
                if (bar == 1) to.exit({"two", "early", 0, none, none, 95, 0});
            },
            "-2 1:99 2:94, -3 1:100 2:94", "-3 1:100, -2 1:99");
    // Two orders may fill on a day. The second one is the stop for two units, and the stop of the trail, which is due
    // at 99 as well, still sells its unit there. The account makes its close at the next price where the way halts, for
    // what is held then, and that is nothing. Without the word the trail's unit is the second fill, and the other two
    // go there, too. Where the stop is for one unit, the account closes the third one at 98.
    setting = Setting{};
    setting.risk.emplace().max_fills_per_day = 2;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    compare(&Rules::trail_meets_at_best, setting, up_and_down, at_its_start,
            "+2 1:100 1:99, +1 1:100 1:99", "+1 1:100 1:99, +2 1:100 1:99");
    alike(setting, up_and_down,
          [](Sender& to, int bar) {
              if (bar != 0) return;
              to.order("entry", 3);
              to.exit({"one", "entry", 1, none, none, 101, 2});
              to.exit({"two", "entry", 1, none, 99});
          },
          "+1 1:100 1:99, +1 1:100 1:99, +1 1:100 1:98");
}

// A trail over a list of entries has run up to 101 with the first of them. That one has gone, and the trail waits. The
// next one is bought at the opening of 105, behind a stop for two other units that was sent there. The way begins at
// 105 and takes the stop of the trail there, too. So that one goes "behind the stops of its batch that stood on that
// tick before" (docs/pages/native-engine.md, trail_meets_at_best).
void a_trail_that_meets_its_next_lot() {
    // Its close takes all that is held of the list.
    struct Lister final : Host {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner))
                terms.units = facts.scope_exposure_units;
            return terms;
        }
    };
    const auto bars = minutes({still(100), still(101), ohlc(105, 105, 95, 95)});
    const auto stop_at = [](no::Request request, double level) {
        request.trigger = no::Stop{level};
        request.batch = 1;
        return request;
    };
    for (const bool later : {true, false}) {
        no::CohortHandle list;
        bool gone = false, back = false;
        Lister host;
        host.calculation = [&](Host& to) {
            const double here = to.current_execution_point()->price;
            if (to.calculations == 1) {
                list = to.cohort_open();
                to.cohort_add(list, put(to, tx(1, "first")));
                no::Request trail{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "trail", ""};
                trail.owner = no::BindCohort{list};
                trail.trigger = no::Trail{0};
                trail.batch = 1;
                put(to, trail);
                put(to, stop_at(tx(2, "two"), 101));
                put(to, stop_at(tx(1, "one"), 105));
            } else if (here == 101 && !std::exchange(gone, true)) {
                apply(to, put(to, reduce(1)));
            } else if (here == 105 && !std::exchange(back, true)) {
                put(to, stop_at(reduce(2), 105));
                const auto next = put(to, tx(1, "next"));
                to.cohort_add(list, next);
                apply(to, next);
            }
        };
        auto setup = spec("next-lot");
        setup.calculation = NativeCalculationTrigger::EachStopWithFills;
        setup.order_rules.trail_meets_at_best = true;
        setup.order_rules.fills_told_at_next_price = later;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        expect(host, "+1 0:100 1:101, +2 1:101 2:105, +1 2:105 2:105, +1 2:105",
               later ? "the program" : "the program that hears at once");
    }
}

// Nobody has sent a stop that moves, so it brings no look of its own. The trail goes on with every bar, and nothing
// else is sent. Only a library with assertions counts its rounds.
void a_stop_that_moves_brings_no_look() {
    std::vector<Bar> bars{still(100)};
    for (int price = 100; price < 110; ++price) bars.push_back(ohlc(price, price + 1, price, price + 1));
    bars = minutes(std::move(bars));
    const Calls calls = [](Sender& to, int bar) {
        if (bar != 0) return;
        to.order("entry", 1);
        to.exit({"exit", "entry", 0, none, none, 100, 2});
    };
    Script script({}, calls);
    run_script(script, {}, bars);
    auto setup = taken_over(script, {}, bars);
    std::uint64_t rounds[2]{};
    for (const bool on : {false, true}) {
        setup.order_rules.trail_meets_at_best = on;
        Program program(calls);
        order_action::TradeWork work;
        auto* const before = std::exchange(order_action::TradeWork::active, &work);
        run_program(program, setup, bars);
        order_action::TradeWork::active = before;
        expect(program, "+1 1:100", "the program");
        rounds[on] = work.rounds;
    }
    if (rounds[0] != rounds[1])
        std::printf(" %d rounds with the word and %d without it\n", int(rounds[1]), int(rounds[0]));
    CHECK(rounds[0] == rounds[1]);
}

// The bar goes up to 104 first. Buying 2 ends the order that sells 3, or leaves it 3 - 2 = 1.
void the_other_side_of_a_group() {
    compare(&Rules::group_ends_other_side, {}, minutes({still(100), ohlc(100, 104, 95, 98)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("buy", 2, none, 103, 1, true);
                to.order("sell", -3, none, 97, 1, true);
            },
            "+2 1:103", "+1 1:103 1:97, +1 1:103");
}

// Buying needs a margin and selling none. A script's run has the word on where the tick is an even
// number of price steps.
void the_side_without_a_margin() {
    Setting setting;
    setting.config.margin_long = 100;
    setting.tick = setting.move = 2;
    compare(&Rules::free_side_shut, setting, minutes({still(100), still(100)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1);
            },
            "", "-1 1:100");
}

// One side needs half of its worth, and the other one has no margin. Twenty units of that one are worth 2,000, and
// there are 1,000. No money is asked for them. Where they have lost 60 each, 200 more than there is, no margin call
// comes. The other side has its own: twenty long units need 950 at 95 and have 900, and 4 * floor(50 / 47.5) = 4 are
// called. Short ones need 1,050 at 105, and 4 * floor(150 / 52.5) = 8. Red before: a program could not set that up.
void a_side_that_has_no_margin() {
    for (const int side : {1, -1}) {
        Setting setting;
        setting.config.initial_capital = 1000;
        (side > 0 ? setting.config.margin_long : setting.config.margin_short) = 50;
        const auto at = [side](double from_100) { return still(100 + side * from_100); };
        alike(setting, minutes({at(0), at(0), at(60), at(0), at(0), at(-5)}),
              [side](Sender& to, int bar) {
                  if (bar == 0) to.order("free", -20 * side);
                  if (bar == 3) to.order("turn", 40 * side);
              },
              side > 0 ? "-20 1:100 4:100, +4 4:100 5:95, +16 4:100"
                       : "+20 1:100 4:100, -8 4:100 5:105, -12 4:100");
    }
}

// Ten units on the side without a margin have lost 200, and the account had 100. A close is asked for no money there,
// the script's nor the program's Reduce. A market order for the same ten would be refused.
void a_close_of_an_account_below_zero() {
    for (const int side : {1, -1}) {
        Setting setting;
        setting.config.initial_capital = 100;
        (side > 0 ? setting.config.margin_long : setting.config.margin_short) = 25;
        const auto at = [side](double from_100) { return still(100 + side * from_100); };
        alike(setting, minutes({at(0), at(0), at(20), at(20)}),
              [side](Sender& to, int bar) {
                  if (bar == 0) to.order("free", -10 * side);
                  if (bar == 2) to.close_all();
              },
              side > 0 ? "-10 1:100 3:120" : "+10 1:100 3:80");
    }
}

// Half of the worth is required. Of fifty units from 100 and fifty from 200, sixty are sold at 190. Behind
// the first lot the other one needs 50 * 190 / 2 = 4,750, and without what the first has won there is 5,000 -
// 50 * 10 = 4,500. The 250 are the margin of 2.6 units, and a call sells four times two. Behind the whole order
// nothing is missing: 5,000 + 50 * 90 - 50 * 10 = 9,000 for the 40 * 190 / 2 = 3,800 of the last forty.
void a_call_between_two_lots() {
    Setting setting;
    setting.config.initial_capital = 5000;
    setting.config.margin_long = setting.config.margin_short = 50;
    compare(&Rules::looks_after_each_lot, setting,
            minutes({still(100), ohlc(100, 200, 100, 200), still(200), still(190)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("first", 50);
                if (bar == 1) to.order("second", 50);
                if (bar == 2) to.order("part", -60);
            },
            "+50 1:100 3:190, +10 2:200 3:190, +8 2:200 3:190, +32 2:200",
            "+50 1:100 3:190, +10 2:200 3:190, +40 2:200");
}

NativeRiskLimits a_day_may_lose(double money) {
    NativeRiskLimits limits;
    limits.max_intraday_loss = NativeLossLimit{money, false};
    limits.action = NativeRiskAction::FlattenAndBlock;
    return limits;
}

// The same orders. The day began with 5,000, and behind the first lot the account has the 4,500 from above. A
// day may lose 400, so the last forty are closed where the way goes on from the opening.
void a_loss_between_two_lots() {
    Setting setting;
    setting.config.initial_capital = 5000;
    setting.risk = a_day_may_lose(400);
    compare(&Rules::looks_after_each_lot, setting,
            minutes({still(100), ohlc(100, 200, 100, 200), still(200), ohlc(190, 195, 190, 195)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("first", 50);
                if (bar == 1) to.order("second", 50);
                if (bar == 2) to.order("part", -60);
            },
            "+50 1:100 3:190, +10 2:200 3:190, +40 2:200 3:190",
            "+50 1:100 3:190, +10 2:200 3:190, +40 2:200");
}

// The whole worth is required, and an order costs 1.
Setting all_that_it_is_worth() {
    Setting setting;
    setting.config.initial_capital = 10000;
    setting.config.margin_long = setting.config.margin_short = 100;
    setting.config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    setting.config.commission_value = 1;
    return setting;
}

// A hundred units from 100 need 10,000, and the fee is missing. No price ends the money of such a long. Four
// times the margin of a hundredth of a unit is no whole step, but a call can sell at least one unit.
void a_call_for_a_part_of_a_unit() {
    for (const Word word : {&Rules::margin_call_without_level, &Rules::margin_call_whole_unit})
        compare(word, all_that_it_is_worth(), minutes({still(100), still(100)}),
                [](Sender& to, int bar) {
                    if (bar == 0) to.order("buy", 100);
                },
                "+1 1:100 1:100, +99 1:100", "+100 1:100");
}

// The limit trades on the way down, and its fee is missing. The account finds that at the low, and the call
// trades where the way goes on from there. Or it finds it right behind the fill, and the call trades there.
void an_order_of_the_account_that_waits() {
    compare(&Rules::account_closes_wait, all_that_it_is_worth(), minutes({still(100), ohlc(103, 103, 98, 99)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 100, 100);
            },
            "+1 1:100 1:98, +99 1:100", "+1 1:100 1:100, +99 1:100");
    // The run may lose 100. The stop sells five of ten units at 85, where 10 * 15 = 150 are lost. The close of
    // the other five waits for the low in the same way. For a short the stop is at 115, and the high at 120.
    Setting setting;
    setting.risk.emplace().max_drawdown = NativeLossLimit{100, false};
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    compare(&Rules::account_closes_wait, setting, minutes({still(100), still(100), ohlc(100, 100, 80, 81)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 10);
                if (bar == 1) to.order("stop", -5, none, 85);
            },
            "+5 1:100 2:85, +5 1:100 2:80", "+5 1:100 2:85, +5 1:100 2:85");
    compare(&Rules::account_closes_wait, setting, minutes({still(100), still(100), ohlc(100, 120, 100, 119)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -10);
                if (bar == 1) to.order("stop", 5, none, 115);
            },
            "-5 1:100 2:115, -5 1:100 2:120", "-5 1:100 2:115, -5 1:100 2:115");
}

// A fill on the way leaves the money short at its own price. Where that way ends the account looks before the
// call has its turn, and counts it anew. Without the word the call trades right behind the fill.
void a_call_that_a_fill_on_the_way_brings() {
    // All of the 1,000 buy ten at 100. The bar opens beyond the limit, and on its way down the ten cost 1,200.
    // The 200 are the margin of 1.7 units at 120, and a call sells four times one. At 90 there are 1,000 - 300
    // for 900. The 200 are the margin of 2.2 units there, and eight are called.
    Setting setting;
    setting.config.initial_capital = 1000;
    setting.config.margin_long = setting.config.margin_short = 100;
    const Calls all_the_money = [](Sender& to, int bar) {
        if (bar == 0) to.order("buy", 10, 120);
    };
    compare(&Rules::account_closes_wait, setting, minutes({still(100), ohlc(150, 160, 90, 100)}), all_the_money,
            "+8 1:120 1:90, +2 1:120", "+4 1:120 1:120, +6 1:120");
    // Fed by prints the call of the first look has its turn at the next print, before the account looks there.
    alike_by_prints(setting, {150, 160, 120, 90, 100}, all_the_money, "+4 1:120 1:90, +6 1:120");
    // A sale costs less the lower it trades, so here two stops have the whole money each. Behind the second one
    // 17 units need 1,360 at 80, and there are 1,000 + 10 * 10. The 260 are 3.25 units, and twelve are called. At
    // 75 there are 1,185 for 1,275. The 90 are the margin of 1.2 units, and four are called.
    const Calls twice_the_money = [](Sender& to, int bar) {
        if (bar != 0) return;
        to.order("first", -10, none, 90);
        to.order("second", -7, none, 80);
    };
    compare(&Rules::account_closes_wait, setting, minutes({still(100), ohlc(100, 101, 75, 78)}), twice_the_money,
            "-4 1:90 1:75, -6 1:90, -7 1:80", "-10 1:90 1:80, -2 1:80 1:80, -5 1:80");
    alike_by_prints(setting, {100, 90, 80, 75, 78}, twice_the_money, "-10 1:90 1:75, -2 1:80 1:75, -5 1:80");
}

// The bar turns, or ends, exactly at the price of a stop for one unit and of a limit for two. The stop goes
// first, whichever was sent first. It opens a unit, and the limit closes that and opens one on its own side.
void a_stop_and_a_limit_at_a_corner() {
    const struct {
        Bar bar;
        int stop; // the units of the stop; the limit has two on the other side
        const char* trades;
    } rows[]{{ohlc(100, 101, 97, 99), -1, "-1 1:97 1:97, +1 1:97"},
             {ohlc(100, 101, 97, 97), -1, "-1 1:97 1:97, +1 1:97"},
             {ohlc(100, 103, 99, 101), 1, "+1 1:103 1:103, -1 1:103"},
             {ohlc(100, 103, 99, 103), 1, "+1 1:103 1:103, -1 1:103"}};
    for (const auto& row : rows)
        for (const bool stop_first : {true, false})
            alike({}, minutes({still(100), row.bar}),
                  [&](Sender& to, int bar) {
                      if (bar != 0) return;
                      const double price = row.stop < 0 ? row.bar.low : row.bar.high;
                      if (stop_first) to.order("stop", row.stop, none, price);
                      to.order("limit", -2 * row.stop, price);
                      if (!stop_first) to.order("stop", row.stop, none, price);
                  },
                  row.trades);
}

// Half of the worth is required, and a hundred units from 100 have just that. The bar turns exactly at the price
// of a stop for ten of them. The stop goes first, and then the account looks: at 90 there are 5,000 - 1,000 for
// 90 * 90 / 2 = 4,050, and the 50 are the margin of 1.1 units. Four are called. At 110 there are 4,000 for
// 90 * 110 / 2 = 4,950, and 950 are the margin of 17.2 units: 68. The call trades at the same price.
void a_stop_and_a_waiting_call_at_a_corner() {
    Setting setting;
    setting.config.initial_capital = 5000;
    setting.config.margin_long = setting.config.margin_short = 50;
    const auto run = [&](int side, const Bar& bar, double stop, const char* trades) {
        alike(setting, minutes({still(100), still(100), bar}),
              [&](Sender& to, int at) {
                  if (at == 0) to.order("held", 100 * side);
                  if (at == 1) to.order("stop", -10 * side, none, stop);
              },
              trades);
    };
    run(1, ohlc(100, 101, 90, 95), 90, "+10 1:100 2:90, +4 1:100 2:90, +86 1:100");
    run(-1, ohlc(100, 110, 99, 105), 110, "-10 1:100 2:110, -68 1:100 2:110, -22 1:100");
}

// The same prices on the other side of 100.
std::vector<Bar> mirrored(std::vector<Bar> bars) {
    for (auto& bar : bars)
        bar = {200 - bar.open, 200 - bar.low, 200 - bar.high, 200 - bar.close, bar.volume, bar.timestamp};
    return bars;
}

// A stop at 108, or at 92, opens ten units, and one farther away opens one more. The close of bar 1 cancels that
// one if nothing is held there.
Calls ten_and_one_more(int side) {
    return [side](Sender& to, int bar) {
        if (bar == 0) to.order("ten", 10 * side, none, 100 + 8 * side);
        if (bar == 0) to.order("more", side, none, 100 + 20 * side);
        if (bar == 1 && to.held() == 0) to.cancel("more");
    };
}

// The ten units come on the last way of bar 1, and at its close they have lost 120. The closing calculation still
// sees them, so it leaves the other order alone. Behind it they are closed, at that price. Without the word they
// are gone before it.
void a_limit_that_is_reached_at_the_close() {
    Setting setting;
    setting.risk = a_day_may_lose(100);
    const auto bars = minutes({still(100), ohlc(100, 110, 95, 96), ohlc(97, 120, 97, 120)});
    compare(&Rules::account_closes_wait, setting, bars, ten_and_one_more(1),
            "+10 1:108 1:96, +1 2:120", "+10 1:108 1:96");
    compare(&Rules::account_closes_wait, setting, mirrored(bars), ten_and_one_more(-1),
            "-10 1:92 1:104, -1 2:80", "-10 1:92 1:104");
    // One fill is allowed on a day, and it comes in the round behind the closing calculation. No turn is left
    // there, so the close waits for the next opening.
    Setting on_close;
    on_close.config.process_orders_on_close = true;
    on_close.risk.emplace().max_fills_per_day = 1;
    on_close.risk->action = NativeRiskAction::FlattenAndBlock;
    compare(&Rules::account_closes_wait, on_close, minutes({still(100), ohlc(102, 103, 101, 101)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 10);
            },
            "+10 0:100 1:102", "+10 0:100 0:100");
}

// Half of a position's worth is required.
Setting half_of_its_worth(double money) {
    Setting setting;
    setting.config.initial_capital = money;
    setting.config.margin_long = setting.config.margin_short = 50;
    return setting;
}

// What is sent at the close of bar 0: at market, or with a stop on its own side of 100.
Calls opens(double units, double from_100 = 0) {
    return [=](Sender& to, int bar) {
        if (bar == 0) to.order("in", units, none, from_100 != 0 ? 100 + from_100 : none);
    };
}

// Bars of five minutes out of bars of one. What the account has to sell where one minute closes trades where the
// next one opens, at 96 or 104. The stop opens the units on the way, and at 97 eighteen from 108 need 873 and have
// 1,000 - 18 * 11 = 802: 4 * floor(71 / 48.5) = 4. At 103 eighteen sold at 92 need 927: 4 * floor(125 / 51.5) = 8.
void an_order_of_the_account_between_two_minutes() {
    auto setting = half_of_its_worth(1000);
    setting.chart = "5";
    std::vector<Bar> bars(5, still(100));
    bars.push_back(ohlc(100, 110, 96, 97));
    bars.push_back(ohlc(96, 98, 96, 98));
    bars.resize(10, still(98));
    bars = minutes(bars);
    compare(&Rules::account_closes_wait, setting, bars, opens(18, 8),
            "+4 1:108 1:96, +14 1:108", "+4 1:108 1:97, +14 1:108");
    compare(&Rules::account_closes_wait, setting, mirrored(bars), opens(-18, -8),
            "-8 1:92 1:104, -10 1:92", "-8 1:92 1:103, -10 1:92");
    // Now a day may lose 100, and ten units have lost 110.
    setting.risk = a_day_may_lose(100);
    compare(&Rules::account_closes_wait, setting, bars, opens(10, 8), "+10 1:108 1:96", "+10 1:108 1:97");
    compare(&Rules::account_closes_wait, setting, mirrored(bars), opens(-10, -8), "-10 1:92 1:104", "-10 1:92 1:103");
}

// Bar 2 opens at 95, and its minutes stand at 97. At 95 twenty units need 950 and have 1,000 - 20 * 5 = 900:
// 4 * floor(50 / 47.5) = 4. They are sold where the first minute opens, before anybody looks there, for at 97 the
// account would count one. On the other side twenty need 1,050 at 105: 4 * floor(150 / 52.5) = 8, and 4 at 103.
void an_order_of_the_account_at_the_charts_own_open() {
    auto setting = half_of_its_worth(1000);
    setting.chart = "5";
    auto bars = std::vector<Bar>(10, still(100));
    bars.resize(15, still(97));
    bars = minutes(bars);
    const auto chart = minutes({still(100), still(100), ohlc(95, 97, 95, 97)}, 5);
    for (const bool limited : {false, true}) {
        // At their first price both have lost 100. The limit closes everything.
        if (limited) setting.risk = a_day_may_lose(90);
        setting.own = chart;
        compare(&Rules::account_closes_wait, setting, bars, opens(20),
                limited ? "+20 1:100 2:97" : "+4 1:100 2:97, +16 1:100",
                limited ? "+20 1:100 2:95" : "+4 1:100 2:95, +16 1:100");
        setting.own = mirrored(chart);
        compare(&Rules::account_closes_wait, setting, mirrored(bars), opens(-20),
                limited ? "-20 1:100 2:103" : "-8 1:100 2:103, -12 1:100",
                limited ? "-20 1:100 2:105" : "-8 1:100 2:105, -12 1:100");
    }
}

constexpr std::int64_t day = 1440 * minute;

struct Print {
    int bar; // of one minute, so in a longer chart it is a minute
    double price;
    int days = 0; // since bar 0
};

// Bar 0 has gone by at 100, and single trades make the bars behind it. A bar has so many minutes. With
// `marks` the feed says at each trade that the chart shows it.
void play(NativeStrategyHost& host, const std::vector<Print>& prints, int chart = 1, bool marks = false) {
    const auto first = minutes(std::vector<Bar>(chart, still(100)));
    CHECK(host.stream_begin(first.data(), chart, "1", std::to_string(chart)));
    std::int64_t number = 0;
    for (const auto& print : prints) {
        const auto time = T + print.days * day + print.bar * minute + ++number;
        CHECK(host.stream_push_tick({time, static_cast<std::uint64_t>(number), print.price, 1}));
        if (marks) CHECK(host.stream_push_calculation(print.price, time));
    }
    CHECK(host.stream_end(true));
    if (!host.last_error().empty()) std::printf(" a live run: %s\n", host.last_error().c_str());
    CHECK(host.last_error().empty());
}

// compare() with single trades. A script without calc_on_every_tick meets each of them, too. With every
// word on, the last orders that trade have these names, in this turn. Only the stream has them: in a script's
// list of trades every margin call is a "Close position order".
void compare_live(Word word, const Setting& setting, const std::vector<Print>& prints, const Calls& calls,
                  const std::string& on, const std::string& off, const std::string& last = "",
                  NativePriceGrid grid = NativePriceGrid::None,
                  NativeGridRounding rounding = NativeGridRounding::HalfUp) {
    const auto all_on = [&](const NativeStrategyHost& host, const char* who) {
        expect(host, on, who);
        std::string names;
        for (int i = 0; i < host.stream_order_actions_len(); ++i)
            names += ", " + host.stream_order_action_at(i).order_id;
        const bool same = names.size() >= last.size() && names.substr(names.size() - last.size()) == last;
        if (!same) std::printf(" %s trades%s and not \"%s\" at last\n", who, names.c_str(), last.c_str());
        CHECK(same);
    };
    Script script(setting, calls);
    play(script, prints);
    all_on(script, "the script");
    auto setup = taken_over(script, setting, {});
    CHECK(setup.order_rules.*word);
    setup.report_policy = NativeReportPolicy::HostRecorded; // this program marks no point of a report
    setup.price_grid = grid;
    setup.grid_rounding = rounding;
    for (const bool stays : {true, false}) {
        setup.order_rules.*word = stays;
        Program program(calls);
        REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
        play(program, prints);
        if (stays) all_on(program, "the program");
        else expect(program, off, "the program without the word");
    }
}

// A child that doesn't see the trade of its entry (NativeArmFirstMatch::AfterArmPrint) meets the next one first. That
// is 115, beyond the 110 + 2 that its limit waits for: "A print beyond a waiting limit fills it at that better price if
// it opens a bar or is the first price the limit meets" (docs/pages/native-engine.md). Had it seen the trade at 104, it
// would sell at 110.
void a_child_that_does_not_see_its_fill() {
    Host host;
    host.calculation = [](Host& to) {
        if (to.calculations != 1) return;
        auto entry = tx(1, "entry");
        entry.trigger = no::Stop{104};
        auto target = reduce(1, "target");
        target.trigger = no::Limit{110};
        target.owner = no::WaitForApplied{put(to, entry), no::NativeArmVisibility::Working,
                                          no::NativeArmFirstMatch::AfterArmPrint};
        put(to, target);
    };
    auto setup = spec("behind-its-fill");
    setup.limit_fill_penetration_ticks = 2;
    setup.price_tick = 1;
    setup.order_rules.limit_level_at_start = true;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    play(host, {{1, 100}, {1, 104}, {1, 115}});
    expect(host, "+1 1:104 1:115", "the program");
}

// The trade at 98 meets the stop, and the limit at 96 waits for 96 + 2 = 98. The trade at 104 fills an entry, and the
// limit of its exit waits for 102 + 2 = 104. Each trades at its own price. Where levels count in ticks, 98 counts from
// 97.5 on and 104 from 103.5, so neither trade lies at the price from which the limit counts.
void a_trade_at_the_price_that_a_limit_waits_for() {
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 2;
    constexpr auto in_ticks = NativePriceGrid::QuantizeFillsAndTriggers;
    compare_live(&Rules::limit_level_at_start, setting, {{1, 100}, {1, 98}},
                 [](Sender& to, int bar) {
                     if (bar == 0) to.order("sell", -1, 96, 98);
                 },
                 "-1 1:96", "-1 1:98", "", in_ticks);
    compare_live(&Rules::limit_level_at_start, setting, {{1, 100}, {1, 104}},
                 [](Sender& to, int bar) {
                     if (bar != 0) return;
                     to.enter("buy", 1, none, 104);
                     to.exit({"exit", "buy", 0, 102});
                 },
                 "+1 1:104 1:102", "+1 1:104 1:104", "", in_ticks);
}

// The trade at 2 comes from -1. It has jumped over 0, so the limit there isn't seen and has its turn behind the look of
// the account, as on the way of a bar: "What it runs past there has its turn where the way halts next"
// (docs/pages/native-engine.md, zero_level_unseen). Ten units are sold at 0. The next look is at 1. There they need
// 10 * 1 / 2 = 5, and 25 - 10 = 15 are left. Without the word the limit goes ahead of the look at 2, where they need 10
// and 5 are left. So all ten are called, and they trade at 1. Red before: the program called them with the word, too.
void a_trade_that_jumps_over_zero() {
    compare_live(&Rules::zero_level_unseen, half_of_its_worth(25), {{1, -1}, {2, -1}, {2, 2}, {2, 1}},
                 [](Sender& to, int bar) {
                     if (bar == 1) to.order("sell", -10, 0);
                 },
                 "-10 2:0", "-10 2:0 2:1", "sell");
    // The exit of such an entry comes with its fill, so it has met the trade at 2: "a later print that jumps over the
    // limit fills it at the limit's own price" (the same page), 3 below 0 and not 5.
    compare_live(&Rules::zero_level_unseen, {}, {{1, -1}, {2, -1}, {2, 2}, {2, -5}},
                 [](Sender& to, int bar) {
                     if (bar != 1) return;
                     to.enter("in", -1, 0, none);
                     to.exit({"out", "in", 0, -3});
                 },
                 "-1 2:0 2:-3", "-1 2:0 2:-3");
    // Two orders may fill on a day, and the stop at 0 is the second. "The fill that reaches it only notes it. The close
    // is made at the next look" (docs/order-machine.md, rule 22). That is at 3, so the close trades at 4. Red before:
    // the program looked once more at 2, and closed at 3.
    Setting setting;
    setting.risk.emplace().max_fills_per_day = 2;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    const auto second_at_zero = [&setting](double start, const char* on, const char* off) {
        compare_live(&Rules::zero_level_unseen, setting, {{1, -1}, {2, -1}, {2, 2}, {2, 3}, {2, 4}},
                     [start](Sender& to, int bar) {
                         if (bar != 1) return;
                         to.order("in", 1);
                         to.order("more", 1, none, 0);
                         if (!std::isnan(start)) to.exit({"out", "more", 0, none, none, start, 5});
                     },
                     on, off);
    };
    second_at_zero(none, "+1 2:-1 2:4, +1 2:2 2:4", "+1 2:-1 2:3, +1 2:2 2:3");
    // Now the lot of that stop has a trail that starts at 2 itself, and "a start at the trade itself is a pause as on a
    // made bar" (the same page, rule 12g). So the account looks there once more, and the close trades at 2. No recording
    // has it: the measure is a script's run. Red before: the program closed at 4 here, too.
    second_at_zero(2, "+1 2:-1 2:2, +1 2:2 2:2", "+1 2:-1 2:2, +1 2:2 2:2");
}

// "The end of a bar is such a state too" (docs/order-machine.md, rule 13), so the account looks there as well. An order
// can have traded behind its look at the last trade. What it finds missing trades behind the closing calculation. Red
// before: a program's account looked again at the next trade, and here there is none.
void an_end_of_a_bar_behind_its_last_trade() {
    // The limit at 0 trades behind the look at 2. Ten units need 10 there and have 25 - 20 = 5, so all are called.
    const std::vector<Print> prints{{1, -1}, {2, -1}, {2, 2}};
    const Calls sells = [](Sender& to, int bar) {
        if (bar == 1) to.order("sell", -10, 0);
    };
    compare_live(&Rules::zero_level_unseen, half_of_its_worth(25), prints, sells, "-10 2:0 2:2", "-10 2:0 2:2");
    // Now a day may lose 15, and they have lost 20. The program hears of that limit first and then of its close.
    Setting limited;
    limited.risk = a_day_may_lose(15);
    compare_live(&Rules::zero_level_unseen, limited, prints, sells, "-10 2:0 2:2", "-10 2:0 2:2");
    Script script(limited, sells);
    play(script, prints);
    auto setup = taken_over(script, limited, {});
    setup.report_policy = NativeReportPolicy::HostRecorded;
    setup.event_retention = NativeEventRetention::Full;
    Program program(sells);
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    play(program, prints);
    std::string heard;
    for (const auto& row : program.native_events(0)) {
        if (!row.command) continue;
        if (std::holds_alternative<no::ExecutionAppliedEvent>(*row.command)) heard += "fill ";
        if (std::holds_alternative<no::NativeRiskEvent>(*row.command)) heard += "limit ";
    }
    CHECK(heard == "fill limit fill ");
    // It needs no price at 0. The trail runs from 101 without a distance. The trade at 104 moves its stop to itself, so
    // ten of the twenty units go there behind the look, and a unit costs 80 in fees. The other ten need 10 * 52 = 520
    // and have 2,700 - 30 * 80 + 20 * 4 = 380: 4 * floor(140 / 52) = 8.
    auto setting = half_of_its_worth(2700);
    setting.config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
    setting.config.commission_value = 80;
    const std::string called = "+10 1:100 2:104, +8 1:100 2:104, +2 1:100";
    compare_live(&Rules::zero_level_unseen, setting, {{1, 100}, {1, 101}, {2, 104}},
                 [](Sender& to, int bar) {
                     if (bar == 0) to.enter("in", 20, none, none);
                     if (bar == 1) to.exit({"out", "in", 10, none, none, 100, 0});
                 },
                 called, called);
}

// A trade at 0 has come to the level of the limit and has run past nothing. So both orders have their turn there, and
// "of those that can trade there, the one that was sent first" goes first (docs/pages/native-engine.md). Red before:
// where levels count in ticks the stop on the way to 0 waited for the look behind the orders, and the limit went first.
void a_trade_at_zero() {
    for (const int side : {-1, 1}) { // of the stop
        const std::string both = side < 0 ? "-1 1:0 1:0" : "+1 1:0 1:0";
        compare_live(&Rules::zero_level_unseen, {}, {{1, -5. * side}, {1, 0}},
                     [side](Sender& to, int bar) {
                         if (bar != 0) return;
                         to.order("stop", side, none, -2 * side);
                         to.order("limit", -side, 0);
                     },
                     both, both, "", NativePriceGrid::QuantizeFillsAndTriggers);
    }
}

// The second trade jumps over two limits that stand on one tick below zero: "a sell limit or a buy stop at -18.4
// stands on -19, a buy limit or a sell stop there on -18", and "a later print that jumps over the limit fills it at the
// limit's own price" (docs/pages/native-engine.md). Red before: the second one got the first one's level as it was
// written, so a purchase paid -19 and a sale got -18.
void a_trade_past_two_limits_below_zero() {
    for (const int side : {1, -1}) {
        const double tick = side > 0 ? -18 : -19;
        const std::string both = side > 0 ? "+1 1:-18, +1 1:-18" : "-1 1:-19, -1 1:-19";
        compare_live(&Rules::limit_level_at_start, {}, {{1, side > 0 ? -10. : -30.}, {1, side > 0 ? -30. : -10.}},
                     [side, tick](Sender& to, int bar) {
                         if (bar != 0) return;
                         to.order("first", side, -18.4);
                         to.order("second", side, tick);
                     },
                     both, both, "", NativePriceGrid::QuantizeFillsAndTriggers, NativeGridRounding::Directional);
    }
}

// A trail without a distance starts at 101, on the way from the trade at 100, and "a price at the stop trades it, also
// where that is the best price" (docs/pages/native-engine.md, trail_meets_at_best). So the way has met its stop at 101,
// and it sells at the trade, ahead of a limit there. Without the word it starts at the trade, and "a price at the best
// price leaves it alone; the first price beyond it ends the ride" (the same page), as in version 1.16.0. Red before:
// between two ticks the program sold at the trade behind, and on a tick behind the limit.
void a_trade_that_jumps_over_the_start_of_a_trail() {
    const auto trailed = [](double limit, double other) -> Calls {
        return [=](Sender& to, int bar) {
            if (bar != 0) return;
            to.enter("in", 3, none, none);
            to.exit({"out", "in", 0, limit, none, 101, 0});
            if (!std::isnan(other)) to.order("other", -1, other);
        };
    };
    compare_live(&Rules::trail_meets_at_best, {}, {{1, 100}, {1, 102.6}, {1, 100.6}}, trailed(none, none),
                 "+3 1:100 1:103", "+3 1:100 1:101", "", NativePriceGrid::QuantizeFillsAndTriggers);
    compare_live(&Rules::trail_meets_at_best, {}, {{1, 100}, {1, 103}, {1, 101}}, trailed(none, 102),
                 "+3 1:100 1:103, -1 1:102", "+1 1:100 1:102, +2 1:100 1:101");
    compare_live(&Rules::trail_meets_at_best, {}, {{1, 100}, {1, 103}, {1, 101}}, trailed(102, none),
                 "+3 1:100 1:103", "+3 1:100 1:102");
}

// The trail is sent at 101 and runs from there, without a distance. The opening of the next bar and each trade behind
// it take its stop along, behind the orders there: "The stop of a trail is an order of its own" (the same page). So the
// limit goes first and pays no slippage. Alone the stop sells at 104, one tick lower, and without the word at the first
// price beyond its best one. Red before: the stop went ahead of the limit, and that made 103.
void a_running_trail_at_a_trade() {
    Setting setting;
    setting.config.slippage = 1;
    const auto trailed = [](double limit) -> Calls {
        return [=](Sender& to, int bar) {
            if (bar == 0) to.enter("in", 1, none, none);
            if (bar == 1) to.exit({"out", "in", 0, limit, none, 100, 0});
        };
    };
    constexpr auto in_ticks = NativePriceGrid::QuantizeFillsAndTriggers;
    compare_live(&Rules::trail_meets_at_best, setting, {{1, 100}, {1, 101}, {2, 104}}, trailed(103),
                 "+1 1:101 2:104", "+1 1:101 2:104");
    compare_live(&Rules::trail_meets_at_best, setting, {{1, 100}, {1, 101}, {2, 102.6}, {2, 104}}, trailed(104),
                 "+1 1:101 2:104", "+1 1:101 2:104", "", in_ticks);
    compare_live(&Rules::trail_meets_at_best, setting, {{1, 100}, {1, 101}, {2, 102.6}, {2, 104}, {2, 103}},
                 trailed(none), "+1 1:101 2:103", "+1 1:101 2:102", "", in_ticks);
}

// What the account has to sell at one trade it sells at the next one, or without the word at once. Half of
// a position's worth is asked. There is one look at each trade: a second one would send a second call.
void an_order_of_the_account_at_single_trades() {
    Setting setting;
    setting.config.initial_capital = 1000;
    setting.config.margin_long = setting.config.margin_short = 50;
    // At 95 twenty units need 950 and have 1,000 - 20 * 5 = 900: 4 * floor(50 / 47.5) = 4.
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 95}, {1, 94}, {1, 96}},
                 [](Sender& to, int bar) {
                     if (bar == 0) to.order("buy", 20);
                 },
                 "+4 1:100 1:94, +16 1:100", "+4 1:100 1:95, +16 1:100", "Margin call 0");
    // At 105 they need 1,050 and have 900: 4 * floor(150 / 52.5) = 8.
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 105}, {1, 106}, {1, 104}},
                 [](Sender& to, int bar) {
                     if (bar == 0) to.order("sell", -20);
                 },
                 "-8 1:100 1:106, -12 1:100", "-8 1:100 1:105, -12 1:100", "Margin call 0");
    // Now a day may lose 90. At 95 it has lost 100, and only the close of the limit is sent. The next day buys
    // 18 at 94. At 90 they need 810 and have 880 - 18 * 4 = 808. That asks for one whole unit, and this is the
    // first margin call. Red before the change: at a single trade a program never asked for the loss of a day.
    // expectation corrected: Margin call 0 -> 1, because the look at 95 has taken the number 0: "every look at
    // which money is missing ... takes the next number, made or not" (docs/order-machine.md, rule 21; recorded).
    setting.risk.emplace().max_intraday_loss = NativeLossLimit{90, false};
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    compare_live(&Rules::account_closes_wait, setting,
                 {{1, 100}, {1, 95}, {1, 94}, {2, 94, 1}, {3, 94, 1}, {3, 90, 1}, {3, 91, 1}},
                 [](Sender& to, int bar) {
                     if (bar == 0) to.order("buy", 20);
                     if (bar == 2) to.order("again", 18);
                 },
                 "+20 1:100 1:94, +1 3:94 3:91, +17 3:94", "+20 1:100 1:95, +18 3:94", "Margin call 1");
}

// The trail of a short runs from its entry, and its start lies above the price. The account looks "where the way comes
// to the start of a trail for the first time, whether that trail runs already or not. That way is a bar's, or the one
// from a single trade to the next." What it sends there has its turn at that trade (looks_after_each_lot in
// include/pineforge/native_run_spec.hpp). No recording has a start between two live trades: the measure is a script's
// run. Red before: a program's account looked at the trades alone, and what it sent came one trade later.
void a_start_at_a_trade() {
    const auto trailed = [](double start) -> Calls {
        return [start](Sender& to, int bar) {
            if (bar != 0) return;
            to.enter("in", -20, none, none);
            to.exit({"out", "in", 0, none, none, start, 20});
        };
    };
    const auto setting = half_of_its_worth(1000);
    const auto called = [&](double start, const std::vector<Print>& prints, const char* waits, const char* off,
                            const char* name) {
        compare_live(&Rules::account_closes_wait, setting, prints, trailed(start), waits, off, name);
    };
    // At 102 twenty units need 1,020 and have 1,000 - 20 * 2 = 960: 4 * floor(60 / 51) = 4. At 103 they need 1,030 and
    // have 940: 4 * floor(90 / 51.5) = 4. The trade at 103 jumps over the first start and stands at the second one.
    for (const double start : {102., 103.})
        called(start, {{1, 100}, {1, 103}, {1, 104}}, "-4 1:100 1:103, -16 1:100", "-4 1:100 1:103, -16 1:100",
               "Margin call 0");
    // Now that trade opens a bar.
    called(103, {{1, 100}, {2, 103}, {2, 104}}, "-4 1:100 2:103, -16 1:100", "-4 1:100 2:103, -16 1:100",
           "Margin call 0");
    // The call from 103 waits for the next trade. On the way there, at 104, they need 1,040 and have 920:
    // 4 * floor(120 / 52) = 8. That is a new call: "every look at which money is missing ... takes the next number,
    // made or not" (docs/order-machine.md, rule 21; recorded).
    called(104, {{1, 100}, {1, 103}, {1, 105}}, "-8 1:100 1:105, -12 1:100", "-4 1:100 1:103, -16 1:100",
           "Margin call 1");
    // Two trails, and the trade at 105 comes past the starts of both. The call from 102 is still to trade at 104, so the
    // eight are counted for all twenty units there, too, and both calls have their turn at the trade. Red before: a
    // program's look at 104 took back the call from 102.
    const auto two_trails = [](Sender& to, int bar) {
        if (bar != 0) return;
        to.enter("in", -20, none, none);
        to.exit({"one", "in", 10, none, none, 102, 20});
        to.exit({"two", "in", 10, none, none, 104, 20});
    };
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 105}, {1, 106}}, two_trails,
                 "-4 1:100 1:105, -8 1:100 1:105, -8 1:100", "-8 1:100 1:105, -12 1:100",
                 "Margin call 0, Margin call 1");
    // Now a day may lose 60, and at 104 it has lost 80. The close of that limit is made there "for everything held then, and
    // it is never resized", and the call from 102 "still trades first" (the same page, rule 22). So the twenty close the
    // other sixteen and open four.
    auto both = setting;
    both.risk = a_day_may_lose(60);
    compare_live(&Rules::account_closes_wait, both, {{1, 100}, {1, 105}, {1, 106}}, two_trails,
                 "-4 1:100 1:105, -16 1:100 1:105, +4 1:105", "-20 1:100 1:105");
    // A day may lose 50, and at 103 it has lost 60. The close of that limit trades at 104, ahead of the limit there.
    // "A limit's close is made once", and "what opens later stays" (the same page, rule 22).
    Setting limited;
    limited.risk = a_day_may_lose(50);
    compare_live(&Rules::account_closes_wait, limited, {{1, 100}, {1, 104}, {1, 105}},
                 [&](Sender& to, int bar) {
                     trailed(103)(to, bar);
                     if (bar == 0) to.order("more", -1, 104);
                 },
                 "-20 1:100 1:104, -1 1:104", "-20 1:100 1:104, -1 1:104 1:104");
}

// The trade at which the account sells meets another order as well. At one trade a purchase goes before a sale, so
// a stop that buys has its turn before the sale of a long, and a stop that sells behind the purchase of a short.
// An order at a limit goes behind both: it closes what the account has left. docs/order-machine.md, rule 13: "A
// waiting margin call joins the same round as a market order on its side." At 110 the 21 units need 1,155 and have
// 1,200. Red before the change: a script sold ahead of that purchase.
void an_order_of_the_account_among_others_at_one_trade() {
    const auto setting = half_of_its_worth(1000);
    const auto stop = [](double units, double at) -> Calls {
        return [=](Sender& to, int bar) {
            if (bar == 0) to.order("in", 20 * units);
            if (bar == 0) to.order("more", units, none, at);
        };
    };
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 95}, {1, 110}, {1, 111}}, stop(1, 110),
                 "+4 1:100 1:110, +16 1:100, +1 1:110", "+4 1:100 1:95, +16 1:100, +1 1:110",
                 "in, more, Margin call 0");
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 105}, {1, 90}, {1, 89}}, stop(-1, 90),
                 "-8 1:100 1:90, -12 1:100, -1 1:90", "-8 1:100 1:105, -12 1:100, -1 1:90",
                 "in, Margin call 0, more");
    const auto limit = [](double units, double at) -> Calls {
        return [=](Sender& to, int bar) {
            if (bar == 0) to.order("in", units);
            if (bar == 0) to.exit({"exit", "in", 0, at});
        };
    };
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 95}, {1, 110}, {1, 111}}, limit(20, 110),
                 "+4 1:100 1:110, +16 1:100 1:110", "+4 1:100 1:95, +16 1:100 1:110", "in, Margin call 0, exit");
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 105}, {1, 90}, {1, 89}}, limit(-20, 90),
                 "-8 1:100 1:90, -12 1:100 1:90", "-8 1:100 1:105, -12 1:100 1:90", "in, Margin call 0, exit");
}

// So many units from 100, opened in this bar, and these of them are closed in bar 1 at this price.
std::string closed_at(double units, double closed, double price, int opened = 1) {
    char part[64];
    std::snprintf(part, sizeof part, "%+g %d:100 1:%g", closed, opened, price);
    const std::string all = part;
    if (closed == units) return all;
    std::snprintf(part, sizeof part, ", %+g %d:100", units - closed, opened);
    return all + part;
}

// Whether the scripts of this test have calc_on_every_tick. The engine asks for it where a stream begins.
struct EveryTick {
    static inline bool on = false;
    EveryTick() { on = true; }
    ~EveryTick() { on = false; }
};

// This program calculates at each mark of its feed.
struct ByMarks final : Program {
    using Program::Program;
    NativeStreamMarks native_stream_marks() override { return NativeStreamMarks::Calculation; }
};

// A run that calculates at each trade: a script with calc_on_every_tick, whose feed marks them all, and a program
// with EachPoint or with the same marks. The numbers are the ones from above. What the account has to sell at a
// trade it sells right behind the calculation there, which still sees everything. Without the word it is sold
// ahead of that calculation. Red before the change: a program sold it at the next trade.
void an_order_of_the_account_behind_a_calculation() {
    const EveryTick calculates;
    const auto check = [](double units, double at, double sold, bool limited) {
        auto setting = half_of_its_worth(1000);
        if (limited) setting.risk = a_day_may_lose(90);
        const double on = at > 100 ? 1 : -1;
        const std::vector<Print> prints{{1, 100}, {1, at}, {1, at + on}, {1, at - on}};
        std::string seen; // by the calculations of bar 1, the closing one behind the four others
        const auto see = [&seen](double held) {
            char part[32];
            std::snprintf(part, sizeof part, " %g", held + 0.);
            seen += part;
        };
        const Calls calls = [see, sends = opens(units)](Sender& to, int bar) {
            sends(to, bar);
            if (bar == 1) see(to.held());
        };
        const auto run = [&](NativeStrategyHost& host, bool waits, const char* who, int opened = 1) {
            seen.clear();
            const double left = units - sold;
            for (const double held : {units, waits ? units : left, left, left, left}) see(held);
            const auto expected = std::exchange(seen, "");
            play(host, prints, 1, true);
            expect(host, closed_at(units, sold, at, opened), who);
            if (seen != expected) std::printf(" %s sees%s and not%s\n", who, seen.c_str(), expected.c_str());
            CHECK(seen == expected);
        };
        Script script(setting, calls);
        run(script, true, "the script");
        auto setup = taken_over(script, setting, {});
        setup.report_policy = NativeReportPolicy::HostRecorded;
        for (const bool waits : {true, false}) {
            setup.order_rules.account_closes_wait = waits;
            setup.calculation = NativeCalculationTrigger::EachPoint;
            Program at_each(calls);
            REQUIRE(at_each.configure_native(setup).status == NativeSetupStatus::Applied);
            // It calculates at each price of bar 0 as well, so it opens there.
            run(at_each, waits, waits ? "the program" : "the program without the word", 0);
            setup.calculation = NativeCalculationTrigger::BarClose;
            ByMarks marked(calls);
            REQUIRE(marked.configure_native(setup).status == NativeSetupStatus::Applied);
            run(marked, waits, waits ? "the program with marks" : "the program with marks and without the word");
        }
    };
    check(20, 95, 4, false);
    check(-20, 105, -8, false);
    check(20, 95, 20, true);
    check(-20, 105, -20, true);
}

// That trade is the last one of bar 1 now, and the run calculates at the close alone. The end of a bar of trades
// is one more price for the account's order. It trades there ahead of the closing calculation, and that one sells
// a quarter of what is left. With the limit nothing is left, and it cancels an order that the next trade would
// meet. A script does so on TradingView (first_shortage in tests/test_order_link_live.cpp). Red before the change:
// the closing calculation of a program still saw everything.
void an_order_of_the_account_at_the_end_of_a_bar_of_trades() {
    auto setting = half_of_its_worth(1000);
    const auto quarter = [](double units) -> Calls {
        return [=](Sender& to, int bar) {
            if (bar == 0) to.order("in", units);
            if (bar == 1) to.order("quarter", -to.held() / 4);
        };
    };
    const std::string longs = "+4 1:100 1:95, +4 1:100 2:96, +12 1:100";
    const std::string shorts = "-8 1:100 1:105, -3 1:100 2:104, -9 1:100";
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 95}, {2, 96}}, quarter(20), longs, longs,
                 "quarter");
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 105}, {2, 104}}, quarter(-20), shorts, shorts,
                 "quarter");
    setting.risk = a_day_may_lose(90);
    const auto one_more = [](int side) -> Calls {
        return [side](Sender& to, int bar) {
            if (bar == 0) to.order("in", 20 * side);
            if (bar == 0) to.order("more", side, none, 100 + 20 * side);
            if (bar == 1 && to.held() == 0) to.cancel("more");
        };
    };
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 95}, {2, 120}}, one_more(1),
                 "+20 1:100 1:95", "+20 1:100 1:95");
    compare_live(&Rules::account_closes_wait, setting, {{1, 100}, {1, 105}, {2, 80}}, one_more(-1),
                 "-20 1:100 1:105", "-20 1:100 1:105");
}

// Bars of five minutes. The trade of minute 6 is the one at 95 or 105 from above, and nobody trades in minute 7.
// A program can have that minute for a bar: it opens at the last price, and there the order of the account trades.
// A script has no such minute, and without it both sell at the next trade.
void an_order_of_the_account_without_a_trade() {
    const auto check = [](double units, double at, double next, double sold, bool limited) {
        auto setting = half_of_its_worth(1000);
        if (limited) setting.risk = a_day_may_lose(90);
        const std::vector<Print> prints{{5, 100}, {6, at}, {8, next}};
        const auto trades = [=](double price) { return closed_at(units, sold, price); };
        Script script(setting, opens(units));
        play(script, prints, 5);
        expect(script, trades(next), "the script");
        auto setup = taken_over(script, setting, {});
        setup.report_policy = NativeReportPolicy::HostRecorded;
        for (const bool quiet : {true, false}) {
            setup.quiet_interval_bars = quiet;
            Program program(opens(units));
            REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
            play(program, prints, 5);
            expect(program, trades(quiet ? at : next), quiet ? "the program" : "the program without that minute");
        }
    };
    check(20, 95, 96, 4, false);
    check(-20, 105, 104, -8, false);
    check(20, 95, 96, 20, true);
    check(-20, 105, 104, -20, true);
}

// Two fills are allowed on a day, and then a call gets no units. The second one is at 95, and money is missing
// behind it: 22 units need 22 * 95 / 2 = 1,045 and have 1,000 - 8 * 5 = 960. The look there finds the count
// first, so no margin call is sent, neither there nor at the next trade.
void a_count_and_a_call_at_one_trade() {
    auto setup = spec("a-count-and-a-call");
    setup.initial_capital = 1000;
    setup.price_tick = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.margin = NativeMarginModel{.25, .25, .5, .5, 4, false};
    setup.risk.emplace().max_fills_per_day = 2;
    auto& rules = setup.order_rules;
    rules.looks_after_each_lot = rules.account_closes_wait = rules.risk_limits_stop_calls = true;
    Program program([](Sender& to, int bar) {
        if (bar != 0) return;
        to.order("buy", 8);
        to.order("more", 14, 95);
    });
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    play(program, {{1, 100}, {1, 95}, {1, 94}});
    expect(program, "+8 1:100, +14 1:95", "the program");
}

// Ten units from 100 with a capital of 100. The next day begins at 80 with 100 - 10 * 20 = -100. At 60
// it has lost 10 * 20 = 200 more, and 150 are allowed.
void a_day_that_begins_without_money() {
    Setting setting;
    setting.config.initial_capital = 100;
    setting.risk.emplace().max_intraday_loss = NativeLossLimit{150, false};
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    auto bars = minutes({still(100), still(100), still(80), still(60)});
    for (int i : {2, 3}) bars[i].timestamp += day;
    compare(&Rules::day_loss_needs_equity, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 10);
            },
            "+10 1:100", "+10 1:100 3:60");
}

// All that twenty units from 100 need: half of what they are worth.
Setting the_money_for_twenty() {
    Setting setting;
    setting.config.initial_capital = 1000;
    setting.config.margin_long = setting.config.margin_short = 50;
    return setting;
}

// Closes what `entry` has opened, from `start` on so many ticks behind the best price.
Exit trailing(const std::string& entry, double start, double ticks) {
    return {"exit", entry, 0, none, none, start, ticks};
}

// The trail runs from its call at 100 on, with its start at 99 yet to come. Where the way first comes there,
// 20 * 99 / 2 = 990 are needed and 980 left, so one unit is sold. At 96 the others need 912 and have 923. Without
// the word the account looks at 96 alone, where 960 are needed and 920 left.
void the_first_visit_to_the_start_of_a_trail() {
    const auto setting = the_money_for_twenty();
    compare(&Rules::looks_after_each_lot, setting, minutes({still(100), still(100), ohlc(100, 100, 96, 98)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 20);
                if (bar == 1) to.exit(trailing("buy", 99, 5));
            },
            "+1 1:100 2:99, +19 1:100", "+1 1:100 2:96, +19 1:100");
    // A short needs 1,010 at 101 and has 980. At 104 the other nineteen need 988 and have 923: 4 * floor(65 / 52)
    // = 4. Without the word it is 4 * floor(120 / 52) = 8 there.
    compare(&Rules::looks_after_each_lot, setting, minutes({still(100), still(100), ohlc(100, 104, 100, 102)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -20);
                if (bar == 1) to.exit(trailing("sell", 101, 5));
            },
            "-1 1:100 2:101, -4 1:100 2:104, -15 1:100", "-8 1:100 2:104, -12 1:100");
}

// With another distance the trail goes on, and its start is still to come.
void a_start_that_goes_on_with_its_trail() {
    const auto setting = the_money_for_twenty();
    compare(&Rules::looks_after_each_lot, setting,
            minutes({still(100), still(100), still(100), ohlc(100, 100, 97, 98)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 20);
                if (bar == 1) to.exit(trailing("buy", 99, 5));
                if (bar == 2) to.exit(trailing("buy", 99, 4));
            },
            "+1 1:100 3:99, +19 1:100", "+1 1:100 3:97, +19 1:100");
    // Or it has been there: the way has come to 99 before the trail got its new distance and two units more were
    // bought. So the account doesn't look there again, and at 97 it has 940 of 970.
    const std::string trades = "+1 1:100 3:97, +17 1:100, +2 3:100";
    compare(&Rules::looks_after_each_lot, setting,
            minutes({still(100), still(100), ohlc(100, 100, 99, 100), ohlc(100, 100, 97, 98)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 18);
                if (bar == 1) to.exit(trailing("buy", 99, 5));
                if (bar != 2) return;
                to.exit(trailing("buy", 99, 4));
                to.order("more", 2);
            },
            trades, trades);
}

// The next day opens at 102, beyond the start at 99, and the trail runs from there on. A day may lose 25. Ten units
// have lost 30 where the way first comes to that start, and 50 at 97.
void a_start_that_an_opening_has_jumped_over() {
    Setting setting;
    setting.risk = a_day_may_lose(25);
    auto bars = minutes({still(100), ohlc(100, 100, 98, 98), ohlc(102, 102, 97, 98)});
    bars[2].timestamp += day;
    compare(&Rules::looks_after_each_lot, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 10);
                if (bar == 1) to.exit(trailing("buy", 99, 10));
            },
            "+10 1:100 2:99", "+10 1:100 2:97");
}

// A long that has to hold twice its worth runs short where the price rises. At 101, where the trail begins, 4,040
// are needed and 4,020 left, and without the word at 104 4,160 and 4,080. A trail without a distance has its stop at
// the start itself, and what the account sells there goes first.
void a_margin_above_the_whole_worth() {
    Setting setting;
    setting.config.initial_capital = 4000;
    setting.config.margin_long = 200;
    const auto bars = minutes({still(100), still(100), ohlc(100, 104, 100, 102)});
    compare(&Rules::looks_after_each_lot, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 20);
                if (bar == 1) to.exit(trailing("buy", 101, 5));
            },
            "+1 1:100 2:101, +19 1:100", "+1 1:100 2:104, +19 1:100");
    compare(&Rules::looks_after_each_lot, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 20);
                if (bar == 1) to.exit(trailing("buy", 101, 0));
            },
            "+1 1:100 2:101, +19 1:100 2:101", "+20 1:100 2:101");
}

// The chart opens at 99, the start of the trail, and its first minute at 97. What the account sells has its turn at
// the chart's own open, and without the word at the first minute's.
void a_start_at_the_charts_own_open() {
    auto setting = the_money_for_twenty();
    setting.chart = "5";
    setting.own = minutes({still(100), still(100), ohlc(99, 99, 97, 98)}, 5);
    std::vector<Bar> bars(10, still(100));
    bars.resize(14, still(97));
    bars.push_back(ohlc(97, 98, 97, 98));
    compare(&Rules::looks_after_each_lot, setting, minutes(bars),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 20);
                if (bar == 1) to.exit(trailing("buy", 99, 5));
            },
            "+1 1:100 2:99, +19 1:100", "+1 1:100 2:97, +19 1:100");
}

// The run trades on the close. A hundred units from 100 take all the money, and the fee of 1 is missing. Their trail
// begins right there, so the account looks before that round is over, and the unit that it sells trades in it.
// Without the word it waits for the next opening.
void a_start_on_the_close() {
    auto setting = all_that_it_is_worth();
    setting.config.process_orders_on_close = true;
    compare(&Rules::looks_after_each_lot, setting, minutes({still(100), still(100)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("buy", 100);
                to.exit(trailing("buy", 100, 5));
            },
            "+1 0:100 0:100, +99 0:100", "+1 0:100 1:100, +99 0:100");
}

// Two fills are allowed on a day, and the second one is in bar 2. The stop is sent at its close and
// could trade on the next day.
void a_call_behind_a_risk_limit() {
    Setting setting;
    setting.risk.emplace().max_fills_per_day = 2;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    auto bars = minutes({still(100), still(100), still(100), ohlc(100, 106, 100, 106)});
    bars[3].timestamp += day;
    compare(&Rules::risk_limits_stop_calls, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1);
                if (bar == 1) to.close_all();
                if (bar == 2) to.order("again", 1, none, 105);
            },
            "+1 1:100 2:100", "+1 1:100 2:100, +1 3:105");
}

// Two orders fill by bar 2, and that is as many as a day may have. A stop at 105 has waited since bar 0. It still
// buys in bar 3, where the day is stopped, and `own` says what becomes of these units.
struct LateEntry {
    Setting setting;
    std::vector<Bar> bars;

    // The bars behind the first three. The next day begins with the one of this number.
    LateEntry(std::vector<Bar> then, std::size_t next) : bars{still(100), still(100), still(100)} {
        setting.risk.emplace().max_fills_per_day = 2;
        setting.risk->action = NativeRiskAction::FlattenAndBlock;
        bars.insert(bars.end(), then.begin(), then.end());
        bars = minutes(std::move(bars));
        for (; next < bars.size(); ++next) bars[next].timestamp += day;
    }
    static Calls calls(double units, const Calls& own) {
        return [=](Sender& to, int bar) {
            if (bar == 0) to.order("buy", 1);
            if (bar == 0) to.order("late", units, none, 105);
            if (bar == 0) to.order("far", 1, none, 200);
            if (bar == 1) to.close_all();
            own(to, bar);
        };
    }
};

// Bars 4 and 6 go down to 101, and bar 5, which begins the next day, to 102.
LateEntry down_three_times() {
    return {{ohlc(100, 106, 100, 104), ohlc(104, 104, 101, 104), ohlc(104, 104, 102, 104), ohlc(104, 104, 101, 101)},
            5};
}

// An exit that is called or whose entry fills while a limit stops the run gets no units. docs/order-machine.md, rule
// 22: "Keep exit instructions without an order while the limit holds, also for a lot opened by a waiting entry", and
// "After that, a kept one gets its order at the next look at its lot (rule 10)." So no stop trades in bar 4, and none
// in bar 5, where the next day begins without such a look. Without the word the limit refuses the late entry at its
// fill.
//
// Red before: the exit of the late entry sold in bar 4, and one that was called in bar 3 was refused and gone.
void an_exit_that_waits_for_a_look() {
    const auto late = down_three_times();
    const auto play = [&late](double units, const Calls& own, const char* on, const char* off = "+1 1:100 2:100") {
        compare(&Rules::risk_limits_stop_calls, late.setting, late.bars, LateEntry::calls(units, own), on, off);
    };
    // Sent with its entry and never called again, it has no units on the next day either.
    play(1, [](Sender& to, int bar) { if (bar == 0) to.exit({"exit", "late", 0, none, 103}); },
         "+1 1:100 2:100, +1 3:105");
    // Its own call at the close of bar 5 brings the look, and moves it to 102.
    play(1,
         [](Sender& to, int bar) {
             if (bar == 0) to.exit({"exit", "late", 0, none, 103});
             if (bar == 5) to.exit({"exit", "late", 0, none, 102});
         },
         "+1 1:100 2:100, +1 3:105 6:102");
    // So does the call for another exit of the lot. The first one was called while the limit held.
    play(2,
         [](Sender& to, int bar) {
             if (bar == 3) to.exit({"one", "late", 1, none, 103});
             if (bar == 5) to.exit({"two", "late", 1, none, 102});
         },
         "+1 1:100 2:100, +1 3:105 6:103, +1 3:105 6:102");
    // So does a cancel, of whatever order, also of one that has traded long ago (rule 8: "even if the cancel found
    // nothing"). This exit was called and moved while the limit held.
    for (const char* order : {"far", "buy"})
        play(1,
             [order](Sender& to, int bar) {
                 if (bar == 3) to.exit({"exit", "late", 0, none, 103});
                 if (bar == 4) to.exit({"exit", "late", 0, none, 102});
                 if (bar == 5) to.cancel(order);
             },
             "+1 1:100 2:100, +1 3:105 6:102");
    // So does a fill that takes a unit from the lot, at the opening of bar 6. Without the word that order opens one.
    play(3,
         [](Sender& to, int bar) {
             if (bar == 0) to.exit({"exit", "late", 2, none, 103});
             if (bar == 5) to.order("cut", -1);
         },
         "+1 1:100 2:100, +1 3:105 6:104, +2 3:105 6:103", "+1 1:100 2:100, -1 6:104");
    // A look gives all exits of the lot their turns, the one that was sent first ahead, whichever call has brought it.
    // So of two stops at 103 the first one trades first, though its call has just moved it there.
    play(3,
         [](Sender& to, int bar) {
             if (bar == 0) to.exit({"one", "late", 1, none, 102});
             if (bar == 0) to.exit({"two", "late", 2, none, 103});
             if (bar == 5) to.exit({"one", "late", 1, none, 103});
         },
         "+1 1:100 2:100, +1 3:105 6:103, +2 3:105 6:103");
    // Where a fill wakes them at a price that is past their stops, they trade right behind it, in the same order. Bar 6
    // opens at 101, and the first of the two was moved while the limit held.
    const LateEntry below{{ohlc(100, 106, 100, 104), ohlc(104, 104, 101, 104), still(104), still(101)}, 5};
    compare(&Rules::risk_limits_stop_calls, below.setting, below.bars,
            LateEntry::calls(4,
                             [](Sender& to, int bar) {
                                 if (bar == 0) to.exit({"one", "late", 1, none, 102});
                                 if (bar == 0) to.exit({"two", "late", 2, none, 103});
                                 if (bar == 4) to.exit({"one", "late", 1, none, 103});
                                 if (bar == 5) to.order("cut", -1);
                             }),
            "+1 1:100 2:100, +1 3:105 6:101, +1 3:105 6:101, +2 3:105 6:101", "+1 1:100 2:100, -1 6:101");
}

// The trail of such an exit goes on all the same: it starts at 108 in bar 4, and its best price is the 112 there. Bar 5
// goes down through its stop at 110 and through the other one, and neither has units. docs/order-machine.md, rule 22:
// "The trail of an exit kept without an order is like any other". Red before: both sold in bar 5.
void a_trail_that_goes_on_without_units() {
    const Bar up = ohlc(100, 106, 100, 105), higher = ohlc(105, 112, 105, 111), down = ohlc(111, 111, 102, 109);
    const auto play = [](const LateEntry& late, const Calls& own, const char* on) {
        const Calls both = [own](Sender& to, int bar) {
            if (bar == 0) to.exit({"trail", "late", 1, none, none, 108, 2});
            if (bar == 0) to.exit({"stop", "late", 1, none, 103});
            own(to, bar);
        };
        compare(&Rules::risk_limits_stop_calls, late.setting, late.bars, LateEntry::calls(2, both), on,
                "+1 1:100 2:100");
    };
    // The next day stays below 112. The call for the other exit wakes both, and the stop of the trail lies at 110.
    play({{up, higher, down, ohlc(109, 111, 109, 111), ohlc(111, 111, 103, 103)}, 6},
         [](Sender& to, int bar) { if (bar == 6) to.exit({"stop", "late", 1, none, 104}); },
         "+1 1:100 2:100, +1 3:105 7:110, +1 3:105 7:104");
    // Here it goes up to 113 first. A better price of the trail wakes both on the way, and its stop goes to 111.
    play({{up, higher, down, ohlc(109, 113, 102, 102)}, 6}, [](Sender&, int) {},
         "+1 1:100 2:100, +1 3:105 6:111, +1 3:105 6:103");
}

// A drawdown stops the run for good: the first unit loses 10, and 5 are allowed. So the exit never gets units, whoever
// calls it and whenever. Red before: it sold in bar 4.
void an_exit_behind_a_limit_for_good() {
    auto late = down_three_times();
    late.bars[2] = Bar{90, 90, 90, 90, 1, late.bars[2].timestamp};
    late.setting.risk = NativeRiskLimits{};
    late.setting.risk->max_drawdown = NativeLossLimit{5, false};
    late.setting.risk->action = NativeRiskAction::FlattenAndBlock;
    compare(&Rules::risk_limits_stop_calls, late.setting, late.bars,
            LateEntry::calls(1, [](Sender& to, int bar) {
                if (bar == 0) to.exit({"exit", "late", 0, none, 103});
                if (bar == 5) to.exit({"exit", "late", 0, none, 102});
            }),
            "+1 1:100 2:90, +1 3:105", "+1 1:100 2:90");
}

// One fill is allowed on a day, and it comes in the round behind the closing calculation. So the limit's close waits
// for the next opening, at 87, with all ten units. The stop at 88 for four of them is due there, too, but it has slept
// since that close was made. The orders of this program are a batch each, and the close stands beside the newest one.
//
// Red before: the stop sold its four ahead of the close, and that opened four on the other side with the rest.
void an_exit_beside_the_close_of_a_limit() {
    Setting setting;
    setting.config.process_orders_on_close = true;
    setting.risk.emplace().max_fills_per_day = 1;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    const auto bars = minutes({still(100), still(87)});
    Script script(setting, [](Sender& to, int bar) {
        if (bar != 0) return;
        to.order("buy", 10);
        to.exit({"part", "buy", 4, none, 88});
        to.order("far", 1, none, 200);
    });
    run_script(script, setting, bars);
    expect(script, "+10 0:100 1:87", "the script");
    Host host;
    host.calculation = [](Host& to) {
        if (to.calculations != 1) return;
        auto part = reduce(4, "part");
        part.trigger = no::Stop{88};
        part.owner = no::WaitForApplied{put(to, tx(10, "buy"))};
        put(to, part);
        auto far = tx(1, "far");
        far.trigger = no::Stop{200};
        put(to, far);
    };
    REQUIRE(host.configure_native(taken_over(script, setting, bars)).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    expect(host, "+10 0:100 1:87", "the program");
}

// What a program sees of such an exit: the price that it was sent with or moved to, and no units until it has them
// again.
void shows(const Host& to, const no::RequestHandle& exit, double price, bool units) {
    const auto row = to.native_working_request(exit);
    REQUIRE(row);
    CHECK(std::get<no::Stop>(row->definition->request.trigger).price == price);
    CHECK(std::holds_alternative<no::RemainingProjectionUnits>(row->remaining) == units);
    CHECK(std::holds_alternative<no::RemainingProjectionUnbound>(row->remaining) == !units);
}

no::Request at_stop(no::Request request, double price) {
    request.trigger = no::Stop{price};
    return request;
}

// It can be cancelled meanwhile. Red before: its call was refused.
void an_exit_without_units() {
    const auto late = down_three_times();
    Script script(late.setting, LateEntry::calls(2, [](Sender&, int) {}));
    run_script(script, late.setting, late.bars);
    no::RequestHandle entry, far, stays, goes;
    Host host;
    host.calculation = [&](Host& to) {
        const int bar = to.calculations - 1;
        if (bar == 0) {
            put(to, tx(1, "buy"));
            auto order = tx(2, "late");
            order.trigger = no::Stop{105};
            entry = put(to, order);
            order = tx(1, "far");
            order.trigger = no::Stop{200};
            far = put(to, order);
        }
        if (bar == 1) put(to, flat());
        if (bar == 3) {
            const auto lots = to.native_open_lots(none);
            REQUIRE(lots.size() == 1);
            auto exit = reduce(1, "exit");
            exit.trigger = no::Stop{103};
            exit.owner = no::BindOpening{entry, lots.front().cycle};
            stays = put(to, exit);
            goes = put(to, exit);
            shows(to, stays, 103, false);
            CHECK(to.reprice(stays, 102).status == no::ReplaceStatus::Replaced);
            shows(to, stays, 102, false);
        }
        if (bar == 4) CHECK(to.cancel(goes).status == no::CancelStatus::Cancelled);
        if (bar == 5) {
            shows(to, stays, 102, false);
            CHECK(to.cancel(far).status == no::CancelStatus::Cancelled);
            shows(to, stays, 102, true);
        }
    };
    REQUIRE(host.configure_native(taken_over(script, late.setting, late.bars)).status == NativeSetupStatus::Applied);
    host.run(late.bars.data(), int(late.bars.size()));
    completed(host);
    expect(host, "+1 1:100 2:100, +1 3:105 6:102, +1 3:105", "the program");
}

// One fill is allowed on a day, and here the limit only blocks openings. So the two units bought in bar 1 stay, and
// the exit that came with them keeps its unit: its price can be moved, but a replace of it is refused. An exit that is
// called there gets none until a look on the next day, and a cancel that finds nothing is one. "One that has its units
// keeps them: its price can be moved, and a replace of it is refused" (NativeOrderRules, risk_limits_stop_calls).
//
// Red before: the second exit was refused at its call.
void an_exit_that_keeps_its_units() {
    Setting setting;
    setting.risk.emplace().max_fills_per_day = 1;
    setting.risk->action = NativeRiskAction::BlockOpenings;
    auto bars = minutes({still(100), still(100), ohlc(100, 100, 90, 95), still(95), ohlc(95, 95, 90, 90)});
    for (std::size_t next = 3; next < bars.size(); ++next) bars[next].timestamp += day;
    Script script(setting, [](Sender&, int) {});
    run_script(script, setting, bars);
    no::RequestHandle entry, keeps, called;
    Host host;
    host.calculation = [&](Host& to) {
        const int bar = to.calculations - 1;
        if (bar == 0) {
            entry = put(to, tx(2, "buy"));
            auto exit = at_stop(reduce(1, "keeps"), 95);
            exit.owner = no::WaitForApplied{entry};
            keeps = put(to, exit);
        }
        if (bar == 1) {
            shows(to, keeps, 95, true);
            CHECK(to.reprice(keeps, 97).status == no::ReplaceStatus::Replaced);
            shows(to, keeps, 97, true);
            auto exit = at_stop(reduce(1, "called"), 96);
            const auto lots = to.native_open_lots(none);
            REQUIRE(lots.size() == 1);
            exit.owner = no::BindOpening{entry, lots.front().cycle};
            const auto refused = to.replace(keeps, exit);
            CHECK(refused.status == no::ReplaceStatus::ReplaceRejected);
            CHECK(refused.reason == no::RequestRejectReason::PlacementAdmission);
            shows(to, keeps, 97, true);
            called = put(to, exit);
            shows(to, called, 96, false);
            const auto moved = to.replace(called, at_stop(exit, 94));
            REQUIRE(moved.successor);
            called = *moved.successor;
            shows(to, called, 94, false);
        }
        if (bar == 3) {
            shows(to, called, 94, false);
            CHECK(to.cancel(keeps).status == no::CancelStatus::NotWorking); // it has traded
            shows(to, called, 94, true);
        }
    };
    REQUIRE(host.configure_native(taken_over(script, setting, bars)).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    expect(host, "+1 1:100 2:97, +1 1:100 4:94", "the program");
}

// Two stops for the whole position are sent while nothing is held, and the first of them is replaced there: it goes to
// 98, where the other one lies. One fill is allowed on a day, and here the limit only blocks openings. Two orders at
// market fill in bar 1, so the stops meet these lots behind the limit and sleep. The cancel at the close of bar 2,
// which begins the next day, wakes both. docs/order-machine.md, rule 22: "they get their turns in the order in which
// they began (rule 12g)", and there: "It begins when it has both its call and a lot". So the two have begun together,
// and the older place goes first: that of the other stop, because a replace takes the last place. In bar 3 it sells its
// two units, all of the older lot, and then the replaced one sells its own. It is all the same whether the replace has
// changed the price alone or the units as well.
//
// Red before: where it had changed the price alone, the stop counted its call as its beginning and sold first.
void a_close_that_is_replaced_before_its_lot() {
    Setting setting;
    setting.risk.emplace().max_fills_per_day = 1;
    setting.risk->action = NativeRiskAction::BlockOpenings;
    auto bars = minutes({still(100), still(100), still(100), ohlc(100, 100, 95, 95)});
    for (std::size_t next = 2; next < bars.size(); ++next) bars[next].timestamp += day;
    Script script(setting, [](Sender&, int) {});
    run_script(script, setting, bars);
    for (const double before : {1, 2}) { // the units of the one that is replaced
        no::RequestHandle far;
        Host host;
        host.calculation = [&](Host& to) {
            const auto in_batch = [](no::Request request) {
                request.batch = 1;
                return request;
            };
            if (to.calculations == 1) {
                put(to, in_batch(tx(2, "older")));
                put(to, in_batch(tx(1, "younger")));
                const auto moves = put(to, in_batch(at_stop(reduce(before, "moves"), 97)));
                put(to, in_batch(at_stop(reduce(2, "other"), 98)));
                CHECK(to.replace(moves, in_batch(at_stop(reduce(1, "moves"), 98))).successor.has_value());
                far = put(to, in_batch(at_stop(reduce(1, "far"), 50)));
            }
            if (to.calculations == 3) CHECK(to.cancel(far).status == no::CancelStatus::Cancelled);
        };
        REQUIRE(host.configure_native(taken_over(script, setting, bars)).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        expect(host, "+2 1:100 3:98, +1 1:100 3:98", before == 1 ? "another price" : "another price and other units");
    }
}

// While an exit sleeps it is in no group. docs/order-machine.md, rule 14: "An exit also leaves on sleep". So the second
// late order, which buys at 106 in bar 3 as well, leaves the exit of the first one alone, in a group of either kind.
// Behind the look at the close of bar 5 the exit is a member again: what the group buys at 110 in bar 6 ends it.
//
// Red before: the second late order ended it.
void a_sleeping_exit_and_its_group() {
    auto late = down_three_times();
    compare(&Rules::risk_limits_stop_calls, late.setting, late.bars,
            LateEntry::calls(1, [](Sender& to, int bar) {
                if (bar == 0) to.order("later", 2, none, 106, 1, true);
                if (bar == 0) to.exit({"exit", "late", 0, none, 103, none, none, 1});
                if (bar == 5) to.exit({"exit", "late", 0, none, 102, none, none, 1});
            }),
            "+1 1:100 2:100, +1 3:105 6:102, +2 3:106", "+1 1:100 2:100");

    late = {{ohlc(100, 106, 100, 104), still(104), still(104), ohlc(104, 110, 104, 104), ohlc(104, 104, 101, 101)}, 5};
    Script script(late.setting, LateEntry::calls(1, [](Sender&, int) {}));
    run_script(script, late.setting, late.bars);
    for (const auto effect : {no::GroupEffect::Cancel, no::GroupEffect::Reduce})
        for (const bool another : {false, true}) {
            std::int64_t cohort = 0;
            const auto member = [&](no::Request request) {
                request.group = no::Member{1, ++cohort, effect};
                return request;
            };
            no::RequestHandle exit;
            Host host;
            host.calculation = [&](Host& to) {
                const int bar = to.calculations - 1;
                if (bar == 0) {
                    put(to, tx(1, "buy"));
                    auto close = member(at_stop(reduce(1, "exit"), 102));
                    close.owner = no::WaitForApplied{put(to, at_stop(tx(1, "late"), 105))};
                    exit = put(to, close);
                    put(to, member(at_stop(tx(2, "later"), 106)));
                }
                if (bar == 1) put(to, flat());
                if (bar != 5) return;
                shows(to, exit, 102, false);
                CHECK(to.reprice(exit, 103).status == no::ReplaceStatus::Replaced);
                shows(to, exit, 103, true);
                if (another) put(to, member(at_stop(tx(1, "last"), 110)));
            };
            REQUIRE(host.configure_native(taken_over(script, late.setting, late.bars)).status
                    == NativeSetupStatus::Applied);
            host.run(late.bars.data(), int(late.bars.size()));
            completed(host);
            expect(host, another ? "+1 1:100 2:100, +1 3:105, +2 3:106, +1 6:110"
                                 : "+1 1:100 2:100, +1 3:105 7:103, +2 3:106", "the program");
        }
}

// Two fills are allowed on a day. The second one is a stop at 102, the high of bar 2, and another stop there buys in
// the same round, so the day has three. The trail of the second one is born with its lot, and without a distance it
// sells right there. docs/order-machine.md, rule 22: "An exit that has its order when a limit is reached keeps it as it
// was made", and a limit's close "is made once, at the look after the round that reaches the limit". So that takes the
// two units that are left.
//
// Red before: the trail fell asleep behind the third fill, and the limit's close took all three.
void a_trail_born_as_the_limit_is_reached() {
    Setting setting;
    setting.config.close_entries_rule_any = true;
    setting.risk.emplace().max_fills_per_day = 2;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    alike(setting, minutes({still(100), still(100), ohlc(100, 102, 100, 100)}),
          [](Sender& to, int bar) {
              if (bar == 0) to.order("old", 1);
              if (bar != 1) return;
              to.order("one", 1, none, 102);
              to.exit({"exit", "one", 0, none, none, 102, 0});
              to.order("two", 1, none, 102);
          },
          "+1 2:102 2:102, +1 1:100 2:102, +1 2:102 2:102");
}

// A child with the scope Book closes the position its parent leaves, and not only the lot that it opens. Its trail is
// born with that lot all the same, whatever was held before, and without a distance it sells right there. A script does
// so by default: its exit takes the units of its own lot, and the list of trades books them on the oldest.
//
// On the way: the stop at 102 buys two beside the one that is held. Its exit is a stop, so it goes ahead of the limit
// at that price. At the chart's own open: at 103 that is beyond the start at 102, and the first minute opens at 101.
//
// Red before: the limit went first, and at the chart's own open the exit missed its price and sold at 101.
void a_trail_over_the_whole_position() {
    Setting minute_bars, own_open;
    own_open.chart = "5";
    own_open.own = minutes({still(100), still(100), ohlc(103, 103, 101, 101)}, 5);
    std::vector<Bar> bars(10, still(100));
    bars.resize(15, still(101));
    const struct {
        Setting setting;
        std::vector<Bar> bars;
        double units, stop; // of the entry behind the first one; none: at market
        const char* trades;
    } rows[]{{minute_bars, minutes({still(100), still(100), ohlc(100, 104, 100, 104)}), 2, 102,
              "+1 1:100 2:102, +1 2:102 2:102, +1 2:102 2:102"},
             {own_open, minutes(bars), 1, none, "+1 1:100 2:103, +1 2:103"}};
    for (const auto& row : rows) {
        Script script(row.setting, [&row](Sender& to, int bar) {
            if (bar == 0) to.order("old", 1);
            if (bar != 1) return;
            to.order("in", row.units, none, row.stop);
            to.exit({"exit", "in", 0, none, none, 102, 0});
            if (row.stop == 102) to.order("out", -1, 102);
        });
        run_script(script, row.setting, row.bars);
        expect(script, row.trades, "the script");
        Host host;
        host.calculation = [&row](Host& to) {
            const auto send = [&to](no::Request request) {
                request.batch = 1;
                return put(to, request);
            };
            if (to.calculations == 1) send(tx(1, "old"));
            if (to.calculations != 2) return;
            auto exit = reduce(row.units, "exit");
            exit.trigger = no::Trail{0., 102.};
            exit.owner = no::WaitForApplied{
                send(std::isnan(row.stop) ? tx(row.units, "in") : at_stop(tx(row.units, "in"), row.stop)),
                no::NativeArmVisibility::Working, no::NativeArmFirstMatch::AtArmPrint, no::NativeArmScope::Book};
            send(exit);
            auto out = tx(-1, "out");
            out.trigger = no::Limit{102};
            if (row.stop == 102) send(out);
        };
        REQUIRE(host.configure_native(taken_over(script, row.setting, row.bars)).status
                == NativeSetupStatus::Applied);
        const auto& fed = row.setting.own.empty() ? row.bars : row.setting.own;
        host.run(fed.data(), int(fed.size()));
        completed(host);
        expect(host, row.trades, "the program");
    }
}

// 101 * 100 = 10,100 is more than the 10,000 at the call. At the fill 101 * 99 = 9,999 fits.
void the_money_at_the_call() {
    Setting setting;
    setting.config.initial_capital = 10000;
    setting.config.margin_long = setting.config.margin_short = 100;
    compare(&Rules::money_at_call, setting, minutes({still(100), still(99)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 101);
            },
            "", "+101 1:99");
}

// Bar 1 meets the stop and comes back to one tick past the limit. The limit needs two, and they come
// in bar 2.
void the_extra_ticks_behind_a_stop() {
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 2;
    compare(&Rules::limit_distance_behind_stop, setting,
            minutes({still(100), ohlc(100, 103, 100, 100), ohlc(100, 100, 98, 99)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1, 101, 102);
            },
            "+1 2:101", "+1 1:101");
    compare(&Rules::limit_distance_behind_stop, setting,
            minutes({still(100), ohlc(100, 100, 97, 100), ohlc(100, 102, 100, 101)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1, 99, 98);
            },
            "-1 2:99", "-1 1:99");
}

void buys_ten(Sender& to, int bar) {
    if (bar == 0) to.order("buy", 10);
}

// A day may lose 100. At the low of bar 2 the ten units have lost 10 * 15 = 150, and at its close nothing.
void a_loss_that_the_day_makes_good() {
    Setting setting;
    setting.risk.emplace().max_intraday_loss = NativeLossLimit{100, false};
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    compare(&Rules::day_loss_at_each_price, setting,
            minutes({still(100), still(100), ohlc(100, 100, 85, 100), still(100)}), buys_ten,
            "+10 1:100 2:85", "+10 1:100");
    // Now an order costs 60, and the first one of the next day trades at its opening. From the equity behind
    // that the day loses 10 * 5 = 50 up to its end, from the one ahead of it 60 + 50 = 110.
    setting.config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    setting.config.commission_value = 60;
    auto bars = minutes({still(100), ohlc(100, 100, 95, 95)});
    bars[1].timestamp += day;
    compare(&Rules::day_loss_at_each_price, setting, bars, buys_ten, "+10 1:100", "+10 1:100 1:95");
}

// The run may lose 100 from its highest equity. The ten units win 10 * 20 = 200 and lose 150 of that again,
// and no order closes one of them.
void a_drawdown_without_a_close() {
    Setting setting;
    setting.risk.emplace().max_drawdown = NativeLossLimit{100, false};
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    compare(&Rules::drawdown_behind_closes, setting,
            minutes({still(100), still(100), still(120), still(105)}), buys_ten,
            "+10 1:100", "+10 1:100 3:105");
    // At 85 they have lost 150. The order that sells five there asks for it, and the limit closes the other
    // five. Without the word the opening asks ahead of that order and finds ten to close. That close has its turn
    // behind the order and keeps its units, as account_closes_wait says, so it opens five on the other side.
    // expectation corrected: "+5 1:100 2:85, +5 1:100 2:85" -> with "-5 2:85" behind it, because that word lets the
    // close keep its units now.
    compare(&Rules::drawdown_behind_closes, setting, minutes({still(100), still(100), still(85)}),
            [](Sender& to, int bar) {
                buys_ten(to, bar);
                if (bar == 1) to.order("sell", -5);
            },
            "+5 1:100 2:85, +5 1:100 2:85", "+5 1:100 2:85, +5 1:100 2:85, -5 2:85");
}

// The first losing day stops the run. The day of bar 1 ends with ten open units that have lost 10 * 5 = 50.
void a_day_that_ends_with_an_open_loss() {
    Setting setting;
    setting.risk.emplace().max_consecutive_loss_days = 1;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    auto bars = minutes({still(100), ohlc(100, 100, 95, 95), still(95)});
    bars[2].timestamp += day;
    compare(&Rules::loss_days_count_open, setting, bars, buys_ten, "+10 1:100 2:95", "+10 1:100");
}

// An order costs 50 here. Ten units trade at the close of the first day, where they need 500 and 450 are left:
// 4 * 50 / 50 = 4 are called. The day has lost, so the next one begins with the close of the limit, for all ten. At its
// opening the call ends four of them. The close ends the other six and opens four with the rest. docs/order-machine.md,
// rule 22: "a margin call that wait there trade first, and the limit's close keeps its size, so it can open the other
// side". Without the word the call has sold at that close, and the limit closes what is left. An order that waits far
// away changes nothing. Red before: in a program the close took the place of the call, and it ended all ten.
void the_lost_days_beside_a_call() {
    auto setting = half_of_its_worth(500);
    setting.config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    setting.config.commission_value = 50;
    setting.config.process_orders_on_close = true;
    setting.risk.emplace().max_consecutive_loss_days = 1;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    auto bars = minutes({still(100), still(98)});
    bars[1].timestamp += day;
    for (const bool far : {false, true}) {
        const auto ten = [far](int side) -> Calls {
            return [=](Sender& to, int bar) {
                if (bar == 0) to.order("ten", 10 * side);
                if (bar == 0 && far) to.order("far", side, none, 100 + 90 * side);
            };
        };
        compare(&Rules::account_closes_wait, setting, bars, ten(1),
                "+4 0:100 1:98, +6 0:100 1:98, -4 1:98", "+4 0:100 0:100, +6 0:100 1:98");
        compare(&Rules::account_closes_wait, setting, mirrored(bars), ten(-1),
                "-4 0:100 1:102, -6 0:100 1:102, +4 1:102", "-4 0:100 0:100, -6 0:100 1:102");
    }
}

// The last order of the day ends one of five units 10 below their price, and that reaches the drawdown. The close of
// this limit waits for the next day, which begins with the close of the lost days. Each has the four units that were
// held when it was sent, and the second one opens four. Recorded on TradingView in this shape
// (tests/test_losing_days_close.cpp, "the drawdown's close waits at the end of the lost day"). Red before: a program
// sent one close for both.
void the_lost_days_beside_another_limit() {
    Setting setting;
    setting.config.process_orders_on_close = true;
    auto& risk = setting.risk.emplace();
    risk.max_drawdown = NativeLossLimit{1, false};
    risk.max_consecutive_loss_days = 1;
    risk.action = NativeRiskAction::FlattenAndBlock;
    auto bars = minutes({still(100), ohlc(100, 100, 90, 90), still(90)});
    bars[2].timestamp += day;
    const auto five = [](int side) -> Calls {
        return [side](Sender& to, int bar) {
            if (bar == 0) to.order("three", 3 * side);
            if (bar == 0) to.order("two", 2 * side);
            if (bar == 1) to.order("cut", -side);
        };
    };
    compare(&Rules::account_closes_wait, setting, bars, five(1),
            "+1 0:100 1:90, +2 0:100 2:90, +2 0:100 2:90, -4 2:90",
            "+1 0:100 1:90, +2 0:100 1:90, +2 0:100 1:90");
    compare(&Rules::account_closes_wait, setting, mirrored(bars), five(-1),
            "-1 0:100 1:110, -2 0:100 2:110, -2 0:100 2:110, +4 2:110",
            "-1 0:100 1:110, -2 0:100 1:110, -2 0:100 1:110");
}

// Its close is where a program with every word on still trades otherwise than a script: it takes what is left. A stop
// buys two units at 104, and they close two of the three that are sold. The exit for all three has the same price and
// trades behind it. The script's still buys three and opens two on the other side. docs/order-machine.md, rule 13:
// "A collected order keeps its units even if its lot disappears."
void an_exit_behind_another_order() {
    const auto bars = minutes({still(100), still(100), ohlc(100, 105, 100, 105)});
    const Calls calls = [](Sender& to, int bar) {
        if (bar != 0) return;
        to.order("two", 2, none, 104);
        to.order("three", -3);
        to.exit({"exit", "three", 0, none, 104});
    };
    Script script({}, calls);
    run_script(script, {}, bars);
    expect(script, "-2 1:100 2:104, -1 1:100 2:104, +2 2:104", "the script");
    Program program(calls);
    run_program(program, taken_over(script, {}, bars), bars);
    expect(program, "-2 1:100 2:104, -1 1:100 2:104", "the program");
}

// In one round two units are bought, which cut the lot of three, and two are sold. The script sends the exit of the lot
// that is cut back at once, so it stands ahead of the one that is born with the new lot. A program hears of the cut
// behind the round. Its `reprice` at the same price, called in that notice, sends the close behind the others from then
// on, and so behind the newborn one as well (docs/pages/native-engine.md, "Where an earlier fill has cut the lot of an
// exit"). The cut comes at market, at a stop or at a limit, and the birth at a stop, at market or at a stop-limit.
void a_cut_and_a_birth_in_one_round() {
    struct Behind final : Program {
        using Program::Program;
        void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
            if (fill.request().label != "cut") return;
            for (const auto& order : native_working_requests())
                if (order.definition->request.label == "exit")
                    CHECK(reprice(order.definition->handle, 104).successor.has_value());
        }
    };
    Setting setting;
    setting.config.close_entries_rule_any = true;
    const auto bars = minutes({still(100), still(100), still(100), ohlc(100, 105, 100, 105)});
    const struct { double cut_limit, cut_stop, limit, stop; } rows[]{
        {none, none, none, 101}, {none, 99, none, none}, {101, none, 99, 101}};
    for (const auto& row : rows) {
        const Calls calls = [row](Sender& to, int bar) {
            if (bar == 0) to.order("three", -3);
            if (bar == 0) to.exit({"exit", "three", 0, none, 104});
            if (bar != 1) return;
            to.order("cut", 2, row.cut_limit, row.cut_stop);
            to.order("born", -2, row.limit, row.stop);
            to.exit({"its exit", "born", 0, none, 104});
        };
        Script script(setting, calls);
        run_script(script, setting, bars);
        expect(script, "-2 1:100 2:100, -1 1:100 3:104, -2 2:100 3:104", "the script");
        Behind program(calls);
        run_program(program, taken_over(script, setting, bars), bars);
        expect(program, "-2 1:100 2:100, -2 2:100 3:104, -1 1:100 3:104", "the program");
    }
}

// A fill takes its units off the other members of its group. A script's exit has them again when its trail moves its
// stop. docs/order-machine.md, rule 12e: "The stop that it moves says something new, so it gets the units back that the
// group has taken". A program's close stays at what is left. The trail for two units starts at 102 and has seen 104.
// The sale of one trades at 103 and closes the lot that was opened first, so the exit's own lot is whole. With 105 the
// stop comes to 103. With 104.5 it stays at 102, so the better price asks for just what is on record, and the exit
// stays at one unit.
void an_exit_that_its_group_lowers() {
    Setting setting;
    setting.move = 10;
    setting.config.close_entries_rule_any = true;
    const Calls calls = [](Sender& to, int bar) {
        if (bar == 0) to.order("one", 1);
        if (bar == 0) to.order("two", 2);
        if (bar == 0) to.exit({"exit", "two", 0, none, none, 102, 2, 1});
        if (bar == 1) to.order("sale", -1, 103, none, 1, true);
    };
    const struct { double best; const char *script, *program; } rows[]{
        {104, "+1 1:100 2:103, +1 1:100 4:102, +1 1:100", "+1 1:100 2:103, +1 1:100 4:102, +1 1:100"},
        {104.5, "+1 1:100 2:103, +1 1:100 4:102, +1 1:100", "+1 1:100 2:103, +1 1:100 4:102, +1 1:100"},
        {105, "+1 1:100 2:103, +2 1:100 4:103", "+1 1:100 2:103, +1 1:100 4:103, +1 1:100"}};
    for (const auto& row : rows) {
        const auto bars = minutes({still(100), ohlc(100, 104, 100, 104), still(103),
                                   ohlc(103, row.best, 103, row.best), ohlc(row.best, row.best, 102, 102)});
        Script script(setting, calls);
        run_script(script, setting, bars);
        expect(script, row.script, "the script");
        auto setup = taken_over(script, setting, bars);
        setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        Program program(calls);
        run_program(program, setup, bars);
        expect(program, row.program, "the program");
    }
}

// The exit of one unit waits at 95 behind an order at market that turns the position and is refused. That needs
// 20 * 100 / 2 = 1,000 at its call and has 1,001. So it may cost 1,001 * 2 / 20 = 100.1 at the most, and the next bar
// opens at 102. docs/order-machine.md, rule 20: "The exits it put to sleep stay asleep." The price passes the script's
// exit by in bar 2, and in bar 3 as well, unless the script has called it anew. A program's close waits for nothing.
void an_exit_behind_a_refused_order() {
    const auto setting = half_of_its_worth(1001);
    const auto bars = minutes({still(100), still(100), ohlc(102, 102, 94, 98), ohlc(98, 98, 94, 94)});
    for (const bool anew : {false, true}) {
        const Calls calls = [anew](Sender& to, int bar) {
            if (bar == 0) to.order("one", 1);
            if (bar == 1) to.order("turn", -21);
            if (bar == 0 || (bar == 2 && anew)) to.exit({"exit", "one", 0, none, 95});
        };
        Script script(setting, calls);
        run_script(script, setting, bars);
        expect(script, anew ? "+1 1:100 3:95" : "+1 1:100", "the script");
        Program program(calls);
        run_program(program, taken_over(script, setting, bars), bars);
        expect(program, "+1 1:100 2:95", "the program");
    }
}

// The same behind a margin call.
// Twenty units trade five ticks beyond the opening at 100. They need 1,000 there, and 1,050 - 20 * 5 = 950 are left:
// 4 * floor(50 / 50) = 4 are called. The stop is sent behind that fill, and the price has reached it already. So both
// trade where the way goes on, the call first. The script's exit keeps its twenty units and opens the other side with
// four. A program's close takes the sixteen that are left.
void an_exit_behind_a_margin_call() {
    auto setting = half_of_its_worth(1050);
    setting.config.slippage = 5;
    setting.config.calc_on_order_fills = true;
    const auto bars = minutes({still(100), ohlc(100, 102, 98, 100)});
    for (const int side : {1, -1}) {
        const Calls calls = [side](Sender& to, int bar) {
            if (bar == 0) to.order("twenty", 20 * side);
            else if (side * to.held() > 0) to.exit({"exit", "", 0, none, 100. + side});
        };
        Script script(setting, calls);
        run_script(script, setting, bars);
        expect(script, side > 0 ? "+4 1:105 1:95, +16 1:105 1:95, -4 1:95"
                                : "-4 1:95 1:105, -16 1:95 1:105, +4 1:105", "the script");
        Program program(calls);
        run_program(program, taken_over(script, setting, bars), bars);
        expect(program, side > 0 ? "+4 1:105 1:95, +16 1:105 1:95" : "-4 1:95 1:105, -16 1:95 1:105", "the program");
    }
}

// With several lots under the rule "ANY" the two differ, on purpose: a script's margin call closes its units on every
// lot, and a program's closes them once, from the oldest lot on. docs/order-machine.md, rule 21: "Under ANY it is a
// close of its size on every lot". Two lots of ten from 100 need 20 * 98 / 2 = 980 at 98, and 1,000 - 20 * 2 = 960 are
// left. 20 * 2 / 98 is less than one unit, so one is called.
void a_margin_call_beside_two_lots() {
    for (const bool any : {false, true}) {
        auto setting = half_of_its_worth(1000);
        setting.config.close_entries_rule_any = any;
        const auto bars = minutes({still(100), still(100), still(98)});
        const Calls calls = [](Sender& to, int bar) {
            if (bar == 0) to.order("one", 10);
            if (bar == 0) to.order("two", 10);
        };
        Script script(setting, calls);
        run_script(script, setting, bars);
        const std::string once = "+1 1:100 2:98, +9 1:100, +10 1:100";
        expect(script, any ? "+1 1:100 2:98, +1 1:100 2:98, +9 1:100, +9 1:100" : once, "the script");
        Program program(calls);
        run_program(program, taken_over(script, setting, bars), bars);
        expect(program, once, "the program");
    }
}

// An order costs 4. Three units and one are held, and one calculation sends one more order at market and closes
// everything. docs/order-machine.md has what a script's close does there, in rules 7, 9, 13 and 16.
//
// By default it is one order for the lots that are open at its call ("make one order"), so the lot of a purchase stays.
// It pays 4 once. The two lots bear 3 and 1 of that by their units, beside the 4 that each has paid at its opening.
// Where a sale uses up the older lot, the close does nothing ("fewer lots in the book than in scope").
//
// With the rule "ANY" it is a close for each lot ("use a market exit per lot"), and each pays 4. It covers later lots,
// too, until no lot is left. "The buys fill, one after the other, then the sells." So the lot of a purchase beside
// longs is there before the others are sold, and it is closed as well, wherever the close was called. Beside shorts the
// closes buy. They go first, no lot is left, and the lot of a sale stays. Where a sale uses up the older of two longs,
// the close sells the other one.
//
// A program names the units, sends no close, or sends one for each lot. That of a lot that is still to open waits for
// its entry. `Flatten` takes what is there at its turn (docs/pages/native-engine.md: "Reduce/Flatten use **current**
// exposure"). Behind the purchase that is the same as under "ANY", but it is one order: eight units share the 4.
void a_close_of_everything_beside_an_order_at_market() {
    Setting setting;
    setting.config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    setting.config.commission_value = 4;
    const auto bars = minutes({still(100), still(100), still(110)});
    const std::string both = "+3 1:100 2:110, +1 1:100 2:110", one_is_left = "+3 1:100 2:110, +1 1:100";
    const std::string new_one_stays = both + ", +4 2:110", new_one_goes = both + ", +4 2:110 2:110";
    const std::string new_short_stays = "-3 1:100 2:110, -1 1:100 2:110, -4 2:110";
    const auto pays = [](const NativeStrategyHost& host, const std::vector<double>& fees) {
        CHECK(host.trade_count() == int(fees.size()));
        for (int i = 0; i < std::min(host.trade_count(), int(fees.size())); ++i)
            CHECK(host.get_trade(i).commission == fees[std::size_t(i)]);
    };
    NativeRunSpec setup;
    const auto by_script = [&](const char* who, bool any, int side, double more, const std::string& trades,
                               const std::vector<double>& fees, bool close_first = false) {
        setting.config.close_entries_rule_any = any;
        Script script(setting, [side, more, close_first](Sender& to, int bar) {
            if (bar == 0) to.order("first", 3 * side);
            if (bar == 0) to.order("second", side);
            if (bar != 1) return;
            if (close_first) to.close_all();
            to.order("one more", more);
            if (!close_first) to.close_all();
        });
        run_script(script, setting, bars);
        expect(script, trades, who);
        pays(script, fees);
        setup = taken_over(script, setting, bars);
    };
    by_script("the script behind a purchase", false, 1, 4, new_one_stays, {7, 5});
    by_script("the script behind a sale", false, 1, -3, one_is_left, {8});
    by_script("ANY behind a purchase", true, 1, 4, new_one_goes, {8, 8, 8});
    by_script("ANY ahead of a purchase", true, 1, 4, new_one_goes, {8, 8, 8}, /*close_first=*/true);
    by_script("ANY behind a sale", true, 1, -3, both, {8, 8});
    by_script("ANY behind a sale beside shorts", true, -1, -4, new_short_stays, {8, 8});

    no::RequestHandle first, second, third;
    const auto by_program = [&](const char* who, int side, double more, const std::function<void(Host&)>& close,
                                const std::string& trades, const std::vector<double>& fees) {
        Host host;
        host.calculation = [&](Host& to) {
            if (to.calculations == 1) first = put(to, tx(3 * side, "first"));
            if (to.calculations == 1) second = put(to, tx(side, "second"));
            if (to.calculations != 2) return;
            third = put(to, tx(more, "one more"));
            close(to);
        };
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        expect(host, trades, who);
        pays(host, fees);
    };
    const auto each_lot = [&](Host& to) {
        const auto lots = to.native_open_lots(none);
        CHECK(lots.size() == 2);
        if (lots.size() != 2) return;
        auto close = reduce(3);
        close.owner = no::BindOpening{first, lots[0].cycle};
        put(to, close);
        close = reduce(1);
        close.owner = no::BindOpening{second, lots[1].cycle};
        put(to, close);
    };
    const auto each_lot_and_the_new_one = [&](Host& to) {
        each_lot(to);
        no::Request close{no::Reduce{no::OwnerOpenedUnits{}}, "close", ""};
        close.owner = no::WaitForApplied{third};
        put(to, close);
    };
    const auto flatten = [](Host& to) { put(to, flat()); };
    by_program("one order with the units", 1, 4, [](Host& to) { put(to, tx(-4, "close")); }, new_one_stays, {7, 5});
    by_program("no close", 1, -3, [](Host&) {}, one_is_left, {8});
    by_program("a close for each lot", 1, 4, each_lot_and_the_new_one, new_one_goes, {8, 8, 8});
    by_program("a close for each short", -1, -4, each_lot, new_short_stays, {8, 8});
    by_program("Flatten behind a purchase", 1, 4, flatten, new_one_goes, {5.5, 4.5, 6});
    by_program("Flatten behind a sale", 1, -3, flatten, both, {8, 8});
}

// Ten units from 108 need 480 at the close of 96 and have 540 - 120: 4 * floor(60 / 48) = 4. The calculation there
// cancels that call and sells eight. Behind it the account finds the same and calls four again. At the next opening the
// sale goes first and leaves two, so the call opens two. docs/order-machine.md, rule 21: "the call keeps its side and
// units. Excess can open the other side." Ten sold at 92 need 520 at 104, and 4 * floor(100 / 52) = 4. Without the word
// the first call has sold at the close, and the sale opens two. Red before: a program's call never opened.
void a_call_for_more_than_is_left() {
    const auto setting = half_of_its_worth(540);
    const auto bars = minutes({still(100), ohlc(100, 110, 95, 96), still(95)});
    const auto sends = [](int side) -> Calls {
        return [side](Sender& to, int bar) {
            if (bar == 0) to.order("ten", 10 * side, none, 100 + 8 * side);
            if (bar == 1) to.cancel_all();
            if (bar == 1) to.order("eight", -8 * side);
        };
    };
    compare(&Rules::account_closes_wait, setting, bars, sends(1),
            "+8 1:108 2:95, +2 1:108 2:95, -2 2:95", "+4 1:108 1:96, +6 1:108 2:95, -2 2:95");
    compare(&Rules::account_closes_wait, setting, mirrored(bars), sends(-1),
            "-8 1:92 2:105, -2 1:92 2:105, +2 2:105", "-4 1:92 1:104, -6 1:92 2:105, +2 2:105");
}

// Here the two differ, on purpose. Four units from 110 have lost 160 at the close, and the account had 120. The
// calculation there sends a close for all four. Behind it the margin call sells them at that very price, and the close
// comes at the next opening. The script's keeps its units, and nobody asks it for money, so it opens four on the other
// side. A market order of the program would be refused, so its close is a Reduce. That never opens and finds nothing
// any more.
void a_close_below_zero_behind_a_margin_call() {
    for (const int side : {1, -1}) {
        Setting setting;
        setting.config.initial_capital = 120;
        (side > 0 ? setting.config.margin_long : setting.config.margin_short) = 25;
        auto bars = minutes({still(100), ohlc(100, 140, 70, 70), still(70)});
        if (side < 0) bars = mirrored(bars);
        const Calls calls = [side](Sender& to, int bar) {
            if (bar == 0) to.order("four", 4 * side, none, 100 + 10 * side);
            if (bar == 1) to.close_all();
        };
        Script script(setting, calls);
        run_script(script, setting, bars);
        expect(script, side > 0 ? "+4 1:110 1:70, -4 2:70" : "-4 1:90 1:130, +4 2:130", "the script");
        Program program(calls);
        run_program(program, taken_over(script, setting, bars), bars);
        expect(program, side > 0 ? "+4 1:110 1:70" : "-4 1:90 1:130", "the program");
        CHECK(program.poor_closes == 1);
    }
}

// The run calculates behind the fills of a stop, and each calculation answers with one more purchase.
// They trade at the open, at the open again, at the high and at the low. That is recorded on
// TradingView (tests/test_order_link_loop.cpp). Otherwise the second one waits for the next opening.
void a_market_order_at_a_corner() {
    Setting setting;
    setting.config.calc_on_order_fills = true;
    compare(&Rules::market_trades_on_the_way, setting,
            minutes({still(100), ohlc(100, 103, 93, 95), still(96)}),
            [sent = 0](Sender& to, int bar) mutable {
                constexpr const char* names[]{"first", "second", "third", "fourth"};
                if (bar < 2 && sent < 4 && to.held() == sent) to.order(names[sent++], 1);
            },
            "+1 1:100, +1 1:100, +1 1:103, +1 1:93", "+1 1:100, +1 2:96");
    // The stop trades on the way up at 105, and the calculation for it comes at the high of 106.
    compare(&Rules::market_trades_on_the_way, setting,
            minutes({still(100), ohlc(100, 106, 90, 95), still(98)}),
            [closed = false](Sender& to, int bar) mutable {
                if (bar == 0) to.order("buy", 1, none, 105);
                if (to.held() > 0 && !std::exchange(closed, true)) to.close_all();
            },
            "+1 1:105 1:106", "+1 1:105 2:98");
}

// A program hears of each fill, which a script doesn't. What it answers on the way to 106 trades where
// the stop has traded, and so does a child at market.
void a_market_order_behind_a_fill() {
    const auto bars = minutes({still(100), ohlc(100, 106, 90, 95), still(98)});
    for (const bool child : {false, true}) for (const bool on : {true, false}) {
        const no::Request close{no::Flatten{}, "close", ""};
        Host host;
        host.calculation = [child](Host& to) {
            if (to.calculations != 1) return;
            auto entry = tx(1, "entry");
            entry.trigger = no::Stop{105};
            const auto parent = put(to, entry);
            no::Request leg{no::Reduce{no::OwnerOpenedUnits{}}, "close", ""};
            leg.owner = no::WaitForApplied{parent};
            if (child) put(to, leg);
        };
        if (!child) host.notification = [close](Host& to, const no::ExecutionAppliedEvent& fill) {
            if (fill.request().label == "entry") put(to, close);
        };
        auto setup = spec("market-on-the-way");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        setup.order_rules.market_trades_on_the_way = on;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        expect(host, on ? "+1 1:105 1:105" : "+1 1:105 2:98", child ? "a child" : "an answer");
    }
}

// The stop trades on the way up at 105. A program hears of it there, and what it answers trades there. With the
// word it hears of it at the high of 106. It stands at that price then and trades there, as a script does that
// calculates behind its fills.
void an_answer_at_the_next_price() {
    Setting setting;
    setting.config.calc_on_order_fills = true;
    const auto bars = minutes({still(100), ohlc(100, 106, 90, 95), still(98)});
    Script script(setting, [closed = false](Sender& to, int bar) mutable {
        if (bar == 0) to.order("buy", 1, none, 105);
        if (to.held() > 0 && !std::exchange(closed, true)) to.close_all();
    });
    run_script(script, setting, bars);
    expect(script, "+1 1:105 1:106", "the script");
    for (const bool later : {true, false}) {
        double traded = 0, stands = 0;
        Host host;
        host.calculation = [](Host& to) {
            if (to.calculations != 1) return;
            auto entry = tx(1, "entry");
            entry.trigger = no::Stop{105};
            put(to, entry);
        };
        host.notification = [&traded, &stands](Host& to, const no::ExecutionAppliedEvent& fill) {
            if (fill.request().label != "entry") return;
            traded = fill.resolved_price;
            stands = to.current_execution_point()->price;
            const no::Request close{no::Flatten{}, "close", ""};
            put(to, close);
        };
        auto setup = spec("answers");
        setup.order_rules.market_trades_on_the_way = true;
        setup.order_rules.fills_told_at_next_price = later;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        expect(host, later ? "+1 1:105 1:106" : "+1 1:105 1:105",
               later ? "the program" : "the program that hears at once");
        CHECK(traded == 105 && stands == (later ? 106 : 105));
    }
}

// A close over a list of entries takes all that is held of it. The host is a program, or it stands beside a script
// that sends nothing.
template<class Engine>
struct Lister : Engine {
    std::function<void(NativeStrategyHost&, int bar)> calls;

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Engine::resolve_execution_terms(facts);
        if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};
struct ListingProgram final : Lister<NativeStrategyHost> {
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        calls(*this, context.coordinate.interval_index);
    }
};
struct ListingScript final : Lister<source::PineStrategyHost> {
    std::optional<NativeLossLimit> loss_of_a_day;

    explicit ListingScript(const Setting& setting) {
        if (setting.risk) loss_of_a_day = setting.risk->max_intraday_loss;
        configure_pine_strategy(setting.config);
        set_syminfo_mintick(setting.tick);
        set_syminfo_metadata("qty_step", 1);
        if (!setting.own.empty()) CHECK(set_chart_bars(setting.own.data(), int(setting.own.size())));
    }
    void on_source_bar(const Bar&) override {
        if (loss_of_a_day) set_pine_risk_max_intraday_loss(loss_of_a_day->value, loss_of_a_day->percent);
        calls(*this, pine_bar_index());
    }
};

// A program by itself, whenever it hears of its fills, and one beside a script. Each has every price walked, and then
// it takes the short ways. All of them trade alike.
void alone_and_beside(const Setting& setting, const std::vector<Bar>& bars,
                      const std::function<void(NativeStrategyHost&, int bar)>& calls, const char* trades) {
    const auto check = [trades](const NativeStrategyHost& host, std::string who, bool quick) {
        who += quick ? ", with short ways" : "";
        CHECK(host.last_error().empty());
        expect(host, trades, who.c_str());
    };
    Script idle(setting, [](Sender&, int) {});
    run_script(idle, setting, bars);
    auto setup = taken_over(idle, setting, bars);
    for (const bool quick : {false, true}) {
        for (const bool later : {false, true}) {
            setup.order_rules.fills_told_at_next_price = later;
            ListingProgram program;
            program.calls = calls;
            NativeExecutionConsumer::bound(program).set_quiet_point_match(quick);
            REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
            program.run(bars.data(), int(bars.size()));
            check(program, later ? "the program" : "the program that hears at once", quick);
        }
        ListingScript script(setting);
        script.calls = calls;
        NativeExecutionConsumer::bound(script).set_quiet_point_match(quick);
        script.run(bars.data(), int(bars.size()), "1", setting.chart, false);
        check(script, "beside a script", quick);
    }
}

// A trail over a list of entries runs five behind, and its best price is 100. The first of them has gone. The second
// one goes to a limit where a bar opens at 110, or where the chart closes there behind minutes that stand at 100. The
// trail "looks at the opening of a made bar, and at a chart's own close, behind the orders there". "While none of its
// lots is held no price counts" (docs/order-machine.md, "Trails"). So the third one, bought at 106, finds the best
// price at 100, however long the second one was held. The opening at 106 lifts it, the stop stands at 101, and the
// fall to 104 leaves the lot alone.
//
// Beside a script the host's order goes by trail_meets_at_best "as if" it was off, and then "a print moves all running
// trails before the first order has its turn there" (docs/pages/native-engine.md). So the 110 counts, and the stop
// stands at 105. The fall sells the third lot there, or at 104 where the chart closes there in one step.
void a_lot_that_goes_before_the_trail_looks() {
    for (const int held : {0, 2}) for (const bool closes : {false, true}) {
        std::vector<Bar> bars(3 + held, still(100));
        if (closes) bars.insert(bars.end(), {ohlc(100, 110, 100, 110), still(106)});
        else bars.push_back(ohlc(110, 110, 106, 106));
        bars.insert(bars.end(), {ohlc(106, 106, 104, 104), still(104)});
        Setting setting;
        if (closes) {
            setting.chart = "5";
            setting.own = minutes(std::exchange(bars, {}), 5);
            for (const Bar& bar : setting.own) bars.insert(bars.end(), 5, still(bar.open));
        }
        bars = minutes(bars);
        const int goes = 3 + held, back = goes + closes;
        const auto calls = [goes, back, list = no::CohortHandle{}](NativeStrategyHost& to, int bar) mutable {
            const auto sends = [&to](const no::Request& request) {
                const auto sent = to.submit(request);
                REQUIRE(sent.handle);
                return *sent.handle;
            };
            const auto trades = [&to](const no::RequestHandle& order) {
                REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(to.execute_current(command(order))));
            };
            const auto joins = [&](const char* label) {
                const auto entry = sends(tx(1, label));
                to.cohort_add(list, entry);
                trades(entry);
            };
            if (bar == 0) {
                list = to.cohort_open();
                joins("first");
                no::Request trail{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "trail", ""};
                trail.owner = no::BindCohort{list};
                trail.trigger = no::Trail{5};
                sends(trail);
            }
            if (bar == 1) trades(sends(reduce(1)));
            if (bar == 2) joins("second");
            if (bar == goes - 1) {
                auto out = reduce(1);
                out.trigger = no::Limit{108};
                sends(out);
            }
            if (bar == back) joins("third");
        };
        const auto check = [&](const NativeStrategyHost& host, std::string who, bool quick, bool counts = false) {
            who += std::string(closes ? ", at a close" : ", at an opening") + (held ? ", held before" : "")
                + (quick ? ", with short ways" : "");
            CHECK(host.last_error().empty());
            std::string trades = "+1 0:100 1:100, +1 2:100 " + std::to_string(goes) + ":110, +1 " + std::to_string(back)
                + ":106";
            if (counts) trades += " " + std::to_string(back + 1) + (closes ? ":104" : ":105");
            expect(host, trades, who.c_str());
        };
        Script idle(setting, [](Sender&, int) {});
        run_script(idle, setting, bars);
        auto setup = taken_over(idle, setting, bars);
        const auto& fed = closes ? setting.own : bars;
        for (const bool quick : {false, true}) {
            // Neither of the account's words has a part in this.
            for (const bool waits : {false, true}) for (const bool later : {false, true}) {
                setup.order_rules.looks_after_each_lot = setup.order_rules.account_closes_wait = waits;
                setup.order_rules.fills_told_at_next_price = later;
                ListingProgram program;
                program.calls = calls;
                NativeExecutionConsumer::bound(program).set_quiet_point_match(quick);
                REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
                program.run(fed.data(), int(fed.size()));
                check(program, std::string("the program") + (waits ? "" : " without the account's words")
                                   + (later ? "" : " that hears at once"), quick);
            }
            ListingScript script(setting);
            script.calls = calls;
            NativeExecutionConsumer::bound(script).set_quiet_point_match(quick);
            script.run(bars.data(), int(bars.size()), "1", setting.chart, closes);
            check(script, "beside a script", quick, /*counts=*/true);
        }
    }
}

// On the way the price counts at which such an entry goes, for it is held up to there: "The first one that does is that
// of the next order that has its turn farther on that way" (docs/pages/native-engine.md, "Cohorts"). A stop buys the
// second one at 108, behind the low of its bar, and its target sells it at 110, before the way ends at 112. So the best
// price is 110, and the fall sells the third one at 105, alone as beside a script.
//
// Or a limit behind a stop buys the second one at 110, exactly where the bar closes, and it stays (`at_the_close`).
// "A lot bought at a corner counts the corner's price, for the next stretch begins there", but behind the close none
// begins. So the first price that counts is the next opening, 106: the stop stands at 101, and the lot is held,
// whenever the program hears of its fills, and beside a script as well.
void a_lot_on_the_way(bool at_the_close) {
    const Setting setting;
    const auto bars = minutes({still(100), still(100), still(100),
                               at_the_close ? ohlc(100, 114, 100, 110) : ohlc(100, 112, 98, 112), still(106),
                               ohlc(106, 106, 104, 104), still(104)});
    const auto calls = [at_the_close, list = no::CohortHandle{}](NativeStrategyHost& to, int bar) mutable {
        const auto sends = [&to](const no::Request& request) {
            const auto sent = to.submit(request);
            REQUIRE(sent.handle);
            return *sent.handle;
        };
        const auto trades = [&to](const no::RequestHandle& order) {
            REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(to.execute_current(command(order))));
        };
        const auto joins = [&](const char* label, no::Trigger trigger) {
            auto entry = tx(1, label);
            entry.trigger = std::move(trigger);
            const auto sent = sends(entry);
            to.cohort_add(list, sent);
            return sent;
        };
        if (bar == 0) {
            list = to.cohort_open();
            trades(joins("first", no::Market{}));
            no::Request trail{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "trail", ""};
            trail.owner = no::BindCohort{list};
            trail.trigger = no::Trail{5};
            sends(trail);
        }
        if (bar == 1) trades(sends(reduce(1)));
        if (bar == 2 && at_the_close) joins("second", no::StopLimit{114, 110});
        if (bar == 2 && !at_the_close) {
            no::Request target{no::Reduce{no::OwnerOpenedUnits{}}, "target", ""};
            target.owner = no::WaitForApplied{joins("second", no::Stop{108})};
            target.trigger = no::Limit{110};
            sends(target);
        }
        if (bar == 4 && !at_the_close) trades(joins("third", no::Market{}));
    };
    alone_and_beside(setting, bars, calls,
                     at_the_close ? "+1 0:100 1:100, +1 3:110" : "+1 0:100 1:100, +1 3:108 3:110, +1 4:106 5:105");
}

// The account looks "where the way of a bar ... comes to the start of a trail for the first time"
// (docs/pages/native-engine.md, `looks_after_each_lot`). This trail starts at 99, and the opening at 102 has jumped
// over that. Bar 4 is the first to come down there, and no limit is reached. The next day may lose 25. At 99 the ten
// units have lost 30, but the way has been there before. So the account looks next at 97, where the way turns.
//
// Red before beside a script, with the short ways: all was quiet from 102 down to the trail's stop, as if no start lay
// between. So bar 4 went by, and a day later the account looked at 99 and sold there. A script's levels are counts of
// ticks, and the start came as a price. With a tick of 1 that is the same, and a program by itself compares prices.
void a_start_behind_a_quiet_bar() {
    Setting setting;
    setting.tick = 0.25;
    setting.risk = a_day_may_lose(25);
    auto bars = minutes({still(100), ohlc(100, 100, 98, 98), still(102), ohlc(102, 102, 101, 102),
                         ohlc(102, 102, 98, 102), ohlc(102, 102, 97, 98)});
    bars[5].timestamp += day;
    alone_and_beside(setting, bars, [](NativeStrategyHost& to, int bar) {
        if (bar == 0) REQUIRE(to.submit(tx(10, "buy")).handle);
        if (bar == 1) REQUIRE(to.submit(no::Request{no::Flatten{}, "trail", "", no::Trail{20, 99}}).handle);
    }, "+10 1:100 5:97");
}

// A trail that names units is a close too: "a sale closes what is long" (docs/pages/native-engine.md). It goes along
// with the way to 110 and sells at 105, five behind, where nobody else waits. Nothing changes that: not when the
// program hears of its fills, not trail_meets_at_best, and not whether the short ways are taken.
void a_trail_on_units_goes_along() {
    const auto bars = minutes({still(100), ohlc(100, 110, 100, 104), still(104)});
    for (const bool later : {true, false}) for (const bool meets : {true, false}) for (const bool quick : {true, false}) {
        Host host;
        NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
        host.calculation = [](Host& to) {
            if (to.calculations != 1) return;
            put(to, tx(1, "buy"));
            auto trail = tx(-1, "trail");
            trail.trigger = no::Trail{5};
            put(to, trail);
        };
        auto setup = spec("trail-on-units");
        setup.order_rules.fills_told_at_next_price = later;
        setup.order_rules.trail_meets_at_best = meets;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        expect(host, "+1 0:100 1:105", later ? "the program" : "the program that hears at once");
    }
}

// Ten units are bought at the close of bar 0 with a capital of 510, and half of their worth is the margin. On the way
// down to 60 the stop sells one of them at 70. The account looks behind that fill: 210 are left where 9 * 70 / 2 = 315
// are needed, so three units go there. At the low it is one more, with 150 against 6 * 60 / 2 = 180. With the word the
// account looks at the low alone. There 120 are left against 9 * 60 / 2 = 270, and that is five units.
void a_margin_that_runs_out_on_the_way() {
    const auto bars = minutes({still(100), ohlc(100, 100, 60, 60), still(60)});
    for (const bool later : {true, false}) {
        Host host;
        host.calculation = [](Host& to) {
            if (to.calculations != 1) return;
            put(to, tx(10, "buy"));
            auto stop = tx(-1, "stop");
            stop.trigger = no::Stop{70};
            put(to, stop);
        };
        auto setup = spec("account-looks");
        setup.initial_capital = 510;
        setup.quantity_grid = 1;
        setup.margin = NativeMarginModel{0.5, 0.5, 0.5, 0.5};
        setup.order_rules.fills_told_at_next_price = later;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), int(bars.size()));
        completed(host);
        expect(host, later ? "+1 0:100 1:70, +5 0:100 1:60, +4 0:100"
                           : "+1 0:100 1:70, +3 0:100 1:70, +1 0:100 1:60, +5 0:100",
               later ? "the program" : "the program that hears at once");
    }
}

// Two fills are allowed on a day, and the second one is on the way up. "A limit's close is made once, at the look after
// the round that reaches the limit, for everything held then", and "what opens later stays" (docs/order-machine.md,
// rule 22). The account looks where the way comes to the start of the trail, at 104. The close trades there, and the
// unit from 106 stays. Red before: a program that hears of its fills at the next price looked for the same limit once
// more where the way ended, and closed that unit, too.
void a_limit_that_closes_on_the_way() {
    Setting setting;
    setting.risk.emplace().max_fills_per_day = 2;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    const auto sent = [](double more, double start, double late) -> Calls {
        return [=](Sender& to, int bar) {
            if (bar != 0) return;
            to.order("in", 1);
            to.exit({"out", "in", 0, none, none, start, 10});
            to.order("more", 1, none, more);
            to.order("late", 1, none, late);
        };
    };
    const auto bars = minutes({still(100), ohlc(100, 108, 100, 108), still(108)});
    alike(setting, bars, sent(102, 104, 106), "+1 1:100 1:104, +1 1:102 1:104, +1 1:106");
    // The way ends at the start, at 3. The stop at 0 that it has run past has its turn there, beside the close and
    // ahead of it, and the account looks once more. Red before, too.
    alike(setting, minutes({still(-5), ohlc(-5, 3, -5, 3), still(3)}), sent(-3, 3, 0),
          "+1 1:-5 1:3, +1 1:-3 1:3, +1 1:3");
    // No trail starts behind the second fill. So the close is made at the high, and the unit from 95 stays.
    alike(setting, minutes({still(100), ohlc(100, 108, 90, 95), still(95)}),
          [](Sender& to, int bar) {
              if (bar != 0) return;
              to.order("in", 1);
              to.order("more", 1, none, 102);
              to.order("late", 1, 95);
          },
          "+1 1:100 1:108, +1 1:102 1:108, +1 1:95");
    // An account whose orders don't wait closes at the fill itself, and no start brings it a look.
    Script script(setting, sent(102, 104, 106));
    run_script(script, setting, bars);
    auto setup = taken_over(script, setting, bars);
    setup.order_rules.account_closes_wait = false;
    Program program(sent(102, 104, 106));
    run_program(program, setup, bars);
    expect(program, "+1 1:100 1:102, +1 1:102 1:102, +1 1:106", "the program whose account doesn't wait");
}

// The way to the low, -1, runs past the stop at 0 unseen. The trail of the short starts at just this low, and there the
// purchase has its extra tick. It goes first, and the trail leaves with its lot. "What the way runs past unseen has its
// turn" then "right there" (docs/order-machine.md, rule 1). So the stop makes the second fill of the day at the low,
// and the close of the limit trades where the way goes on from it. Red before: the program's stop had its turn only
// there, and the close came at the next opening.
void a_start_that_goes_with_its_lot() {
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 1;
    setting.risk.emplace().max_fills_per_day = 2;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    auto bars = minutes({still(3), still(3), ohlc(3, 3, -1, 1), still(1)});
    for (int i : {2, 3}) bars[i].timestamp += day;
    alike(setting, bars,
          [](Sender& to, int bar) {
              if (bar != 0) return;
              to.order("in", -1);
              to.exit({"out", "in", 0, none, none, -1, 3});
              to.order("turn", 2, 0);
              to.order("back", -2, none, 0);
          },
          "-1 1:3 2:0, +1 2:0 2:-1, -1 2:-1 2:-1");
}

// A program that only calculates trades alike with these words off, too, whenever it hears of its fills.
void both_ways(const Setting& setting, const std::vector<Bar>& bars, const Calls& calls,
               std::initializer_list<Word> off, const std::string& trades) {
    Script script(setting, calls);
    run_script(script, setting, bars);
    auto setup = taken_over(script, setting, bars);
    for (const auto word : off) setup.order_rules.*word = false;
    for (const bool later : {true, false}) {
        setup.order_rules.fills_told_at_next_price = later;
        Program program(calls);
        run_program(program, setup, bars);
        expect(program, trades, later ? "the program" : "the program that hears at once");
    }
}

// The loss at 106 reaches the drawdown and the loss of the day, and nothing is held behind it. A look finds one limit,
// and "the limits of the risk are measured behind each fill all the same" (include/pineforge/native_run_spec.hpp,
// fills_told_at_next_price). So the purchase at 90 finds the other one, and its unit is closed where the way turns.
// Red before: where a program hears of its fills at the next price, that price was one more look, and the unit stayed.
void a_second_limit_behind_the_same_fill() {
    Setting setting;
    setting.risk = a_day_may_lose(5);
    setting.risk->max_drawdown = NativeLossLimit{5, false};
    both_ways(setting, minutes({still(100), ohlc(100, 107, 88, 95), still(95)}),
              [](Sender& to, int bar) {
                  if (bar != 0) return;
                  to.order("in", -1);
                  to.exit({"out", "in", 0, none, 106});
                  to.order("late", 1, 90);
              },
              {&Rules::drawdown_behind_closes, &Rules::day_loss_at_each_price},
              "-1 1:100 1:106, +1 1:90 1:88");
}

// The trail has no distance, and its stop rides the best price, 0. The way goes up from there and doesn't see it: "What
// it runs past there has its turn where the way halts next: a stop at the price there" (docs/pages/native-engine.md,
// zero_level_unseen). That is at 3, where the other stop trades. Red before: for a program that hears of its fills at
// once the stop at 0 hid the other one, and both traded at the high.
void a_stop_that_rides_at_zero() {
    both_ways({}, minutes({still(2), ohlc(2, 5, 0, 5), still(5)}),
              [](Sender& to, int bar) {
                  if (bar != 0) return;
                  to.order("in", -2);
                  to.exit({"out", "in", 1, none, none, 1, 0});
                  to.order("more", 1, none, 3);
              },
              {&Rules::trail_meets_at_best}, "-1 1:2 1:3, -1 1:2 1:3");
}

// Two fills a day are allowed, and three units come behind them, so their closes sleep. On the next day the way goes
// from -2 up to 4, and that is a better price for the trail beside them. "One look wakes all of the lot, and they get
// their turns in the order in which they began" (docs/order-machine.md, rule 22). So the limit at 2 goes first. Red
// before: for a program that hears of its fills at once the way across 0 counted as having run past that limit, though
// it had slept on it, and the one at -3 went first.
void two_closes_that_wake_beyond_zero() {
    Setting setting;
    setting.risk.emplace().max_fills_per_day = 2;
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    auto bars = minutes({still(-3), still(-3), still(-3), ohlc(-3, -1, -3, -2), ohlc(-2, 4, -2, 3)});
    bars[4].timestamp += day;
    both_ways(setting, bars,
              [](Sender& to, int bar) {
                  if (bar == 1) to.close_all();
                  if (bar != 0) return;
                  to.order("one", 1);
                  to.order("late", 3, none, -2);
                  to.exit({"first", "late", 1, 2, none, -5, 10});
                  to.exit({"second", "late", 2, -3});
              },
              {&Rules::trail_meets_at_best}, "+1 1:-3 2:-3, +1 3:-2 4:4, +2 3:-2 4:4");
}

// Two fills a day are allowed, and the limit only keeps openings out. The close that is called behind them waits
// without units for the next look at its lot. A better price of the trail brings that look at the high of the next day.
// "An order at a price that answers the open, the high or the low trades first at the start of the next leg and names
// that leg" (docs/pages/native-engine.md, "The leg a fill names"). Red before: for a program that hears of its fills at
// once the close woke ahead of the turns at the high, and the fill named the leg to the high.
void a_close_that_wakes_at_a_corner() {
    Setting setting;
    setting.risk.emplace().max_fills_per_day = 2;
    auto bars = minutes({still(100), ohlc(100, 104, 100, 104), ohlc(104, 110, 97, 100)});
    bars[2].timestamp += day;
    const Calls calls = [](Sender& to, int bar) {
        if (bar == 1) to.exit({"close", "in", 1, 105});
        if (bar != 0) return;
        to.order("in", 2);
        to.exit({"trail", "in", 1, none, none, 102, 20});
        to.order("more", 1, none, 103);
    };
    Script script(setting, calls);
    run_script(script, setting, bars);
    auto setup = taken_over(script, setting, bars);
    setup.event_retention = NativeEventRetention::Full;
    for (const bool waits : {true, false}) {
        setup.order_rules.looks_after_each_lot = setup.order_rules.account_closes_wait = waits;
        for (const bool later : {true, false}) {
            setup.order_rules.fills_told_at_next_price = later;
            Program program(calls);
            run_program(program, setup, bars);
            expect(program, "+1 1:100 2:110, +1 1:100, +1 1:103",
                   later ? "the program" : "the program that hears at once");
            auto leg = NativePathPhase::None;
            for (const auto& row : program.native_events(0))
                if (const auto* fill = row.command ? std::get_if<no::ExecutionAppliedEvent>(&*row.command) : nullptr)
                    leg = fill->cursor.point.path_phase;
            CHECK(leg == NativePathPhase::Low);
        }
    }
}

// The lot of LateEntry has an exit at 107 and one with a trail, and neither gets units on the first day. On the next
// one the way comes to the start of the trail, 110, and that brings a look at the lot. "The first visit to a trail's
// start" gives a pause, and there comes "another round at once" (docs/order-machine.md, rule 2). So the limit sells at
// 110. Red before: for a program that hears of its fills at once the way went on, and the limit sold at the high.
void a_close_that_wakes_at_a_start() {
    const auto exits = [](double start) {
        return LateEntry::calls(2, [start](Sender& to, int bar) {
            if (bar != 0) return;
            to.exit({"trail", "late", 1, none, none, start, 20});
            to.exit({"limit", "late", 1, 107});
        });
    };
    const LateEntry starts{{ohlc(100, 106, 100, 104), ohlc(104, 112, 103, 104)}, 4};
    alike(starts.setting, starts.bars, exits(110), "+1 1:100 2:100, +1 3:105 4:110, +1 3:105");
    // This trail has started on the first day, and the next day opens above its best price. An open is a pause as well.
    // Red before: a program that hears at once, without these two words, sold at the high.
    const LateEntry opens{{ohlc(100, 112, 100, 111), ohlc(114, 116, 104, 105)}, 4};
    both_ways(opens.setting, opens.bars, exits(108), {&Rules::looks_after_each_lot, &Rules::account_closes_wait},
              "+1 1:100 2:100, +1 3:105 4:114, +1 3:105");
}

// The same lot in a live run, where the next day comes trade by trade. "On the way to that trade it starts where the
// way comes to its start", and "a start at the trade itself is a pause as on a made bar" (docs/order-machine.md, rule
// 12g). So the limit wakes on the way from 103 to 112 and has its turn at that trade, at its own level if the way comes
// to that at the start or behind it. Red before: a program's limit woke behind the orders of the trade and had its turn
// at the next one. Where it lies at the start itself, it traded at the trade's price.
//
// A price that only moves the trail brings no other round, nor does a first trade that jumps over the start: no way
// leads there. What wakes there waits for the next trade, in a script as well.
void a_close_that_wakes_at_a_trade() {
    struct Case {
        double high, start, limit; // of the first day, of the trail and of the other exit
        std::vector<double> next_day;
        const char* sold;
        double ticks = 20;
    };
    const Case cases[]{
        {106, 110, 107, {104, 103, 112, 104}, "4:112"}, // red before
        {106, 110, 110, {104, 103, 112, 104}, "4:110"}, // red before, at 112
        {106, 108, 110, {104, 103, 112, 104}, "4:110"}, // red before
        {106, 110, 107, {110, 109}, "4:110"},           // red before
        {106, 110, 107, {104, 103, 110, 109}, "4:110"},
        {106, 110, 107, {112, 111}, "4:111"},
        {112, 108, 107, {104, 114, 113}, "4:113"},
        // The trail sells here at its stop, 106. The limit is 106 as well, and it wakes at 108, beyond that price. "On a
        // live leg the chart sees only the end" (docs/order-machine.md, rule 13), and 103 isn't at 106, so it waits.
        // 1.16.0 says the same of two orders of a program that are sent at 105 ahead of a trade at 102: the trail
        // sells, whose stop is 104, and the limit at 104 stays. Red before: the way halts at the trail's stop, and
        // the script sold at the limit there, too. The program waited.
        {105, 101, 106, {105, 108, 103}, "4:103", 2},
    };
    const auto setting = LateEntry({}, 3).setting;
    for (const auto& one : cases) {
        std::vector<Print> prints{{1, 100}, {2, 100}, {3, 105}, {3, one.high}};
        for (const double price : one.next_day) prints.push_back({4, price, 1});
        compare_live(&Rules::risk_limits_stop_calls, setting, prints,
                     LateEntry::calls(2, [&one](Sender& to, int bar) {
                         if (bar != 0) return;
                         to.exit({"trail", "late", 1, none, none, one.start, one.ticks});
                         to.exit({"limit", "late", 1, one.limit});
                     }),
                     std::string("+1 1:100 2:100, +1 3:105 ") + one.sold + ", +1 3:105", "+1 1:100 2:100");
    }
}

// Two orders may fill on a day. A trail that comes to its start behind the second one gets no order: "Keep exit
// instructions without an order while the limit holds", and "the trail of an exit kept without an order is like any
// other: it starts and improves by rule 12" (docs/order-machine.md, rule 22). None of these trails has a distance, so
// the trade that starts one would meet its stop as well.
void a_trail_that_starts_behind_a_limit() {
    // The lot of LateEntry comes on the stopped day, and on the same day a trade jumps over the start of its trail. Red
    // before: a program's close traded there.
    const auto setting = LateEntry({}, 3).setting;
    compare_live(&Rules::risk_limits_stop_calls, setting, {{1, 100}, {2, 100}, {3, 105}, {3, 106}, {3, 109}, {3, 104}},
                 LateEntry::calls(1, [](Sender& to, int bar) {
                     if (bar == 0) to.exit({"trail", "late", 0, none, none, 107, 0});
                 }),
                 "+1 1:100 2:100, +1 3:105", "+1 1:100 2:100");
    const auto alike_live = [&setting](const std::vector<Print>& prints, const Calls& calls, const char* trades) {
        compare_live(&Rules::zero_level_unseen, setting, prints, calls, trades, trades); // no price comes to 0
    };
    // Three units come at 100. At 103 the limit exit sells one, and that is the second fill. The trail starts at this
    // very trade, behind it. The account looks at that start, so the close of the limit of the day takes the other two
    // at once. Red before: the program's trail sold at 103. Where the start lies at 102, on the way, the trail had its
    // order before that fill: "What that round has already collected still trades first" (the same rule).
    // expectation corrected: 1:104 -> 1:103 where the start is 103, because the account looks at the start of a trail
    // at a single trade, too, as a script's does (see a_start_at_a_trade).
    for (const double start : {103., 102.})
        alike_live({{1, 100}, {1, 103}, {1, 104}},
                   [start](Sender& to, int bar) {
                       if (bar != 0) return;
                       to.enter("in", 3, none, none);
                       to.exit({"limit", "in", 1, 103});
                       to.exit({"trail", "in", 1, none, none, start, 0});
                   },
                   start == 103 ? "+1 1:100 1:103, +2 1:100 1:103" : "+1 1:100 1:103, +1 1:100 1:103, +1 1:100 1:104");
    // The first trail runs from its call, so the trade at 102 moves its stop to itself and trades it behind the look of
    // the account. That is the second fill, and nobody has looked since. So the second trail, whose start lies on the
    // way to 106, gets no order either, and the close that the account sends at this start trades at 106. Red before:
    // the program's second trail sold there.
    // expectation corrected: 2:107 -> 2:106, for the same reason.
    alike_live({{1, 100}, {2, 102}, {2, 106}, {2, 107}},
               [](Sender& to, int bar) {
                   if (bar == 0) to.enter("in", 3, none, none);
                   if (bar != 1) return;
                   to.exit({"first", "in", 1, none, none, 99, 0});
                   to.exit({"second", "in", 1, none, none, 105, 0});
               },
               "+1 1:100 2:102, +2 1:100 2:106");
}

// Bars of five minutes out of bars of one. All of bar 1's minutes stand at 100, and its own open is 104.
// Both orders trade there: the bar jumps over the stop at 103. The price of the minutes is the next
// opening, for what is sent at 104.
void the_charts_own_open() {
    Setting setting;
    setting.chart = "5";
    setting.own = minutes({still(100), ohlc(104, 104, 100, 100), still(100)}, 5);
    const auto bars = minutes(std::vector<Bar>(15, still(100)));
    compare(&Rules::chart_open_and_close_trade, setting, bars,
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("buy", 1);
                to.order("more", 1, none, 103);
            },
            "+1 1:104, +1 1:104", "+1 1:100");
    setting.config.calc_on_order_fills = true;
    compare(&Rules::chart_open_and_close_trade, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1);
                if (to.held() > 0) to.close_all();
            },
            "+1 1:104 1:100", "+1 1:100 1:100");
}

// The minutes of bar 1 stand at 100, and it closes at 104. The stop at 103 trades there, ahead of the
// closing calculation. With orders on the close that one sells in the same bar, as in a recorded run
// (separate_close in tests/test_order_link_small_bars.cpp). Otherwise the stop has its first price at
// 105, or in the round on the close behind the calculation.
void the_charts_own_close() {
    Setting setting;
    setting.chart = "5";
    setting.own = minutes({still(100), ohlc(100, 104, 100, 104), still(105)}, 5);
    std::vector<Bar> bars(10, still(100));
    bars.resize(15, still(105));
    const Calls calls = [](Sender& to, int bar) {
        if (bar == 0) to.order("buy", 1, none, 103);
        if (bar == 1 && to.held() > 0) to.close_all();
    };
    compare(&Rules::chart_open_and_close_trade, setting, minutes(bars), calls, "+1 1:104 2:105", "+1 2:105");
    setting.config.process_orders_on_close = true;
    compare(&Rules::chart_open_and_close_trade, setting, minutes(bars), calls, "+1 1:104 1:104", "+1 1:104");

    // A trail sees that close, too. It starts at 103 and stays two ticks behind the price: from 106 on
    // its stop is at 104.
    setting.config.process_orders_on_close = false;
    setting.own = minutes({still(100), still(100), ohlc(100, 106, 100, 106), still(101)}, 5);
    bars.assign(15, still(100));
    bars.resize(20, still(101));
    compare(&Rules::chart_open_and_close_trade, setting, minutes(bars),
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1);
                if (bar == 1) to.trail(103, 2);
            },
            "+1 1:100 3:101", "+1 1:100");
}

// A margin call that waits has no turn at the chart's own close. The last minute goes to 90, to 112 and
// back to 90. On the way up it meets the stop at 102, on the way down the limit at 99. Then 20 units
// need 20 * 90 / 2 = 900, and the account has 1,040 - 100 - 90 = 850. 50 are missing, 100 / 90 = 1.1...,
// and four times one unit are called. The chart closes at 92: 1,040 - 80 - 70 = 890 against 920, and
// 60 / 92 is less than one unit. So the call that trades behind the calculation is for one alone.
void a_waiting_call_at_the_charts_own_close() {
    Setting setting;
    setting.config.initial_capital = 1040;
    setting.config.margin_long = setting.config.margin_short = 50;
    setting.chart = "5";
    setting.own = minutes({still(100), ohlc(100, 112, 90, 92), still(92)}, 5);
    std::vector<Bar> bars(9, still(100));
    bars.push_back(ohlc(100, 112, 90, 90));
    bars.resize(15, still(92));
    const std::string trades = "+1 1:100 1:92, +9 1:100, +10 1:99";
    compare(&Rules::chart_open_and_close_trade, setting, minutes(bars),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("buy", 10);
                to.order("more", 10, 99, 102);
            },
            trades, trades);
    // The close of a limit has none there either. At 97, where the last minute ends, ten units from 108 have lost
    // 110. The chart closes at 98. The calculation there still sees them, and they are closed behind it.
    Setting limited;
    limited.risk = a_day_may_lose(100);
    limited.chart = "5";
    limited.own = minutes({still(100), ohlc(100, 110, 96, 98), ohlc(98, 120, 98, 120)}, 5);
    bars.assign(9, still(100));
    bars.push_back(ohlc(100, 110, 96, 97));
    bars.resize(14, still(98));
    bars.push_back(ohlc(98, 120, 98, 120));
    const std::string closed = "+10 1:108 1:98, +1 2:120";
    compare(&Rules::chart_open_and_close_trade, limited, minutes(bars), ten_and_one_more(1), closed, closed);
}

// The run trades on the close. Both orders are sent at 100, a price that has reached them already.
void an_order_at_a_price_on_the_close() {
    Setting setting;
    setting.config.process_orders_on_close = true;
    const auto bars = minutes({still(100), still(98)});
    compare(&Rules::priced_orders_on_close, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("buy", 1, 101);
            },
            "+1 0:100", "+1 1:98");
    compare(&Rules::priced_orders_on_close, setting, bars,
            [](Sender& to, int bar) {
                if (bar == 0) to.order("sell", -1, none, 101);
            },
            "-1 0:100", "-1 1:98");
}

// With two extra ticks the limit at 100 buys where the price comes to 98. The stop at 99 for what it
// buys lies between the two. From 98 on it has been passed and sells there, and from 100 on the way
// comes to its own level. A limit that sells at 100 has its turn at 102, and its stop lies at 101.
void the_way_behind_the_extra_ticks() {
    Setting setting;
    setting.config.backtest_fill_limits_assumption = 2;
    compare(&Rules::way_on_from_distance, setting, minutes({still(101), ohlc(101, 101, 97, 97)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.guarded("buy", 1, 100, 99);
            },
            "+1 1:100 1:98", "+1 1:100 1:99");
    compare(&Rules::way_on_from_distance, setting, minutes({still(99), ohlc(99, 103, 99, 103)}),
            [](Sender& to, int bar) {
                if (bar == 0) to.guarded("sell", -1, 100, 101);
            },
            "-1 1:100 1:102", "-1 1:100 1:101");
    // In place of the stop a trail from 100 on, one tick behind. It counts the price at which its lot was bought,
    // and so its stop lies at 99, too. The price of 98 alone would not start it.
    compare(&Rules::way_on_from_distance, setting, minutes({still(101), ohlc(101, 101, 97, 97)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("buy", 1, 100);
                to.exit({"exit", "buy", 0, none, none, 100, 1});
            },
            "+1 1:100 1:98", "+1 1:100 1:99");
    compare(&Rules::way_on_from_distance, setting, minutes({still(99), ohlc(99, 103, 99, 103)}),
            [](Sender& to, int bar) {
                if (bar != 0) return;
                to.order("sell", -1, 100);
                to.exit({"exit", "sell", 0, none, none, 100, 1});
            },
            "-1 1:100 1:102", "-1 1:100 1:101");
}

}  // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        const std::string every = EveryTick::on ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every +
            ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

int main() {
    test("each bit turns its own word on", each_bit_turns_its_own_word_on);
    test("each word counts in the identity", each_word_counts_in_the_identity);
    test("zero_level_unseen", a_level_of_zero);
    test("zero_level_unseen, the start of a trail", a_level_of_zero_and_the_start_of_a_trail);
    test("zero_level_unseen, a trail without a distance", a_trail_that_falls_to_zero);
    test("zero_level_unseen, beside a margin call", a_margin_call_beside_a_level_of_zero);
    test("zero_level_unseen, a start that goes with its lot", a_start_that_goes_with_its_lot);
    test("zero_level_unseen, single trades", a_trade_that_jumps_over_zero);
    test("account_closes_wait, the end of a live bar", an_end_of_a_bar_behind_its_last_trade);
    test("zero_level_unseen, a trade at zero", a_trade_at_zero);
    test("two limits below zero, a single trade", a_trade_past_two_limits_below_zero);
    test("levels_wrap", a_level_past_every_count);
    test("limit_without_slippage", the_slippage_of_a_limit);
    test("limit_without_slippage on a decimal tick", a_limit_on_a_decimal_tick);
    test("limit_distance_at_opening", the_extra_ticks_at_an_opening);
    test("limit_distance_with_smaller_bars", the_extra_ticks_with_smaller_bars);
    test("limit_level_at_start", a_way_that_begins_at_the_price_of_a_limit);
    test("limit_level_at_start, single trades", a_trade_at_the_price_that_a_limit_waits_for);
    test("limit_level_at_start, a child that doesn't see its fill", a_child_that_does_not_see_its_fill);
    test("trail_counts_call", the_price_at_the_call_of_a_trail);
    test("zero_start_is_none", a_trail_that_starts_at_zero);
    test("trail_meets_at_best", a_trail_without_a_distance);
    test("trail_meets_at_best, prices between two ticks", a_best_price_between_two_ticks);
    test("trail_meets_at_best, an opening", a_stop_that_an_opening_moves_to_itself);
    test("trail_meets_at_best, two stops on one tick", a_stop_that_moves_goes_behind);
    test("trail_meets_at_best, a trail over a list of entries", a_trail_that_meets_its_next_lot);
    test("trail_meets_at_best, no look of its own", a_stop_that_moves_brings_no_look);
    test("trail_meets_at_best, a trade over the start", a_trade_that_jumps_over_the_start_of_a_trail);
    test("trail_meets_at_best, a running trail at a trade", a_running_trail_at_a_trade);
    test("group_ends_other_side", the_other_side_of_a_group);
    test("free_side_shut", the_side_without_a_margin);
    test("a side that has no margin", a_side_that_has_no_margin);
    test("a close of an account below zero", a_close_of_an_account_below_zero);
    test("looks_after_each_lot", a_call_between_two_lots);
    test("looks_after_each_lot, the loss of a day", a_loss_between_two_lots);
    test("looks_after_each_lot, the start of a trail", the_first_visit_to_the_start_of_a_trail);
    test("looks_after_each_lot, another distance", a_start_that_goes_on_with_its_trail);
    test("looks_after_each_lot, a start behind an opening", a_start_that_an_opening_has_jumped_over);
    test("looks_after_each_lot, a start behind a quiet bar", a_start_behind_a_quiet_bar);
    test("looks_after_each_lot, more than the whole worth", a_margin_above_the_whole_worth);
    test("looks_after_each_lot, the chart's own open", a_start_at_the_charts_own_open);
    test("looks_after_each_lot, on the close", a_start_on_the_close);
    test("account_closes_wait", an_order_of_the_account_that_waits);
    test("account_closes_wait, a limit at the close", a_limit_that_is_reached_at_the_close);
    test("account_closes_wait, between two minutes", an_order_of_the_account_between_two_minutes);
    test("account_closes_wait, the chart's own open", an_order_of_the_account_at_the_charts_own_open);
    test("account_closes_wait, single trades", an_order_of_the_account_at_single_trades);
    test("account_closes_wait, the start of a trail at a trade", a_start_at_a_trade);
    test("account_closes_wait, among others", an_order_of_the_account_among_others_at_one_trade);
    test("account_closes_wait, behind a calculation", an_order_of_the_account_behind_a_calculation);
    test("account_closes_wait, the end of a bar of trades", an_order_of_the_account_at_the_end_of_a_bar_of_trades);
    test("account_closes_wait, without a trade", an_order_of_the_account_without_a_trade);
    test("risk_limits_stop_calls, a single trade", a_count_and_a_call_at_one_trade);
    test("account_closes_wait, a fill on the way", a_call_that_a_fill_on_the_way_brings);
    test("a stop and a limit at a corner", a_stop_and_a_limit_at_a_corner);
    test("a stop and a waiting call at a corner", a_stop_and_a_waiting_call_at_a_corner);
    test("margin_call_without_level, margin_call_whole_unit", a_call_for_a_part_of_a_unit);
    test("day_loss_needs_equity", a_day_that_begins_without_money);
    test("risk_limits_stop_calls", a_call_behind_a_risk_limit);
    test("risk_limits_stop_calls, an exit that waits for a look", an_exit_that_waits_for_a_look);
    test("risk_limits_stop_calls, a trail that goes on", a_trail_that_goes_on_without_units);
    test("risk_limits_stop_calls, a limit for good", an_exit_behind_a_limit_for_good);
    test("risk_limits_stop_calls, beside the limit's close", an_exit_beside_the_close_of_a_limit);
    test("risk_limits_stop_calls, what a program sees", an_exit_without_units);
    test("risk_limits_stop_calls, an exit that keeps its units", an_exit_that_keeps_its_units);
    test("risk_limits_stop_calls, a close replaced before its lot", a_close_that_is_replaced_before_its_lot);
    test("risk_limits_stop_calls, a group", a_sleeping_exit_and_its_group);
    test("risk_limits_stop_calls, a trail born as the limit is reached", a_trail_born_as_the_limit_is_reached);
    test("trail_meets_at_best, a trail over the whole position", a_trail_over_the_whole_position);
    test("money_at_call", the_money_at_the_call);
    test("limit_distance_behind_stop", the_extra_ticks_behind_a_stop);
    test("day_loss_at_each_price", a_loss_that_the_day_makes_good);
    test("drawdown_behind_closes", a_drawdown_without_a_close);
    test("loss_days_count_open", a_day_that_ends_with_an_open_loss);
    test("a close behind another order", an_exit_behind_another_order);
    test("a close that is cut as another lot opens", a_cut_and_a_birth_in_one_round);
    test("a close that its group has lowered", an_exit_that_its_group_lowers);
    test("a close behind an order that is refused", an_exit_behind_a_refused_order);
    test("a close behind a margin call", an_exit_behind_a_margin_call);
    test("a margin call beside two lots", a_margin_call_beside_two_lots);
    test("a close of everything beside an order at market", a_close_of_everything_beside_an_order_at_market);
    test("account_closes_wait, the lost days beside a call", the_lost_days_beside_a_call);
    test("account_closes_wait, the lost days beside another limit", the_lost_days_beside_another_limit);
    test("account_closes_wait, a call for more than is left", a_call_for_more_than_is_left);
    test("a close below zero behind a margin call", a_close_below_zero_behind_a_margin_call);
    test("market_trades_on_the_way", a_market_order_at_a_corner);
    test("market_trades_on_the_way, behind a fill", a_market_order_behind_a_fill);
    test("fills_told_at_next_price", an_answer_at_the_next_price);
    test("trail_meets_at_best, a lot that goes before the look", a_lot_that_goes_before_the_trail_looks);
    test("trail_meets_at_best, a lot that goes on the way", [] { a_lot_on_the_way(false); });
    test("fills_told_at_next_price, a lot that comes at the close", [] { a_lot_on_the_way(true); });
    test("fills_told_at_next_price, a trail on units", a_trail_on_units_goes_along);
    test("fills_told_at_next_price, the account's look", a_margin_that_runs_out_on_the_way);
    test("fills_told_at_next_price, a limit of the risk", a_limit_that_closes_on_the_way);
    test("fills_told_at_next_price, two limits behind one fill", a_second_limit_behind_the_same_fill);
    test("fills_told_at_next_price, a stop that rides at 0", a_stop_that_rides_at_zero);
    test("fills_told_at_next_price, two closes that wake beyond 0", two_closes_that_wake_beyond_zero);
    test("fills_told_at_next_price, a close that wakes at a corner", a_close_that_wakes_at_a_corner);
    test("fills_told_at_next_price, a close that wakes at a start", a_close_that_wakes_at_a_start);
    test("risk_limits_stop_calls, a close that wakes at a single trade", a_close_that_wakes_at_a_trade);
    test("risk_limits_stop_calls, a trail that starts behind a limit", a_trail_that_starts_behind_a_limit);
    test("chart_open_and_close_trade, the open", the_charts_own_open);
    test("chart_open_and_close_trade, the close", the_charts_own_close);
    test("chart_open_and_close_trade, a call that waits", a_waiting_call_at_the_charts_own_close);
    test("priced_orders_on_close", an_order_at_a_price_on_the_close);
    test("way_on_from_distance", the_way_behind_the_extra_ticks);
    std::printf("test_native_order_rules: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

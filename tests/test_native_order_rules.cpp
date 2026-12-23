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
#include "order_rules_fixture.hpp"
#include <pineforge/checked_settings.hpp>
#include <pineforge/native_c_api.h>

#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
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
// word as `off`. All prices lie on ticks, so the price grid of a program changes nothing. Only levels
// that count in ticks can wrap.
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
        for (const bool stays : {true, false}) {
            setup.order_rules.*word = stays;
            Program program(calls);
            run_program(program, setup, setting.own.empty() ? bars : setting.own);
            expect(program, stays ? on : off, stays ? "the program" : "the program without the word");
        }
    }
}

// The script and the program with every word on trade alike.
void alike(const Setting& setting, const std::vector<Bar>& bars, const Calls& calls, const std::string& trades) {
    Script script(setting, calls);
    run_script(script, setting, bars);
    expect(script, trades, "the script");
    Program program(calls);
    run_program(program, taken_over(script, setting, bars), bars);
    expect(program, trades, "the program");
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
                  const std::string& on, const std::string& off, const std::string& last = "") {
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
    for (const bool stays : {true, false}) {
        setup.order_rules.*word = stays;
        Program program(calls);
        REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
        play(program, prints);
        if (stays) all_on(program, "the program");
        else expect(program, off, "the program without the word");
    }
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
    setting.risk.emplace().max_intraday_loss = NativeLossLimit{90, false};
    setting.risk->action = NativeRiskAction::FlattenAndBlock;
    compare_live(&Rules::account_closes_wait, setting,
                 {{1, 100}, {1, 95}, {1, 94}, {2, 94, 1}, {3, 94, 1}, {3, 90, 1}, {3, 91, 1}},
                 [](Sender& to, int bar) {
                     if (bar == 0) to.order("buy", 20);
                     if (bar == 2) to.order("again", 18);
                 },
                 "+20 1:100 1:94, +1 3:94 3:91, +17 3:94", "+20 1:100 1:95, +18 3:94", "Margin call 0");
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
    test("zero_level_unseen, beside a margin call", a_margin_call_beside_a_level_of_zero);
    test("levels_wrap", a_level_past_every_count);
    test("limit_without_slippage", the_slippage_of_a_limit);
    test("limit_without_slippage on a decimal tick", a_limit_on_a_decimal_tick);
    test("limit_distance_at_opening", the_extra_ticks_at_an_opening);
    test("limit_distance_with_smaller_bars", the_extra_ticks_with_smaller_bars);
    test("limit_level_at_start", a_way_that_begins_at_the_price_of_a_limit);
    test("trail_counts_call", the_price_at_the_call_of_a_trail);
    test("zero_start_is_none", a_trail_that_starts_at_zero);
    test("trail_meets_at_best", a_trail_without_a_distance);
    test("trail_meets_at_best, an opening", a_stop_that_an_opening_moves_to_itself);
    test("group_ends_other_side", the_other_side_of_a_group);
    test("free_side_shut", the_side_without_a_margin);
    test("a side that has no margin", a_side_that_has_no_margin);
    test("a close of an account below zero", a_close_of_an_account_below_zero);
    test("looks_after_each_lot", a_call_between_two_lots);
    test("looks_after_each_lot, the loss of a day", a_loss_between_two_lots);
    test("account_closes_wait", an_order_of_the_account_that_waits);
    test("account_closes_wait, a limit at the close", a_limit_that_is_reached_at_the_close);
    test("account_closes_wait, between two minutes", an_order_of_the_account_between_two_minutes);
    test("account_closes_wait, the chart's own open", an_order_of_the_account_at_the_charts_own_open);
    test("account_closes_wait, single trades", an_order_of_the_account_at_single_trades);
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
    test("money_at_call", the_money_at_the_call);
    test("limit_distance_behind_stop", the_extra_ticks_behind_a_stop);
    test("day_loss_at_each_price", a_loss_that_the_day_makes_good);
    test("drawdown_behind_closes", a_drawdown_without_a_close);
    test("loss_days_count_open", a_day_that_ends_with_an_open_loss);
    test("account_closes_wait, the lost days beside a call", the_lost_days_beside_a_call);
    test("account_closes_wait, the lost days beside another limit", the_lost_days_beside_another_limit);
    test("account_closes_wait, a call for more than is left", a_call_for_more_than_is_left);
    test("market_trades_on_the_way", a_market_order_at_a_corner);
    test("market_trades_on_the_way, behind a fill", a_market_order_behind_a_fill);
    test("chart_open_and_close_trade, the open", the_charts_own_open);
    test("chart_open_and_close_trade, the close", the_charts_own_close);
    test("chart_open_and_close_trade, a call that waits", a_waiting_call_at_the_charts_own_close);
    test("priced_orders_on_close", an_order_at_a_price_on_the_close);
    test("way_on_from_distance", the_way_behind_the_extra_ticks);
    std::printf("test_native_order_rules: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

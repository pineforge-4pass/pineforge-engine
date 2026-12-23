#include <pineforge/source/pine_strategy_host.hpp>
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace {
using namespace r4_test;

// A waiting limit takes the first trade's price if the bar opens through it.
// Empty minutes supply no trades. The required distance applies at every trade, and for a
// script at the opening of a bar of history as well.
// A script has no bar in such a minute, a program a flat one at the last price.
constexpr std::int64_t minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Prices {
    double buy, sell;
    double for_side(bool buying) const { return buying ? buy : sell; }
};

constexpr Prices level{96, 104};
constexpr Prices better{93, 107};

struct Row {
    const char* name;
    Prices first, booked;
    int slippage = 0;
    int depth = 0;
    int empty = 0;
    Prices second{};
};

constexpr Row rows[] = {
    // Tick = 1. Buy 96 - 3 = 93; sell 104 + 3 = 107.
    {"past", better, better},
    // Two ticks of slippage add zero to a script's limit: still 93 and 107.
    {"slippage", better, better, 2},
    // Zero ticks required: 96 and 104 themselves qualify.
    {"touch", level, level},
    // 97 > 96 and 103 < 104 miss. Only the second trade touches the level.
    {"short", {97, 103}, level, 0, 0, 0, level},
    // Skip minutes 3 and 4. Minute 5 still opens three ticks through.
    {"quiet", better, better, 0, 0, 2},
    // Depth one: 96 and 104 miss by one. On the next trade 96 - 1 = 95 and
    // 104 + 1 = 105 reach the triggers; the resting limits book 96/104. A bar of
    // history that opens at 96/104 trades a program's limit there.
    {"depth", level, level, 0, 1, 0, {95, 105}},
};

struct Order {
    bool buy, exit;
    double units() const { return buy ? 1 : -1; }
    double limit() const { return level.for_side(buy); }
};

struct Script final : source::PineStrategyHost {
    Order order;
    int calculations = 0;
    NativeCoordinate fill_point{};

    Script(const Row& row, Order o) : order(o) {
        source::PineStrategyConfig config;
        config.slippage = row.slippage;
        config.backtest_fill_limits_assumption = row.depth;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        ++calculations;
        if (calculations == 1 && order.exit)
            strategy_entry("held", !order.buy, none, none, 1);
        if (calculations != 2) return;
        if (order.exit) strategy_exit("limit", "held", order.limit(), none);
        else strategy_entry("limit", order.buy, order.limit(), none, 1);
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fill_point = fill.cursor.point;
    }
};

struct Native final : Host {
    NativeCoordinate fill_point{};

    Native(const Row& row, Order order) {
        auto setup = spec("limit at open");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        setup.price_tick = 1;
        setup.slippage_ticks = row.slippage;
        setup.limit_fill_penetration_ticks = row.depth;
        REQUIRE(configure_native(setup).status == NativeSetupStatus::Applied);
        calculation = [order](Host& h) {
            if (h.calculations == 1 && order.exit) put(h, tx(-order.units(), "held"));
            if (h.calculations != 2) return;
            auto request = order.exit ? flat("limit") : tx(order.units(), "limit");
            request.trigger = no::Limit{order.limit()};
            put(h, request);
        };
        notification = [this](Host&, const no::ExecutionAppliedEvent& fill) {
            fill_point = fill.cursor.point;
        };
    }
};

enum class Feed { Trades, Advance, History };

template<class H>
void exercise(const Row& row, Order order, Feed feed) {
    H host(row, order);
    const double first = row.first.for_side(order.buy);
    const double second = row.second.for_side(order.buy);
    const double last = second ? second : first;
    // A program is asked for the distance "at every print, the first of a bar too". "An
    // opening that has reached the limit trades it at that price" (native_run_spec.hpp).
    // expectation corrected: a program with a distance on history, the way to 95/105 -> the
    // opening of the bar, both times at 96/104, as in version 1.16.0.
    const bool first_trades = !second || (row.depth && feed == Feed::History && std::is_same_v<H, Native>);
    const auto open = T + (3 + row.empty) * minute;
    // Source: docs/pages/native-engine.md, "Batch OHLCV vs ticks vs quiet": a quiet
    // tradable interval is a bar. expectation corrected: a program's third bar ->
    // its fifth behind two empty minutes, because the clock makes its bars.
    const auto bars_until = [&](std::int64_t now) {
        const bool clock = std::is_same_v<H, Native> && feed != Feed::History;
        return 3 + (clock ? static_cast<int>((now - T) / minute) - 3 : 0);
    };
    // Two warm bars: a market order from minute 0 holds one opposite unit
    // at minute 1's open. With two ticks of slippage it sells at 98 or buys at 102.
    // The limit sent at minute 1's close rests through minute 2 (100 -> 101).
    const Bar bars[] = {
        {100, 100, 100, 100, 1, T},
        {100, 100, 100, 100, 1, T + minute},
        {100, 101, 100, 101, 2, T + 2 * minute},
        {first, std::max(first, last), std::min(first, last), last, second ? 2.0 : 1.0, open},
    };
    const auto input = [&](bool ok, const char* step) {
        if (!ok || !host.last_error().empty())
            throw std::runtime_error(std::string("NOT COMPARED: ") + step
                + " expected success, got " + (ok ? "error: " : "failure: ") + host.last_error());
    };
    const auto count = [](const char* field, auto expected, auto actual) {
        if (expected != actual)
            throw std::runtime_error(std::string("NOT COMPARED: ") + field + " expected "
                + std::to_string(expected) + ", got " + std::to_string(actual));
    };
    const auto waiting = [&] {
        count("closed trades while waiting", 0u, host.closed_trade_count());
        count("units while waiting", order.exit ? -order.units() : 0, host.physical_position().signed_units);
    };
    if (feed == Feed::History) {
        host.run(bars, 4, "1", "1");
        input(host.last_run_status() == 0, "history");
        count("completed bars", 4, host.calculations);
        CHECK((host.fill_point.path_phase == NativePathPhase::Open) == first_trades);
    } else {
        input(host.stream_begin(bars, 2, "1", "1"), "warmup");
        count("warm bars", 2, host.calculations);
        waiting();
        input(host.stream_push_tick({bars[2].timestamp + 1000, 1, 100, 1}), "prior open");
        input(host.stream_push_tick({bars[2].timestamp + 2000, 2, 101, 1}), "prior trade");
        waiting();
        if (feed == Feed::Advance) {
            for (auto time = T + 3 * minute; time <= open; time += minute) {
                input(host.stream_advance_time(time), "advance");
                count("completed bars during silence", bars_until(time), host.calculations);
                waiting();
            }
        }
        input(host.stream_push_tick({open + 1000, 3, first, 1}), "first trade");
        count("completed bars at open", bars_until(open), host.calculations);
        if (!first_trades) waiting();
        if (second) input(host.stream_push_tick({open + 2000, 4, second, 1}), "second trade");
        CHECK(host.fill_point.effective_time_ms == open + (first_trades ? 1000 : 2000));
    }

    // Read the booking before any later trade or end-of-stream calculation.
    const auto position = host.physical_position();
    count("units after fill", order.exit ? 0 : order.units(), position.signed_units);
    count("closed trades after fill", order.exit ? 1u : 0u, host.closed_trade_count());
    // Two warm bars plus one traded minute: the fill is on bar 3. A script stays
    // there after silence.
    CHECK(host.fill_point.interval_index == bars_until(open));
    // A program's limit pays the two ticks up to its own level (native-engine.md,
    // "caps the resolved fill at the level after slippage").
    // expectation corrected: 93 -> 95 and 107 -> 105 for a program, because 93 + 2 = 95 and
    // 107 - 2 = 105 are still better than 96 and 104.
    constexpr Prices slipped{95, 105};
    const Prices& booked = row.slippage && std::is_same_v<H, Native> ? slipped : row.booked;
    const double expected = booked.for_side(order.buy);
    if (order.exit) {
        const auto trade = host.closed_trade(0);
        CHECK(trade.entry_price == 100 - order.units() * row.slippage);
        CHECK(trade.exit_bar_index == bars_until(open));
        CHECK(trade.exit_price == expected);
    } else {
        CHECK(position.average_price == expected);
    }
    if (feed != Feed::History) input(host.stream_end(false), "end");
}

template<class H>
void cases(const char* host) {
    for (const auto& row : rows) {
        for (bool buy : {true, false}) {
            for (bool exit : {false, true}) {
                const auto run = [&](Feed feed, const char* mode) {
                    const auto name = std::string(host) + (buy ? "/buy/" : "/sell/")
                        + (exit ? "exit/" : "entry/") + row.name + "/" + mode;
                    test(name.c_str(), [&] { exercise<H>(row, {buy, exit}, feed); });
                };
                run(Feed::Trades, "trades");
                if (row.empty) run(Feed::Advance, "advance");
                run(Feed::History, "history");
            }
        }
    }
}
} // namespace

int main() {
    cases<Script>("script");
    cases<Native>("native");
    return r4_test::failures ? 1 : 0;
}

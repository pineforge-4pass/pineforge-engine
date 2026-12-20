// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}

void size(const char* field, std::int64_t actual, std::int64_t expected) {
    if (actual != expected)
        throw std::runtime_error(std::string("NOT COMPARED ") + field + " "
                                 + std::to_string(actual) + "/" + std::to_string(expected));
}

void completed(const source::PineStrategyHost& host) {
    require(host.last_run_status() == 0 && host.last_error().empty(),
            "NOT COMPARED status " + std::to_string(host.last_run_status())
            + "/0, error '" + host.last_error() + "'/''");
}

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = 1'743'379'200'000LL;
const Bar warmup[] = {
    {100, 102, 98, 101, 50, start},
    {102, 103, 100, 101, 50, start + minute},
};

struct DailyEntry final : source::PineStrategyHost {
    DailyEntry() {
        source::PineStrategyConfig config{};
        config.initial_capital = 100'000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_pine_risk_max_intraday_filled_orders(1);
        set_syminfo_metadata("intraday_cap_defer_pooc_close", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("FIRST", true);
    }

    void check_close() const {
        size("closed trades", closed_trade_count(), 1);
        const auto trade = closed_trade(0);
        require(trade.entry_time == warmup[0].timestamp && trade.entry_price == 101
                && trade.exit_time == warmup[1].timestamp && trade.exit_price == 102,
                "entry and sale did not use the first close and second open");
        require(live_position_size() == 0, "the sale left a position");
        size("pending orders after sale", pending_order_count(), 0);
    }
};

void completed_bar_after_warmup() {
    DailyEntry host;
    require(host.stream_begin(warmup, 1, "1", "1"), "NOT COMPARED stream start failed/required");
    size("closed trades before next open", host.closed_trade_count(), 0);
    require(host.live_position_size() == 1, "the entry did not carry to the next open");
    require(host.stream_push_bar(warmup[1]), "NOT COMPARED second bar refused/required");
    host.check_close();
    require(host.stream_end(false), "NOT COMPARED stream end failed/required");
}

void confirmed_pair_before_tick() {
    DailyEntry host;
    require(host.stream_begin(warmup, 2, "1", "1"), "NOT COMPARED stream start failed/required");
    host.check_close();
    const TradeTick tick{start + 2 * minute + 1, 1, 102, 1};
    require(host.stream_push_tick(tick), "NOT COMPARED live tick refused/required");
    size("closed trades after live tick", host.closed_trade_count(), 1);
    require(host.live_position_size() == 0, "the live tick reopened a position");
    require(host.stream_end(false), "NOT COMPARED stream end failed/required");
}

constexpr int at(int hour, int minutes) { return hour * 60 + minutes; }
constexpr int day = at(24, 0);

std::int64_t stamp(int minutes) {
    return start + (at(16, 0) + minutes) * minute;
}

enum class Call { Sell, Cover, Target, Bracket, None };
struct Step {
    int minutes;
    Call call;
    double low = 100;
};

struct Shorts final : source::PineStrategyHost {
    const std::vector<Step>& steps;

    Shorts(const std::vector<Step>& schedule, bool separate) : steps(schedule) {
        source::PineStrategyConfig config{};
        config.process_orders_on_close = true;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345:23456");
        if (separate)
            require(set_syminfo_string("session_legs", "leg"),
                    "NOT COMPARED separate sessions refused/required");
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_intraday_filled_orders(6);
        switch (steps.at(pine_bar_index()).call) {
        case Call::Sell: strategy_entry("short", false); break;
        case Call::Cover: strategy_close("short"); break;
        case Call::Target: strategy_entry("target", false); break;
        case Call::Bracket: strategy_exit("bracket", "target", 99, 102); break;
        case Call::None: break;
        }
    }
};

void last_short(const std::vector<Step>& steps, bool separate, int entry, int exit,
                execution::CloseCause cause) {
    Shorts host(steps, separate);
    std::vector<Bar> bars;
    for (const auto& step : steps)
        bars.push_back({100, 100, step.low, 100, 1, stamp(step.minutes)});
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    completed(host);
    size("closed trades", host.closed_trade_count(), 4);
    const auto trade = host.closed_trade(3);
    require(trade.entry_id == "target" && !trade.is_long, "last trade was not the target short");
    require(trade.entry_time == stamp(entry) && trade.exit_time == stamp(exit),
            "unexpected short interval " + std::to_string(trade.entry_time) + " to "
            + std::to_string(trade.exit_time));
    if (cause == execution::CloseCause::Bracket)
        require(trade.exit_id == "bracket" && trade.exit_price == 99, "wrong bracket fill");
    else
        require(BacktestEngine::classify_report_close_cause(trade) == static_cast<int>(cause)
                && trade.exit_price == 100, "expected a fill cap close at the open");
    require(host.live_position_size() == 0, "a position remained after the short");
}

void morning_entry_after_two_round_trips() {
    last_short({{at(22, 45) - day, Call::Sell}, {at(23, 0) - day, Call::Cover},
                {at(0, 30), Call::Sell}, {at(2, 15), Call::Cover},
                {at(9, 0), Call::Sell}, {at(9, 30), Call::Cover},
                {at(11, 15), Call::Target}, {at(11, 30), Call::Bracket},
                {at(15, 0), Call::None}, {day + at(2, 0), Call::None, 98}},
               true, at(11, 15), day + at(2, 0), execution::CloseCause::Bracket);
}

const std::vector<Step> carried = {
    {at(13, 0) - day, Call::Sell}, {at(19, 0) - day, Call::Cover},
    {at(1, 45), Call::Sell}, {at(3, 0), Call::Cover},
    {at(8, 45), Call::Sell}, {at(9, 0), Call::Cover},
    {at(10, 0), Call::Target}, {at(10, 15), Call::Bracket},
    {at(17, 45), Call::None, 98},
};

void morning_count_starts_again() {
    last_short(carried, true, at(10, 0), at(17, 45), execution::CloseCause::Bracket);
}

void night_count_crosses_midnight() {
    last_short({{at(13, 0) - day, Call::Sell}, {at(19, 0) - day, Call::Cover},
                {at(22, 45) - day, Call::Sell}, {at(23, 0) - day, Call::Cover},
                {at(0, 0), Call::Sell}, {at(0, 15), Call::Cover},
                {at(0, 30), Call::Target}, {at(0, 45), Call::None},
                {at(1, 0), Call::Sell}, {at(1, 15), Call::Cover}},
               true, at(0, 30), at(0, 45), execution::CloseCause::FillCap);
}

void whole_day_counts_each_window() {
    last_short(carried, false, at(10, 0), at(17, 45), execution::CloseCause::Bracket);
}

constexpr std::int64_t first = (18'267LL * day + at(10, 0)) * minute;
constexpr std::int64_t period = 15 * minute;
constexpr std::int64_t daily = day * minute;
constexpr char scheduled[] = "session close";
const Bar sessions[] = {
    {40, 41, 39, 40, 1, first},
    {40, 43, 40, 42, 1, first + period},
    {48, 50, 48, 49, 1, first + daily},
    {49, 51, 49, 50, 1, first + daily + period},
    {52, 54, 46, 53, 1, first + 2 * daily},
    {53, 55, 52, 54, 1, first + 2 * daily + period},
    {54, 55, 54, 55, 1, first + 3 * daily},
    {55, 57, 55, 56, 1, first + 3 * daily + period},
};

struct ClosingLong final : source::PineStrategyHost {
    int closing_bars = 0;
    double sold = 0;
    double sale_price = 0;
    double bought = 0;
    double sold_at_open = 0;

    explicit ClosingLong(double limit) {
        source::PineStrategyConfig config{};
        config.initial_capital = 100'000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 4;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = false;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_session("1000-1030");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        if (limit > 0) set_pine_risk_max_intraday_loss(limit, false);
    }

    void on_source_bar(const Bar& bar) override {
        if (!session_islastbar_regular_) return;
        ++closing_bars;
        strategy_close("", scheduled);
        if (bar.timestamp < first + 3 * daily) strategy_entry("L", true);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext& point) override {
        // Historical timestamps alone do not distinguish the open from the close.
        if (point.script_bar_open_ms == sessions[3].timestamp
            && point.coordinate.path_phase == NativePathPhase::Close) {
            if (fill.closed_units > 0) {
                sold += fill.closed_units;
                sale_price = fill.resolved_price;
            }
            bought += fill.opened_units;
        }
        if (point.script_bar_open_ms == sessions[4].timestamp
            && point.coordinate.path_phase == NativePathPhase::Open)
            sold_at_open += fill.closed_units;
    }
};

void long_trade(const ClosingLong& host, int index, int entry, int exit, double profit,
                execution::CloseCause cause) {
    const auto trade = host.closed_trade(index);
    const auto row = "trade " + std::to_string(index + 1) + ": ";
    const bool forced = cause == execution::CloseCause::RiskLimit;
    require(trade.is_long && trade.entry_id == "L" && trade.entry_comment.empty()
            && trade.qty == 4 && !trade.open_at_end, row + "expected four closed long units");
    require(trade.entry_bar_index == entry && trade.exit_bar_index == exit,
            row + "unexpected bars " + std::to_string(trade.entry_bar_index) + " to "
            + std::to_string(trade.exit_bar_index));
    require(trade.entry_time == sessions[entry].timestamp && trade.entry_price == sessions[entry].close,
            row + "wrong entry time or price");
    require(trade.exit_time == sessions[exit].timestamp
            && trade.exit_price == (forced ? sessions[exit].open : sessions[exit].close),
            row + "wrong sale time or price");
    require(BacktestEngine::classify_report_close_cause(trade) == static_cast<int>(cause),
            row + "wrong sale cause");
    if (!forced) require(trade.exit_comment == scheduled, row + "missing session comment");
    require(trade.pnl == profit, row + "profit " + std::to_string(trade.pnl)
            + "/" + std::to_string(profit));
}

void closing_reentry(double limit, bool forced) {
    ClosingLong host(limit);
    host.run(sessions, 8, "15", "15");
    completed(host);
    size("session closes", host.closing_bars, 4);
    size("closed trades", host.closed_trade_count(), 3);
    size("report trades", host.report_trade_count(), 3);
    require(host.sold == 4 && host.sale_price == 50,
            "expected four sold at the closing 50, got " + std::to_string(host.sold)
            + " at " + std::to_string(host.sale_price));
    require(host.bought == 4, "bought on the same print " + std::to_string(host.bought) + "/4");
    require(host.sold_at_open == (forced ? 4 : 0),
            "sold at the next open " + std::to_string(host.sold_at_open) + (forced ? "/4" : "/0"));
    long_trade(host, 0, 1, 3, 32, execution::CloseCause::Script);
    if (forced)
        long_trade(host, 1, 3, 4, 8, execution::CloseCause::RiskLimit);
    else
        long_trade(host, 1, 3, 5, 16, execution::CloseCause::Script);
    long_trade(host, 2, 5, 7, 8, execution::CloseCause::Script);
}

} // namespace

int main() {
    const struct {
        const char* name;
        void (*run)();
    } tests[] = {
        {"completed bar after warmup", completed_bar_after_warmup},
        {"confirmed pair before tick", confirmed_pair_before_tick},
        {"morning entry after two round trips", morning_entry_after_two_round_trips},
        {"morning count starts again", morning_count_starts_again},
        {"night count crosses midnight", night_count_crosses_midnight},
        {"whole day counts each window", whole_day_counts_each_window},
        {"loss limit below the opening gain", [] { closing_reentry(9, true); }},
        {"no loss limit", [] { closing_reentry(0, false); }},
        {"loss limit above the opening gain", [] { closing_reentry(27, false); }},
    };
    int failures = 0;
    for (const auto& test : tests) {
        try {
            test.run();
        } catch (const std::exception& e) {
            std::cerr << "FAIL " << test.name << ": " << e.what() << '\n';
            ++failures;
        }
    }
    return failures != 0;
}

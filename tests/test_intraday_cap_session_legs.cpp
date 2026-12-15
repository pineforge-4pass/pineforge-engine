#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {
enum class Action { None, Enter, Close, Target, Bracket };
struct Step {
    int minute;
    Action action;
    double low = 100.0;
};
constexpr int at(int hour, int minute) { return hour * 60 + minute; }
constexpr int day = at(24, 0);

std::int64_t timestamp(int minute) {
    // 2025-04-01 00:00 in the exchange zone is 2025-03-31 16:00 UTC.
    return 1'743'379'200'000LL + (16 * 60 + minute) * 60'000LL;
}

template<int Limit = 6>
class Script : public source::PineStrategyHost {
public:
    Script(std::vector<Step> steps, bool per_leg)
        : Script("1500-0500,0845-1345:23456", std::move(steps)) {
        if (per_leg) set_syminfo_string("session_legs", "leg");
    }

    Script(const char* session, std::vector<Step> steps, bool on_close = true)
        : steps_(std::move(steps)) {
        source::PineStrategyConfig cfg{};
        cfg.process_orders_on_close = on_close;
        cfg.pyramiding = 0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session(session);
    }

    void replay() {
        std::vector<Bar> bars;
        for (const auto& step : steps_)
            bars.push_back({100, 100, step.low, 100, 1, timestamp(step.minute)});
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_intraday_filled_orders(Limit);
        switch (steps_.at(pine_bar_index()).action) {
        case Action::Enter:   strategy_entry("short", false); break;
        case Action::Close:   strategy_close("short"); break;
        case Action::Target:  strategy_entry("target", false); break;
        case Action::Bracket: strategy_exit("bracket", "target", 99.0, 102.0); break;
        case Action::None:    break;
        }
    }

private:
    std::vector<Step> steps_;
};

// With no more orders scheduled, the closed trades and the final position
// also show whether a later entry was blocked or left open.
bool expect_last(const source::PineStrategyHost& script, const char* row, int count,
                 int entry, int exit, bool cap_close) {
    if (!script.last_error().empty() || script.trade_count() != count) {
        std::printf("FAIL %s: NOT COMPARED: expected %d closed trades, got %d; error: %s\n",
                    row, count, script.trade_count(), script.last_error().c_str());
        return false;
    }
    const auto trade = script.get_trade(count - 1);
    const bool cause = cap_close ? trade.exit_comment == "Close Position (Max number of filled orders in one day)"
                                 : trade.exit_id == "bracket";
    const double position = script.live_position_size();
    if (trade.entry_id == "target" && !trade.is_long && trade.entry_time == timestamp(entry)
        && trade.exit_time == timestamp(exit) && cause && position == 0.0) {
        std::printf("PASS %s\n", row);
        return true;
    }
    std::printf("FAIL %s: expected target short %lld to %lld (%s), flat; "
                "got %s %lld to %lld (%s, %s), position %g\n",
                row, static_cast<long long>(timestamp(entry)), static_cast<long long>(timestamp(exit)),
                cap_close ? "cap" : "bracket", trade.entry_id.c_str(),
                static_cast<long long>(trade.entry_time), static_cast<long long>(trade.exit_time),
                trade.exit_id.c_str(), trade.exit_comment.c_str(), position);
    return false;
}

// Each hour offers the same trade. The entry at the first close and the
// bracket at the third bar's low spend both fills, leaving the account flat.
void offer_trade(std::vector<Step>& steps, int open) {
    steps.push_back({open, Action::Target});
    steps.push_back({open + 15, Action::Bracket});
    steps.push_back({open + 30, Action::None, 98});
    steps.push_back({open + 45, Action::None});
}

bool count_trades(const char* session, std::initializer_list<int> opens, int count, int last) {
    std::vector<Step> steps;
    for (int open : opens) offer_trade(steps, open);
    const int bars = static_cast<int>(steps.size());
    Script<2> s(session, std::move(steps));
    s.replay();
    if (s.pine_bar_index() + 1 != bars) {
        std::printf("FAIL %s: NOT COMPARED: expected %d bars, got %d; error: %s\n",
                    session, bars, s.pine_bar_index() + 1, s.last_error().c_str());
        return false;
    }
    return expect_last(s, session, count, last, last + 30, false);
}

bool joined_day_parts() {
    // Recorded on TradingView (2026-12-15): U continues the session.
    // The two fills at 09:00 and 09:30 block the 11:00 entry.
    return count_trades("0900-1000U1100-1200", {at(9, 0), at(11, 0)}, 1, at(9, 0));
}

bool separate_day_parts() {
    // Recorded on TradingView (2026-12-15): a comma starts a new session.
    // With the same prices and calls, 11:00 has two fresh fills.
    return count_trades("0900-1000,1100-1200", {at(9, 0), at(11, 0)}, 2, at(11, 0));
}

bool joined_night_and_day() {
    // Recorded on TradingView (2026-12-15): U joins night and day.
    // The trade across midnight spends both fills, so 09:00 is blocked.
    const int night = at(23, 30) - day;
    return count_trades("2330-0030U0900-1000", {night, at(9, 0)}, 1, night);
}

bool joined_then_separate() {
    // Derived from "a comma starts a new session, the letter U joins a
    // further piece to the same session": only 13:00 renews the count.
    return count_trades("0900-1000U1100-1200,1300-1400",
                        {at(9, 0), at(11, 0), at(13, 0)}, 2, at(13, 0));
}

bool last_and_first_calls() {
    // Recorded on TradingView (2026-12-15): the first order that gets
    // through is called at the close of the new session's first bar.
    // Next-open fills at 09:15 and 09:30 block the 09:45 call even though
    // it would fill at 11:00. The 11:00 call fills at 11:15 instead.
    Script<2> s("0900-1000,1100-1200",
                {{at(9, 0), Action::Enter}, {at(9, 15), Action::Close},
                 {at(9, 30), Action::None}, {at(9, 45), Action::Enter},
                 {at(11, 0), Action::Target}, {at(11, 15), Action::Bracket},
                 {at(11, 30), Action::None, 98}, {at(11, 45), Action::None}}, false);
    s.replay();
    return expect_last(s, "last and first calls", 2, at(11, 15), at(11, 30), false);
}

// Recorded on TradingView (2026-12-15): the comma between these two
// windows starts a new session, independent of the flag setting.

// Two night round trips cost four fills. The day round trip costs two, so a
// shared count latches while flat at 09:30. Per leg the 11:15 short is fill
// three; its bracket cannot fill until the low reaches 98 at 02:00.
bool day_entry_is_admitted() {
    Script s({{at(22, 45) - day, Action::Enter}, {at(23, 0) - day, Action::Close},
              {at(0, 30), Action::Enter}, {at(2, 15), Action::Close},
              {at(9, 0), Action::Enter}, {at(9, 30), Action::Close},
              {at(11, 15), Action::Target}, {at(11, 30), Action::Bracket},
              {at(15, 0), Action::None}, {day + at(2, 0), Action::None, 98}}, true);
    s.replay();
    return expect_last(s, "day entry", 4, at(11, 15), day + at(2, 0), false);
}

std::vector<Step> carried_exit_steps() {
    return {{at(13, 0) - day, Action::Enter}, {at(19, 0) - day, Action::Close},
            {at(1, 45), Action::Enter}, {at(3, 0), Action::Close},
            {at(8, 45), Action::Enter}, {at(9, 0), Action::Close},
            {at(10, 0), Action::Target}, {at(10, 15), Action::Bracket},
            {at(17, 45), Action::None, 98}};
}

// The first short opens in the previous day leg. Its exit and the round
// trip after midnight use three night slots. Only the 08:45 round trip
// precedes the 10:00 entry in the day leg: slot three holds to the bracket.
bool day_entry_is_held() {
    Script s(carried_exit_steps(), true);
    s.replay();
    return expect_last(s, "held short", 4, at(10, 0), at(17, 45), false);
}

// The carried exit is night fill one. Two more round trips straddle
// midnight and use four more slots in the same leg. The target is fill six:
// the cap closes it at the next open and blocks the 01:00 entry.
bool one_night_still_halts() {
    Script s({{at(13, 0) - day, Action::Enter}, {at(19, 0) - day, Action::Close},
              {at(22, 45) - day, Action::Enter}, {at(23, 0) - day, Action::Close},
              {at(0, 0), Action::Enter}, {at(0, 15), Action::Close},
              {at(0, 30), Action::Target}, {at(0, 45), Action::None},
              {at(1, 0), Action::Enter}, {at(1, 15), Action::Close}}, true);
    s.replay();
    return expect_last(s, "one night", 4, at(0, 30), at(0, 45), true);
}

// expectation corrected: cap close at 10:15 -> bracket at 17:45, because
// the morning range has its own fill count without any metadata.
// The comma starts a new session, so the night fills cannot force the
// morning short to close.
bool default_counts_each_leg() {
    Script s(carried_exit_steps(), false);
    s.replay();
    // Derived from "a comma starts a new session": the short stays below
    // the new session's six-fill limit, so the bracket closes it at 17:45.
    return expect_last(s, "default leg", 4, at(10, 0), at(17, 45), false);
}

bool cap_at_close_waits_for_next_open() {
    class OneFillDay final : public source::PineStrategyHost {
    public:
        OneFillDay() {
            source::PineStrategyConfig cfg{};
            cfg.initial_capital = 50'000;
            cfg.process_orders_on_close = true;
            cfg.calc_on_order_fills = false;
            cfg.pyramiding = 1;
            cfg.close_entries_rule_any = false;
            cfg.margin_long = cfg.margin_short = 100;
            cfg.slippage = 2;
            cfg.commission_value = 0;
            configure_pine_strategy(cfg);
            set_syminfo_timezone("UTC");
            set_syminfo_session("24x7");
            set_syminfo_string("currency", "USD");
            set_syminfo_mintick(0.05);
            set_syminfo_pointvalue(1);
            set_syminfo_metadata("qty_step", 1);
        }

        void on_source_bar(const Bar&) override {
            set_pine_risk_max_intraday_filled_orders(1);
            constexpr double market = std::numeric_limits<double>::quiet_NaN();
            last_bar = pine_bar_index();
            if (last_bar == 1) strategy_entry("Go", true, market, market, 4);
            if (last_bar == 2) strategy_entry("Retry", true, market, market, 4);
        }

        void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                     const NativeDecisionContext&) override {
            fills.push_back(fill);
            if (fill.request().label == "Retry") ++retry_fills;
        }

        std::vector<native_order::ExecutionAppliedEvent> fills;
        int retry_fills = 0;
        int last_bar = -1;
    } script;

    constexpr std::int64_t start = 1'743'415'200'000LL; // 2025-03-31 10:00 UTC
    constexpr std::int64_t step = 900'000;
    const Bar bars[] = {
        {200.00, 201.00, 199.00, 200.50, 1, start},
        {200.50, 201.50, 199.50, 201.00, 1, start + step},
        {200.80, 201.20, 200.40, 200.90, 1, start + 2 * step},
        {200.90, 201.30, 200.60, 201.00, 1, start + 3 * step},
    };
    script.run(bars, 4, "15", "15", false);

    constexpr char omitted[] = "NOT COMPARED: forced close comment and control without orders on the close";
    // Rule 3: calculate through bar 3. Rule 22: only Go and the cap sell fill, closing one trade.
    if (!script.last_error().empty() || script.last_bar != 3 || script.fills.size() != 2
        || script.closed_trade_count() != 1) {
        std::printf("FAIL daily cap: NOT COMPARED: expected bar 3, 2 fills, 1 trade, no error; "
                    "got bar %d, %zu fills (%d Retry), %zu trades, error '%s'; %s\n",
                    script.last_bar, script.fills.size(), script.retry_fills,
                    script.closed_trade_count(), script.last_error().c_str(), omitted);
        return false;
    }

    const auto& go = script.fills[0];
    const auto& sale = script.fills[1];
    const auto trade = script.get_trade(0);
    const double position = script.live_position_size();
    // Rule 3c, 4, 13: buy four at bar 1's close plus two ticks, 201.00 + 0.10.
    const bool entry = go.request().label == "Go" && go.interval_index() == 1
        && go.cursor.point.path_phase == NativePathPhase::Close && go.opened_units == 4
        && std::abs(go.resolved_price - 201.10) < 1e-9;
    // Rule 22, 3d, 21d, 13: sell all four at the next open less two ticks, 200.80 - 0.10.
    const bool exit = sale.interval_index() == 2 && sale.cursor.point.path_phase == NativePathPhase::Open
        && sale.closed_units == 4 && std::abs(sale.resolved_price - 200.70) < 1e-9;
    // Rule 15, 17: the one long lot earns 4 * (200.70 - 201.10) = -1.60 with no fees.
    const bool closed = trade.entry_id == "Go" && trade.is_long && trade.qty == 4
        && trade.entry_time == bars[1].timestamp && trade.exit_time == bars[2].timestamp
        && trade.entry_price == go.resolved_price && trade.exit_price == sale.resolved_price
        && std::abs(trade.pnl + 1.60) < 1e-9;
    // Rule 22: Retry cannot trade again that day, so bar 3 ends flat.
    const bool ok = entry && exit && closed && script.retry_fills == 0 && position == 0;
    std::printf("%s daily cap: expected Go long 4 at bar 1 close 201.10, bar 2 open 200.70, "
                "one trade -1.60, no Retry fills, flat; got fills %d@%g -> %d@%g, "
                "trade %s %g at %g -> %g, profit %g, Retry fills %d, position %g; %s\n",
                ok ? "PASS" : "FAIL", go.interval_index(), go.resolved_price, sale.interval_index(),
                sale.resolved_price, trade.entry_id.c_str(), trade.qty, trade.entry_price,
                trade.exit_price, trade.pnl, script.retry_fills, position, omitted);
    return ok;
}
// Offer a two-fill trade at each open. Leave the last night slot out:
// the next bar still belongs to the session named by the string.
bool night_count(const char* session, int evening, int morning, bool split) {
    const int night = evening + at(17, 0);
    const int next = morning + at(17, 0);
    std::vector<Step> steps;
    offer_trade(steps, night);
    steps.push_back({evening + day + at(2, 30), Action::None});
    offer_trade(steps, morning + at(9, 15));
    offer_trade(steps, morning + at(13, 0));
    offer_trade(steps, next);

    struct Nights final : Script<2> {
        using Script<2>::Script;
        std::vector<std::int64_t> first;
        void on_source_bar(const Bar& bar) override {
            if (session_isfirstbar_) first.push_back(bar.timestamp);
            Script<2>::on_source_bar(bar);
        }
    };
    const int bars = static_cast<int>(steps.size());
    Nights s(session, std::move(steps));
    s.replay();
    if (s.last_run_status() || !s.last_error().empty() || s.pine_bar_index() + 1 != bars) {
        std::printf("FAIL %s: NOT COMPARED: expected status 0, no error, %d bars; "
                    "got %d, '%s', %d bars\n", session, bars, s.last_run_status(),
                    s.last_error().c_str(), s.pine_bar_index() + 1);
        return false;
    }
    std::vector<std::int64_t> opens{timestamp(night)};
    if (split) opens.push_back(timestamp(morning + at(9, 15)));
    opens.push_back(timestamp(next));
    const int count = static_cast<int>(opens.size());
    if (s.first.size() != opens.size() || s.trade_count() != count) {
        std::printf("FAIL %s: NOT COMPARED: expected %d first bars and trades, got %zu and %d\n",
                    session, count, s.first.size(), s.trade_count());
        return false;
    }
    for (std::size_t i = 0; i < opens.size(); ++i) {
        const auto trade = s.get_trade(static_cast<int>(i));
        if (s.first[i] != opens[i] || trade.entry_time != opens[i]) {
            std::printf("FAIL %s: expected first bar and entry at %lld, got %lld and %lld\n",
                        session, static_cast<long long>(opens[i]), static_cast<long long>(s.first[i]),
                        static_cast<long long>(trade.entry_time));
            return false;
        }
    }
    return expect_last(s, session, count, next, next + 30, false);
}

// Derived from "a day loses if the equity at its end, open profit included,
// is below that of the day before": the losing-day streak and daily loss
// use the same risk day. These trades measure the filled-order limit only.
bool joined_weekend() {
    // Recorded on TradingView (2026-12-15): U joins night and day, also over a weekend.
    // Friday spends both fills. Neither Monday window renews them before 17:00.
    return night_count("1700-0300U0915-1200U1300-1630:23456", 3 * day, 6 * day, false);
}

bool separate_weekend() {
    // Derived from "a comma starts a new session": 09:15 gets two fills, 13:00 shares them.
    return night_count("1700-0300,0915-1200U1300-1630:23456", 3 * day, 6 * day, true);
}

bool joined_weekday() {
    // Recorded on TradingView (2026-12-15): U joins night and day.
    // Monday's count lasts through both Tuesday windows until the evening.
    return night_count("1700-0300U0915-1200U1300-1630:23456", -day, 0, false);
}
} // namespace

int main() {
    int failed = !joined_day_parts();
    failed += !separate_day_parts();
    failed += !joined_night_and_day();
    failed += !joined_then_separate();
    failed += !last_and_first_calls();
    failed += !joined_weekend();
    failed += !separate_weekend();
    failed += !joined_weekday();
    failed += !day_entry_is_admitted();
    failed += !day_entry_is_held();
    failed += !one_night_still_halts();
    failed += !default_counts_each_leg();
    failed += !cap_at_close_waits_for_next_open();
    return failed != 0;
}

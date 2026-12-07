#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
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

class Script final : public source::PineStrategyHost {
public:
    Script(std::vector<Step> steps, bool per_leg, int cap = 6, bool on_close = true)
        : steps_(std::move(steps)), cap_(cap) {
        source::PineStrategyConfig cfg{};
        cfg.process_orders_on_close = on_close;
        cfg.pyramiding = 0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345:23456");
        if (per_leg) set_syminfo_string("session_legs", "leg");
    }

    void replay() {
        std::vector<Bar> bars;
        for (const auto& step : steps_)
            bars.push_back({100, 100, step.low, 100, 1, timestamp(step.minute)});
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_intraday_filled_orders(cap_);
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
    int cap_;
};

// With no more orders scheduled, the closed trades and the final position
// also show whether a later entry was blocked or left open.
bool expect_last(const Script& script, const char* row, int count, int entry, int exit,
                 bool cap_close) {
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

// TradingView counts fills per session leg here. Midnight does not renew the night budget.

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

// expectation corrected: 10:15 cap close -> 17:45 bracket, because the day leg starts a new count.
bool default_counts_session_legs() {
    Script s(carried_exit_steps(), false);
    s.replay();
    return expect_last(s, "default legs", 4, at(10, 0), at(17, 45), false);
}

// Three night fills and two morning fills make the 10:00 short the sixth fill of the trading day.
bool explicit_day_keeps_trading_day() {
    Script s(carried_exit_steps(), false);
    if (!s.set_syminfo_string("session_legs", "day")) {
        std::printf("NOT COMPARED explicit day: expected day accepted, got refusal\n");
        return false;
    }
    s.replay();
    return expect_last(s, "explicit day", 4, at(10, 0), at(10, 15), true);
}

bool other_session_keeps_trading_day() {
    Script s(carried_exit_steps(), false);
    s.set_syminfo_session("1500-0500,0845-1344:23456");
    s.replay();
    return expect_last(s, "other session", 4, at(10, 0), at(10, 15), true);
}

bool midnight_cap_then_day_entry() {
    // Orders fill at the next open. The first round trip uses two night fills. The third fill
    // must close on its own bar, even though the script also asks to close it at the next open.
    Script s({{at(23, 0) - day, Action::Enter}, {at(23, 15) - day, Action::Close},
              {at(23, 30) - day, Action::None}, {at(0, 0), Action::Enter},
              {at(0, 15), Action::Close}, {at(0, 30), Action::None},
              {at(8, 45), Action::None}, {at(9, 0), Action::Enter},
              {at(9, 15), Action::Close}, {at(9, 30), Action::None}}, false, 3, false);
    s.replay();
    const int count = s.trade_count();
    if (!s.last_error().empty() || count < 2) {
        std::printf("NOT COMPARED midnight: expected two night trades, got %d; error: %s\n",
                    count, s.last_error().c_str());
        return false;
    }
    const auto first = s.get_trade(0);
    const auto third = s.get_trade(1);
    if (first.entry_time != timestamp(at(23, 15) - day)
        || first.exit_time != timestamp(at(23, 30) - day) || !first.exit_comment.empty()
        || third.entry_time != timestamp(at(0, 15)) || third.exit_time != third.entry_time
        || third.close_cause != execution::CloseCause::FillCap) {
        std::printf("FAIL midnight: expected 23:15/23:30 and a 00:15/00:15 cap close; "
                    "got bars %d/%d and %d/%d, exit '%s'\n",
                    first.entry_bar_index, first.exit_bar_index, third.entry_bar_index,
                    third.exit_bar_index, third.exit_comment.c_str());
        return false;
    }
    if (count != 3) {
        std::printf("FAIL day entry: expected 3 trades including 09:15/09:30, got %d; "
                    "day fill times NOT COMPARED\n", count);
        return false;
    }
    const auto morning = s.get_trade(2);
    if (morning.entry_time != timestamp(at(9, 15)) || morning.exit_time != timestamp(at(9, 30))
        || !morning.exit_comment.empty() || s.live_position_size() != 0.0) {
        std::printf("FAIL day entry: expected 09:15/09:30 by script, flat; "
                    "got bars %d/%d, exit '%s', position %g\n", morning.entry_bar_index,
                    morning.exit_bar_index, morning.exit_comment.c_str(), s.live_position_size());
        return false;
    }
    return true;
}
} // namespace

int main() {
    int failed = !day_entry_is_admitted();
    failed += !day_entry_is_held();
    failed += !one_night_still_halts();
    failed += !default_counts_session_legs();
    failed += !explicit_day_keeps_trading_day();
    failed += !other_session_keeps_trading_day();
    failed += !midnight_cap_then_day_entry();
    return failed != 0;
}

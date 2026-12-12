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
    Script(std::vector<Step> steps, bool per_leg) : steps_(std::move(steps)) {
        source::PineStrategyConfig cfg{};
        cfg.process_orders_on_close = true;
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
        set_pine_risk_max_intraday_filled_orders(6);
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

// TradingView counts fills per session leg, including with no session metadata.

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
// #1382: TradingView reset the order count
// at each leg, so the night fills cannot force the morning short to close.
bool default_counts_each_leg() {
    Script s(carried_exit_steps(), false);
    s.replay();
    // Derived, not measured: the short stays below the new leg's six-fill
    // limit, so the bracket closes it at 17:45.
    return expect_last(s, "default leg", 4, at(10, 0), at(17, 45), false);
}
} // namespace

int main() {
    int failed = !day_entry_is_admitted();
    failed += !day_entry_is_held();
    failed += !one_night_still_halts();
    failed += !default_counts_each_leg();
    return failed != 0;
}

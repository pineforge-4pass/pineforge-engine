#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {

using namespace pineforge;

constexpr char kSplitSession[] = "1725-0500,0845-1345:23456";
constexpr char kDaySession[] = "0930-1600";
constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kTuesday = 1704153600000LL;  // 2024-01-02, midnight UTC

constexpr std::int64_t stamp(int day, int hhmm) {
    return kTuesday + (day * 1440 + hhmm / 100 * 60 + hhmm % 100) * kMinute;
}

constexpr auto kSeed = stamp(0, 1330);
constexpr auto kDayOpen = stamp(1, 845);
constexpr auto kShortPrint = stamp(1, 1315);
constexpr auto kLastDaySlot = stamp(1, 1330);
constexpr auto kNightOpen = stamp(1, 1725);

Bar flat(std::int64_t time) {
    return {120, 120, 120, 120, 1, time};
}

void append_slots(std::vector<Bar>& bars, std::int64_t open, std::int64_t close) {
    for (auto time = open; time < close; time += 15 * kMinute)
        bars.push_back(flat(time));
}

struct Flags {
    std::int64_t time;
    bool first_regular, last_regular, last;
};

class Script : public source::PineStrategyHost {
public:
    explicit Script(const char* session, bool trade = false) : trade_(trade) {
        source::PineStrategyConfig config{};
        config.initial_capital = 10'000;
        config.margin_long = 100;
        configure_pine_strategy(config);
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        seen.push_back({time, session_isfirstbar_regular_, session_islastbar_regular_,
                        session_islastbar_});
        if (!trade_) return;
        if (time == kSeed) strategy_entry("entry", true, na<double>(), na<double>(), 1);
        if (live_position_size() <= 0) return;
        if (time == kDayOpen || time == kNightOpen)
            strategy_exit("bracket", "entry", 140, 110);
        else if (session_islastbar_regular_)
            strategy_exit("bracket", "entry", 145, na<double>());
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.closed_units > 0) close_phase = fill.cursor.point.path_phase;
    }

    std::vector<Flags> seen;
    NativePathPhase close_phase = NativePathPhase::None;

private:
    bool trade_;
};

void run_aligned(const char* row, Script& script, const std::vector<Bar>& bars,
                 std::size_t expected_bars) {
    if (bars.size() != expected_bars) {
        std::cerr << "ROW " << row << " NOT COMPARED: expected input bars " << expected_bars
                  << ", actual " << bars.size() << '\n';
        std::exit(2);
    }
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.seen.size() != bars.size()) {
        std::cerr << "ROW " << row << " NOT COMPARED: expected status=0 error='' bars="
                  << bars.size() << ", actual status=" << script.last_run_status()
                  << " error='" << script.last_error() << "' bars=" << script.seen.size() << '\n';
        std::exit(2);
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (script.seen[i].time == bars[i].timestamp) continue;
        std::cerr << "ROW " << row << " NOT COMPARED: bar " << i << " expected time="
                  << bars[i].timestamp << ", actual time=" << script.seen[i].time << '\n';
        std::exit(2);
    }
}

bool check_flags(const char* row, const Script& script, std::size_t count,
                 std::initializer_list<std::int64_t> first,
                 std::initializer_list<std::int64_t> last) {
    for (std::size_t i = 0; i < count; ++i) {
        const auto& flags = script.seen[i];
        const bool first_wanted = std::find(first.begin(), first.end(), flags.time) != first.end();
        const bool last_wanted = std::find(last.begin(), last.end(), flags.time) != last.end();
        if (flags.first_regular == first_wanted && flags.last_regular == last_wanted
            && flags.last == last_wanted) continue;
        std::cerr << "ROW " << row << " FAIL: bar " << i << " open_ms=" << flags.time
                  << " first_regular/last_regular/last expected " << first_wanted << '/'
                  << last_wanted << '/' << last_wanted << ", actual " << flags.first_regular
                  << '/' << flags.last_regular << '/' << flags.last << '\n';
        return false;
    }
    std::cout << "ROW " << row << " PASS\n";
    return true;
}

bool short_day_flags() {
    // 08:45 is the first of 19 prints. 13:15 ends at 13:30; the unprinted
    // 13:30–13:45 slot alone could carry either last flag.
    // No TradingView side: synthetic bars, an engine control.
    constexpr char row[] = "short_day_flags";
    std::vector<Bar> bars;
    append_slots(bars, kDayOpen, kShortPrint + 15 * kMinute);
    bars.push_back(flat(kNightOpen));
    Script script(kSplitSession);
    run_aligned(row, script, bars, 20);
    return check_flags(row, script, bars.size() - 1, {kDayOpen}, {});
}

bool short_day_stop() {
    // The seed submits one unit for the 08:45 open at 120. The 110 stop
    // cannot fill during the flat day, so it should fill at the 17:25 gap
    // open of 100. If the 13:15 print is flagged, its limit-only reissue
    // drops the stop and the stop placed again at 17:25 fills at 17:40 at 96.
    // No TradingView side: synthetic bars, an engine control.
    constexpr char row[] = "short_day_stop";
    std::vector<Bar> bars{flat(kSeed)};
    append_slots(bars, kDayOpen, kShortPrint + 15 * kMinute);
    bars.push_back({100, 104, 98, 103, 1, kNightOpen});
    bars.push_back({96, 97, 94, 95, 1, stamp(1, 1740)});
    Script script(kSplitSession, true);
    run_aligned(row, script, bars, 22);
    if (script.trade_count() != 1) {
        std::cerr << "ROW " << row << " NOT COMPARED: expected one closed trade, actual "
                  << script.trade_count() << '\n';
        std::exit(2);
    }
    const auto trade = script.get_trade(0);
    if (trade.entry_time != kDayOpen || trade.entry_price != 120 || trade.qty != 1) {
        std::cerr << "ROW " << row << " NOT COMPARED: expected entry time/price/qty "
                  << kDayOpen << "/120/1, actual " << trade.entry_time << '/'
                  << trade.entry_price << '/' << trade.qty << '\n';
        std::exit(2);
    }
    if (trade.exit_time != kNightOpen || trade.exit_price != 100 || !trade.exit_from_bracket
        || trade.exit_id != "bracket" || script.close_phase != NativePathPhase::Open) {
        std::cerr << "ROW " << row << " FAIL: expected exit time/price/bracket/id/phase "
                  << kNightOpen << "/100/1/bracket/" << static_cast<int>(NativePathPhase::Open)
                  << ", actual " << trade.exit_time << '/' << trade.exit_price << '/'
                  << trade.exit_from_bracket << '/' << trade.exit_id << '/'
                  << static_cast<int>(script.close_phase) << '\n';
        return false;
    }
    std::cout << "ROW " << row << " PASS\n";
    return true;
}

bool full_day_flags() {
    // The complete 08:45–13:45 leg has 20 slots. First is 08:45; only the
    // 13:30–13:45 slot reaches the close before the night open.
    // No TradingView side: synthetic bars, an engine control.
    constexpr char row[] = "full_day_flags";
    std::vector<Bar> bars;
    append_slots(bars, kDayOpen, stamp(1, 1345));
    bars.push_back(flat(kNightOpen));
    Script script(kSplitSession);
    run_aligned(row, script, bars, 21);
    return check_flags(row, script, bars.size() - 1, {kDayOpen}, {kLastDaySlot});
}

bool full_night_flags() {
    // From 17:25 to 05:00 there are 46 full slots and a 5-minute slot at
    // 04:55. First is 17:25; the 04:55 slot closes the leg. Supply the
    // following night open so the result does not depend on the batch end.
    // No TradingView side: synthetic bars, an engine control.
    constexpr char row[] = "full_night_flags";
    std::vector<Bar> bars;
    append_slots(bars, stamp(0, 1725), stamp(1, 500));
    bars.push_back(flat(kNightOpen));
    Script script(kSplitSession);
    run_aligned(row, script, bars, 48);
    return check_flags(row, script, bars.size() - 1, {stamp(0, 1725)}, {stamp(1, 455)});
}

bool one_leg_flags() {
    // Each 09:30–16:00 day has 26 slots, first at 09:30 and last at 15:45.
    // No TradingView side: synthetic bars, an engine control.
    constexpr char row[] = "one_leg_flags";
    std::vector<Bar> bars;
    append_slots(bars, stamp(0, 930), stamp(0, 1600));
    append_slots(bars, stamp(1, 930), stamp(1, 1600));
    Script script(kDaySession);
    run_aligned(row, script, bars, 52);
    return check_flags(row, script, bars.size(), {stamp(0, 930), stamp(1, 930)},
                       {stamp(0, 1545), stamp(1, 1545)});
}

bool early_close_flags() {
    // An installed 09:30–13:00 day has 14 slots. First is 09:30 and last
    // is 12:45, even though the nominal 09:30–16:00 session has more slots.
    // No TradingView side: synthetic bars, an engine control.
    constexpr char row[] = "early_close_flags";
    std::vector<Bar> bars;
    append_slots(bars, stamp(0, 930), stamp(0, 1300));
    bars.push_back(flat(stamp(1, 930)));
    Script script(kDaySession);
    if (!script.set_symbol_calendar({{stamp(0, 930), stamp(0, 1300)},
                                     {stamp(1, 930), stamp(1, 1600)}})) {
        std::cerr << "ROW " << row << " NOT COMPARED: expected calendar installed=1, actual 0\n";
        std::exit(2);
    }
    run_aligned(row, script, bars, 15);
    return check_flags(row, script, bars.size(), {stamp(0, 930), stamp(1, 930)}, {stamp(0, 1245)});
}

bool batch_end_flags() {
    // The batch ends with the 19th print at 13:15. That bar ends at 13:30
    // and the 13:30 slot can still trade, so the end of the data closes
    // nothing: 08:45 is first and no bar is last.
    // No TradingView side: synthetic bars, an engine control.
    constexpr char row[] = "batch_end_flags";
    std::vector<Bar> bars;
    append_slots(bars, kDayOpen, kShortPrint + 15 * kMinute);
    Script script(kSplitSession);
    run_aligned(row, script, bars, 19);
    return check_flags(row, script, bars.size(), {kDayOpen}, {});
}

bool one_window_early_close_orders() {
    // TradingView export (stored, 2026-12-06): on a 09:30–13:00 half day it
    // flags the 12:45 bar as the last regular bar.
    constexpr char row[] = "one_window_early_close_orders";
    static constexpr auto thursday = stamp(2, 1245);
    constexpr auto monday = stamp(6, 930);
    struct Week : Script {
        using Script::Script;
        double held = 0;

        void on_source_bar(const Bar& bar) override {
            Script::on_source_bar(bar);
            if (bar.timestamp != thursday) return;
            held = live_position_size();
            if (!session_islastbar_regular_) return;
            strategy_close("", "", na<double>(), na<double>(), true);
            strategy_entry("next", true, na<double>(), na<double>(), 1);
        }
    } script(kDaySession, true);

    std::vector<Bar> bars;
    append_slots(bars, stamp(0, 930), stamp(0, 1600));
    append_slots(bars, stamp(1, 930), stamp(1, 1600));
    append_slots(bars, stamp(2, 930), stamp(2, 1300));
    bars.back() = {120, 127, 118, 124, 1, thursday};
    bars.push_back({128, 131, 126, 130, 1, monday});
    run_aligned(row, script, bars, 67);
    if (script.held != 1) {
        std::cerr << "ROW " << row << " NOT COMPARED: expected 1 unit before the close, actual "
                  << script.held << '\n';
        return false;
    }
    if (!script.seen[bars.size() - 2].last_regular) {
        std::cerr << "ROW " << row << " FAIL: Thursday 12:45 last regular expected 1, actual 0\n";
        return false;
    }
    if (script.trade_count() != 1 || script.report_trade_count() != 2) {
        std::cerr << "ROW " << row << " NOT COMPARED: expected 1 closed and 2 report trades, got "
                  << script.trade_count() << " and " << script.report_trade_count() << '\n';
        return false;
    }
    const auto closed = script.get_trade(0);
    const auto next = script.get_report_trade(1);
    if (closed.entry_id != "entry" || closed.exit_time != thursday || closed.exit_price != 124
        || next.entry_id != "next" || next.entry_time != monday || next.entry_price != 128
        || !next.open_at_end) {
        std::cerr << "ROW " << row << " FAIL: expected entry closed at " << thursday
                  << "/124 and next opened at " << monday << "/128; got " << closed.entry_id
                  << ' ' << closed.exit_time << '/' << closed.exit_price
                  << " and " << next.entry_id << ' ' << next.entry_time << '/' << next.entry_price
                  << ", open at end " << next.open_at_end << '\n';
        return false;
    }
    std::cout << "ROW " << row << " PASS\n";
    return true;
}

}  // namespace

int main() {
    bool ok = short_day_flags();
    ok &= short_day_stop();
    ok &= full_day_flags();
    ok &= full_night_flags();
    ok &= one_leg_flags();
    ok &= early_close_flags();
    ok &= batch_end_flags();
    ok &= one_window_early_close_orders();
    return ok ? 0 : 1;
}

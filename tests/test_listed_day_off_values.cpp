#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A live run over listed dates gives what the run over all bars gives: every
// bar, every value that reads the calendar, the daily bars of a request, every
// trade. The live bars come whole, or trade by trade while the clock goes on
// through the closed hours: no bar is made there. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute;

// January 2001 in UTC: the 8th and the 15th are Mondays.
constexpr Stamp at(int date, int hhmm) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// The first and the last bar of a stretch without a hole.
using Piece = std::pair<Stamp, Stamp>;

struct Row {
    const char* name;
    const char* hours;
    std::vector<int> off;                          // listed days off
    std::vector<std::pair<int, const char*>> own;  // dates with hours of their own
    std::vector<Piece> pieces;                     // the first one is history
    // Trading on a day off stops before the usual hours end. Only the next bar
    // tells that, so a live run can't name its last bar: not compared.
    bool stops_early = false;
};

// Numbers with their names, one line for each bar or trade.
using Table = std::vector<std::vector<double>>;
const std::vector<const char*> bar_names{
    "time", "time of the day", "close of the day", "trading date", "new day", "first bar", "last bar",
    "average", "daily bars", "daily time", "daily open", "daily close", "daily volume"};
const std::vector<const char*> trade_names{"entry time", "exit time", "entry price", "exit price", "quantity"};

class Chart final : public source::PineStrategyHost {
public:
    Table reads;  // what the script sees at the end of each bar

    explicit Chart(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

    Table trades() const {
        Table rows;
        for (int i = 0; i < trade_count(); ++i) {
            const auto trade = get_trade(i);
            rows.push_back({static_cast<double>(trade.entry_time), static_cast<double>(trade.exit_time),
                            trade.entry_price, trade.exit_price, trade.qty});
        }
        return rows;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        daily_ = bar;
        ++days_;
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const bool new_day = before_ && tf_change(before_, time, "D", tz, hours);
        before_ = time;
        reads.push_back({static_cast<double>(time),
                         static_cast<double>(pine_time(time, "D", "", "", session_timeframe(), tz, hours)),
                         static_cast<double>(pine_time_close(time, "D", "", "", session_timeframe(), tz, hours)),
                         static_cast<double>(pine_time_tradingday_calendar(time)), double(new_day),
                         double(bool(session_isfirstbar_)), double(bool(session_islastbar_)),
                         average_.compute(bar.close, bar.volume, time, tz, hours), days_,
                         static_cast<double>(daily_.timestamp), daily_.open, daily_.close, daily_.volume});
        // In and out on every bar: some trade fills over each closed time.
        if (live_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }

    ta::VWAP average_;
    Bar daily_{};
    double days_ = 0;
    Stamp before_ = 0;
};

enum Run { Whole, Bars, Trades };
constexpr const char* run_names[]{"all bars at once", "live, bar by bar", "live, trade by trade"};

// Whether the run took the dates and every bar. Flat bars of volume 1, their
// price counts them.
bool play(Chart& chart, const Row& row, Run run) {
    bool ok = true;
    for (const int date : row.off) ok &= chart.add_session_holiday(20010100 + date);
    for (const auto& [date, hours] : row.own) ok &= chart.add_session_correction(20010100 + date, hours);
    std::vector<Bar> bars;
    std::size_t history = 0;
    for (const auto& [first, last] : row.pieces) {
        for (auto time = first; time <= last; time += step) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, time});
        }
        if (!history) history = bars.size();
    }
    if (run == Whole) {
        chart.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        ok = ok && !chart.last_run_status() && chart.last_error().empty();
    } else {
        ok = ok && chart.stream_begin(bars.data(), static_cast<int>(history), "15", "15");
        std::uint64_t sequence = 0;
        for (auto i = history; ok && i < bars.size(); ++i) {
            const auto& bar = bars[i];
            if (run == Bars) {
                ok = chart.stream_push_bar(bar);
                continue;
            }
            ok = chart.stream_push_tick({bar.timestamp, ++sequence, bar.close, 1});
            // The clock goes on up to the next trade.
            const auto next = i + 1 < bars.size() ? bars[i + 1].timestamp : bar.timestamp + step;
            for (auto time = bar.timestamp + step; ok && time <= next; time += step)
                ok = chart.stream_advance_time(time);
        }
        ok = ok && chart.stream_end(false);
    }
    // A run stopped on its way has fewer bars, one that made some has more.
    if (ok && chart.reads.size() == bars.size()) return true;
    std::cerr << "FAIL " << row.name << ", " << run_names[run] << ": expected " << bars.size()
              << " bars without an error, got " << chart.reads.size() << ", '" << chart.last_error() << "'\n";
    return false;
}

bool same(const Row& row, Run run, const char* what, const std::vector<const char*>& names,
          const Table& got, const Table& want) {
    const auto say = [&]() -> std::ostream& {
        return std::cerr << "FAIL " << row.name << ", " << run_names[run] << ": ";
    };
    if (want.empty() || got.size() != want.size()) {
        say() << "expected as many " << what << "s as the run over all bars, " << want.size()
              << " and more than none; got " << got.size() << '\n';
        return false;
    }
    for (std::size_t i = 0; i < want.size(); ++i)
        for (std::size_t k = 0; k < names.size(); ++k) {
            if (got[i][k] == want[i][k] || (row.stops_early && names[k] == std::string("last bar"))) continue;
            say() << what << ' ' << i << " of " << static_cast<Stamp>(want[i][0]) << ", " << names[k]
                  << ": expected " << std::to_string(want[i][k]) << " as over all bars, got "
                  << std::to_string(got[i][k]) << '\n';
            return false;
        }
    return true;
}

bool check(const Row& row) {
    Chart whole(row.hours);
    if (!play(whole, row, Whole)) return false;
    bool ok = true;
    for (const Run run : {Bars, Trades}) {
        Chart live(row.hours);
        ok &= play(live, row, run) && same(row, run, "bar", bar_names, live.reads, whole.reads)
            && same(row, run, "trade", trade_names, live.trades(), whole.trades());
    }
    return ok;
}

// Hours of one window: 26 bars a day, the last one at 15:45.
constexpr char one[] = "0930-1600";
constexpr Piece whole_day(int date) { return {at(date, 930), at(date, 1545)}; }

// Hours with an evening and a day. An evening belongs to the next trading date.
constexpr char two[] = "1500-0500,0845-1345";
constexpr Piece evening(int date) { return {at(date, 1500), at(date + 1, 445)}; }
constexpr Piece morning(int date) { return {at(date, 845), at(date, 1330)}; }

const std::vector<Row> rows{
    {"a day off", one, {10}, {}, {whole_day(9), whole_day(11), whole_day(12)}},
    {"a day off beside a weekend", one, {15}, {}, {whole_day(12), whole_day(16), whole_day(17)}},
    {"two days off", one, {10, 11}, {}, {whole_day(9), whole_day(12), whole_day(15)}},
    {"a day that closes early", one, {}, {{10, "0930-1300"}},
     {whole_day(9), {at(10, 930), at(10, 1245)}, whole_day(11)}},
    {"a day that closes early, then a day off", one, {11}, {{10, "0930-1300"}},
     {whole_day(9), {at(10, 930), at(10, 1245)}, whole_day(12)}},
    {"trading on a day off", one, {10}, {}, {whole_day(9), whole_day(10), whole_day(11)}},
    {"trading on a day off, with holes", one, {10}, {},
     {whole_day(9), {at(10, 1000), at(10, 1045)}, {at(10, 1200), at(10, 1245)}, whole_day(11)}, true},
    {"the evening before a day off traded, its own did not", two, {10}, {},
     {{at(8, 1500), at(9, 445)}, morning(9), evening(9), morning(11), evening(11), morning(12)}},
    {"a day off's own evening traded, the one before it did not", two, {10}, {},
     {{at(8, 1500), at(9, 445)}, morning(9), evening(10), morning(11), evening(11), morning(12)}},
    {"both evenings of a day off traded", two, {10}, {},
     {{at(8, 1500), at(9, 445)}, morning(9), evening(9), evening(10), morning(11)}},
    {"neither evening of a day off traded", two, {10}, {},
     {{at(8, 1500), at(9, 445)}, morning(9), morning(11), evening(11), morning(12)}},
    {"a day off, the next date with its day alone", two, {10}, {{11, "0845-1345"}},
     {{at(8, 1500), at(9, 445)}, morning(9), evening(9), morning(11), evening(11), morning(12)}},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}

#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Where the hours put a night in front of the day, as in 1500-0500,0845-1345, a run can be told of a Saturday that
// trades to make up for a day off: "List the date with its hours in `session_corrections`, and it is a trading day for
// good" (docs/pages/mtf.md). A file can stamp each of its daily bars where the day ends, as at 13:45. The Saturday has
// such a bar like every other date. So a request for "3D" holds three bars each time, over that weekend, too, whether
// the Saturday begins one, ends it or lies inside. A bar shows without lookahead when its last day is over, and
// timeframe.change("3D") is true with its first one. The same goes for a Monday whose own hours open half an hour ahead
// of the usual evening. It is so beside a weekday off that nobody has told the run, which has no bar and is no date
// of several days (docs/pages/public-contract.md), over history and live. The dates and the prices are made up: a day
// trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // Monday is 0

// From a Monday on. A live run begins with the bars of January.
constexpr Stamp first = on(1, 6), known_until = on(1, 31), saturday = on(2, 8), last = on(3, 14);
constexpr Stamp quiet = on(1, 22);  // the Wednesday off

struct Market {
    const char *hours, *one_date;  // of every week, and the same without days for a single date
    const char* early_monday;      // these, opened half an hour earlier on the Friday before
    int closes;                    // in minutes from midnight
};
constexpr Market markets[]{
    {"1500-0500,0845-1345", "1500-0500,0845-1345", "1430F3-0500F2,0845-1345", 825},
    {"1500-0500,0845-1345:23456", "1500-0500,0845-1345", "1430F3-0500F2,0845-1345", 825},
    {"1700-0100,0900-1500", "1700-0100,0900-1500", "1630F3-0100F2,0900-1500", 900}};

struct Run {
    const Market& market;
    int count;        // the days of a requested bar
    bool weekend;     // whether the Saturday trades, else the Monday behind it opens early
    bool day_off;     // whether the Wednesday is off
    bool live;

    std::string name() const {
        return "[\"" + std::to_string(count) + "D\" beside " + market.hours + ", "
            + (weekend ? "a told Saturday" : "a Monday told to open early") + (day_off ? ", with a day off" : "")
            + (live ? ", live]" : ", over history]");
    }
};

struct Script final : source::PineStrategyHost {
    struct Read {
        int begins;    // the first day of the requested bar
        bool changed;  // timeframe.change()
    };
    std::vector<Read> reads;  // by chart bar
    // The requested bars that are over: the first and the last day of each, and the chart bar with which it came.
    std::vector<std::pair<std::pair<int, int>, int>> whole;

    explicit Script(const Run& run) : timeframe_(std::to_string(run.count) + "D") {
        set_syminfo_timezone("UTC");
        set_syminfo_session(run.market.hours);
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete)
            whole.push_back({{static_cast<int>(bar.open), static_cast<int>(bar.close)},
                             static_cast<int>(reads.size()) + 1});
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({static_cast<int>(security_eval_states_.front().aggregator.current().open),
                         !reads.empty() && tf_change(before_, bar.timestamp, timeframe_, syminfo_.timezone,
                                                     syminfo_.session)});
        before_ = bar.timestamp;
    }

    std::string timeframe_;
    Stamp before_ = 0;
};

bool check(const Run& run) {
    std::vector<Bar> rows;
    std::size_t known = 0;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 4 ? !(run.weekend && date == saturday) : run.day_off && date == quiet) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, (date * 1440 + run.market.closes) * 60'000});
        if (date <= known_until) known = rows.size();
    }
    Script script(run);
    bool taken = run.weekend ? script.add_session_correction(20310208, run.market.one_date)
                             : script.add_session_correction(20310210, run.market.early_monday);
    if (taken && !run.live) {
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    } else if (taken) {
        taken = script.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto i = known; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    }
    const int days = static_cast<int>(rows.size());
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << run.name() << ": expected " << days << " bars without an error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    // The bar with which the data begin can have opened before them. The next one is whole, and all behind it.
    int whole_from = 2;
    while (whole_from <= days && script.reads[static_cast<std::size_t>(whole_from) - 1].begins != whole_from)
        ++whole_from;
    if (whole_from > run.count + 1) {
        std::cerr << "FAIL " << run.name() << ": expected a bar to begin with one of the days 2 to " << run.count + 1
                  << ", got day " << whole_from << '\n';
        return false;
    }
    for (int day = whole_from; day <= days; ++day) {
        const int begins = day - (day - whole_from) % run.count;
        const auto& got = script.reads[static_cast<std::size_t>(day) - 1];
        if (got.begins == begins && got.changed == (begins == day)) continue;
        std::cerr << "FAIL " << run.name() << ", day " << day << " of " << days << ": expected a bar from day "
                  << begins << " on and change " << (begins == day) << ", got one from day " << got.begins
                  << " on and change " << got.changed << '\n';
        return false;
    }
    auto shown = script.whole.begin();
    while (shown != script.whole.end() && shown->first.first < whole_from) ++shown;
    for (int begins = whole_from; begins + run.count <= days; begins += run.count) {
        const std::pair<std::pair<int, int>, int> want{{begins, begins + run.count - 1}, begins + run.count - 1};
        const auto got = shown == script.whole.end() ? std::pair<std::pair<int, int>, int>{} : *shown++;
        // With which day it comes is asked over history alone.
        if (got.first == want.first && (run.live || got.second == want.second)) continue;
        std::cerr << "FAIL " << run.name() << ", without lookahead: expected the days " << want.first.first << " to "
                  << want.first.second << " with day " << want.second << ", got the days " << got.first.first << " to "
                  << got.first.second << " with day " << got.second << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int count : {2, 3, 5})
            for (const bool weekend : {true, false})
                for (const bool day_off : {false, true})
                    for (const bool live : {false, true}) {
                        // A stream takes a weekend's bars where the hours name no days (docs/pages/native-engine.md).
                        if (live && weekend && std::string(market.hours) != market.one_date) continue;
                        ok &= check({market, count, weekend, day_off, live});
                    }
    return ok ? 0 : 1;
}

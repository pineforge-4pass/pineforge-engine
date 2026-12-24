#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A run lists a date as off, and one row of an hour trades there all the same. It opens at 12:00, in the
// break of the hours, and trades from 12:30 on. On any other date such a row belongs to its day
// (tests/test_chart_bar_opens_in_break.cpp). So it is trading on a day off like every other, and that counts
// for the next trading date (docs/pages/timeframes.md). On a chart of days the two are one bar. A week that
// begins with the day off begins with this row, and behind a week's last day the row opens the next week.
// time() gives such a day and such a week the first opening of the hours on the row's date, and
// timeframe.change("D") finds no new day behind it. A live run says the same as one over all rows. All of
// this holds for a day off that trades only behind the break, from 13:00 on, as well.
//
// A row that also ends in the break is in no day (docs/pages/mtf.md). It shows nothing, and the next date
// opens with its own hours.
//
// The dates and the prices are made up. Each row trades at its number, so "43-49" is a bar of the rows 43
// to 49.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr const char* zone = "Asia/Tokyo";  // always nine hours ahead of UTC
constexpr const char* hours = "0900-1130U1230-1500";
constexpr int opening = 540, ahead_of_utc = 540;

constexpr Stamp january(int day) { return native_calendar::native_civil_days(2033, 1, day); }
constexpr Stamp first = january(3), last = january(21);                       // a Monday and a Friday
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
static_assert(weekday(first) == 0 && weekday(last) == 4);

constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes - ahead_of_utc) * minute; }

struct Ask {
    const char* timeframe;
    bool ahead;
};
constexpr Ask asks[]{{"D", false}, {"W", false}, {"D", true}, {"W", true}};
constexpr const char* clocks[]{"D", "W"};  // of time()

Stamp period_of(const std::string& timeframe, Stamp date) { return timeframe == "W" ? (date + 3) / 7 : date; }

std::string bar_of(double open, double close) {
    return std::to_string(static_cast<int>(open)) + '-' + std::to_string(static_cast<int>(close));
}

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string value = "-";

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = bar_of(bar.open, bar.close); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// The bars of its chart, and beside each of them what the requests read, known before the run and made during
// it, the time() of a day and of a week, and whether a day begins there.
class Script final : public source::PineStrategyHost {
public:
    std::vector<std::string> bars;
    std::vector<std::vector<std::string>> reads;
    std::vector<std::vector<Stamp>> times;
    std::vector<bool> begins;

    Script() : now_(std::size(asks), "-") {
        set_syminfo_type("stock");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        set_syminfo_string("tickerid", "TEST:BREAK");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asks); ++i)
            register_security_eval(static_cast<int>(i), std::string(asks[i].timeframe), input_tf_, asks[i].ahead,
                                   false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        now_[static_cast<std::size_t>(id)] = bar_of(bar.open, bar.close);
    }
    void on_source_bar(const Bar& bar) override {
        bars.push_back(bar_of(bar.open, bar.close));
        times.emplace_back();
        for (const char* timeframe : clocks)
            times.back().push_back(pine_time(bar.timestamp, timeframe, "", "", script_tf_, syminfo_.timezone,
                                             syminfo_.session));
        begins.push_back(tf_change(before_, bar.timestamp, "D", syminfo_.timezone, syminfo_.session));
        before_ = bar.timestamp;
        reads.push_back(now_);
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < std::size(asks); ++i) {
            const auto handle = service.get_or_create({100 + i, asks[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asks[i].timeframe, asks[i].ahead, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            reads.back().push_back(dynamic_cast<Made&>(service.published(handle)).value);
        }
    }

    std::vector<std::string> now_;
    Stamp before_ = na<Stamp>();
};

struct Tape {
    std::vector<Bar> rows;
    std::vector<Stamp> date, counts;  // the date of each row, and the trading date for which it counts
    std::size_t known = 0;            // the rows that a live run has at its begin
};

// The day off has the row of 12:00 alone, or those `behind` the break.
Tape tape_of(Stamp off, int width, bool behind) {
    Tape tape;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 4) continue;
        if (date == january(7)) tape.known = tape.rows.size();
        const Stamp next = weekday(date) == 4 ? date + 3 : date + 1;
        for (int from = opening; from < 900; from += width) {
            const bool closed = from >= 690 && from + width <= 750;
            if (date == off ? (behind ? from < 780 : from != 720) : closed) continue;
            const double price = static_cast<double>(tape.rows.size() + 1);
            tape.rows.push_back({price, price, price, price, 1, at(date, from)});
            tape.date.push_back(date);
            tape.counts.push_back(date == off ? next : date);
        }
    }
    return tape;
}

std::int32_t written(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

bool played(Script& run, const Tape& tape, Stamp off, const char* rows, const char* chart, bool live,
            const std::string& name) {
    const auto count = static_cast<int>(tape.rows.size());
    bool taken = run.add_session_holiday(written(off));
    if (!live) {
        run.run(tape.rows.data(), count, rows, chart);
    } else {
        taken = taken && run.stream_begin(tape.rows.data(), static_cast<int>(tape.known), rows, chart);
        for (auto i = tape.known; taken && i < tape.rows.size(); ++i) taken = run.stream_push_bar(tape.rows[i]);
        taken = taken && run.stream_end(false);
    }
    if (taken && run.last_run_status() == 0 && run.last_error().empty()) return true;
    std::cerr << "NOT COMPARED " << name << ": '" << run.last_error() << "'\n";
    return false;
}

bool check(Stamp off, const char* place, const std::string& chart, bool live, bool behind) {
    const auto tape = tape_of(off, 60, behind);
    const auto count = tape.rows.size();
    const std::string name = std::string(live ? "live" : "all rows at once") + ", chart " + chart
        + " of rows of 60, " + place + (behind ? ", from 13:00 on" : "");

    // The rows of each chart bar, the first one and the last one. A bar of four hours ends at 13:00.
    const bool in_days = chart == "D" || chart == "W";
    const auto cell = [&](std::size_t row) -> Stamp {
        if (in_days) return period_of(chart, tape.counts[row]);
        if (chart == "60") return static_cast<Stamp>(row);
        return 2 * tape.date[row] + (tape.rows[row].timestamp >= at(tape.date[row], 780) ? 1 : 0);
    };
    std::vector<std::pair<std::size_t, std::size_t>> held;
    for (std::size_t i = 0; i < count; ++i)
        if (!i || cell(i) != cell(i - 1)) held.emplace_back(i, i);
        else held.back().second = i;

    Script run;
    if (!played(run, tape, off, "60", chart.c_str(), live, name)) return false;

    const auto starts = [&](const std::string& timeframe, std::size_t row) {
        while (row && period_of(timeframe, tape.counts[row]) == period_of(timeframe, tape.counts[row - 1])) --row;
        return row;
    };
    const auto ends = [&](const std::string& timeframe, std::size_t row) {
        while (row + 1 < count && period_of(timeframe, tape.counts[row]) == period_of(timeframe, tape.counts[row + 1]))
            ++row;
        return row;
    };
    bool ok = true;
    // From the second week on, up to the bar with the last whole day before the data end.
    const auto compare = [&](const std::string& what, const auto& wanted_at, const auto& got_at) {
        std::string wanted, got;
        for (std::size_t bar = 0; bar < held.size(); ++bar) {
            const auto [from, to] = held[bar];
            if (tape.date[to] < january(10) || tape.date[to] > last - 1) continue;
            wanted += ' ' + wanted_at(bar, from, to);
            got += ' ' + (bar < run.bars.size() ? got_at(bar) : std::string("nothing"));
        }
        if (wanted == got) return;
        ok = false;
        std::cerr << "FAIL " << name << ", " << what << ":\n  expected" << wanted << "\n  got     " << got << '\n';
    };
    const auto rows_from_to = [&](std::size_t from, std::size_t to) {
        return bar_of(tape.rows[from].open, tape.rows[to].close);
    };
    compare("the chart", [&](std::size_t, std::size_t from, std::size_t to) { return rows_from_to(from, to); },
            [&](std::size_t bar) { return run.bars[bar]; });
    for (std::size_t i = 0; i < 2 * std::size(asks); ++i) {
        const Ask& ask = asks[i % std::size(asks)];
        const std::string timeframe = ask.timeframe;
        // A live run knows a bar with lookahead only as far as its rows have come, and one that is shorter
        // than the chart's is another question.
        if (ask.ahead && (live || (chart == "W" && timeframe == "D"))) continue;
        compare(timeframe + (ask.ahead ? ", lookahead" : "") + (i < std::size(asks) ? "" : ", made during the run"),
            [&](std::size_t, std::size_t from, std::size_t to) -> std::string {
                if (ask.ahead) return rows_from_to(starts(timeframe, from), ends(timeframe, from));
                auto row = to;
                if (ends(timeframe, row) != row) {
                    const auto begins = starts(timeframe, row);
                    if (!begins) return "-";
                    row = begins - 1;
                }
                return rows_from_to(starts(timeframe, row), row);
            },
            [&](std::size_t bar) { return run.reads[bar][i]; });
    }
    for (std::size_t i = 0; i < std::size(clocks); ++i)
        compare(std::string("time() of ") + clocks[i],
            [&](std::size_t, std::size_t from, std::size_t) {
                return std::to_string(at(tape.date[starts(clocks[i], from)], opening) / minute);
            },
            [&](std::size_t bar) { return std::to_string(run.times[bar][i] / minute); });
    compare("timeframe.change(\"D\")",
        [&](std::size_t, std::size_t from, std::size_t) -> std::string {
            return tape.counts[from] != tape.counts[from - 1] ? "yes" : "no";
        },
        [&](std::size_t bar) -> std::string { return run.begins[bar] ? "yes" : "no"; });
    return ok;
}

// Half an hour from 12:00 on lies in the break as a whole.
bool ends_in_the_break() {
    const Stamp off = january(12), next = off + 1;
    const auto tape = tape_of(off, 30, false);
    Script run;
    if (!played(run, tape, off, "30", "30", false, "a row that ends in the break")) return false;
    const auto from = static_cast<std::size_t>(std::find(tape.date.begin(), tape.date.end(), next) - tape.date.begin());
    auto to = from;
    while (tape.date[to + 1] == next) ++to;
    const auto day = bar_of(tape.rows[from].open, tape.rows[to].close);
    if (run.reads.size() <= to || run.reads[to][0] != day || run.reads[to][std::size(asks)] != day
        || run.times[from][0] != at(next, opening) || !run.begins[from]) {
        std::cerr << "FAIL a row that ends in the break: the next date is no day of its own, " << day << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = ends_in_the_break();
    const std::pair<Stamp, const char*> places[]{{january(12), "in the middle of a week"},
                                                {january(10), "on a week's first day"},
                                                {january(14), "on a week's last day"}};
    for (const auto& [off, place] : places)
        for (const char* chart : {"D", "60", "240", "W"})
            for (const bool live : {false, true})
                for (const bool behind : {false, true}) ok = check(off, place, chart, live, behind) && ok;
    return ok ? 0 : 1;
}

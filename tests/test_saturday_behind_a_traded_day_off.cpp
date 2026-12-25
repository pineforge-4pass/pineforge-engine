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

// A run is told that a Friday is off. The market trades on it all the same, and its rows show that it
// trades on the Saturday behind it, too. Nobody has told the run of that. Trading on a day off counts
// for the next date that trades, and a Saturday with rows inside the hours is such a date. Both are
// recorded on TradingView. So the two dates are one day of the chart and one requested day, in the week
// and the month of the Saturday, and Monday is a day of its own. Without the Saturday the Friday goes on
// into Monday. What the run says itself comes first: where its list of all trading days has one day from
// that Friday to Monday, it is one day, and the week and the month behind begin with it.
//
// Where a night stands in front of the day, a Saturday that nobody has told of goes on into Monday: recorded on
// TradingView, one daily bar runs from Friday's evening over the Saturday to Monday's close, and the new week and
// the new month open with it. So the Friday and the Saturday are one day with Monday there.
//
// Three things are asked: whether a run over all rows says so, whether a live run does, which hears of the
// Saturday with its first row, and whether the evening in front of a Monday stays Monday's where a night
// stands in front of the day. In a live run the week and the month before the Friday are out by then. They
// stay as they were, and those that follow are the ones of a run over all rows. A live chart of weeks has
// opened its next bar with the Friday and goes on with it. Single trades can make the days of a live chart
// themselves, behind a history of daily bars. Then the Saturday's first trade tells.
//
// The dates and the hours are made up, and each row trades at its number, so "150-163" is a bar of the
// rows 150 to 163. So are the rows by day of a Saturday behind a night: within the day TradingView has no
// bar there, and Monday's date is the only one that fits those on both sides.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// Dates of 2032 in days since 1970. The Friday off is the last but one of January.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2032, month, day); }
constexpr Stamp first = on(1, 1), day_off = on(1, 30), saturday = on(1, 31), monday = on(2, 2), last = on(2, 11);
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Market {
    const char* hours;
    int opens, closes;           // in minutes of the date,
    int evening = 0, night = 0;  // and those of the night in front of it, in minutes of the date before
};
constexpr Market unnamed{"0930-1600", 570, 960}, named{"0930-1600:23456", 570, 960},
    futures{"1500-0500,0845-1345", 525, 825, 900, 1740};

// How the run is told of the Friday: by its date, or by a list of all trading days that has one day from
// that Friday to Monday. Or it is told of the Saturday as well, by hours of its own or by one day of both
// on that list.
enum Told { ByDate, ByLongDay, WithSaturday, ByOneDay };
constexpr const char* words[]{"told by its date", "one day with Monday on the list of all days",
                              "told, and the Saturday, too", "one day with the Saturday on the list of all days"};

struct Scene {
    const Market& market;
    bool trades_on_saturday;
    Told told;
    const char* chart;
    bool live = false;
    const char* rows = "60";
    // Without lookahead and without requests that are made during the run. Then the engine's own series
    // give the requests of a chart of its own rows.
    bool alone = false;
    // In a live run each row is one trade, and the history has whole bars of the chart.
    bool by_trades = false;
    // Where the exchange's own daily bars beside the rows are stamped, or "" without them. They have one bar for
    // the Friday and the Saturday.
    const char* file = "";

    bool weeks() const { return std::string(chart) == "W" || std::string(chart) == "M"; }
    // Whether the Saturday goes on into Monday behind a night, and the Friday with it.
    // expectation corrected: one day of both dates -> one day with Monday, because the Saturday is recorded so
    // (above), and trading on a day off counts for the next date that trades.
    bool goes_on() const { return market.night && told == ByDate; }
    // Whether only the rows of a live run tell of the Saturday.
    bool hears_late() const { return live && trades_on_saturday && told == ByDate && !goes_on(); }
    std::string name() const {
        return std::string(live ? "live" : "all rows at once") + ", " + market.hours + ", chart " + chart
            + (by_trades ? " made of trades" : std::string(" of rows of ") + rows) + ", a Friday off, " + words[told]
            + (trades_on_saturday ? ", and a Saturday with rows" : "") + (alone ? ", alone" : "")
            + (*file ? std::string(", beside daily bars stamped at the ") + file : "");
    }
};

struct Tape {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;                     // the trading date of each
    std::vector<bool> late;                       // whether it lies on the Friday or on the Saturday
    std::vector<std::pair<Stamp, Stamp>> listed;  // all trading days that the list has
    std::size_t known = 0;                        // the rows that a live run has at its begin
    std::size_t heard = 0;                        // the first row of the Saturday, or none
};

Tape tape_of(const Scene& scene) {
    const Market& market = scene.market;
    const bool with_monday = !scene.trades_on_saturday || scene.told == ByLongDay || scene.goes_on()
        || (scene.weeks() && scene.hears_late());
    const bool of_days = std::string(scene.rows) == "1D";
    Tape tape;
    Stamp before = first - 1;
    for (Stamp date = first; date <= last + 14; ++date) {
        const bool shown = date == saturday && scene.trades_on_saturday;
        if (weekday(date) > 4 && !shown) continue;
        const bool late = date == day_off || shown;
        const auto opens = (market.night ? before * 1440 + market.evening : date * 1440 + market.opens) * minute;
        const auto closes = (date * 1440 + market.closes) * minute;
        if (scene.told == ByOneDay ? shown : date == monday) tape.listed.back().second = closes;
        else if (!shown) tape.listed.emplace_back(opens, closes);
        if (date == day_off - 1) tape.known = tape.rows.size();  // a live run begins ahead of the Thursday
        if (shown) tape.heard = tape.rows.size() + static_cast<std::size_t>((market.night - market.evening + 59) / 60);
        const auto add = [&](Stamp day, int from, int until) {
            for (int at = from; at < until && date <= last; at += of_days ? 1440 : 60) {
                const double price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, (day * 1440 + at) * minute});
                tape.dates.push_back(!late ? date : with_monday ? monday : saturday);
                tape.late.push_back(late);
            }
        };
        if (market.night) add(before, market.evening, market.night);
        add(date, market.opens, market.closes);
        before = date;
    }
    return tape;
}

struct Ask {
    const char* timeframe;
    bool ahead;
};
constexpr Ask asks[]{{"D", false}, {"W", false}, {"M", false}, {"D", true}, {"W", true}, {"M", true}};
constexpr const char* clocks[]{"D", "W", "M"};  // of time()

// The day, the week or the month of a trading date as a number that grows.
Stamp period_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "W") return (date + 3) / 7;
    if (timeframe != "M") return date;
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month;
}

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

// The bars of its chart, and beside each of them what every request reads, known before the run and made
// during it, and the time() of a day, a week and a month.
class Script final : public source::PineStrategyHost {
public:
    std::vector<std::string> bars;
    std::vector<std::vector<std::string>> reads;
    std::vector<std::vector<Stamp>> times;
    const std::size_t count;  // of the requests

    explicit Script(bool alone)
        : count(alone ? std::size(asks) / 2 : std::size(asks)), alone_(alone), now_(count, "-") {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_string("tickerid", "TEST:SATURDAY");
        if (!alone) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i)
            register_security_eval(static_cast<int>(i), std::string(asks[i].timeframe), input_tf_, asks[i].ahead,
                                   false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        now_[static_cast<std::size_t>(id)] = bar_of(bar.open, bar.close);
    }
    void on_source_bar(const Bar& bar) override {
        bars.push_back(bar_of(bar.open, bar.close));
        reads.push_back(now_);
        times.emplace_back();
        for (const char* timeframe : clocks)
            times.back().push_back(pine_time(bar.timestamp, timeframe, "", "", script_tf_, syminfo_.timezone,
                                             syminfo_.session));
        if (alone_) return;
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < count; ++i) {
            const auto handle = service.get_or_create({100 + i, asks[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asks[i].timeframe, asks[i].ahead, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            reads.back().push_back(dynamic_cast<Made&>(service.published(handle)).value);
        }
    }

    const bool alone_;
    std::vector<std::string> now_;
};

std::string line_of(const std::vector<std::string>& values) {
    std::string line;
    for (const auto& value : values) line += ' ' + value;
    return line;
}

// Plays the scene and compares what it shows from the week of the Friday on.
bool check(const Scene& scene) {
    const auto tape = tape_of(scene);
    const auto count = tape.rows.size();
    const std::string chart = scene.chart, rows = scene.rows, hours = scene.market.hours;
    const bool own_rows = chart == rows, live = scene.live;

    // The rows of each chart bar, the first one and the last one.
    std::vector<std::pair<std::size_t, std::size_t>> held;
    for (std::size_t i = 0; i < count; ++i)
        if (own_rows || !i || period_of(chart, tape.dates[i]) != period_of(chart, tape.dates[i - 1]))
            held.emplace_back(i, i);
        else held.back().second = i;

    Script run(scene.alone);
    run.set_syminfo_session(hours);
    const bool listed = scene.told == ByLongDay || scene.told == ByOneDay;
    bool taken = listed ? run.set_symbol_calendar(tape.listed) : run.add_session_holiday(20320130);
    // The usual hours without the days that they name.
    if (scene.told == WithSaturday)
        taken = taken && run.add_session_correction(20320131, hours.substr(0, hours.find(':')).c_str());
    std::vector<Bar> file;
    for (std::size_t i = 0; *scene.file && i < count; ++i) {
        const Bar& row = tape.rows[i];
        if (!i || tape.dates[i] != tape.dates[i - 1]) file.push_back(row);
        file.back().high = file.back().close = row.close;
        if (scene.file == std::string("closes"))
            file.back().timestamp = (row.timestamp / (1440 * minute) * 1440 + scene.market.closes) * minute;
    }
    if (!file.empty())
        taken = taken && run.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    if (!live) {
        run.run(tape.rows.data(), static_cast<int>(count), rows, chart);
    } else if (scene.by_trades) {
        std::vector<Bar> whole;
        for (const auto& [from, to] : held) {
            if (to >= tape.known) break;
            const Bar &begins = tape.rows[from], &ends = tape.rows[to];
            whole.push_back({begins.open, ends.high, begins.low, ends.close, static_cast<double>(to - from + 1),
                             begins.timestamp});
        }
        taken = taken && run.stream_begin(whole.data(), static_cast<int>(whole.size()), chart, chart);
        const auto date_of = [&](std::size_t row) { return tape.rows[row].timestamp / (1440 * minute); };
        for (auto i = tape.known; taken && i < count; ++i) {
            const Bar& row = tape.rows[i];
            taken = run.stream_push_tick({row.timestamp, static_cast<std::uint64_t>(i + 1), row.open, row.volume});
            // The run is told of the time at the close of each date.
            if (taken && (i + 1 == count || date_of(i + 1) != date_of(i)))
                taken = run.stream_advance_time((date_of(i) * 1440 + scene.market.closes) * minute);
        }
        taken = taken && run.stream_end(false);
    } else {
        taken = taken && run.stream_begin(tape.rows.data(), static_cast<int>(tape.known), rows, chart);
        for (auto i = tape.known; taken && i < count; ++i) {
            // Only a day off that is told by its date tells a live run that no row is missing.
            if (listed) taken = run.stream_advance_time(tape.rows[i].timestamp);
            taken = taken && run.stream_push_bar(tape.rows[i]);
        }
        taken = taken && run.stream_end(false);
    }
    if (!taken || run.last_run_status() != 0 || !run.last_error().empty()) {
        std::cerr << "NOT COMPARED " << scene.name() << ": expected " << held.size() << " bars without an error, got "
                  << run.bars.size() << ", '" << run.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto compare = [&](const std::string& what, const auto& wanted_at, const auto& got_at) {
        std::vector<std::string> wanted, got;
        for (std::size_t bar = 0; bar < held.size(); ++bar) {
            // From that Monday on, up to the last whole day. A run gives the last bar of a longer chart out
            // only where its hours end it.
            const auto row = held[bar].second;
            if (tape.dates[row] < on(1, 26) || tape.dates[row] > on(2, 10)) continue;
            // On a chart of hours the first and the last row of each day are enough.
            if (chart == "60" && row && tape.dates[row] == tape.dates[row + 1]
                && tape.dates[row] == tape.dates[row - 1]) continue;
            wanted.push_back(wanted_at(bar));
            got.push_back(bar < run.bars.size() ? got_at(bar) : "nothing");
        }
        if (wanted == got) return;
        ok = false;
        std::cerr << "FAIL " << scene.name() << ", " << what << ":\n  expected" << line_of(wanted) << "\n  got     "
                  << line_of(got) << '\n';
    };
    const auto rows_from_to = [&](std::size_t from, std::size_t to) {
        return bar_of(tape.rows[from].open, tape.rows[to].close);
    };
    compare("the chart", [&](std::size_t bar) { return rows_from_to(held[bar].first, held[bar].second); },
            [&](std::size_t bar) { return run.bars[bar]; });

    // A live run that hears late has given out the week and the month by then, without the rows of the two
    // dates. These are in none that it gives out: they have an odd number here.
    const auto key = [&](const std::string& timeframe, std::size_t row) {
        const bool none = scene.hears_late() && !scene.weeks() && timeframe != "D" && tape.late[row];
        return 2 * period_of(timeframe, tape.dates[row]) + (none ? 1 : 0);
    };
    const auto starts = [&](const std::string& timeframe, std::size_t row) {
        while (row && key(timeframe, row) == key(timeframe, row - 1)) --row;
        return row;
    };
    const auto ends = [&](const std::string& timeframe, std::size_t row) {
        while (row + 1 < count && key(timeframe, row) == key(timeframe, row + 1)) ++row;
        return row;
    };
    // The first row of the period that holds a chart bar, as far as the run knows it there: from the
    // Saturday's first row on both dates have its week and its month in a live run, too.
    const auto opens_with = [&](const std::string& timeframe, std::size_t bar) {
        auto [row, to] = held[bar];
        if (!scene.hears_late() || scene.weeks() || !tape.late[row] || to < tape.heard) return starts(timeframe, row);
        while (row && period_of(timeframe, tape.dates[row - 1]) == period_of(timeframe, saturday)) --row;
        return row;
    };
    for (std::size_t i = 0; i < (scene.alone ? run.count : 2 * run.count); ++i) {
        const Ask& ask = asks[i % run.count];
        const std::string timeframe = ask.timeframe;
        // With lookahead a request that is shorter than the chart is another question, and so is a day of
        // rows that are days themselves.
        if (ask.ahead && ((chart == "W" && timeframe == "D") || (chart == "M" && timeframe != "M"))) continue;
        if (rows == "1D" && timeframe == "D") continue;
        compare(timeframe + (ask.ahead ? ", lookahead" : "") + (i < run.count ? "" : ", made during the run"),
            [&](std::size_t bar) -> std::string {
                const auto [from, to] = held[bar];
                // With lookahead the whole period of the bar, live as far as its rows have come.
                if (ask.ahead) {
                    const auto until = live && to >= tape.known ? to
                        : std::min(ends(timeframe, from), live ? tape.known - 1 : count);
                    return rows_from_to(opens_with(timeframe, bar), until);
                }
                // Else the last period that is over and has been given out.
                auto row = to;
                bool over = ends(timeframe, row) == row;
                while (!over || key(timeframe, row) % 2) {
                    const auto begins = starts(timeframe, row);
                    if (!begins) return "-";
                    row = begins - 1;
                    over = true;
                }
                return rows_from_to(starts(timeframe, row), row);
            },
            [&](std::size_t bar) { return run.reads[bar][i]; });
    }
    for (std::size_t i = 0; i < std::size(clocks); ++i) {
        const std::string timeframe = clocks[i];
        if (rows == "1D" && timeframe == "D") continue;
        // The first week and the first month can have begun before the first row.
        const std::string before = "before the rows";
        compare("time() of " + timeframe,
            [&](std::size_t bar) {
                const auto opens = opens_with(timeframe, bar);
                return opens ? std::to_string(opens + 1) : before;
            },
            [&](std::size_t bar) {
                if (!opens_with(timeframe, bar)) return before;
                const Stamp at = run.times[bar][i];
                const auto row = std::find_if(tape.rows.begin(), tape.rows.end(),
                                              [&](const Bar& one) { return one.timestamp == at; });
                return row == tape.rows.end() ? "no row, " + std::to_string(at)
                                              : std::to_string(row - tape.rows.begin() + 1);
            });
    }
    return ok;
}

bool over_history() {
    bool ok = true;
    for (const Market* market : {&unnamed, &named})
        for (const bool trades : {true, false})
            for (const Told told : {ByDate, ByLongDay, WithSaturday, ByOneDay}) {
                if (!trades && (told == WithSaturday || told == ByOneDay)) continue;
                for (const char* chart : {"D", "60", "W", "M"}) ok = check({*market, trades, told, chart}) && ok;
                ok = check({*market, trades, told, "60", false, "60", true}) && ok;
                for (const char* chart : {"1D", "W"}) ok = check({*market, trades, told, chart, false, "1D"}) && ok;
                if (told != ByDate) continue;
                for (const char* file : {"openings", "closes"})
                    for (const char* chart : {"D", "60"})
                        ok = check({*market, trades, told, chart, false, "60", false, false, file}) && ok;
            }
    return ok;
}

// Hours that name their days refuse a row on a Saturday that nobody has told of.
bool live() {
    bool ok = true;
    for (const bool trades : {true, false})
        for (const Told told : {ByDate, ByLongDay, WithSaturday, ByOneDay}) {
            if (!trades && (told == WithSaturday || told == ByOneDay)) continue;
            for (const char* chart : {"D", "60", "W"})
                if (told != WithSaturday || std::string(chart) != "W")
                    ok = check({unnamed, trades, told, chart, true}) && ok;
            ok = check({unnamed, trades, told, "D", true, "60", false, true}) && ok;
        }
    return ok;
}

bool evening_before_monday() {
    bool ok = true;
    for (const auto& [trades, told] : {std::pair(true, ByDate), std::pair(true, WithSaturday), std::pair(false, ByDate)})
        for (const char* chart : {"D", "60", "W"}) {
            ok = check({futures, trades, told, chart}) && ok;
            if (std::string(chart) != "W") ok = check({futures, trades, told, chart, true}) && ok;
        }
    return ok;
}
}  // namespace

int main() {
    const bool history = over_history(), stream = live(), evening = evening_before_monday();
    return history && stream && evening ? 0 : 1;
}

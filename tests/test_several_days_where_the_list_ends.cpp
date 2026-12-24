#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A run can be given all of its trading days (symbol_calendar_days), and this list can end with its bars or
// before them. "Dates after the last listed day have the usual hours" (docs/pages/timeframes.md). So the
// dates up to that day count by the list and those behind it by the hours, in one count: the periods of
// "2D" and "3D" are the same as with a longer list that leaves no other date out. Two of them never
// overlap. Here the list leaves out one Thursday, which the hours count, so a count by the hours alone is
// one date ahead from there on. timeframe.change, time and time_close go by the same periods, whichever of
// them a script asks first, over history and live, also where the list opens the first day of its last
// period later than the hours do. So does a request for these days, known before the run or made during it,
// and a chart of them that the run joins from hours. A list can begin inside the year as well, for instance
// with the bars. The hours count up to its first day then. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr bool weekday(Stamp date) { return (date + 3) % 7 < 5; }

// Several days count from the year's first trading date, Tuesday the 1st of January. The bars begin with
// Friday the 8th of March, which has 48 dates before it, so a "2D" and a "3D" open there.
constexpr Stamp list_begins = on(2029, 12, 3), new_year = on(2030, 1, 1), bars_begin = on(2030, 3, 8),
                day_off = on(2030, 3, 28);

struct Market {
    const char* hours;
    int night_opens, night_rows;  // the night that opens a date: from which hour on, and how many hours
    bool over_days_off;           // it lies behind the trading date before, else on the evening before
    int opens, rows;              // the date's own part
};
constexpr Market markets[]{{"0900-1500", 0, 0, false, 9, 6},
                           {"1700-0100,0900-1500", 17, 8, true, 9, 6},
                           {"1700-1700", 17, 24, false, 0, 0}};

struct Setup {
    const Market& market;
    int count;           // the days of a period
    Stamp listed_until;  // the last date on the list
    Stamp until;         // the last date with bars
    bool late = false;   // the list's last period opens an hour later than by the hours
    Stamp listed_from = list_begins;

    std::string name() const {
        const auto text = [](Stamp date) {
            const auto civil = native_calendar::native_civil_date(date);
            return std::to_string(civil.month) + '/' + std::to_string(civil.day);
        };
        return std::string(market.hours) + ", \"" + std::to_string(count) + "D\", a list "
            + (listed_from == list_begins ? "" : "from " + text(listed_from) + ' ') + "up to " + text(listed_until)
            + ", bars up to " + text(until) + (late ? ", a late opening" : "");
    }
};

struct Day {
    Stamp date;
    std::vector<Stamp> rows;  // where its bars of an hour open
    Stamp opens() const { return rows.front(); }
    Stamp closes() const { return rows.back() + hour; }
};

// The trading dates, on the list and behind it, with the periods that they make.
struct Dates {
    std::vector<Day> days;
    std::size_t year = 0;  // the place of the year's first date
    std::size_t count;

    explicit Dates(const Setup& setup) : count(static_cast<std::size_t>(setup.count)) {
        const auto& market = setup.market;
        Stamp before = list_begins - 3;
        for (Stamp date = list_begins; date < on(2030, 6, 1); ++date) {
            if (!weekday(date) || date == day_off) continue;
            if (date == new_year) year = days.size();
            Day day{date, {}};
            const Stamp evening = market.over_days_off ? before : date - 1;
            for (int n = 0; n < market.night_rows; ++n)
                day.rows.push_back((evening * 24 + market.night_opens + n) * hour);
            for (int n = 0; n < market.rows; ++n) day.rows.push_back((date * 24 + market.opens + n) * hour);
            days.push_back(std::move(day));
            before = date;
        }
        if (!setup.late) return;
        auto& rows = days[first_of(place(setup.listed_until))].rows;
        rows.erase(rows.begin());
    }
    std::size_t place(Stamp date) const {
        return static_cast<std::size_t>(std::find_if(days.begin(), days.end(),
            [date](const Day& day) { return day.date >= date; }) - days.begin());
    }
    std::size_t period(std::size_t at) const { return (at - year) / count; }
    std::size_t first_of(std::size_t at) const { return year + period(at) * count; }
};

struct Chart final : source::PineStrategyHost {
    struct Read {
        Stamp at = 0, last_row = 0, rows = 0;  // the bar itself, the price of its last row, how many it has
        bool changed = false;
        Stamp opens = 0, closes = 0;
        std::array<Stamp, 4> requested{};  // without lookahead and with it, then both made during the run
    };
    std::vector<Read> reads;

    Chart(const Setup& setup, bool closes_first)
        : asked_(std::to_string(setup.count) + "D"), closes_first_(closes_first) {
        runtime_contexts().enable_history();
        set_syminfo_timezone("UTC");
        set_syminfo_session(setup.market.hours);
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int ahead : {0, 1}) register_security_eval(ahead, asked_, input_tf_, ahead == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) now_[static_cast<std::size_t>(id)] = bar.timestamp;
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = 0; }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Read read;
        read.at = bar.timestamp;
        read.last_row = static_cast<Stamp>(bar.close);
        read.rows = static_cast<Stamp>(bar.volume);
        const auto ask_close = [&] {
            read.closes = pine_time_close(bar.timestamp, asked_, "", "", script_tf_, zone, hours);
        };
        if (closes_first_) ask_close();
        read.changed = tf_change(prev_bar_timestamp_, bar.timestamp, asked_, zone, hours);
        read.opens = pine_time(bar.timestamp, asked_, "", "", script_tf_, zone, hours);
        if (!closes_first_) ask_close();

        for (const int ahead : {0, 1})
            if (made_.size() < 2) made_.push_back(make_runtime_security_cursor(asked_, ahead == 1, false, false));
        // Each one takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (const std::size_t ahead : {std::size_t{0}, std::size_t{1}}) {
            const auto take = [&](const Bar& requested, bool complete) {
                if (complete || ahead == 1) now_[2 + ahead] = requested.timestamp;
            };
            for (auto row = fed_; row < given; ++row)
                made_[ahead].feed({runtime_contexts().row(row).value(), row, row + 1}, take, [] {});
            made_[ahead].feed({{}, given, given, false}, take, [] {});
        }
        fed_ = given;
        read.requested = now_;
        reads.push_back(read);
    }

    const std::string asked_;
    const bool closes_first_;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    std::array<Stamp, 4> now_{};
};

enum Way { history, history_closes_first, live };
constexpr const char* way_names[]{"", ", time_close asked first", ", live"};

// The chart's own bars and what the script reads there. The k-th row trades at 100 + k, with a volume of one.
bool check(const Setup& setup, const std::string& chart, Way way) {
    const Dates dates(setup);
    const auto& days = dates.days;
    std::vector<SessionDates::value_type> list;
    for (const Day& day : days)
        if (day.date >= setup.listed_from && day.date <= setup.listed_until)
            list.emplace_back(day.opens(), day.closes());
    struct Expected {
        Stamp opens;
        std::size_t day;  // the date that holds it, and whether the date is over with it
        bool over;
        Stamp last_row = 0, rows = 0;
    };
    std::vector<Bar> rows;
    std::vector<Expected> bars;
    std::size_t warmup = 0;  // a live run begins behind the day off
    const bool own_chart = chart != "60" && chart != "1D";
    auto at = dates.place(bars_begin);
    for (; days[at].date <= setup.until; ++at) {
        for (const Stamp row : days[at].rows) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, row});
            const bool over = row == days[at].rows.back();
            const bool begins = chart == "60" || (row == days[at].opens()
                && (!own_chart || rows.size() == 1 || at == dates.first_of(at)));
            if (begins) bars.push_back({row, at, chart != "60" || over});
            bars.back().last_row = static_cast<Stamp>(price);
            ++bars.back().rows;
        }
        if (days[at].date < on(2030, 4, 1)) warmup = rows.size();
    }
    // "An unfinished bar is not calculated, on every timeframe" (docs/pages/lifecycle.md).
    if (own_chart && at != dates.first_of(at)) bars.pop_back();

    Chart script(setup, way == history_closes_first);
    bool taken = script.set_symbol_calendar(list);
    if (way != live) {
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
        taken = taken && !script.last_run_status();
    } else {
        taken = taken && script.stream_begin(rows.data(), static_cast<int>(warmup), "60", chart);
        for (auto i = warmup; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    }
    const auto name = setup.name() + ", chart " + chart + way_names[way];
    const auto& reads = script.reads;
    if (!taken || !script.last_error().empty() || reads.size() != bars.size()) {
        std::cerr << (own_chart && taken && script.last_error().empty() ? "FAIL " : "NOT COMPARED ") << name
                  << ": expected " << bars.size() << " chart bars and no error, got " << reads.size() << " and '"
                  << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    // Tells the first chart bar on which a value is another one.
    const auto compare = [&](const char* what, const auto& wanted, const auto& got) {
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const Stamp want = wanted(i), has = got(reads[i]);
            if (want == has) continue;
            std::cerr << "FAIL " << name << ", " << what << " on chart bar " << i + 1 << " of " << bars.size()
                      << ", opened at " << bars[i].opens << ": expected " << want << ", got " << has << '\n';
            ok = false;
            return;
        }
    };
    compare("the bar itself", [&](std::size_t i) { return bars[i].opens; }, [](const auto& read) { return read.at; });
    compare("its last row", [&](std::size_t i) { return bars[i].last_row; },
            [](const auto& read) { return read.last_row; });
    compare("the number of its rows", [&](std::size_t i) { return bars[i].rows; },
            [](const auto& read) { return read.rows; });
    const auto period = [&](std::size_t i) { return dates.period(bars[i].day); };
    const auto first = [&](std::size_t number) { return dates.year + number * dates.count; };
    compare("timeframe.change", [&](std::size_t i) { return Stamp{i && period(i) != period(i - 1)}; },
            [](const auto& read) { return Stamp{read.changed}; });
    compare("time", [&](std::size_t i) { return days[first(period(i))].opens(); },
            [](const auto& read) { return read.opens; });
    // On a chart within the day a period closes where the next one opens, on a chart of days with its last one.
    compare("time_close", [&](std::size_t i) {
        const auto next = first(period(i) + 1);
        return chart == "60" ? days[next].opens() : days[next - 1].closes();
    }, [](const auto& read) { return read.closes; });
    // Two periods never overlap.
    for (std::size_t i = 1; chart == "60" && i < reads.size(); ++i) {
        if (reads[i].opens == reads[i - 1].opens || reads[i].opens >= reads[i - 1].closes) continue;
        std::cerr << "FAIL " << name << ", on chart bar " << i + 1 << " a period begins at " << reads[i].opens
                  << ", but the one before it ends at " << reads[i - 1].closes << '\n';
        ok = false;
        break;
    }
    if (way == live || own_chart) return ok;
    constexpr const char* requests[]{"a request", "a request with lookahead", "a request made during the run",
                                     "a request with lookahead made during the run"};
    for (std::size_t request = 0; request < std::size(requests); ++request)
        compare(requests[request], [&](std::size_t i) {
            const auto now = period(i);
            if (request % 2) return days[first(now)].opens();
            // Without lookahead it shows the last one that is over.
            const bool over = bars[i].over && bars[i].day + 1 == first(now + 1);
            if (over) return days[first(now)].opens();
            return now == period(0) ? Stamp{0} : days[first(now - 1)].opens();
        }, [request](const auto& read) { return read.requested[request]; });
    return ok;
}

struct Openings final : source::PineStrategyHost {
    std::vector<Stamp> at;
    void on_source_bar(const Bar& bar) override { at.push_back(bar.timestamp); }
};

// Each year counts from its own first trading date. So over two years the chart bars are those of a longer list,
// if a list begins with the first of these years or inside it. The second year has two dates off of its own.
// With `joined` the two dates ahead of the 8th of March are off and trade all the same. The list has that trading
// in the day of the 8th, so they are no dates of their own, also where the list begins with this day.
bool check_years(int count, bool joined) {
    std::vector<Stamp> dates;
    for (Stamp date = list_begins; date < on(2031, 3, 1); ++date)
        if (weekday(date) && date != day_off && date != on(2031, 1, 1) && date != on(2031, 1, 9)) dates.push_back(date);
    const auto chart = std::to_string(count) + "D";
    const auto openings = [&](Stamp listed_from) {
        std::vector<SessionDates::value_type> list;
        std::vector<Bar> rows;
        for (const Stamp date : dates) {
            if (joined && (date == bars_begin - 2 || date == bars_begin - 1)) continue;
            const Stamp first = joined && date == bars_begin ? date - 2 : date;
            if (date >= listed_from) list.emplace_back((first * 24 + 9) * hour, (date * 24 + 15) * hour);
            if (date < bars_begin) continue;
            for (Stamp day = first; day <= date; ++day)
                for (int n = 9; n < 15; ++n) rows.push_back({1, 1, 1, 1, 1, (day * 24 + n) * hour});
        }
        Openings script;
        script.set_syminfo_timezone("UTC");
        script.set_syminfo_session("0900-1500");
        script.set_syminfo_type("futures");
        if (script.set_symbol_calendar(list)) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
        if (script.last_run_status() || !script.last_error().empty()) script.at.clear();
        return script.at;
    };
    const auto longer = openings(list_begins);
    bool ok = true;
    for (const Stamp from : {new_year, bars_begin}) {
        const auto got = openings(from);
        if (!longer.empty() && got == longer) continue;
        const auto place = std::mismatch(got.begin(), got.end(), longer.begin(), longer.end());
        std::cerr << "FAIL chart " << chart << " over two years, a list from " << (from == new_year ? "1/1" : "3/8")
                  << (joined ? ", with two days off in the day of 3/8" : "") << ": expected the " << longer.size()
                  << " chart bars of a longer list, got " << got.size();
        if (place.first != got.end() && place.second != longer.end())
            std::cerr << ", and chart bar " << place.first - got.begin() + 1 << " opens at " << *place.first
                      << ", expected " << *place.second;
        std::cerr << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int count : {2, 3, 4})
        for (const bool joined : {false, true}) ok &= check_years(count, joined);
    for (const auto& market : markets)
        for (const int count : {2, 3}) {
            const std::string own = std::to_string(count) + "D";
            // Friday the 29th of March and Tuesday the 2nd of April begin a "2D", the days behind them end it.
            // Monday the 1st of April begins a "3D", which ends with Wednesday.
            for (const Stamp listed_until : {on(2030, 3, 29), on(2030, 4, 1), on(2030, 4, 2), on(2030, 4, 3)})
                for (const Stamp until : {listed_until, on(2030, 4, 12)}) {
                    const Setup usual{market, count, listed_until, until};
                    for (const char* chart : {"60", "1D", own.c_str()}) ok &= check(usual, chart, history);
                    ok &= check(usual, "60", history_closes_first);
                    if (until > on(2030, 3, 29)) ok &= check(usual, "60", live);
                    if (market.night_rows) continue;
                    // The bar of a chart of single days keeps the usual opening on such a date.
                    const Setup late{market, count, listed_until, until, true};
                    for (const char* chart : {"60", own.c_str()}) ok &= check(late, chart, history);
                }
            // A run can go on live behind a file that ends with the list. Of three live dates the last one ends
            // a period. The bars, the times and the changes are the same as over history.
            const Setup goes_on{market, count, on(2030, 3, 29), on(2030, 4, 3)};
            for (const Way way : {history, live})
                for (const char* chart : {"60", "1D", own.c_str()}) ok &= check(goes_on, chart, way);
            // The list begins with the bars, and it ends inside them or with them.
            for (const Stamp listed_until : {on(2030, 3, 29), on(2030, 4, 12)}) {
                const Setup begins{market, count, listed_until, on(2030, 4, 12), false, bars_begin};
                for (const char* chart : {"60", "1D", own.c_str()}) ok &= check(begins, chart, history);
            }
        }
    return ok ? 0 : 1;
}

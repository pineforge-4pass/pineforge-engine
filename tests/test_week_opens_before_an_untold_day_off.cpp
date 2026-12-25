#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file of weekly or monthly bars has one row for each week or month. On a market with a night ahead of its day the
// evening before a day off counts for the next day that trades, and for its week: recorded on TradingView for a holiday,
// by day and by week (test_request_day_of_two_bars.cpp). So behind a Friday off the row of the next week is stamped on
// Thursday's evening. A run that nobody told of that day off counts this evening for the Friday by its hours, and so for
// the week of the row in front of it. But no two rows share a week. As recorded on TradingView, on every one of 275
// weekly bars timeframe.change("W") is true and time("W") is the bar's own time, and time_close("W") is the end of that
// very week. So the row opens the next week, for the words of the calendar and for a requested month. All of it holds
// for months, too, and in the warmup of a live run. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int evening = 900, closes = 825;  // 15:00 and 13:45, in minutes
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2026, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }

struct Scene {
    const char* name;
    bool months;
    Stamp first, last;      // the dates of the data, from the first day of a week or a month to the last one
    std::vector<Stamp> off;
};
const std::vector<Scene> scenes{
    {"no day off", false, on(3, 2), on(5, 1), {}},
    {"a Friday off", false, on(3, 2), on(5, 1), {on(4, 3)}},
    {"a Thursday and a Friday off", false, on(3, 2), on(5, 1), {on(4, 2), on(4, 3)}},
    {"two Fridays off, one behind the other", false, on(3, 2), on(5, 1), {on(4, 3), on(4, 10)}},
    {"a month's last Friday off", false, on(6, 1), on(8, 28), {on(7, 31)}},
    {"months, one's last day off", true, on(2, 2), on(6, 30), {on(3, 31)}},
};

// What a script reads on a bar of the chart.
struct Seen {
    Stamp time, time_close;
    Stamp week, week_close, two_weeks, month, day, day_close, trading_day;
    bool own_changes, week_changes, month_changes;
    double month_before;  // the close of the last whole month that a request holds, na where that isn't asked
};

struct Days {
    std::vector<Stamp> off;

    bool trade(Stamp date) const {
        return weekday(date) < 5 && std::find(off.begin(), off.end(), date) == off.end();
    }
    Stamp from(Stamp date, int step) const {  // the nearest one that trades, from this one on
        while (!trade(date)) date += step;
        return date;
    }
    Stamp opening(Stamp date) const { return at(from(date - 1, -1), evening); }  // of the day `date`
};

// The bars of the file, and what each of them has to show. A run that isn't told counts the days off by its hours
// (`known`), but a row shows itself where its week or its month opens.
struct Tape {
    std::vector<Bar> rows;
    std::vector<Seen> wanted;
};
Tape tape_of(const Scene& scene, bool told) {
    const Days real{scene.off}, known{told ? scene.off : std::vector<Stamp>{}};
    Tape tape;
    Stamp before = 0;
    double month_before = na<double>(), month_close = na<double>();
    const auto unit_of = [&](Stamp date) { return scene.months ? month_of(date) : (date + 3) / 7; };
    for (auto date = real.from(scene.first, 1); date <= scene.last;) {
        auto next = date;
        do ++next;
        while (!real.trade(next) || unit_of(next) == unit_of(date));
        const auto price = static_cast<double>(tape.rows.size() + 1);
        const auto own = real.opening(date);
        tape.rows.push_back({price, price, price, price, 1, own});
        // An opening of this bar's own first day is that of the bar.
        const auto opens = [&](Stamp first) {
            first = known.from(first, 1);
            return first == date ? own : known.opening(first);
        };
        const auto monday = date - weekday(date);
        const auto month = date + 1 - native_calendar::native_civil_date(date).day;
        const auto next_month = month + 32 - native_calendar::native_civil_date(month + 31).day;
        const auto pair = monday - (monday - on(1, 5)) % 14;
        const auto last = known.from((scene.months ? next_month : monday + 5) - 1, -1);
        Seen want{};
        want.time = own;
        want.time_close = at(last, closes);
        want.week = opens(monday);
        want.week_close = at(known.from(monday + 4, -1), closes);
        want.two_weeks = opens(pair);
        want.month = opens(month);
        want.day = own;
        want.day_close = at(date, closes);
        // Expectation corrected: the first trading day of the bar -> the last one, because every bar of a weekly
        // chart recorded on TradingView has the date of its close.
        want.trading_day = at(last, 0);
        want.own_changes = before != 0;
        want.week_changes = before && (before + 3) / 7 != (date + 3) / 7;
        want.month_changes = before && month_of(before) != month_of(date);
        if (want.month_changes) month_before = month_close;
        month_close = price;
        // The last week of a month ends it, so there the request can hold this month already.
        want.month_before = month_of(next) == month_of(date) ? month_before : na<double>();
        tape.wanted.push_back(want);
        before = date;
        date = next;
    }
    return tape;
}

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Seen> seen;

    Reader() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1500-0500,0845-1345");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) month_before_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto opens = [&](const char* timeframe) {
            return pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
        };
        const auto ends = [&](const char* timeframe) {
            return pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
        };
        const auto changes = [&](const std::string& timeframe) {
            return tf_change(prev_bar_timestamp_, bar.timestamp, timeframe, zone, hours);
        };
        seen.push_back({bar.timestamp, time_close(), opens("W"), ends("W"), opens("2W"), opens("M"), opens("D"),
                        ends("D"), pine_time_tradingday_calendar(bar.timestamp), changes(script_tf_), changes("W"),
                        changes("M"), month_before_});
    }

    double month_before_ = na<double>();
};

std::string when(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = ms / minute, of_day = minutes % 1440;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    return std::to_string(date.month) + '-' + std::to_string(date.day) + ' ' + std::to_string(of_day / 60) + ':'
        + (of_day % 60 < 10 ? "0" : "") + std::to_string(of_day % 60);
}

bool check(const Scene& scene, bool told, bool live) {
    const auto tape = tape_of(scene, told);
    const auto name = std::string("[") + scene.name + (told ? ", told" : "") + (live ? ", live]" : "]");
    const std::string chart = scene.months ? "1M" : "1W";
    Reader reader;
    bool ok = true;
    for (const auto date : told ? scene.off : std::vector<Stamp>{}) {
        const auto civil = native_calendar::native_civil_date(date);
        ok = ok && reader.add_session_holiday(static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day));
    }
    if (ok && live) {
        // The last bar comes live. A row that opens before the hours say so can only come in the warmup.
        ok = reader.stream_begin(tape.rows.data(), static_cast<int>(tape.rows.size()) - 1, chart, chart)
            && reader.stream_push_bar(tape.rows.back()) && reader.stream_end(false);
    } else if (ok) {
        reader.run(tape.rows.data(), static_cast<int>(tape.rows.size()), chart, chart);
    }
    if (!ok || !reader.last_error().empty() || reader.seen.size() != tape.wanted.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << tape.wanted.size() << " bars without an error, got "
                  << reader.seen.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < tape.wanted.size(); ++i) {
        const auto &want = tape.wanted[i], &got = reader.seen[i];
        const auto bar = name + " bar of " + when(want.time) + ", ";
        const auto same = [&](const char* word, Stamp wanted, Stamp read) {
            if (wanted == read) return;
            ok = false;
            std::cerr << "FAIL " << bar << word << ": expected " << when(wanted) << ", got " << when(read) << '\n';
        };
        const auto truth = [&](const char* word, bool wanted, bool read) {
            if (wanted == read) return;
            ok = false;
            std::cerr << "FAIL " << bar << word << ": expected " << wanted << ", got " << read << '\n';
        };
        same("time", want.time, got.time);
        same("time_close", want.time_close, got.time_close);
        if (!scene.months) {
            same("time(\"W\")", want.week, got.week);
            same("time_close(\"W\")", want.week_close, got.week_close);
            same("time(\"2W\")", want.two_weeks, got.two_weeks);
            truth("timeframe.change(\"W\")", want.week_changes, got.week_changes);
        }
        same("time(\"M\")", want.month, got.month);
        same("time(\"D\")", want.day, got.day);
        same("time_close(\"D\")", want.day_close, got.day_close);
        same("time_tradingday", want.trading_day, got.trading_day);
        truth("timeframe.change() of the chart", want.own_changes, got.own_changes);
        truth("timeframe.change(\"M\")", want.month_changes, got.month_changes);
        if (!scene.months && !is_na(want.month_before) && want.month_before != got.month_before) {
            ok = false;
            std::cerr << "FAIL " << bar << "the close of the month before: expected " << want.month_before << ", got "
                      << got.month_before << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& scene : scenes)
        for (const bool told : {false, true})
            for (const bool live : {false, true})
                if (!told || !scene.off.empty()) ok &= check(scene, told, live);
    return ok ? 0 : 1;
}

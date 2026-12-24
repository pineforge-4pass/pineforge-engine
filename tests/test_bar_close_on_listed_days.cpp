#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// time_close of a bar is the end of its last trading: by the hours, and on a day
// that the run lists by that day's own hours. A day that no list names keeps the
// usual end, and so does a day off that trades, also where the list of all trading
// days joins it with the next date. Inside a request it is the requested bar's own.
// It is the same instant as time_close(<the bar's own timeframe>), and the next bar
// reads it one bar back. A live run gives what the run over all bars gives. A chart
// of several days, weeks or months goes the same way, also when the run joins its
// bars from shorter ones. The dates, hours and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// Dates of 2031 as day numbers. 14 July is a Monday.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp at(Stamp date, int hhmm) { return (date * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute; }

// From Monday to Friday. Times are in UTC.
struct Hours {
    const char* text;
    int opens, closes;  // in minutes from midnight of the trading date
};
constexpr Hours by_day{"0930-1600", 570, 960};
constexpr Hours overnight{"1700-1600", -420, 960};  // Monday opens on Sunday evening

// A day without trading, or one that trades until 13:00. The bars leave out what
// did not trade, whether a list names the day or not. Or a day off that trades as
// on any other day: only the lists tell it apart.
struct Special {
    enum Kind { None, Off, Short, Traded } kind = None;
    Stamp date = 0;
    bool leaves_a_hole() const { return kind == Off || kind == Short; }
};

struct Row {
    const char* name;
    const char* timeframe;
    Hours hours;
    Special special;
    Stamp from, until;    // the dates of the bars
    Stamp opens;          // the bar that is read
    Stamp usual, listed;  // its end by the hours, and where a list names the special day
};

enum Lists { NoList, OwnHours, DaysOff, AllDays };
constexpr const char* list_names[]{"no list", "hours of single dates", "days off", "all trading days"};

bool names_day(Lists lists, const Special& special) {
    return lists == AllDays || (lists == OwnHours && special.kind == Special::Short)
        || (lists == DaysOff && (special.kind == Special::Off || special.kind == Special::Traded));
}

enum Way { OnChart, Joined, Requested, Lookahead };
constexpr const char* way_names[]{"the chart's bar", "the chart's bar, joined from shorter ones", "a request",
                                  "a request with lookahead"};

class Reader final : public source::PineStrategyHost {
public:
    struct Reading {
        const char* word;
        Stamp close;
    };
    std::vector<Reading> readings;  // of the row's bar, as often as it is read

    Reader(const Row& row, Way way) : row_(row), way_(way) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours.text);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (way_ >= Requested) register_security_eval(0, row_.timeframe, input_tf_, way_ == Lookahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { read(bar.timestamp); }
    void on_source_bar(const Bar& bar) override {
        if (way_ >= Requested) return;
        read(bar.timestamp);
        if (before_ == row_.opens)
            readings.push_back({"time_close one bar back",
                                pine_time_offset(bar.timestamp, 1, "", "", "", 0, true)});
        before_ = bar.timestamp;
    }
    void read(Stamp time) {
        if (time != row_.opens) return;
        readings.push_back({"time_close", time_close()});
        readings.push_back({"time_close(timeframe.period)",
                            pine_time_close(time, row_.timeframe, "", "", session_timeframe(),
                                            syminfo_.timezone, syminfo_.session)});
    }

    const Row& row_;
    const Way way_;
    Stamp before_ = 0;
};

// Monday to Friday, without the day off.
std::vector<Stamp> dates_of(const Row& row) {
    std::vector<Stamp> dates;
    for (auto date = row.from; date <= row.until; ++date)
        if ((date + 3) % 7 < 5 && !(row.special.kind == Special::Off && row.special.date == date))
            dates.push_back(date);
    return dates;
}

// The opening and the close of a trading date.
std::pair<Stamp, Stamp> session_of(const Row& row, Stamp date) {
    const bool cut = row.special.kind == Special::Short && row.special.date == date;
    return {(date * 1440 + row.hours.opens) * minute, (date * 1440 + (cut ? 780 : row.hours.closes)) * minute};
}

std::vector<Bar> bars_of(const Row& row, const std::string& timeframe) {
    std::vector<Bar> bars;
    const auto add = [&bars](Stamp time) {
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, time});
    };
    const char unit = timeframe.back();
    const Stamp count = timeframe.size() > 1 ? std::stoi(timeframe) : 1;
    Stamp period = -1, trading_day = 0;
    for (const auto date : dates_of(row)) {
        const auto session = session_of(row, date);
        if (unit == 'D' || unit == 'W' || unit == 'M') {
            // One bar for each period, at its first opening. Several days count from 1 January,
            // where their rows begin, several weeks from the year's first Monday, 6 January, and
            // several months from January.
            const Stamp now = (unit == 'D' ? trading_day++ : unit == 'W' ? (date - on(1, 6)) / 7
                : native_calendar::native_civil_date(date).month - 1) / count;
            if (now != period) add(session.first);
            period = now;
            continue;
        }
        for (auto time = session.first; time < session.second; time += count * minute) add(time);
    }
    return bars;
}

// The first two lists also name a date behind the bars, so they are never empty.
bool give(Reader& host, const Row& row, Lists lists) {
    const auto key = [](Stamp date) {
        const auto civil = native_calendar::native_civil_date(date);
        return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
    };
    const bool named = names_day(lists, row.special);
    if (lists == OwnHours)
        return host.add_session_correction(key(on(12, 24)), "0930-1300")
            && (!named || host.add_session_correction(key(row.special.date), "0930-1300"));
    if (lists == DaysOff)
        return host.add_session_holiday(key(on(12, 25)))
            && (!named || host.add_session_holiday(key(row.special.date)));
    if (lists == NoList) return true;
    std::vector<std::pair<Stamp, Stamp>> days;
    for (const auto date : dates_of(row)) {
        const auto session = session_of(row, date);
        // Trading on a day off belongs to the next date: one long day.
        if (row.special.kind == Special::Traded && date == row.special.date + 1) days.back().second = session.second;
        else days.push_back(session);
    }
    return host.set_symbol_calendar(days);
}

bool check(const Row& row, Lists lists, Way way, bool live) {
    const std::string chart = way < Requested ? row.timeframe : "30", input = way == OnChart ? row.timeframe : "30";
    auto bars = bars_of(row, input);
    // A live run asks the hours and the first two lists whether a bar is missing. With
    // the list of all days it ends before the hole behind the special day.
    if (live && lists == AllDays && row.special.leaves_a_hole())
        while (bars.back().timestamp >= row.listed) bars.pop_back();

    Reader host(row, way);
    bool ok = give(host, row, lists);
    if (live) {
        std::size_t next = 0;
        while (bars[next].timestamp < row.opens) ++next;
        ok = ok && host.stream_begin(bars.data(), static_cast<int>(next), input, chart);
        for (; ok && next < bars.size(); ++next) ok = host.stream_push_bar(bars[next]);
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), input, chart);
        ok = ok && !host.last_run_status();
    }

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << row.name << " [" << row.timeframe << "; " << row.hours.text << "; "
                         << list_names[lists] << "; " << way_names[way] << "; "
                         << (live ? "live" : "all bars at once") << "]: ";
    };
    if (!ok || !host.last_error().empty() || host.readings.empty()) {
        say("NOT COMPARED") << "expected a run without an error that reads the bar of " << row.opens << ", got "
                            << host.readings.size() << " readings, '" << host.last_error() << "'\n";
        return false;
    }
    const Stamp want = names_day(lists, row.special) ? row.listed : row.usual;
    for (const auto& reading : host.readings) {
        if (reading.close == want) continue;
        say("FAIL") << reading.word << " expected " << want << ", got " << reading.close << '\n';
        return false;
    }
    return true;
}

bool check_all(const std::vector<Row>& rows, std::initializer_list<Way> ways) {
    bool ok = true;
    for (const auto& row : rows)
        for (const auto lists : {NoList, OwnHours, DaysOff, AllDays})
            for (const auto way : ways) {
                ok &= check(row, lists, way, false);
                // A live run takes no hole that no list explains, and no chart of months. Charts of
                // several periods are compared over all bars alone.
                const bool explained = !row.special.leaves_a_hole() || names_day(lists, row.special);
                const std::string timeframe = row.timeframe;
                const bool several = timeframe.size() > 1 && timeframe.back() > '9';
                if (explained && !(way < Requested && (several || timeframe == "M")))
                    ok &= check(row, lists, way, true);
            }
    return ok;
}

const std::vector<Row> rows{
    // A week and a month end with their last trading day, not with the weekend behind it.
    {"a week before a weekend", "W", by_day, {}, on(7, 7), on(7, 23), at(on(7, 14), 930),
     at(on(7, 18), 1600), at(on(7, 18), 1600)},
    {"a week before a weekend", "W", overnight, {}, on(7, 7), on(7, 23), at(on(7, 13), 1700),
     at(on(7, 18), 1600), at(on(7, 18), 1600)},
    {"a month whose last day is a Saturday", "M", by_day, {}, on(4, 1), on(6, 4), at(on(5, 1), 930),
     at(on(5, 30), 1600), at(on(5, 30), 1600)},
    {"a month whose last day is a Saturday", "M", overnight, {}, on(4, 1), on(6, 4), at(on(4, 30), 1700),
     at(on(5, 30), 1600), at(on(5, 30), 1600)},
    {"a month whose last day is a Sunday", "M", by_day, {}, on(7, 1), on(9, 3), at(on(8, 1), 930),
     at(on(8, 29), 1600), at(on(8, 29), 1600)},
    // The evening of Sunday, 31 August, is September's.
    {"a month whose last day is a Sunday", "M", overnight, {}, on(7, 1), on(9, 3), at(on(7, 31), 1700),
     at(on(8, 29), 1600), at(on(8, 29), 1600)},
    // The last trading day is the day before the one off, or it ends early.
    {"a week whose Friday is off", "W", by_day, {Special::Off, on(7, 18)}, on(7, 7), on(7, 23),
     at(on(7, 14), 930), at(on(7, 18), 1600), at(on(7, 17), 1600)},
    {"a week whose Friday is short", "W", by_day, {Special::Short, on(7, 18)}, on(7, 7), on(7, 23),
     at(on(7, 14), 930), at(on(7, 18), 1600), at(on(7, 18), 1300)},
    {"a month whose last day is off", "M", by_day, {Special::Off, on(6, 30)}, on(5, 1), on(7, 3),
     at(on(6, 2), 930), at(on(6, 30), 1600), at(on(6, 27), 1600)},
    // 12:30 + 1:00 = 13:30 and 9:30 + 4:00 = 13:30. The short day ends at 13:00.
    {"an hour of a short day", "60", by_day, {Special::Short, on(7, 18)}, on(7, 14), on(7, 23),
     at(on(7, 18), 1230), at(on(7, 18), 1330), at(on(7, 18), 1300)},
    {"four hours of a short day", "240", by_day, {Special::Short, on(7, 18)}, on(7, 14), on(7, 23),
     at(on(7, 18), 930), at(on(7, 18), 1330), at(on(7, 18), 1300)},
    {"a short day", "D", by_day, {Special::Short, on(7, 18)}, on(7, 14), on(7, 23),
     at(on(7, 18), 930), at(on(7, 18), 1600), at(on(7, 18), 1300)},
    // Wednesday is a day off that trades. 15:30 + 1:00 = 16:30, 13:30 + 4:00 = 17:30 and
    // 13:00 + 4:00 = 17:00. The hours end at 16:00, on Wednesday as on any other day.
    {"the last hour of a day off that trades", "60", by_day, {Special::Traded, on(7, 16)}, on(7, 14), on(7, 23),
     at(on(7, 16), 1530), at(on(7, 16), 1600), at(on(7, 16), 1600)},
    {"the last four hours of a day off that trades", "240", by_day, {Special::Traded, on(7, 16)}, on(7, 14),
     on(7, 23), at(on(7, 16), 1330), at(on(7, 16), 1600), at(on(7, 16), 1600)},
    {"the last four hours of a day off that trades", "240", overnight, {Special::Traded, on(7, 16)}, on(7, 14),
     on(7, 23), at(on(7, 16), 1300), at(on(7, 16), 1600), at(on(7, 16), 1600)},
};

// Two days count from the year's first trading date, 1 January: 7 January is the
// fifth one and opens a period, 8 January ends it.
const std::vector<Row> counted{
    {"two days, the second one short", "2D", by_day, {Special::Short, on(1, 8)}, on(1, 1), on(1, 14),
     at(on(1, 7), 930), at(on(1, 8), 1600), at(on(1, 8), 1300)},
};
// Bars of the chart itself. 3 January is a Friday and the third trading date, so its period
// ends on Monday. A day off behind a period doesn't make it longer. 7 July begins the
// fourteenth two weeks. The first five months end with May, whose last day is a Saturday.
const std::vector<Row> charts{
    {"two days around a weekend", "2D", by_day, {}, on(1, 1), on(1, 14), at(on(1, 3), 930),
     at(on(1, 6), 1600), at(on(1, 6), 1600)},
    {"two days before a day off", "2D", by_day, {Special::Off, on(1, 9)}, on(1, 1), on(1, 15), at(on(1, 7), 930),
     at(on(1, 8), 1600), at(on(1, 8), 1600)},
    {"two weeks whose Friday is off", "2W", by_day, {Special::Off, on(7, 18)}, on(6, 23), on(7, 23),
     at(on(7, 7), 930), at(on(7, 18), 1600), at(on(7, 17), 1600)},
    {"three months whose last day is off", "3M", by_day, {Special::Off, on(6, 30)}, on(1, 1), on(7, 3),
     at(on(4, 1), 930), at(on(6, 30), 1600), at(on(6, 27), 1600)},
    {"the first five months", "5M", by_day, {}, on(1, 1), on(7, 3), at(on(1, 1), 930),
     at(on(5, 30), 1600), at(on(5, 30), 1600)},
    // 1 June is a Sunday, so these months open with Monday, 2 June. docs/pages/streaming.md:
    // "carries the opening of its first day with trading by session and lists".
    {"five months", "5M", by_day, {}, on(1, 1), on(11, 4), at(on(6, 2), 930),
     at(on(10, 31), 1600), at(on(10, 31), 1600)},
};
}  // namespace

int main() {
    bool ok = check_all(rows, {OnChart, Requested, Lookahead});
    ok &= check_all(counted, {OnChart, Joined, Requested, Lookahead});
    ok &= check_all(charts, {OnChart, Joined});
    return ok ? 0 : 1;
}

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include "../src/native_calendar_memo.hpp"
#include "../src/timezone.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// What the calendar says about an ordinary day is looked up once, not again for
// each of its bars: for timeframe.change("D") and that of a week or a month, for time()
// and time_close() of a day, a week, a month or several of them, for the day of ta.vwap,
// for a daily request that is built from finer bars, and for the finer bars that a
// chart of days or weeks shares out among its own. A night apart from its day
// part is looked up once, too. So is a day that opens at the close of the one before,
// where the first bar behind a weekend's close could be the print there: ta.vwap and a
// request for a day ask that once a day, beside listed dates, too. Where a day has only two bars, nothing is worked
// out for a third one, and ta.vwap reads the date that the first one found. A symbol
// that lists a holiday and a short day in each month needs no more lookups than one
// that lists none, and the bars of the short day are alike, too. So are those of a day
// off that trades, also beside the exchange's daily bars. On a date that the
// hours leave out, such as a Saturday that trades, the bars of one window are alike
// from the second one on. On a chart of days weeks and months, or several of them, are
// looked up for their first bar alone. A request of the chart's own length takes
// each bar as it is and looks nothing up for it. One whose bars don't end with the
// chart's, such as 10 minutes on 15, asks once for a part of the day whether a print
// at a close can follow, and not at the end of each chart bar. The hours, dates
// and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day_ms = 1440 * minute;
constexpr Stamp monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr std::size_t bars_a_day = 24;       // of 15 minutes, from 09:00 to 15:00

// The chart has bars of 15 minutes. The finer ones have 5: the chart is built
// from them, or they lie beside it.
enum Shape { Change, FinerInput, FinerFeed, OwnLength, OddLength, LongerChange, Openings, Closes, Average };

const char* name_of(Shape shape) {
    switch (shape) {
        case Change: return "timeframe.change";
        case FinerInput: return "finer input";
        case FinerFeed: return "finer feed";
        case OwnLength: return "a request of the chart's own length";
        case OddLength: return "a request of 10 minutes on a chart of 15";
        case LongerChange: return "timeframe.change of a day, a week and a month";
        case Openings: return "time of days, weeks and months";
        case Closes: return "time_close of days, weeks and months";
        case Average: return "ta.vwap";
    }
    return "";
}

class Host final : public source::PineStrategyHost {
public:
    explicit Host(Shape asked, const char* chart = "15") : shape_(asked), chart_(chart) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

    // The 25th of each month is off and the 26th ends at noon, December first.
    bool list_dates() {
        bool ok = true;
        for (int month = 12; month > 0; --month) {
            const int date = 20300000 + month * 100;
            ok = add_session_holiday(date + 25) && add_session_correction(date + 26, "0900-1200") && ok;
        }
        return ok;
    }

    int days = 0;                        // the days that began, or the completed daily bars
    int longer = 0;                      // the longer periods that began
    std::vector<std::uint64_t> lookups;  // as each bar of the chart begins its calculation
    std::vector<std::uint64_t> asked;    // in each calculation

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (shape_ == FinerInput || shape_ == FinerFeed) register_security_eval(0, "D", input_tf_, false, false);
        if (shape_ == OwnLength) register_security_eval(0, chart_, input_tf_, false, false);
        if (shape_ == OddLength) register_security_eval(0, "10", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override { days += complete; }
    void on_source_bar(const Bar& bar) override {
        lookups.push_back(tz_util::ZoneRestoreScope::calendar_lookups_for_test);
        const auto change = [&](const char* tf) {
            return last_ && tf_change(last_, bar.timestamp, tf, syminfo_.timezone, syminfo_.session);
        };
        if (shape_ == Change) days += change("D");
        if (shape_ == LongerChange) {
            days += change("D");
            longer += change("W");
            longer += change("M");
        }
        if (shape_ == Openings || shape_ == Closes) {
            const auto begins = [&](const char* tf, Stamp& before) {
                const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
                const Stamp now = shape_ == Openings ? pine_time(bar.timestamp, tf, "", "", chart_, zone, hours)
                                                     : pine_time_close(bar.timestamp, tf, "", "", chart_, zone, hours);
                return now != std::exchange(before, now);
            };
            days += begins("D", bounds_[0]);
            const char* const others[]{"W", "M", "2D", "2W", "3M"};
            for (std::size_t i = 0; i < 5; ++i) longer += begins(others[i], bounds_[i + 1]);
        }
        if (shape_ == Average) {
            // The price is the number of the bar: only the first of a day is its own average.
            const auto price = static_cast<double>(lookups.size());
            days += average_.compute(price, 1, bar.timestamp, syminfo_.timezone, syminfo_.session) == price;
        }
        last_ = bar.timestamp;
        asked.push_back(tz_util::ZoneRestoreScope::calendar_lookups_for_test - lookups.back());
    }

    const Shape shape_;
    const char* const chart_;
    Stamp last_ = 0, bounds_[6] = {};
    ta::VWAP average_;
};

// Three weeks from Monday to Friday, far from the listed dates.
std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    for (int date = 0; date < 19; ++date) {
        if (date % 7 > 4) continue;
        for (int time = 9 * 60; time < 15 * 60; time += minutes)
            bars.push_back({100, 100, 100, 100, 1, monday + date * day_ms + time * minute});
    }
    return bars;
}

// The lookups from the second bar of the second Wednesday to the last but one. What
// a script asks for by itself is worked out for the day at its second bar: from the
// third one there.
std::optional<std::uint64_t> count(Shape shape, bool lists) {
    const auto chart = bars_of(15), finer = bars_of(5);
    const int finer_count = static_cast<int>(finer.size());
    Host host(shape);
    bool ok = !lists || host.list_dates();
    if (shape == FinerFeed) ok = host.set_aux_security_feed(finer.data(), finer_count, "5") && ok;
    if (ok && (shape == FinerInput || shape == OddLength)) host.run(finer.data(), finer_count, "5", "15");
    else if (ok) host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    const bool asks_longer = shape == LongerChange || shape == Openings || shape == Closes;
    if (!ok || host.last_run_status() != 0 || !host.last_error().empty()
        || host.lookups.size() != chart.size() || host.days < 14 || (asks_longer && host.longer < 2)) {
        std::cerr << "NOT COMPARED " << name_of(shape) << (lists ? ", dates listed" : ", no dates") << ": expected "
                  << chart.size() << " bars, 14 days or more" << (asks_longer ? ", two weeks or more" : "")
                  << " and no error, got " << host.lookups.size() << " bars, " << host.days << " days, " << host.longer
                  << " weeks and months, '" << host.last_error() << "'\n";
        return std::nullopt;
    }
    constexpr std::size_t wednesday = 7 * bars_a_day;
    return host.lookups[wednesday + bars_a_day - 2] - host.lookups[wednesday + (shape >= LongerChange ? 2 : 1)];
}

// What trades on a date, with its early and its late trading, is worked out once: at its first bar, and not again on the
// next day, which reads what all dates before it have shown beside their hours. The first bar of a history asks for the
// dates of its first weeks all at once, and those aren't worked out again either.
bool each_date_once(bool lists) {
    const auto chart = bars_of(15);
    Host host(Change);
    const bool ready = !lists || host.list_dates();
    const auto before = tz_util::ZoneRestoreScope::dates_worked_out_for_test;
    if (ready) host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    const auto worked_out = tz_util::ZoneRestoreScope::dates_worked_out_for_test - before;
    const auto dates = chart.size() / bars_a_day;
    const char* const beside = lists ? ", dates listed" : ", no dates";
    if (!ready || host.last_run_status() != 0 || !host.last_error().empty() || host.lookups.size() != chart.size()) {
        std::cerr << "NOT COMPARED what trades on a date" << beside << ": expected " << chart.size()
                  << " bars and no error, got " << host.lookups.size() << " bars, '" << host.last_error() << "'\n";
        return false;
    }
    if (worked_out && worked_out <= dates) return true;
    std::cerr << "FAIL what trades on a date" << beside << ": expected it to be worked out at most once for each of the "
              << dates << " dates, got " << worked_out << " times\n";
    return false;
}

// Two weeks of a market whose date begins on the evening before, with the parts of its day in minutes from the
// midnight that begins the date. The lookups that the script itself makes from the third bar of the second
// Wednesday's first part to its last. `lists`: the symbol lists dates, none of them in these weeks.
bool over_midnight(Shape shape, const char* hours, const std::vector<std::pair<int, int>>& parts, std::uint64_t most,
                   bool lists = false) {
    std::vector<Bar> bars;
    std::size_t third = 0, behind = 0;
    for (int date = 0; date < 12; ++date) {
        if (date % 7 > 4) continue;
        if (date == 9) third = bars.size() + 2;
        for (const auto& [from, until] : parts) {
            for (int time = from; time < until; time += 15)
                bars.push_back({100, 100, 100, 100, 1, monday + date * day_ms + time * minute});
            if (date == 9 && !behind) behind = bars.size();
        }
    }
    Host host(shape);
    host.set_syminfo_session(hours);
    const bool ready = !lists || host.list_dates();
    if (ready) host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    const bool asks_longer = shape != Average;
    const char* const beside = lists ? ", dates listed" : "";
    if (!ready || host.last_run_status() != 0 || !host.last_error().empty() || host.asked.size() != bars.size()
        || host.days < 9 || (asks_longer && host.longer < 1)) {
        std::cerr << "NOT COMPARED " << name_of(shape) << " on " << hours << beside << ": expected " << bars.size()
                  << " bars, 9 days or more" << (asks_longer ? ", a week or more" : "") << " and no error, got "
                  << host.asked.size() << " bars, " << host.days << " days, " << host.longer << " weeks and months, '"
                  << host.last_error() << "'\n";
        return false;
    }
    std::uint64_t asked = 0;
    for (auto i = third; i < behind; ++i) asked += host.asked[i];
    if (asked <= most) return true;
    std::cerr << "FAIL " << name_of(shape) << " on " << hours << beside << ": expected at most " << most
              << " lookups for the " << behind - third << " bars behind the second one, got " << asked << '\n';
    return false;
}

// Asks on each bar whether it is the print at the close of the day before: once so that the run keeps the answer for
// the bars behind it, as ta.vwap does or as the bar of a request does, and once anew.
class Prints final : public source::PineStrategyHost {
public:
    std::vector<Stamp> kept, anew;
    std::vector<std::uint64_t> asked;  // the lookups of the first question

    explicit Prints(bool of_request) : of_request_(of_request) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-1700");
    }

private:
    void on_source_bar(const Bar& bar) override {
        using Days = internal::TradingCalendarScope;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
        // A request for a longer bar asks for its opening and for the row at hand in turn.
        if (!began_) began_ = bar.timestamp;
        if (of_request_) (void)Days::instant_in_day(began_, zone, hours);
        kept.push_back(of_request_ ? Days::instant_in_day(bar.timestamp, zone, hours)
                                   : Days::within_ended_day(bar.timestamp, zone, hours));
        asked.push_back(tz_util::ZoneRestoreScope::calendar_lookups_for_test - before);
        const auto ended = Days::ended_by_print(bar.timestamp, zone, hours);
        anew.push_back(ended && !ended->in_day ? ended->close - 1 : bar.timestamp);
    }

    const bool of_request_;
    Stamp began_ = 0;
};

// Three weeks on 1700-1700, where each day opens at the close of the one before. Two Wednesdays are off: on the evening
// before the 13th the market trades on, on the one before the 20th it ends with a print, as in front of a weekend. The
// 15th ends at 13:00, and Saturday the 16th trades up to noon. The symbol lists these dates, or all its trading days.
// Each bar has the answer that it gets anew. A day beside such a date and a short one are looked up where the answer
// can change, and not for each bar: bars of five minutes need no more lookups than bars of 15.
bool prints_beside_listed_dates(bool all_days, bool of_request) {
    struct Span {
        int date, from, until;  // days behind Monday the 4th, and minutes from the midnight that begins this day
    };
    constexpr int opens = -420, closes = 1020;
    const std::vector<Span> days{{0, opens, closes}, {1, opens, closes}, {2, opens, closes}, {3, opens, closes},
                                 {4, opens, closes}, {7, opens, closes}, {8, opens, closes}, {10, opens, closes},
                                 {11, opens, 780}, {12, opens, 720}, {14, opens, closes}, {15, opens, closes},
                                 {17, opens, closes}, {18, opens, closes}, {21, opens, closes}};
    const auto name = std::string(all_days ? "prints beside a list of all trading days" : "prints beside listed dates")
        + (of_request ? ", asked for a request" : "");
    const auto at = [](int date, int time) { return monday + date * day_ms + time * minute; };
    // The 12th in front of a day off, the 14th between it and the short day, and the 15th itself.
    constexpr int beside[]{8, 10, 11};
    std::uint64_t lookups[2][3]{};
    for (const int step : {15, 5}) {
        std::vector<Bar> bars;
        const auto add = [&](int date, int from, int until) {
            for (int time = from; time < until; time += step)
                bars.push_back({100, 100, 100, 100, 1, at(date, time)});
        };
        for (const auto& day : days) {
            if (day.date == 10) add(9, opens, -60);
            add(day.date, day.from, day.until);
            if (day.date == 4 || day.date == 15 || day.date == 18) add(day.date, closes, closes + step);  // the print
        }
        Prints host(of_request);
        bool ok = true;
        if (all_days) {
            internal::TradingSessions::Values listed;
            for (const auto& day : days) listed.emplace_back(at(day.date, day.from), at(day.date, day.until));
            ok = host.set_symbol_calendar(internal::TradingSessions(std::move(listed)));
        } else {
            ok = host.add_session_holiday(20300313) && host.add_session_holiday(20300320)
                && host.add_session_correction(20300315, "1700-1300")
                && host.add_session_correction(20300316, "1700-1200");
        }
        const auto tf = std::to_string(step);
        if (ok) host.run(bars.data(), static_cast<int>(bars.size()), tf, tf);
        std::size_t prints = 0;
        for (std::size_t i = 0; i < host.anew.size() && i < bars.size(); ++i)
            prints += host.anew[i] != bars[i].timestamp;
        if (!ok || host.last_run_status() != 0 || !host.last_error().empty() || host.anew.size() != bars.size()
            || prints < 2) {
            std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars of " << tf
                      << " minutes, two prints or more and no error, got " << host.anew.size() << " bars, " << prints
                      << " prints, '" << host.last_error() << "'\n";
            return false;
        }
        for (std::size_t i = 0; i < bars.size(); ++i) {
            if (host.kept[i] == host.anew[i]) continue;
            std::cerr << "FAIL " << name << ": expected the bar of " << tf << " minutes at " << bars[i].timestamp
                      << " to count at " << host.anew[i] << ", got " << host.kept[i] << '\n';
            return false;
        }
        // Without the first two bars of each of these days.
        for (std::size_t day = 0; day < 3; ++day)
            for (std::size_t i = 0; i < bars.size(); ++i)
                if (bars[i].timestamp >= at(beside[day], opens + 2 * step)
                    && bars[i].timestamp < at(beside[day], beside[day] == 11 ? 780 : closes))
                    lookups[step == 5][day] += host.asked[i];
    }
    bool ok = true;
    for (std::size_t day = 0; day < 3; ++day) {
        if (lookups[1][day] <= lookups[0][day]) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", " << 4 + beside[day] << " March: expected no more than the "
                  << lookups[0][day] << " lookups of bars of 15 minutes for bars of five, got " << lookups[1][day]
                  << '\n';
    }
    return ok;
}

// A chart of four hours has two bars a day. No third one reads what the second could
// work out for the day. It needs one lookup more than the first, to see just that,
// and none for the date alone.
bool two_bars_a_day(Shape shape) {
    const auto chart = bars_of(240);
    Host host(shape, "240");
    host.run(chart.data(), static_cast<int>(chart.size()), "240", "240");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.asked.size() != chart.size() || host.days < 14) {
        std::cerr << "NOT COMPARED " << name_of(shape) << ", two bars a day: expected " << chart.size()
                  << " bars, 14 days or more and no error, got " << host.asked.size() << " bars, " << host.days
                  << " days, '" << host.last_error() << "'\n";
        return false;
    }
    constexpr std::size_t wednesday = 7 * 2;
    const auto first = host.asked[wednesday], second = host.asked[wednesday + 1];
    const auto most = shape == Average ? 0 : first + 1;
    if (first && second <= most) return true;
    std::cerr << "FAIL " << name_of(shape) << ", two bars a day: expected lookups for the first bar and at most " << most
              << " for the second, got " << first << " and " << second << '\n';
    return false;
}

// The bars of one window on a date that the hours leave out, behind one of the Friday before. None behind the
// first begins a session, and none is an early or a late one.
bool left_out_window(const char* session, Stamp opens, Stamp closes) {
    std::vector<Bar> bars{{100, 100, 100, 100, 1, monday + 4 * day_ms + 10 * 60 * minute}};
    for (Stamp at = opens; at < closes; at += 15 * minute) bars.push_back({100, 100, 100, 100, 1, at});
    Host host(Change);
    host.set_syminfo_session(session);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.lookups.size() != bars.size()) {
        std::cerr << "NOT COMPARED a date that " << session << " leaves out: expected " << bars.size()
                  << " bars and no error, got " << host.lookups.size() << " bars, '" << host.last_error() << "'\n";
        return false;
    }
    auto lookups = host.lookups.back() - host.lookups[2];
    for (std::size_t i = 2; i + 1 < bars.size(); ++i) lookups -= host.asked[i];  // by the script
    if (!lookups) return true;
    std::cerr << "FAIL a date that " << session << " leaves out: expected no lookup of the run's own behind the second bar"
              << " of the window, got " << lookups << '\n';
    return false;
}

enum Dates { None, Listed, OnFile };

const char* name_of(Dates dates) { return dates == None ? "no dates" : dates == Listed ? "dates listed" : "days on file"; }

// The lookups before the first bar of a chart of days or weeks. No request reads
// the finer bars beside it, but the run finds the chart bar of each.
std::optional<std::uint64_t> count_before(const char* chart_tf, int minutes, Dates dates) {
    const auto finer = bars_of(minutes);
    std::vector<Bar> chart;
    internal::TradingSessions::Values days;
    for (const auto& bar : bars_of(6 * 60)) {  // one a day
        days.emplace_back(bar.timestamp, bar.timestamp + 6 * 60 * minute);
        if (chart_tf[1] == 'D' || (bar.timestamp - monday) % (7 * day_ms) < day_ms) chart.push_back(bar);
    }
    Host host(Change);
    bool ok = dates != Listed || host.list_dates();
    if (dates == OnFile) ok = host.set_symbol_calendar(internal::TradingSessions(std::move(days)));
    ok = host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), std::to_string(minutes)) && ok;
    const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
    if (ok) host.run(chart.data(), static_cast<int>(chart.size()), chart_tf, chart_tf);
    if (ok && host.last_run_status() == 0 && host.last_error().empty() && host.lookups.size() == chart.size())
        return host.lookups.front() - before;
    std::cerr << "NOT COMPARED finer bars of " << chart_tf << ", " << name_of(dates) << ": expected " << chart.size()
              << " bars and no error, got " << host.lookups.size() << " bars, '" << host.last_error() << "'\n";
    return std::nullopt;
}

// A chart of days that asks when these periods open and close, with the lookups that each bar takes for it.
class OnDays final : public source::PineStrategyHost {
public:
    std::vector<std::uint64_t> asked;
    std::string wrong;  // the first answer that isn't the one of a question by itself

    explicit OnDays(std::vector<std::string> periods) : periods_(std::move(periods)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        std::vector<Stamp> said;
        const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
        for (const auto& period : periods_) {
            said.push_back(pine_time(bar.timestamp, period, "", "", "1D", zone, hours));
            said.push_back(pine_time_close(bar.timestamp, period, "", "", "1D", zone, hours));
        }
        asked.push_back(tz_util::ZoneRestoreScope::calendar_lookups_for_test - before);
        for (std::size_t i = 0; i < said.size() && wrong.empty(); ++i) {
            const auto& period = periods_[i / 2];
            const auto want = i % 2 ? pineforge::pine_time_close(bar.timestamp, period, "", "", "1D", zone, hours)
                                    : pineforge::pine_time(bar.timestamp, period, "", "", "1D", zone, hours);
            if (said[i] != want)
                wrong = (i % 2 ? "time_close(\"" : "time(\"") + period + "\") on bar " + std::to_string(asked.size())
                    + ": expected " + std::to_string(want) + ", got " + std::to_string(said[i]);
        }
    }

    const std::vector<std::string> periods_;
};

// Eighteen weeks from Monday to Friday. One Wednesday has no bar, and the list leaves it out.
bool periods_on_a_chart_of_days(bool listed) {
    constexpr int dates = 18 * 7, missing = 37;
    std::vector<Bar> bars;
    std::vector<std::pair<int, int>> places;  // the week and the month of each bar
    internal::TradingSessions::Values days;
    for (int date = 0; date < dates; ++date) {
        if (date % 7 > 4 || date == missing) continue;
        const Stamp opens = monday + date * day_ms + 9 * 60 * minute;
        bars.push_back({100, 100, 100, 100, 1, opens});
        days.emplace_back(opens, opens + 6 * 60 * minute);
        places.emplace_back(date / 7, native_calendar::native_civil_date(monday / day_ms + date).month);
    }
    const std::string name = listed ? "a chart of days, all of them listed" : "a chart of days";
    OnDays few({"W"}), many({"W", "M", "2W", "3M", "12M"});
    for (auto* const host : {&few, &many}) {
        bool ok = !listed || host->set_symbol_calendar(internal::TradingSessions(days));
        if (ok) host->run(bars.data(), static_cast<int>(bars.size()), "1D", "1D");
        ok = ok && host->last_run_status() == 0 && host->last_error().empty() && host->asked.size() == bars.size();
        if (ok && host->wrong.empty()) continue;
        std::cerr << (ok ? "FAIL " : "NOT COMPARED ") << name << ": " << (ok ? host->wrong
            : "expected " + std::to_string(bars.size()) + " bars and no error, got "
                + std::to_string(host->asked.size()) + ", '" + host->last_error() + "'") << '\n';
        return false;
    }
    // A bar that begins none of them asks only for its own date, however many of them the script reads.
    for (std::size_t i = 1; i < bars.size(); ++i) {
        if (places[i] != places[i - 1] || many.asked[i] <= few.asked[i]) continue;
        std::cerr << "FAIL " << name << ": expected no more than the " << few.asked[i] << " lookups of two questions for"
                  << " ten on bar " << i + 1 << ", inside its week and its month, got " << many.asked[i] << '\n';
        return false;
    }
    return true;
}

// The last regular session is Friday, January 12. Looking back from the 22nd
// crosses the closed days one minute at a time, outside the chart's history.
class WeeklyReader final : public source::PineStrategyHost {
public:
    Stamp open = 0, close = 0;
    std::uint64_t lookups = 0;
    int seen = 0;

private:
    void on_source_bar(const Bar& bar) override {
        // Bind the ordinary hours so reading them every minute does not count
        // as a fresh calendar lookup. Searches of the date lists still count.
        internal::CalendarBinding binding;
        const native_calendar::CalendarUse use(binding, syminfo_.session, syminfo_.timezone);
        const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
        open = pine_time_offset(bar.timestamp, 0, "W", "24x7", "UTC", 2, false);
        close = pine_time_offset(bar.timestamp, 0, "W", "24x7", "UTC", 2, true);
        lookups = tz_util::ZoneRestoreScope::calendar_lookups_for_test - before;
        ++seen;
    }
};

bool weeks_back(bool listed) {
    constexpr Stamp first = native_calendar::native_civil_days(2024, 1, 1) * day_ms;
    const Bar bar{100, 100, 100, 100, 1, first + 21 * day_ms + 12 * 60 * minute};
    WeeklyReader host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0930-1600:23456#20240113/#20240129/0930-1600:23456");
    if (listed && (!host.add_session_holiday(20240115) || !host.add_session_holiday(20240117))) {
        std::cerr << "NOT COMPARED weeks back: expected two accepted holidays, got a refusal\n";
        return false;
    }
    host.run(&bar, 1, "1", "1");
    const auto* which = listed ? "with holidays" : "without holidays";
    if (host.seen != 1 || host.last_run_status() || !host.last_error().empty() || !host.lookups) {
        std::cerr << "NOT COMPARED weeks back " << which << ": bars " << host.seen << "/1, status "
                  << host.last_run_status() << "/0, error '" << host.last_error() << "'/empty, lookups "
                  << host.lookups << "/at least one\n";
        return false;
    }
    // The two preceding traded weeks end with January 12 and 5. On a minute
    // chart the 24x7 week of the 5th runs from Monday midnight to the next.
    if (host.open != first || host.close != first + 7 * day_ms) {
        std::cerr << "FAIL weeks back " << which << ": expected " << first << " to " << first + 7 * day_ms
                  << ", got " << host.open << " to " << host.close << '\n';
        return false;
    }
    // Allow several lookups per date for each question, far fewer than one
    // per minute of even a single holiday.
    constexpr std::uint64_t most = 2 * 21 * 10;
    if (host.lookups <= most) return true;
    std::cerr << "FAIL weeks back " << which << ": expected at most " << most
              << " calendar lookups, got " << host.lookups << '\n';
    return false;
}

bool changed_dates() {
    // The only date with hours is Tuesday the 16th, but its hours name only
    // Mondays. The correction for Monday the 15th names only Tuesdays.
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "x#20240116/0930-1600:2#20240117/x";
    symbol.session_holidays = {20240115};
    symbol.session_corrections.emplace_back(20240115, "0900-1200:3");
    const auto hours = native_calendar::parse_session(symbol.session, symbol.timezone, native_calendar::as_written);
    if (!hours) {
        std::cerr << "NOT COMPARED closed calendar: expected readable hours, got '" << symbol.session << "'\n";
        return false;
    }
    internal::EarlyOpenings owner;
    owner.hours = &*hours;
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol, &owner);
    constexpr Stamp jan15 = native_calendar::native_civil_days(2024, 1, 15) * day_ms;
    const auto check = [&](Stamp want_open, Stamp want_close) {
        const tz_util::ZoneRestoreScope call;
        const auto at = jan15 + 10 * 60 * minute;
        const auto open = timeframe_time(at, "D", "", "", "1", symbol.timezone, symbol.session);
        const auto close = timeframe_time_close(at, "D", "", "", "1", symbol.timezone, symbol.session);
        if (open == want_open && close == want_close) return true;
        std::cerr << "FAIL changed dates: expected " << want_open << " to " << want_close
                  << ", got " << open << " to " << close << '\n';
        return false;
    };
    // No trading day at all. In the next call the same list, in the same
    // place, gives Monday its own hours, which take priority over a holiday.
    if (!check(na<Stamp>(), na<Stamp>())) return false;
    symbol.session_corrections.front().second = "0900-1200:2";
    return check(jan15 + 9 * 60 * minute, jan15 + 12 * 60 * minute);
}

// On a date with hours of its own every bar asks for its day. The lists are searched where the answer can change, and
// not for each bar: those of a minute need no more lookups than those of five. So it is on a day off that trades up to
// noon (`own` is empty), also beside the exchange's daily bars, by which its answer goes as well: the one of the next
// date opens with it. The bars behind the date are the next one's, also in its evening, and nothing is listed for them.
// The times are minutes from the midnight of the date.
bool told_date(const std::string& usual, const std::string& own, bool on_file, int opens, int closes, int opens_next) {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = usual;
    if (own.empty()) symbol.session_holidays = {20300306};
    else symbol.session_corrections.emplace_back(20300306, own);
    const auto hours = native_calendar::parse_session(symbol.session, symbol.timezone);
    NativeDayPartition days;
    std::vector<Stamp> stamps;
    for (const int date : {0, 1, 2, 4}) stamps.push_back(monday + (date * 1440 + opens) * minute);
    if (!hours || (on_file && !build_native_day_partition(days, symbol.timezone, usual, stamps, nullptr, 0))) {
        std::cerr << "NOT COMPARED a told date: expected readable hours and four days on file, got '" << usual << "'\n";
        return false;
    }
    int listed = 0;
    const auto lookups = [&](int step) {
        const tz_util::ZoneRestoreScope call;
        internal::EarlyOpenings owner;
        owner.hours = &*hours;
        const internal::TradingCalendarScope dates(on_file ? &days : nullptr, nullptr, &symbol, &owner);
        const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
        const auto ask = [&](int from, int until) {
            for (Stamp at = from; at < until; at += step)
                listed += internal::TradingCalendarScope::corrected_day(monday + 2 * day_ms + at * minute,
                                                                        symbol.timezone, symbol.session).has_value();
        };
        ask(opens, closes);
        ask(opens_next, 1440 + closes);
        return tz_util::ZoneRestoreScope::calendar_lookups_for_test - before;
    };
    const auto five = lookups(5), one = lookups(1);
    const int want = (closes - opens) / 5 + closes - opens;  // each bar of the date, and no other one
    const bool same = listed == want && five && one <= five;
    if (!same)
        std::cerr << "FAIL a day " << (own.empty() ? "off" : "of " + own) << " beside " << usual
                  << (on_file ? " and daily bars" : "") << ": expected " << want
                  << " listed bars and no more lookups with bars of a minute than with bars of five, got " << listed
                  << ", " << one << " and " << five << '\n';
    return same;
}
}  // namespace

int main() {
    // A bar can ask nine questions of its day: one lookup for each of them at most.
    constexpr std::uint64_t most = 9;
    bool ok = true;
    ok &= weeks_back(false);
    ok &= weeks_back(true);
    ok &= changed_dates();
    ok &= told_date("1800-1700", "1800-1300", false, -360, 1020, 1080);
    ok &= told_date("0930-1600", "0930-1300", false, 570, 960, 2010);
    for (const bool on_file : {false, true}) ok &= told_date("1800-1700", "", on_file, -360, 720, 1080);
    for (const auto shape : {LongerChange, Openings, Closes})
        ok = over_midnight(shape, "1900-0745,0830-1320:23456", {{-300, 465}, {510, 800}}, most) && ok;
    for (const bool lists : {false, true})
        ok = over_midnight(Average, "1700-1700", {{-420, 1020}}, most, lists) && ok;
    for (const bool of_request : {false, true})
        for (const bool all_days : {false, true}) ok = prints_beside_listed_dates(all_days, of_request) && ok;
    for (const auto shape : {Change, FinerInput, FinerFeed, OwnLength, LongerChange, Openings, Closes, Average}) {
        const auto plain = count(shape, false), listed = count(shape, true);
        if (plain && listed && *plain <= most && *listed <= *plain) continue;
        ok = false;
        if (!plain || !listed) continue;
        std::cerr << "FAIL " << name_of(shape) << ": expected at most " << most
                  << " lookups for the bars of a day and no more with listed dates, got " << *plain << " and "
                  << *listed << '\n';
    }
    // Its bar is asked for its own end at every other chart bar. The print isn't, but beside listed dates.
    if (const auto odd = count(OddLength, false); !odd || *odd > bars_a_day) {
        ok = false;
        if (odd)
            std::cerr << "FAIL " << name_of(OddLength) << ": expected at most " << bars_a_day
                      << " lookups for the bars of a day, got " << *odd << '\n';
    }
    for (const bool lists : {false, true}) ok = each_date_once(lists) && ok;
    for (const auto shape : {LongerChange, Openings, Average}) ok = two_bars_a_day(shape) && ok;
    // A Saturday, and the night from Sunday to Monday.
    constexpr Stamp saturday = monday + 5 * day_ms, sunday = saturday + day_ms;
    ok &= left_out_window("0900-1500:23456", saturday + 540 * minute, saturday + 900 * minute);
    ok &= left_out_window("1900-0745,0830-1320:23456", sunday + 1140 * minute, sunday + 1905 * minute);
    for (const char* chart : {"1D", "1W"}) {
        for (const auto dates : {None, Listed, OnFile}) {
            const auto few = count_before(chart, 30, dates), many = count_before(chart, 1, dates);
            if (few && many && *many <= *few) continue;
            ok = false;
            if (!few || !many) continue;
            std::cerr << "FAIL finer bars of " << chart << ", " << name_of(dates) << ": expected no more than the "
                      << *few << " lookups of bars of half an hour for bars of a minute, got " << *many << '\n';
        }
    }
    for (const bool listed : {false, true}) ok = periods_on_a_chart_of_days(listed) && ok;
    return ok ? 0 : 1;
}

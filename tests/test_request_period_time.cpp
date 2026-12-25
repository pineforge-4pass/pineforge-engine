// A requested bar can open before the first chart bar that contributes to it.
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time hour = 3'600'000, day = 24 * hour;
const Time missing = na<Time>();

enum Site { Off, On, ChosenOff, ChosenOn, Sites };
using Values = std::array<Time, Sites>;
using Prices = std::array<double, Sites>;

struct Reading {
    Time at, clock;
    Values shown;
    Prices prices;
};

class Requests final : public source::PineStrategyHost {
public:
    explicit Requests(const std::string& tf) : tf_(tf) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(Off, tf_, input_tf_, false, false);
        register_security_eval(On, tf_, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete && id != On) return;
        shown_.at(static_cast<std::size_t>(id)) = bar.timestamp;
        prices_.at(static_cast<std::size_t>(id)) = bar.close;
    }
    void clear_security(int id) override { shown_.at(static_cast<std::size_t>(id)) = missing; }
    void on_source_bar(const Bar& bar) override {
        // Ask for the same period through a timeframe chosen at run time.
        for (const auto site : {ChosenOff, ChosenOn}) {
            auto& cursor = cursors_[static_cast<std::size_t>(site - ChosenOff)];
            if (!cursor)
                cursor.emplace(make_runtime_security_cursor(tf_, site == ChosenOn, false, false, false));
            const auto take = [&](const Bar& input, std::size_t place) {
                const auto index = static_cast<std::uint64_t>(place);
                cursor->feed({input, index, index + 1}, [&](const Bar& requested, bool complete) {
                    if (!complete && site != ChosenOn) return;
                    shown_[site] = requested.timestamp;
                    prices_[site] = requested.close;
                }, [] {});
            };
            const auto place = reads.size();
            if (joined.empty()) take(bar, place);
            else for (auto i = place ? ends[place - 1] : 0; i < ends[place]; ++i) take(joined[i], i);
        }
        const auto open = pine_time(bar.timestamp, tf_, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
        reads.push_back({bar.timestamp, open, shown_, prices_});
    }
    std::vector<Reading> reads;
    std::vector<Bar> joined;        // the bars that the run joins the chart from, if it does
    std::vector<std::size_t> ends;  // by chart bar, where its own of them end

private:
    std::string tf_;
    Values shown_{missing, missing, missing, missing};
    Prices prices_{};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, 2> cursors_;
};

struct Expected {
    Time at, clock, off, on;
};

struct Market {
    const char *zone, *session, *type;
};

// Over history, or live behind the first `known` bars. With a `feed` the run has the exchange's own bars of
// that timeframe, the requested one or the chart's days. Each has the number of its requested period as
// its price, counted from 1 on.
bool check(const std::string& name, const Market& market, const std::string& chart, const std::string& tf,
           const std::vector<int>& holidays, const std::vector<Expected>& rows, std::size_t known = 0,
           const std::string& feed = "") {
    const auto label = name + ", " + tf + " on " + chart + (known ? ", live" : "");
    std::vector<Bar> bars, own;
    std::vector<Time> periods;  // where they open
    for (const auto& row : rows) {
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, row.at});
        const bool opens = periods.empty() || periods.back() != row.on;
        if (opens) periods.push_back(row.on);
        const auto number = static_cast<double>(periods.size());
        if (feed != tf || opens) own.push_back({number, number, number, number, 1, feed == tf ? row.on : row.at});
    }
    Requests host(tf);
    host.set_syminfo_timezone(market.zone);
    host.set_syminfo_session(market.session);
    host.set_syminfo_type(market.type);
    for (const auto date : holidays) {
        if (!host.add_session_holiday(date)) {
            std::cerr << "NOT COMPARED " << label << ": expected day off " << date
                      << " accepted, got '" << host.last_error() << "'\n";
            return false;
        }
    }
    bool taken = feed.empty() || host.set_native_security_feed(feed, own.data(), static_cast<int>(own.size()));
    if (known) {
        taken = taken && host.stream_begin(bars.data(), static_cast<int>(known), chart, chart);
        for (auto i = known; taken && i < bars.size(); ++i) taken = host.stream_push_bar(bars[i]);
        taken = taken && host.stream_end(false);
    } else if (taken) {
        host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    }
    if (!taken || host.last_run_status() || !host.last_error().empty() || host.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << label << ": expected " << rows.size()
                  << " bars, status 0 and no error, got " << host.reads.size() << ", status "
                  << host.last_run_status() << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (host.reads[i].at == rows[i].at) continue;
        std::cerr << "NOT COMPARED " << label << ": expected bar " << i << " at "
                  << rows[i].at << ", got " << host.reads[i].at << '\n';
        return false;
    }
    constexpr const char* names[] = {"lookahead off", "lookahead on",
                                     "chosen, lookahead off", "chosen, lookahead on"};
    bool ok = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& want = rows[i];
        const auto& got = host.reads[i];
        if (got.clock != want.clock) {
            std::cerr << "FAIL " << label << " at " << got.at << ": expected time(" << tf
                      << ") " << want.clock << ", got " << got.clock << '\n';
            ok = false;
            break;
        }
    }
    for (const auto site : {Off, On, ChosenOff, ChosenOn}) {
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& want = rows[i];
            const auto& got = host.reads[i];
            const auto stamp = site == Off || site == ChosenOff ? want.off : want.on;
            if (got.shown[site] == stamp) continue;
            std::cerr << "FAIL " << label << ", " << names[site] << " at " << got.at
                      << ": expected " << stamp << ", got " << got.shown[site] << '\n';
            ok = false;
            break;
        }
        // A request chosen during the run puts its weeks and months together from the chart's days.
        if (feed.empty() || (feed != tf && site >= ChosenOff)) continue;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto stamp = site == Off || site == ChosenOff ? rows[i].off : rows[i].on;
            if (stamp == missing) continue;
            double number = 1;
            for (const auto open : periods) number += open < stamp;
            const auto got = host.reads[i].prices[site];
            if (got == number) continue;
            std::cerr << "FAIL " << label << ", " << names[site] << " at " << rows[i].at
                      << ": expected the prices of period " << number << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// Monday 1 January opens both a week and a month. At 17:00 in New York the
// session of the next day starts, so the two possible labels are 22:00 UTC
// on 31 December and on 1 January. The chart has no bars for Monday.
bool overnight(const std::string& chart, const std::string& tf) {
    constexpr auto jan = native_calendar::native_civil_days(2024, 1, 1);
    const auto first = tf == "W" ? jan - 7 : jan - 31;  // 25 or 1 December
    const auto next = tf == "W" ? jan + 7 : jan + 31;   // 8 January or 1 February
    const auto open = [](Time date) { return date * day - 2 * hour; };
    const auto width = chart == "D" ? day : hour;
    const auto run = [&](const char* name, const std::vector<int>& holidays, Time clock, Time stamp) {
        std::vector<Expected> rows;
        // Begin with a whole December period. Its value stays visible until
        // the last bar on Friday 5 January or Wednesday 31 January.
        Time held = missing;
        for (auto date = first; date <= next; ++date) {
            if (date == jan || (date + 3) % 7 >= 5) continue;
            for (auto at = open(date); at < open(date + 1); at += width) {
                const bool last = at + width == open(date + 1);
                if (last && date == jan - 3) held = open(first);  // Friday 29 December
                if (last && date == (tf == "W" ? jan + 4 : jan + 30)) held = stamp;
                const auto now = date < jan ? open(first) : date == next ? open(next) : clock;
                const auto shown = date < jan || date == next ? now : stamp;
                rows.push_back({at, now, held, shown});
            }
        }
        return check(name, {"America/New_York", "1700-1700", "cfd"}, chart, tf, holidays, rows);
    };
    bool ok = run("another date off", {20240704}, open(jan), open(jan));
    ok &= run("Monday off", {20240101}, open(jan + 1), open(jan + 1));
    // Without a list the hours alone name Monday, but the first bar dates the request.
    ok &= run("no list", {}, open(jan), open(jan + 1));
    return ok;
}

// 09:30 in New York was 13:30 UTC until the clocks changed on 6 November.
// November and December both started inside the last week of the previous month.
bool weekly() {
    const auto at = [](int month, int date) {
        const int utc_hour = month == 10 || (month == 11 && date < 6) ? 13 : 14;
        return native_calendar::native_civil_days(2022, month, date) * day + utc_hour * hour + hour / 2;
    };
    const auto oct = at(10, 3), nov = at(11, 1), dec = at(12, 1);
    const std::vector<int> holidays{20221124, 20221226};
    const std::vector<Expected> months{
        // Chart open, time("M"), last closed month, month with lookahead.
        {at(10, 3),  oct, missing, oct},
        {at(10, 10), oct, missing, oct},
        {at(10, 17), oct, missing, oct},
        {at(10, 24), oct, missing, oct},
        {at(10, 31), oct, oct,     oct},
        {at(11, 7),  nov, oct,     nov},
        {at(11, 14), nov, oct,     nov},
        {at(11, 21), nov, oct,     nov},
        {at(11, 28), nov, nov,     nov},
        {at(12, 5),  dec, nov,     dec},
        {at(12, 12), dec, nov,     dec},
        {at(12, 19), dec, nov,     dec},
        {at(12, 27), dec, dec,     dec},
    };
    // Monday 26 December was off, so the last week opens on Tuesday.
    std::vector<Expected> weeks;
    for (const auto& row : months) weeks.push_back({row.at, row.at, row.at, row.at});
    const Market stock{"America/New_York", "0930-1600", "stock"};
    bool ok = check("month across weeks", stock, "W", "M", holidays, months);
    ok &= check("week on its own chart", stock, "W", "W", holidays, weeks);
    return ok;
}

struct Hours {
    Market market;
    Time opens;  // from midnight UTC of the date on which a trading day opens
    int before;  // that is its own date, the date before it, or the last weekday before it
};

// Bars of weeks from Monday 1 July 2024 up to November, or of two days. A month can begin inside either of
// them, and a week inside one of two days. It opens with its first session all the same. That is recorded on
// TradingView for a month on a chart of weeks, by day, round the clock and with evenings, and for time() on
// a chart of two days, by day and round the clock. A bar belongs to the period in which it opens. One of two
// days takes the next date that trades, over a weekend or the day `off`: that of Friday 27 September holds
// the last day of its month, too, and without lookahead the month is over with it.
bool inside_a_bar(const Hours& hours, const std::string& chart, const std::string& tf, bool listed, bool live,
                  Time off = 0) {
    const auto trades = [&](Time date) {
        return std::string(hours.market.session) == "24x7" || ((date + 3) % 7 < 5 && date != off);
    };
    const auto open = [&](Time date) {
        date -= hours.before != 0;
        while (hours.before == 2 && !trades(date)) --date;
        return date * day + hours.opens;
    };
    const auto period = [&](Time date) -> Time {
        if (tf == "W") return (date + 3) / 7;
        const auto civil = native_calendar::native_civil_date(date);
        const Time month = civil.year * 12 + civil.month - 1;
        return tf == "M" ? month : month / 3;
    };
    constexpr Time start = native_calendar::native_civil_days(2024, 7, 1);
    // Hours that never close and name no weekdays have a weekend trade as well. There these bars of two
    // days end ahead of the first month that is over behind one.
    const bool every_date = std::string(hours.market.session) == "1700-1700";
    const Time end = chart == "W" || !every_date ? native_calendar::native_civil_days(2024, 11, 14)
                                                 : native_calendar::native_civil_days(2024, 9, 12);
    std::vector<Time> dates;  // on which the bars open
    Time traded = 0;
    for (auto date = start; date < end; ++date)
        if (chart == "W" ? (date - start) % 7 == 0 : trades(date) && traded++ % 2 == 0) dates.push_back(date);
    std::vector<Expected> rows;
    Time held = missing;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        auto first = dates[i];
        while (period(first - 1) == period(dates[i])) --first;
        while (!trades(first)) ++first;
        if (i + 1 < dates.size() && period(dates[i + 1]) != period(dates[i])) held = open(first);
        rows.push_back({open(dates[i]), open(first), held, open(first)});
    }
    // The day off that the run lists is that one, or else it lies behind these bars.
    const auto name = std::string("begun inside a bar, ") + hours.market.session + (off ? ", 4 July off" : "")
        + (listed ? ", a list" : "");
    return check(name, hours.market, chart, tf,
                 listed ? std::vector<int>{off ? 20240704 : 20241128} : std::vector<int>{}, rows, live ? 3 : 0);
}

// A chart of two days that the run joins from daily bars, from 1 to 29 July 2024. Nobody tells that a Monday
// was off, but these bars show it, and the requested week opens with its first one. That is the Tuesday,
// whether it begins a chart bar, as behind the 15th, or lies inside one, as behind the 8th.
bool joined_from_days(int off) {
    constexpr Time july = native_calendar::native_civil_days(2024, 7, 1);
    const auto open = [](Time date) { return date * day + 9 * hour + hour / 2; };
    const auto week = [](Time date) { return (date + 3) / 7; };
    Requests host("W");
    std::vector<Time> days;
    for (Time date = july; date < july + 29; ++date) {
        if ((date + 3) % 7 >= 5 || date == july + off - 1) continue;
        const double price = 100 + static_cast<double>(days.size());
        host.joined.push_back({price, price, price, price, 1, open(date)});
        days.push_back(date);
    }
    std::vector<Values> want;
    Time held = missing;
    for (std::size_t i = 0; i < days.size(); i += 2) {
        auto first = i;
        while (first && week(days[first - 1]) == week(days[i])) --first;
        host.ends.push_back(i + 2);
        // Without lookahead the last week that is over with this chart bar.
        if (week(days[std::min(i + 2, days.size() - 1)]) != week(days[i])) held = open(days[first]);
        want.push_back({held, open(days[first]), held, open(days[first])});
    }
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0930-1600");
    host.set_syminfo_type("stock");
    host.run(host.joined.data(), static_cast<int>(host.joined.size()), "D", "2D");
    const auto label = "W on 2D joined from D, Monday " + std::to_string(off) + " July off";
    if (host.last_run_status() || !host.last_error().empty() || host.reads.size() != want.size()) {
        std::cerr << "NOT COMPARED " << label << ": expected " << want.size() << " bars and no error, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < want.size(); ++i)
        for (const auto site : {Off, On, ChosenOff, ChosenOn}) {
            const auto got = host.reads[i].shown[site];
            if (got == want[i][site]) continue;
            std::cerr << "FAIL " << label << ", request " << site << " on chart bar " << i << ": expected "
                      << want[i][site] << ", got " << got << '\n';
            ok = false;
        }
    return ok;
}

// A run that lists days off goes by its list, for several months too. Nothing trades on Monday 1 July, but
// the list doesn't name it, so the period opens there. Recorded on TradingView on a chart of days: a quarter
// opens on 1 January 1973, a day off that lies before the days which TradingView lists.
bool unknown_to_the_list(const std::string& tf) {
    constexpr auto july = native_calendar::native_civil_days(2024, 7, 1);
    const auto open = [](Time date) { return date * day + 9 * hour + hour / 2; };
    const auto weekend = [](Time date) { return (date + 3) % 7 >= 5; };
    const auto period = [&](Time date) {
        const auto civil = native_calendar::native_civil_date(date);
        return (civil.year * 12 + civil.month - 1) / (tf == "2M" ? 2 : 3);
    };
    const auto opening = [&](Time date) {  // of its period, whether that date has a bar or not
        while (period(date - 1) == period(date)) --date;
        while (weekend(date)) ++date;
        return open(date);
    };
    // From the first date of the period before July's up to the first one of the period behind it.
    auto date = july - 1;
    while (period(date - 1) == period(date)) --date;
    std::vector<Time> dates;
    for (; dates.empty() || period(dates.back()) <= period(july); ++date)
        if (!weekend(date) && date != july) dates.push_back(date);
    std::vector<Expected> rows;
    Time held = missing;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const auto stamp = opening(dates[i]);
        if (i + 1 < dates.size() && period(dates[i + 1]) != period(dates[i])) held = stamp;
        rows.push_back({open(dates[i]), stamp, held, stamp});
    }
    return check("a day off that the list doesn't name", {"UTC", "0930-1600", "stock"}, "D", tf, {20241128}, rows);
}

struct Way {
    bool listed = true;         // the run lists the days off
    bool live = false;
    std::string feed{};         // the timeframe of the exchange's own bars, empty without any
};

// Hours with a night and a day, on a clock eight hours ahead of UTC: a trading day opens at 15:00 on
// the weekday before and closes at 13:45. Monday 1 July opens a week, a pair of weeks, a month and a
// pair of months, but it, the 2nd and the 3rd are off. Recorded on TradingView: a requested week opens
// with the first session that trades. Here that is Thursday's, at 15:00 on Wednesday, or on the Friday
// before if that evening trades, which then counts for Thursday.
bool behind_days_off(const std::string& chart, const std::string& tf, bool friday, const Way& way) {
    constexpr auto july = native_calendar::native_civil_days(2024, 7, 1);
    const auto at = [](Time date, int hours, int minutes) {
        return date * day + (hours - 8) * hour + minutes * (hour / 60);
    };
    const auto off = [](Time date) { return date >= july && date < july + 3; };
    const auto weekend = [](Time date) { return (date + 3) % 7 >= 5; };
    const auto open = [&](Time date) {
        do --date;
        while (weekend(date) || (friday && off(date)));
        return at(date, 15, 0);
    };
    const auto period = [&](Time date) {
        const auto civil = native_calendar::native_civil_date(date);
        const Time month = civil.year * 12 + civil.month - 1;
        return tf == "W" ? (date + 3) / 7 : tf == "2W" ? (date + 3) / 14 : tf == "M" ? month : month / 2;
    };
    const auto opening = [&](Time date) {  // of its period
        auto first = date;
        for (auto before = date - 1; period(before) == period(date); --before)
            if (!weekend(before) && !off(before)) first = before;
        return open(first);
    };

    // The first date of each chart bar, from the period before July up to the first one behind.
    auto date = july - 1;
    while (period(date - 1) == period(date)) --date;
    std::vector<Time> dates;
    for (; dates.empty() || period(dates.back()) <= period(july); ++date) {
        const bool same_week = !dates.empty() && (date + 3) / 7 == (dates.back() + 3) / 7;
        if (!weekend(date) && !off(date) && !(chart == "W" && same_week)) dates.push_back(date);
    }
    std::vector<Expected> rows;
    Time held = missing;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const auto stamp = opening(dates[i]);
        // On a chart of days or weeks without a list the hours alone name Monday, but the first bar dates
        // the request, and the exchange's own bars do.
        const bool monday = !way.listed && chart != "60" && period(dates[i]) == period(july);
        const auto clock = monday ? at(july - 3, 15, 0) : stamp;
        std::vector<Time> bars{open(dates[i])};
        const bool next = i + 1 < dates.size();
        if (chart == "60" && next) {
            for (int n = 1; n < 14; ++n) bars.push_back(bars.front() + n * hour);
            for (int n = 8; n < 13; ++n) bars.push_back(at(dates[i], n, 45));
        }
        for (const auto bar : bars) {
            if (next && period(dates[i + 1]) != period(dates[i]) && bar == bars.back()) held = stamp;
            rows.push_back({bar, clock, held, stamp});
        }
    }
    const auto name = std::string("three days off") + (friday ? " behind an evening that trades" : "")
        + (way.listed ? "" : " that nobody lists") + (way.feed.empty() ? "" : ", the exchange's " + way.feed);
    return check(name, {"Etc/GMT-8", "1500-0500,0845-1345", "futures"}, chart, tf,
                 way.listed ? std::vector<int>{20240701, 20240702, 20240703} : std::vector<int>{}, rows,
                 !way.live ? 0 : chart == "60" ? 57 : 3, way.feed);
}

// The same clock and daily bars that are stamped with their dates alone, at midnight of the exchange or of
// UTC. Monday 1 July opens a week and a month, and nobody tells that it was off. The stamp of Tuesday's bar
// doesn't show on which evening that one opened. By the hours it is the one right before its date, though
// nobody trades then, and so the week and the month open on Monday at 15:00, without lookahead, too. Recorded
// on TradingView for a requested week and month behind days off, on charts of days and of weeks.
// expectation corrected: 15:00 on Friday -> 15:00 on Monday, because of that recording.
bool stamped_with_dates(const std::string& session, const std::string& tf, bool utc) {
    constexpr Time july = native_calendar::native_civil_days(2024, 7, 1);
    const auto weekend = [](Time date) { return (date + 3) % 7 >= 5; };
    const auto period = [&](Time date) -> Time {
        return tf == "W" ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
    };
    // 15:00 on the weekday before the first date of the period that has a bar.
    const auto opening = [&](Time date) {
        while (period(date - 1) == period(date)) --date;
        while (weekend(date) || date == july) ++date;
        do --date;
        while (weekend(date));
        return date * day + 7 * hour;
    };
    // From the first date of the period before July's up to the first one of the period behind it.
    Time date = july - 1;
    while (period(date - 1) == period(date)) --date;
    std::vector<Time> dates;
    for (; dates.empty() || period(dates.back()) <= period(july); ++date)
        if (!weekend(date) && date != july) dates.push_back(date);
    std::vector<Bar> bars;
    std::vector<Time> want;  // the last period that is over with each bar
    Time held = missing;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const double price = 100 + static_cast<double>(i);
        bars.push_back({price, price, price, price, 1, dates[i] * day - (utc ? 0 : 8 * hour)});
        if (i + 1 < dates.size() && period(dates[i + 1]) != period(dates[i])) held = opening(dates[i]);
        want.push_back(held);
    }
    Requests host(tf);
    host.set_syminfo_timezone("Etc/GMT-8");
    host.set_syminfo_session(session);
    host.set_syminfo_type("futures");
    host.run(bars.data(), static_cast<int>(bars.size()), "D", "D");
    const auto label = tf + " on daily bars stamped at midnight" + (utc ? " of UTC, " : ", ") + session;
    if (host.last_run_status() || !host.last_error().empty() || host.reads.size() != want.size()) {
        std::cerr << "NOT COMPARED " << label << ": expected " << want.size() << " bars and no error, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const auto site : {Off, ChosenOff})
        for (std::size_t i = 0; i < want.size(); ++i) {
            const auto got = host.reads[i].shown[site];
            if (got == want[i]) continue;
            std::cerr << "FAIL " << label << ", request " << site << " on bar " << i << ": expected "
                      << want[i] << ", got " << got << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = weekly();
    for (const char* chart : {"60", "D"})
        for (const char* tf : {"W", "M"}) ok &= overnight(chart, tf);
    const Hours longer_bars[]{{{"UTC", "0930-1600", "stock"}, 9 * hour + hour / 2, 0},
                              {{"UTC", "1700-1700", "futures"}, 17 * hour, 1},
                              {{"UTC", "1700-1700:23456", "futures"}, 17 * hour, 1},
                              {{"UTC", "24x7", "crypto"}, 0, 0},
                              {{"Etc/GMT-8", "1500-0500,0845-1345", "futures"}, 7 * hour, 2}};
    for (const auto& hours : longer_bars)
        for (const bool has_list : {false, true}) {
            for (const char* tf : {"M", "3M"})
                for (const bool streams : {false, true}) ok &= inside_a_bar(hours, "W", tf, has_list, streams);
            // A live run is fed with daily bars there.
            for (const char* tf : {"W", "M"}) ok &= inside_a_bar(hours, "2D", tf, has_list, false);
        }
    // The bar of Wednesday 3 July holds Friday as well, and the week is over with it.
    for (const bool has_list : {false, true})
        for (const char* tf : {"W", "M"})
            ok &= inside_a_bar(longer_bars[0], "2D", tf, has_list, false, native_calendar::native_civil_days(2024, 7, 4));
    for (const int off : {8, 15}) ok &= joined_from_days(off);
    for (const char* tf : {"2M", "3M"}) ok &= unknown_to_the_list(tf);
    const Way listed{}, unlisted{false}, live{true, true};
    for (const bool friday : {false, true}) {
        for (const char* chart : {"60", "D"})
            for (const char* tf : {"W", "2W", "M", "2M"})
                for (const auto& way : {listed, unlisted, live}) ok &= behind_days_off(chart, tf, friday, way);
        for (const char* tf : {"M", "2M"})
            for (const auto& way : {listed, unlisted, live}) ok &= behind_days_off("W", tf, friday, way);
        // Beside the exchange's own bars a week or a month has their prices, too.
        for (const bool told : {false, true}) {
            for (const std::string tf : {"W", "M"})
                for (const std::string feed : {tf, std::string("D")})
                    ok &= behind_days_off("D", tf, friday, {told, false, feed});
            ok &= behind_days_off("W", "M", friday, {told, false, "M"});
        }
    }
    for (const char* session : {"1500-0500,0845-1345", "1500-0500,0845-1345:23456"})
        for (const char* tf : {"W", "M"})
            for (const bool utc : {false, true}) ok &= stamped_with_dates(session, tf, utc);
    return ok ? 0 : 1;
}

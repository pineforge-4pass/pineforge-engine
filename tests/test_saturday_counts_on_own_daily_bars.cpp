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

// A chart of the exchange's own daily bars can hold one for a Saturday that trades to make up for a day off.
// The hours leave that date out. With a night ahead of the day, as in 1500-0500,0845-1345, they give its bar
// to Monday, and so does TradingView: recorded there around eight such weekends, the Saturday has Monday's date,
// and the new week and the new month open with it (test_saturday_behind_a_night.cpp). Nobody tells the run of the
// date, but the next bar does: it opens before Monday is over. The chart keeps the two bars. Each of them closes on
// its own date, and Monday opens with the evening behind the Saturday. "But the date is still Monday's:
// `time_tradingday`, `2D`, the week and the month count the Saturday's bar with Monday" (docs/pages/mtf.md). That
// goes for time(), time_close() and timeframe.change(), and for the price of a requested week, month and pair, with
// lookahead and without, also where the script makes the request during the run.
// The Monday behind it can be off, and the next bar is Tuesday's. "If Monday is off, a stamp at midnight tells it by
// its date, and the Saturday counts as if the run had listed it" (the same page). A run that is told of the date
// counts it for itself in any case. So it does beside hours without a night, where such a Saturday ends its own week
// and month (test_saturday_ends_its_week.cpp), and beside a chart of shorter rows the exchange's file still makes a
// date that has a bar in it a day of its own (test_saturday_beside_the_exchange_days.cpp).
//
// expectation corrected: the Saturday's own week, month, pair and date -> Monday's, because those eight weekends say
// so, and the bar that a file has for the date changes nothing about whose it is.
//
// Several days are counted from the first trading date of the year. The bars end the days here, so a weekday
// without one doesn't count among them. Such a Saturday tells nothing of the other dates, and that stays so.
// What the run lists itself for the date comes first: its own hours, or that it is a day off. The hours decide
// where the file ends with the Saturday, since nothing tells of the date there. A live run knows the ones of
// its warmup. The dates and the prices are made up: a bar trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // 0 is a Monday
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }

// The 1st of July is a Monday. The first Saturday lies inside its month, the second one ends August. The bars
// before the first date read only lead up to it.
constexpr Stamp first_date = on(7, 1), first_read = on(7, 8), last_date = on(9, 13);
constexpr Stamp saturdays[]{on(7, 13), on(8, 31)};
constexpr Stamp a_wednesday = on(7, 24), monday_behind = on(7, 15);

struct Market {
    const char* hours;
    const char* named;      // the days that they name, or none
    const char* short_day;  // the hours of a day that ends early
    int evening, closes, short_closes;  // in minutes from midnight
};
constexpr Market markets[]{
    {"1500-0500,0845-1345", "", "1500-0500,0845-1200", 900, 825, 720},
    {"1500-0500,0845-1345", ":23456", "1500-0500,0845-1200", 900, 825, 720},
    {"1700-0100,0900-1500", "", "1700-0100,0900-1300", 1020, 900, 780},
    {"1700-0100,0900-1500", ":23456", "1700-0100,0900-1300", 1020, 900, 780},
};
// Its two parts count their bars from one opening. The days are the same.
constexpr Market joined_market{"1500-0500U0845-1345", ":23456", "1500-0500U0845-1200", 900, 825, 720};

enum class Stamped { at_the_opening, at_midnight, at_midnight_utc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};

enum class Told { nothing, the_usual_hours, a_short_day, a_day_off };
constexpr const char* told_names[]{"nobody tells", "told of the date", "told of a short day", "told of a day off"};

struct Scene {
    const char* name;
    Told told = Told::nothing;
    Stamp until = last_date;       // the last date with a bar
    Stamp without = 0;             // a weekday that has none, or 0
    std::size_t live_from = 0;     // the number of the first live bar, or 0
    bool two_requests = false;     // a week and a month alone, without lookahead
};

enum Unit { day, week, month, pair };
constexpr const char* units[]{"D", "W", "M", "2D"};

struct Period {
    Stamp first, last;  // trading dates
};

// The dates of the bars, and what they and the hours say of every other date.
struct Calendar {
    const Market& market;
    std::vector<Stamp> dates;
    int saturday_closes;
    bool told = false;  // the run lists hours for each Saturday

    bool has_bar(Stamp date) const { return std::binary_search(dates.begin(), dates.end(), date); }
    bool trades(Stamp date) const { return weekday(date) < 5 || has_bar(date); }
    // A Saturday that nobody tells counts for Monday, if that one has a bar.
    bool goes_on(Stamp date) const { return !told && weekday(date) == 5 && has_bar(date) && has_bar(date + 2); }
    // Among several days.
    bool counts(Stamp date) const {
        return date < dates.front() || date > dates.back() ? weekday(date) < 5 : has_bar(date) && !goes_on(date);
    }
    // A day opens on the evening of the trading date before it.
    Stamp opening(Stamp date) const {
        do --date;
        while (!trades(date));
        return local(date, market.evening);
    }
    Stamp closing(Stamp date) const { return local(date, weekday(date) == 5 ? saturday_closes : market.closes); }

    Period period(Unit unit, Stamp date) const {
        if (unit == day) return {date, date};
        if (goes_on(date)) date += 2;
        Period held{};
        if (unit == pair) {
            int before = 0;
            for (Stamp one = on(1, 1); one < date; ++one) before += counts(one);
            const auto beside = [&](int step) {
                Stamp other = date;
                do other += step;
                while (!counts(other));
                return other;
            };
            held = before % 2 ? Period{beside(-1), date} : Period{date, beside(1)};
        } else {
            const auto civil = native_calendar::native_civil_date(date);
            held = unit == week ? Period{date - weekday(date), date - weekday(date) + 6}
                                : Period{on(civil.month, 1), on(civil.month + 1, 1) - 1};
            while (!trades(held.first)) ++held.first;
            while (!trades(held.last) || goes_on(held.last)) --held.last;
        }
        // Where Monday begins it, the Saturday's bar is its first one.
        if (goes_on(held.first - 2)) held.first -= 2;
        return held;
    }
    bool shares(Unit unit, std::size_t a, std::size_t b) const {
        return period(unit, dates[a]).first == period(unit, dates[b]).first;
    }
    // Whether a period is over with the bar of this number.
    bool ends(Unit unit, std::size_t bar) const {
        return period(unit, dates[bar]).last == dates[bar] || (bar + 1 < dates.size() && !shares(unit, bar, bar + 1));
    }
};

// What a script reads on a bar, in this order.
struct Column {
    std::string name;
    bool time;       // printed as a time
    bool by_dates;   // compared for every stamp; a requested bar's own time only where the bars open at theirs
    bool clock;      // read without a request
    bool history;    // read in runs over history alone
    bool told;       // read in a run that was told, too
};
std::vector<Column> columns() {
    std::vector<Column> all;
    for (const auto* unit : units) {
        const auto text = '"' + std::string(unit) + '"';
        all.push_back({"time(" + text + ')', true, true, true, false, true});
        all.push_back({"time_close(" + text + ')', true, true, true, false, true});
        all.push_back({"timeframe.change(" + text + ')', false, true, true, false, true});
    }
    all.push_back({"time_tradingday", true, true, true, false, true});
    for (const Unit unit : {week, month, pair}) {
        const auto text = " the requested \"" + std::string(units[unit]) + '"';
        all.push_back({"the price of" + text, false, true, false, false, true});
        all.push_back({"time_close inside" + text, true, true, false, false, true});
        all.push_back({"time_tradingday inside" + text, true, true, false, false, true});
        all.push_back({"the price with lookahead of" + text, false, true, false, true, true});
        all.push_back({"the price, asked for during the run, of" + text, false, true, false, true, false});
        all.push_back({"time inside" + text, true, false, false, false, true});
        all.push_back({"time with lookahead inside" + text, true, false, false, true, true});
    }
    return all;
}

using Row = std::vector<Stamp>;

Row wanted(const Calendar& calendar, std::size_t bar) {
    const auto date = calendar.dates[bar];
    Row row;
    for (const Unit unit : {day, week, month, pair}) {
        const auto held = calendar.period(unit, date);
        row.push_back(calendar.opening(held.first));
        row.push_back(calendar.closing(held.last));
        row.push_back(bar > 0 && !calendar.shares(unit, bar - 1, bar));
    }
    row.push_back((calendar.goes_on(date) ? date + 2 : date) * whole_day);
    for (const Unit unit : {week, month, pair}) {
        std::size_t whole = bar + 1, ahead = bar;
        while (whole > 0 && !calendar.ends(unit, whole - 1)) --whole;
        while (ahead + 1 < calendar.dates.size() && calendar.shares(unit, bar, ahead + 1)) ++ahead;
        const auto over = whole ? calendar.period(unit, calendar.dates[whole - 1]) : Period{};
        const auto price = static_cast<Stamp>(whole) - 1;
        row.insert(row.end(), {price, whole ? calendar.closing(over.last) : 0, over.last * whole_day,
                               static_cast<Stamp>(ahead), price, whole ? calendar.opening(over.first) : 0,
                               calendar.opening(calendar.period(unit, date).first)});
    }
    return row;
}

struct Reader final : source::PineStrategyHost {
    std::vector<Row> rows;

    Reader(const Market& market, bool two_requests) : two_requests_(two_requests) {
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session(std::string(market.hours) + market.named);
        set_syminfo_type("futures");
        if (!two_requests_) runtime_contexts().enable_history();
    }

private:
    struct Requested {
        Stamp price = -1, opens = 0, closes = 0, date = 0;
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const int count = two_requests_ ? 2 : 3;
        for (int i = 0; i < count; ++i) register_security_eval(i, units[i + 1], input_tf_, false, false);
        for (int i = 0; i < count && !two_requests_; ++i)
            register_security_eval(i + count, units[i + 1], input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id < 3 && !complete) return;
        requested_[id] = {static_cast<Stamp>(bar.close), bar.timestamp, time_close(),
                          pine_time_tradingday_calendar(bar.timestamp)};
    }
    void on_source_bar(const Bar& bar) override {
        const Stamp now = bar.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        Row row;
        for (const auto* unit : units) {
            row.push_back(pine_time(now, unit, "", "", chart, zone, hours));
            row.push_back(pine_time_close(now, unit, "", "", chart, zone, hours));
            row.push_back(!rows.empty() && tf_change(before_, now, unit, zone, hours));
        }
        row.push_back(pine_time_tradingday_calendar(now));
        for (int i = 0; i < 3; ++i) {
            if (!two_requests_) feed(i, bar);
            const auto &whole = requested_[i], &ahead = requested_[i + 3];
            row.insert(row.end(), {whole.price, whole.closes, whole.date, ahead.price, made_[i], whole.opens,
                                   ahead.opens});
        }
        rows.push_back(row);
        before_ = now;
    }
    // A request that the script makes during the run takes the bar here.
    void feed(int i, const Bar& bar) {
        auto& cursor = cursors_[i];
        if (!cursor) cursor.emplace(make_runtime_security_cursor(std::string(units[i + 1]), false, false, false));
        const auto at = static_cast<std::uint64_t>(rows.size());
        cursor->feed({bar, at, at + 1}, [&](const Bar& value, bool complete) {
            if (complete) made_[i] = static_cast<Stamp>(value.close);
        }, [] {});
    }

    const bool two_requests_;
    std::array<Requested, 6> requested_{};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, 3> cursors_;
    std::array<Stamp, 3> made_{-1, -1, -1};
    Stamp before_ = 0;
};

std::int32_t number(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

std::string text(Stamp value, bool time) {
    if (!time) return std::to_string(value);
    if (is_na(value)) return "na";
    const auto minutes = value / minute + 8 * 60;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    return std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
        + std::to_string(10000 + minutes % 1440 / 60 * 100 + minutes % 60).substr(1);
}

// A run with its bars and the dates that they count for.
struct Played {
    std::string name;
    std::vector<Stamp> dates;
    std::vector<Row> rows;
    bool taken = false;
};

Played play(const Market& market, Stamped stamped, const Scene& scene) {
    Played run;
    run.name = std::string(market.hours) + market.named + ", " + stamp_names[static_cast<int>(stamped)] + ", "
        + told_names[static_cast<int>(scene.told)] + scene.name;
    for (Stamp date = first_date; date <= scene.until; ++date)
        if (date != scene.without && (weekday(date) < 5 || date == saturdays[0] || date == saturdays[1]))
            run.dates.push_back(date);
    // The Saturday that ends a file opens where the hours open Monday: on Friday's evening.
    const Calendar calendar{market, run.dates, market.closes};
    std::vector<Bar> bars;
    for (const auto date : run.dates) {
        const double price = static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, stamped == Stamped::at_the_opening ? calendar.opening(date)
                            : stamped == Stamped::at_midnight ? local(date, 0) : date * whole_day});
    }
    Reader reader(market, scene.two_requests);
    bool taken = true;
    for (const auto date : saturdays) {
        if (scene.told == Told::a_day_off) taken = reader.add_session_holiday(number(date)) && taken;
        else if (scene.told != Told::nothing)
            taken = reader.add_session_correction(
                number(date), scene.told == Told::a_short_day ? market.short_day : market.hours) && taken;
    }
    const auto known = scene.live_from ? scene.live_from : bars.size();
    if (taken && scene.live_from) {
        taken = reader.stream_begin(bars.data(), static_cast<int>(known), "1D", "1D");
        for (auto i = known; taken && i < bars.size(); ++i) taken = reader.stream_push_bar(bars[i]);
        taken = taken && reader.stream_end(false);
    } else if (taken) {
        reader.run(bars.data(), static_cast<int>(bars.size()), "1D", "1D");
    }
    run.rows = reader.rows;
    run.taken = taken && !reader.last_run_status() && reader.last_error().empty() && run.rows.size() == bars.size();
    if (!run.taken)
        std::cerr << "NOT COMPARED [" << run.name << "]: expected " << bars.size() << " bars without an error, got "
                  << run.rows.size() << " and '" << reader.last_error() << "'\n";
    return run;
}

bool fail(const Played& run, std::size_t bar, const Column& column, Stamp want, Stamp got) {
    std::cerr << "FAIL [" << run.name << "] " << column.name << " on the bar of " << number(run.dates[bar])
              << ": expected " << text(want, column.time) << ", got " << text(got, column.time) << '\n';
    return false;
}

// What the bars and the hours say, on every bar.
bool by_the_dates(const Market& market, Stamped stamped, const Scene& scene) {
    auto run = play(market, stamped, scene);
    if (!run.taken) return false;
    const auto all = columns();
    const bool ends_with_saturday = weekday(run.dates.back()) == 5;
    Calendar calendar{market, run.dates, scene.told == Told::a_short_day ? market.short_closes : market.closes,
                      scene.told != Told::nothing};
    if (ends_with_saturday) calendar.dates.back() += 2;  // it counts for Monday, and closes with it
    bool ok = true;
    for (std::size_t bar = 0; bar < run.rows.size(); ++bar) {
        if (run.dates[bar] < first_read) continue;
        const auto want = wanted(calendar, bar);
        for (std::size_t n = 0; n < all.size(); ++n) {
            const auto& column = all[n];
            const bool requested_pair = column.name.find("\"2D\"") != std::string::npos;
            if ((!column.by_dates && stamped != Stamped::at_the_opening)
                || (ends_with_saturday && !column.clock) || (scene.live_from && column.history)
                || (scene.told != Told::nothing && !column.told)
                || (scene.two_requests && !column.clock && (column.history || requested_pair))) continue;
            if (run.rows[bar][n] != want[n]) ok = fail(run, bar, column, want[n], run.rows[bar][n]);
        }
    }
    return ok;
}

// A run that lists the Saturday as a day off counts its bar for Monday's week, which opens on Friday's evening.
bool stays_a_day_off(const Market& market, Stamped stamped) {
    const auto run = play(market, stamped, {"", Told::a_day_off});
    if (!run.taken) return false;
    const auto all = columns();
    const std::size_t weeks = 3;  // time("W")
    bool ok = true;
    for (std::size_t bar = 0; bar < run.rows.size(); ++bar)
        if (weekday(run.dates[bar]) == 5) {
            const auto want = local(run.dates[bar] - 1, market.evening);
            if (run.rows[bar][weeks] != want) ok = fail(run, bar, all[weeks], want, run.rows[bar][weeks]);
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto stamped : {Stamped::at_the_opening, Stamped::at_midnight, Stamped::at_midnight_utc}) {
        for (const auto& market : markets) {
            ok &= by_the_dates(market, stamped, {""});
            ok &= by_the_dates(market, stamped, {", a week and a month alone", Told::nothing, last_date, 0, 0, true});
            ok &= by_the_dates(market, stamped, {", a weekday without a bar", Told::nothing, last_date, a_wednesday});
            ok &= by_the_dates(market, stamped, {", the Saturday last", Told::nothing, saturdays[0]});
            ok &= by_the_dates(market, stamped, {"", Told::the_usual_hours});
            ok &= by_the_dates(market, stamped, {"", Told::a_short_day});
            ok &= stays_a_day_off(market, stamped);
            // The first live bar is that of the 17th of July.
            if (stamped == Stamped::at_the_opening)
                ok &= by_the_dates(market, stamped, {", live", Told::nothing, on(7, 26), 0, 13});
            else
                ok &= by_the_dates(market, stamped, {", Monday off", Told::nothing, last_date, monday_behind});
        }
        for (const Told told : {Told::nothing, Told::the_usual_hours})
            ok &= by_the_dates(joined_market, stamped, {"", told});
    }
    return ok ? 0 : 1;
}

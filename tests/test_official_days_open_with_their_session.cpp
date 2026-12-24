#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart within the day can have the exchange's own bars of days, weeks or months beside it, with
// prices that its rows don't show, such as the official close. Whatever stamp such a bar carries, a
// request shows it only when its last session is over, or with lookahead from its first row on, and
// counts it in the week of its own date:
// - midnight, by the exchange's clock or by UTC, carries only a date (docs/pages/timeframes.md);
// - on a chart with early bars the regular opening lies behind the first rows of its day, and the
//   day begins with "the first early bar" (docs/pages/mtf.md). Where the run is told the regular
//   hours, lookahead shows the new day from their opening on (the same page). Where it isn't, the
//   stamp tells this opening: the bar shows it as its time, and with lookahead it shows from there
//   on. So does the longer bar that begins with this day. Recorded on TradingView
//   on a 15-minute chart of a US share with the hours 0400-2000: with lookahead "D" turned on the bar
//   of 09:30 on each of 33 days, "2D" did so at ten of its starts, "3D" at seven and "W" on Monday's
//   bar in eight weeks. "M" isn't recorded and follows the same rule. Several days, a week or a month
//   that began on a date before the data show nothing, as recorded where something had traded in them
//   by then. Where nothing had, TradingView shows the bar (recorded, too), but a run
//   can't tell. A chart that begins in the middle of a day has no earlier row there, but the other
//   bars of the file show its habit;
// - between two sessions, from the very close on, it stands for the session that opens next
//   (docs/pages/mtf.md), also on the evening before a Monday and in front of a Monday off;
// - on the evening before it can lie inside the hours of that evening's own date, as 18:00 beside 0400-2000. The
//   file's bars for Mondays, which lie on Sundays then, tell that each one stands for the next day (the same page);
// - at the opening of the part behind a night it counts from the evening, also where that night has no
//   row. Recorded on TradingView for two futures markets: the first day behind a holiday opens with its
//   evening, also where nobody traded that night. It opens in the morning only where the calendar gives
//   that date hours of its own.
// But for a stamp inside the day each request reads the same as with stamps at the openings, its time
// too: a day, two days, a week, a month and four hours, known before the run or made during it, also
// inside of another request of either kind, which "runs as on a chart of the outer timeframe" (the
// same page), with a list of all trading days, which leaves some out, and without it. With gaps only
// one chart bar has the value (the same page). The script's own days are the same as well. A Friday
// that trades for a short time and is joined with Monday, as TradingView stamps it, stays one bar, in
// Monday's week, whether the run knows the day off or not. A night counts for the next date that
// trades. Behind the last official bar only the rows tell which one that is, where a Monday was off
// or a Saturday traded. Where the exchange has a bar for such a Saturday, it is one day with the night
// before it, which is over with its last row (docs/pages/mtf.md). So they are beside a day off that the
// run is told: behind a Friday off that night is Thursday's evening, and in front of a Monday off the
// next night is Tuesday's (test_saturday_behind_a_night.cpp). Weeks of the exchange have no bar for a day,
// and there the Saturday goes on into Monday's day. Recorded on TradingView, one daily bar runs from
// Friday's evening to Monday's close, and the new week opens with it. A Saturday can trade beside
// hours that name Monday to Friday, too. A stamp at midnight carries that date, and not Monday's,
// also as the last one of the file. Its official bar says that it traded in the regular hours, so it is
// a day like the others where the run is told them (docs/pages/mtf.md). A date that trades late alone
// has no official bar. Its row lies in front of the next one and ends the one before, but it doesn't
// date that one, which has the regular hours alone. A chart of days has the official stamps itself, and
// a request for its days shows the same time. Such a chart bar ends with its own rows, also where it
// shows the close of the day before. An extended chart that isn't told its regular hours reads a Friday
// that is joined with Monday like any other chart. The dates and the prices are made up. So are the rows by
// day of a Saturday behind a night: within the day TradingView has no bar there, and Monday's date is the
// only one that fits those on both sides.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;

// The dates count from the 1st of January 2030, a Tuesday, so every seventh one is a Monday. The
// 32nd is the first one of February.
constexpr Stamp utc(int date) { return (native_calendar::native_civil_days(2030, 1, 1) + date - 1) * day; }
constexpr int first_date = 14, last_date = 37, friday = 18;
constexpr int week(int date) { return date / 7; }

// A stretch of rows, in minutes from the exchange's midnight of the date, or of the last date
// before it that traded.
struct Stretch {
    int from, until;
    bool evening_before;
};

struct Market {
    const char* name;
    const char* zone;
    const char* hours;
    int behind_utc;  // the exchange's midnight, in minutes behind that of UTC
    int step;        // minutes of a row
    std::vector<Stretch> day;
    int inside;           // a stamp behind the first rows of the day, in minutes; 0: none is tried
    const char* regular;  // the regular hours that the run is told, from `inside` on, or null
};

// New York is five hours behind UTC, Chicago six. Asia/Taipei is eight ahead and Seoul nine, so that
// midnight UTC is Seoul's opening.
const Market markets[]{
    {"early and late bars", "America/New_York", "0400-2000", 300, 120, {{240, 1200, false}}, 570, nullptr},
    {"early and late bars, regular hours told", "America/New_York", "0400-2000", 300, 120, {{240, 1200, false}}, 570,
     "0930-1600"},
    {"a future", "America/Chicago", "1700-1600", 360, 120, {{-420, 960, false}}, 510, nullptr},
    {"a night before the day", "Asia/Taipei", "1500-0500,0845-1345", -480, 120,
     {{900, 1740, true}, {525, 825, false}}, 525, nullptr},
    {"a day market", "Asia/Seoul", "0900-1530", -540, 60, {{540, 930, false}}, 600, nullptr},
    {"around the clock", "UTC", "24x7", 0, 120, {{0, 1440, false}}, 0, nullptr},
};
bool every_day(const Market& market) { return std::string(market.hours) == "24x7"; }

enum Stamped { at_the_opening, at_midnight, at_midnight_utc, inside_the_day, at_the_close, on_the_evening,
               inside_the_day_before };
constexpr const char* stamp_names[]{"at the opening", "at midnight", "at midnight UTC", "behind the first rows",
                                    "at the close before", "on the evening before", "inside the day before"};
constexpr bool ahead_of_the_day(Stamped stamped) { return stamped >= at_the_close; }

struct Form {
    const char* name;
    const char* feed = "D";       // the official bars: days, weeks or months
    bool listed = false;          // the run holds a list of all trading days
    bool joined = false;          // Friday, the 18th, trades until noon, and its bar is joined with Monday's
    bool told = false;            // the run knows that this Friday is off
    bool from_noon = false;       // the chart begins at noon of its first date
    const char* chart = nullptr;  // null: the rows themselves
    int until = last_date;        // the last date
    int off = 0;                  // a date without trading, told only beside a `saturday`
    int late = 0;                 // a date with its last row alone
    int saturday = 0;             // it trades, although the hours name Monday to Friday, or beside `off`
    bool extended = false;        // an extended chart that isn't told its regular hours
};
bool names_days(const Form& form) { return form.saturday && !form.off; }
const Form forms[]{
    {""},
    {", from the middle of a day", "D", false, false, false, true},
    {", all trading days listed", "D", true},
    {", weeks of the exchange", "W"},
    {", weeks of the exchange, all trading days listed", "W", true},
    {", months of the exchange", "M"},
    {", months of the exchange, all trading days listed", "M", true},
    {", on a chart of days", "D", false, false, false, false, "1D"},
    {", on a chart of 1440 minutes", "D", false, false, false, false, "1440"},
    {", on a chart of days, weeks of the exchange, all trading days listed", "W", true, false, false, false, "1D"},
    {", a Friday joined with Monday", "D", false, true},
    {", a Friday off joined with Monday", "D", false, true, true},
    {", a Friday joined with Monday on an extended chart", "D", false, true, false, false, nullptr, last_date, 0, 0, 0,
     true},
    {", a Monday with a late row alone", "D", false, false, false, false, nullptr, last_date, 0, 28},
    {", a Monday off before the last date", "D", false, false, false, false, nullptr, 36, 35},
    {", a Saturday at the end", "D", false, false, false, false, nullptr, 26},
    {", weeks of the exchange, a Saturday at the end", "W", false, false, false, false, nullptr, 26},
    {", on a chart of days, weeks of the exchange, a Saturday at the end", "W", false, false, false, false, "1D", 26},
    {", a Saturday beside named days", "D", false, false, false, false, nullptr, last_date, 0, 0, 26},
    {", a Saturday beside named days at the end", "D", false, false, false, false, nullptr, 26, 0, 0, 26},
    {", a Saturday behind a Friday off", "D", false, false, false, false, nullptr, last_date, 25, 0, 26},
    {", a Saturday in front of a Monday off", "D", false, false, false, false, nullptr, last_date, 28, 0, 26},
};

// Of these markets only the future closes at noon on such a Friday, only the one with its regular
// hours told can know a late row, and only one has a night that counts for the next date that trades.
// There a chart of 1440 minutes has a bar for each of the two parts of a day, and named days give the
// Saturday to Monday. A Saturday beside a day off trades there and in the day market, where only the
// rows show that it comes first. Around the clock a list says nothing new.
bool plays(const Market& market, const Form& form) {
    const auto& first = market.day.front();
    if (names_days(form)) return !first.evening_before && !every_day(market);
    if (form.saturday) return first.evening_before || std::string(market.name) == "a day market";
    if (form.joined) return first.from < 0;
    if (form.late) return market.regular != nullptr;
    if (form.until != last_date) return first.evening_before;
    if (form.chart && std::string(form.chart) == "1440") return !first.evening_before;
    return !form.listed || !every_day(market);
}

// The list leaves out a Monday, a Friday and the first date of February.
bool trades(const Market& market, const Form& form, int date) {
    if (date % 7 > 4 && !every_day(market) && date != form.until && date != form.saturday) return false;
    return date != form.off && !(form.listed && (date == 21 || date == 25 || date == 32));
}

// Each timeframe is asked for without lookahead and with it, then a day and a week in both ways with
// gaps: before the run, and again during it. Of both kinds the four for a day and a week without gaps ask
// for four hours themselves, without lookahead and with it: the last and the first ones in their bars.
constexpr const char* timeframes[]{"D", "W", "M", "2D", "240"};
constexpr std::size_t whole = 2 * std::size(timeframes), requests = whole + 4, inside_from = 2 * requests,
                      outer = 4, all_requests = inside_from + 2 * 2 * outer;
constexpr std::size_t few_requests[]{0, 2, 8, 10, 12};  // known ones without lookahead

bool asks_inside(std::size_t request) { return request < inside_from && request % requests < outer; }
std::size_t inside_of(std::size_t request) {  // the first one of the two in its expression
    return inside_from + 2 * (request < requests ? request : request - requests + outer);
}
std::size_t outer_of(std::size_t inner) {
    const auto place = (inner - inside_from) / 2;
    return place < outer ? place : place - outer + requests;
}
bool looks_ahead(std::size_t request) { return request % 2 != 0; }
bool has_gaps(std::size_t request) { return request % requests >= whole; }
const char* asked_timeframe(std::size_t request) {
    return timeframes[(request % requests - (has_gaps(request) ? whole : 0)) / 2];
}
std::string named(std::size_t request) {
    const std::string ahead = looks_ahead(request) ? " with lookahead" : "";
    if (request >= inside_from) return "\"240\"" + ahead + " inside of " + named(outer_of(request));
    return '"' + std::string(asked_timeframe(request)) + '"' + ahead
        + (!has_gaps(request) ? "" : looks_ahead(request) ? " and gaps" : " with gaps")
        + (request < requests ? "" : ", made during the run");
}

struct Shown {
    Stamp time = 0;
    double close = 0, volume = 0;
};
std::ostream& operator<<(std::ostream& out, const Shown& shown) {
    return out << shown.time << '/' << shown.close << '/' << shown.volume;
}
bool same(const Shown& one, const Shown& other) {
    return one.time == other.time && one.close == other.close && one.volume == other.volume;
}

// The script's own words for its days, and what they say on a chart bar.
constexpr const char* day_words[]{"time(\"D\")", "time_close(\"D\")", "time(\"W\")", "time_tradingday"};
using OwnDays = std::array<Stamp, 4>;

struct Chart;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    Chart& script;
    const std::size_t request;
    source::PineRuntimeSecurityCursor cursor;
    Shown now, first;  // the last bar that came, and the one that the run names for the bar around it

    Made(Chart& owner, std::size_t place, source::PineRuntimeSecurityCursor made)
        : script(owner), request(place), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override;
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Chart final : source::PineStrategyHost {
    std::vector<std::vector<Shown>> bars;  // what the requests show on each chart bar
    std::vector<Stamp> times;              // of the chart bars themselves
    std::vector<OwnDays> own_days;

    explicit Chart(bool few = false) : few_(few) {
        if (!few) runtime_contexts().enable_history();
    }
    // Whether the kernel serves the requests by itself, as it can without lookahead and without any
    // that are made during the run.
    bool by_kernel() const {
        const auto view = native_state();
        return view.spec && !view.spec->subscriptions.empty();
    }
    // The two requests in the expression of this one. `shows` tells whether it shows the bar that has come.
    void ask_inside(std::size_t request, bool shows) {
        for (const std::size_t ahead : {0, 1}) {
            const auto place = inside_of(request) + ahead;
            const auto value = made(place, "240", ahead != 0, false);
            if (shows) now_[place] = value;
        }
    }

private:
    const bool few_;
    std::vector<Shown> now_ = std::vector<Shown>(all_requests);

    Shown made(std::size_t request, const char* asked, bool ahead, bool with_gaps) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({request, asked, service.active_context()}, [&] {
            return std::make_unique<Made>(*this, request,
                                          make_runtime_security_cursor(asked, ahead, with_gaps, false));
        });
        service.advance(handle, runtime_security_frontier());
        const auto& its = dynamic_cast<Made&>(service.published(handle));
        const auto read = current_request_read(its.cursor);
        return read.action == source::PineRequestReadAction::Selected ? its.first : its.now;
    }
    std::size_t place_of(int id) const {
        return few_ ? few_requests[static_cast<std::size_t>(id)] : static_cast<std::size_t>(id);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const auto count = static_cast<int>(few_ ? std::size(few_requests) : requests);
        for (int id = 0; id < count; ++id) {
            const auto request = place_of(id);
            register_security_eval(id, asked_timeframe(request), input_tf_, looks_ahead(request), has_gaps(request));
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto request = place_of(id);
        const bool shows = complete || looks_ahead(request);
        if (shows) now_[request] = {bar.timestamp, bar.close, bar.volume};
        if (!few_ && asks_inside(request)) ask_inside(request, shows);
    }
    void clear_security(int id) override { now_[place_of(id)] = {}; }
    void on_source_bar(const Bar& bar) override {
        for (auto request = requests; request < inside_from && !few_; ++request)
            now_[request] = made(request, asked_timeframe(request), looks_ahead(request), has_gaps(request));
        bars.push_back(now_);
        times.push_back(bar.timestamp);
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        own_days.push_back({pine_time(bar.timestamp, "D", "", "", script_tf_, zone, hours),
                            pine_time_close(bar.timestamp, "D", "", "", script_tf_, zone, hours),
                            pine_time(bar.timestamp, "W", "", "", script_tf_, zone, hours),
                            pine_time_tradingday_calendar(bar.timestamp)});
    }
};

void Made::consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) {
    cursor.feed(event,
                [&](const Bar& bar, bool complete) {
                    const bool shows = complete || cursor.lookahead_on;
                    if (asks_inside(request)) {
                        const source::PineRuntimeSecurityScope body(script, cursor);
                        script.ask_inside(request, shows);
                    }
                    if (shows) now = {bar.timestamp, bar.close, bar.volume};
                    if (script.current_request_delivery(cursor).eligible) first = now;
                },
                [&] { if (cursor.gaps_on) now = {}; });
}

struct Data {
    std::vector<Bar> rows, official;
    std::vector<int> dates;   // the trading date of each row
    std::vector<int> traded;  // the trading dates, one for each bar of a chart of days
    std::vector<std::pair<Stamp, Stamp>> list;
};

// The official close of a date, and of a week or a month that ends with it. No row has such a price.
constexpr double official_close(int date) { return 500.25 + date; }

// The date for which a trading date counts beside weeks of the exchange: behind a night a Saturday that nobody
// has told of counts for Monday.
int counts_for(const Market& market, const Form& form, int date) {
    const bool goes_on = market.day.front().evening_before && *form.feed == 'W' && !form.listed && date % 7 == 5;
    return goes_on ? date + 2 : date;
}

Data data(const Market& market, const Form& form, Stamped stamped) {
    Data all;
    const auto on = [&](int date, int minutes) { return utc(date) + (market.behind_utc + minutes) * minute; };
    const auto opening = [&](int date, int before) {
        const auto& first = market.day.front();
        return on(first.evening_before ? before : date, first.from);
    };
    const int close = market.day.back().until;
    int before = first_date - 3;  // the Friday before the first Monday
    int ended = before;           // the last date whose hours are over, with or without an official bar
    int period = 0;               // the first date of the official bar in progress
    Stamp joined = 0;
    for (int date = first_date; date <= form.until; ++date) {
        if (!trades(market, form, date)) continue;
        const bool short_day = form.joined && date == friday, half = form.from_noon && date == first_date;
        const bool late = date == form.late;
        for (const auto& [from, until, evening_before] : market.day) {
            for (int time = from; time < until; time += market.step) {
                if ((short_day && time >= 720) || (half && (evening_before || time < 720))) continue;
                if (late && time + market.step < until) continue;
                const double price = 100 + static_cast<double>(all.rows.size()) / 100;
                all.rows.push_back({price, price, price, price, 1, on(evening_before ? before : date, time)});
                all.dates.push_back(late ? before : short_day ? friday + 3 : date);
            }
        }
        const int closed = std::exchange(ended, date);
        if (late) continue;
        const Stamp opens = opening(date, before);
        before = date;
        // expectation corrected: 11 chart bars up to a Saturday behind a night -> 10, and the exchange's week over
        // with the Saturday -> over with Friday, because one daily bar that goes on to Monday's close and opens the
        // new week is recorded (above).
        const int counts = counts_for(market, form, date);
        if (counts == date) all.traded.push_back(date);
        all.list.emplace_back(opens, on(date, close));
        if (short_day) {
            joined = opens;
            continue;
        }
        const int first = *form.feed == 'D' ? date : *form.feed == 'W' ? counts - counts % 7 : date < 32 ? 1 : 32;
        if (first != period) {
            // January began before the chart did.
            const bool began = first < first_date;
            const Stamp start = began ? opening(first, first - 1) : opens;
            const Stamp stamp = joined ? joined : stamped == at_midnight ? on(first, 0)
                : stamped == at_midnight_utc ? utc(first) : stamped == inside_the_day ? on(counts, market.inside)
                : stamped == at_the_close ? on(began ? first - 1 : closed, close)
                : stamped == on_the_evening ? on((began ? first : counts) - 1, close + 30)
                : stamped == inside_the_day_before ? on(date - 1, close - 120) : start;
            all.official.push_back({500, 600, 400, 0, 0, stamp});
        }
        period = first;
        joined = 0;
        all.official.back().close = official_close(date);
        all.official.back().volume = 1000.0 + date;
    }
    return all;
}

bool play(const Market& market, const Form& form, Stamped stamped, const Data& all, Chart& chart) {
    chart.set_syminfo_timezone(market.zone);
    chart.set_syminfo_session(std::string(market.hours) + (names_days(form) ? ":23456" : ""));
    bool ok = chart.set_native_security_feed(form.feed, all.official.data(), static_cast<int>(all.official.size()));
    if (market.regular)
        ok = ok && chart.set_syminfo_string("session_kind", "extended")
            && chart.set_syminfo_string("extended_hours", market.hours)
            && chart.set_syminfo_string("regular_hours", market.regular);
    if (form.extended) ok = ok && chart.set_syminfo_string("session_kind", "extended");
    if (form.told) ok = ok && chart.add_session_holiday(20300100 + friday);
    if (form.saturday && form.off) ok = ok && chart.add_session_holiday(20300100 + form.off);
    if (form.listed) ok = ok && chart.set_symbol_calendar(all.list);
    const auto step = std::to_string(market.step);
    if (ok) chart.run(all.rows.data(), static_cast<int>(all.rows.size()), step, form.chart ? form.chart : step);
    if (ok && !chart.last_run_status() && chart.last_error().empty()
        && chart.bars.size() == (form.chart ? all.traded.size() : all.rows.size())) return true;
    std::cerr << "NOT COMPARED " << market.name << form.name << ", stamped " << stamp_names[stamped] << ": got "
              << chart.bars.size() << " chart bars from " << all.rows.size() << " rows on " << all.traded.size()
              << " dates and '" << chart.last_error() << "'\n";
    return false;
}

std::ostream& fail(const Market& market, const Form& form, Stamped stamped) {
    return std::cerr << "FAIL " << market.name << form.name << ", stamped " << stamp_names[stamped] << ", ";
}

// With gaps only one chart bar has the value: with lookahead the first one of the requested bar,
// without it the one that ends it. On both the same request without gaps shows another bar than before.
bool with_gaps(const Market& market, const Form& form, Stamped stamped, const Chart& chart) {
    bool ok = true;
    for (std::size_t request = 0; request < inside_from; ++request) {
        if (!has_gaps(request)) continue;
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const auto &kept = chart.bars[i][request - whole], &got = chart.bars[i][request];
            const bool other = kept.time != (i ? chart.bars[i - 1][request - whole].time : 0);
            const auto want = other ? kept : Shown{};
            if (same(want, got)) continue;
            fail(market, form, stamped) << named(request) << " on chart bar " << i + 1 << " of " << chart.bars.size()
                                        << ": expected time/close/volume " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// A request that the script makes while it runs shows the same as the one that was known before the run.
bool both_ways(const Market& market, const Form& form, Stamped stamped, const Chart& chart) {
    bool ok = true;
    for (std::size_t request = 0; request < requests; ++request) {
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const auto &want = chart.bars[i][request], &got = chart.bars[i][request + requests];
            if (same(want, got)) continue;
            fail(market, form, stamped) << named(request + requests) << " on chart bar " << i + 1 << " of "
                                        << chart.bars.size() << ": expected time/close/volume " << want
                                        << " as before the run, got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// A few requests show the same when no others stand beside them, also where the kernel serves them.
bool alone(const Market& market, const Form& form, Stamped stamped, const Data& all, const Chart& chart,
           int& by_kernel) {
    Chart few(true);
    if (!play(market, form, stamped, all, few)) return false;
    by_kernel += few.by_kernel();
    bool ok = true;
    for (const auto request : few_requests) {
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const auto &want = chart.bars[i][request], &got = few.bars[i][request];
            if (same(want, got)) continue;
            fail(market, form, stamped) << named(request) << ", without the other requests, on chart bar " << i + 1
                                        << " of " << chart.bars.size() << ": expected time/close/volume " << want
                                        << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// On a chart within the day a stamp behind the first rows of a day says from when on its bar shows,
// where the run isn't told the regular hours. One at the opening of the part behind a night doesn't.
bool shows_by_stamp(const Market& market, const Form& form, Stamped stamped) {
    return stamped == inside_the_day && market.inside != market.day.back().from && !market.regular && !form.chart;
}

// What the requests show then, by what they show with stamps at the openings. A bar has its own stamp
// for a time, or that of its first day. With lookahead it shows from the first chart bar on that opens
// then or later, and until then the one before it stays. What is asked inside of it goes along.
std::vector<std::vector<Shown>> by_stamps(const Form& form, const Data& usual, const Data& other,
                                          const Chart& opening) {
    const auto stamp_of = [&](std::size_t request, Stamp time) {
        // Beside official weeks a day, two days and a month come from the rows.
        const std::string asked = asked_timeframe(request);
        if (asked == "240" || (*form.feed != 'D' && asked != form.feed)) return time;
        for (std::size_t bar = 0; bar < usual.official.size(); ++bar)
            if (usual.official[bar].timestamp == time) return other.official[bar].timestamp;
        return time;
    };
    auto all = opening.bars;
    for (std::size_t request = 0; request < all_requests; ++request) {
        Shown next;  // the bar that waits for its stamp
        for (std::size_t i = 0; i < all.size(); ++i) {
            auto& shown = all[i][request];
            const Shown before = i ? all[i - 1][request] : Shown{};
            if (request >= inside_from) {
                const auto around = outer_of(request);
                if (all[i][around].time != stamp_of(around, opening.bars[i][around].time)) shown = before;
                continue;
            }
            shown.time = stamp_of(request, shown.time);
            if (!looks_ahead(request)) continue;
            if (shown.time) next = shown;
            const bool opens = next.time && next.time <= opening.times[i];
            shown = opens ? next : has_gaps(request) ? Shown{} : before;
            if (opens && has_gaps(request)) next = {};
        }
    }
    return all;
}

// Whose official close the known requests of a day and of a week have on each chart bar: without
// lookahead of the last one that is over with the bar, with it of the one that holds the bar.
bool official(const Market& market, const Form& form, Stamped stamped, const Data& all, const Chart& chart) {
    const auto week_of = [&](int date) { return week(counts_for(market, form, date)); };
    const auto last_of = [&](int number) {  // the last official date of a week, or 0
        int last = 0;
        for (const auto& bar : all.official)
            if (const int date = static_cast<int>(bar.close - 500); week_of(date) == number) last = date;
        return last;
    };
    const auto& dates = form.chart ? all.traded : all.dates;
    const int behind = form.until + (form.until % 7 == 5 ? 2 : 1);  // the next date behind the chart's last bar
    int before = 0;  // the date before that of the chart bar
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const int date = dates[i], next = i + 1 < dates.size() ? dates[i + 1] : behind;
        if (i && dates[i - 1] != date) before = dates[i - 1];
        const int own = week_of(date);
        const bool new_week = !before || week_of(before) != own;
        const auto time = (chart.times[i] - utc(date)) / minute - market.behind_utc;
        const bool early = ((market.regular && !form.chart) || shows_by_stamp(market, form, stamped))
            && time < market.inside;
        const int want[]{next != date ? date : before, early ? before : date,
                         last_of(week_of(next) != own ? own : own - 1), last_of(early && new_week ? own - 1 : own)};
        for (std::size_t request = 0; request < std::size(want); ++request) {
            const bool in_days = request < 2;
            // The first date and the first week can have begun before such a chart.
            if (form.from_noon && (!in_days || want[request] <= first_date)) continue;
            // Beside official weeks a day comes from the rows.
            if (in_days && *form.feed != 'D') continue;
            const double close = want[request] ? official_close(want[request]) : 0, got = chart.bars[i][request].close;
            if (got == close) continue;
            fail(market, form, stamped) << named(request) << " on chart bar " << i + 1 << " of " << dates.size()
                                        << ", minute " << time << " of date " << date
                                        << ": expected the official close " << close << ", got " << got << '\n';
            return false;
        }
    }
    return true;
}

// Everything reads as with stamps at the openings, or as these tell it for a stamp inside the day (by_stamps).
bool as_opened(const Market& market, const Form& form, Stamped stamped, const Chart& opening,
               const std::vector<std::vector<Shown>>& wanted, const Chart& chart) {
    bool ok = true;
    for (std::size_t request = 0; request < all_requests; ++request) {
        std::size_t wrong = 0, at = 0;
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const auto &want = wanted[i][request], &got = chart.bars[i][request];
            // On a chart of days the times are the chart's own (own_times). The exchange has no bar of two
            // days, so this one shows its opening, as in 1.16.0.
            const bool own_time = form.chart && request < inside_from && std::string(asked_timeframe(request)) != "2D";
            if (want.close == got.close && want.volume == got.volume && (own_time || want.time == got.time)) continue;
            if (!wrong++) at = i;
        }
        if (!wrong) continue;
        ok = false;
        fail(market, form, stamped) << named(request) << ": " << wrong << " of " << chart.bars.size()
                                    << " chart bars are not as stamps at the opening tell it, number " << at + 1
                                    << " first: expected time/close/volume " << wanted[at][request] << ", got "
                                    << chart.bars[at][request] << '\n';
    }
    const bool shows_an_end = form.chart && std::string(form.chart) == "1D" && ahead_of_the_day(stamped);
    for (std::size_t word = 0; word < std::size(day_words); ++word) {
        // Of the script's own words a chart of days shares the end of a bar and its date.
        if (form.chart && !(shows_an_end && word % 2 != 0)) continue;
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const auto want = opening.own_days[i][word], got = chart.own_days[i][word];
            if (want == got) continue;
            fail(market, form, stamped) << day_words[word] << " on chart bar " << i + 1 << " of " << chart.bars.size()
                                        << ": expected " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// On a chart of days a request with lookahead shows the time of the chart bar that opens with it.
bool own_times(const Market& market, const Form& form, Stamped stamped, const Data& all, const Chart& chart) {
    bool ok = true;
    for (const std::size_t request : {std::size_t{1}, std::size_t{3}, requests + 1, requests + 3}) {
        std::size_t first = 0;  // the first chart bar of the requested one
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            if (*asked_timeframe(request) == 'D' || week(all.traded[i]) != week(all.traded[first])) first = i;
            if (chart.bars[i][request].time == chart.times[first]) continue;
            fail(market, form, stamped) << named(request) << " on chart bar " << i + 1
                                        << ": expected the chart's own time " << chart.times[first] << ", got "
                                        << chart.bars[i][request].time << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

bool check(const Market& market, const Form& form, int& by_kernel) {
    Chart opening;
    const auto usual = data(market, form, at_the_opening);
    if (!play(market, form, at_the_opening, usual, opening)) return false;
    bool ok = with_gaps(market, form, at_the_opening, opening);
    ok &= alone(market, form, at_the_opening, usual, opening, by_kernel);
    ok &= both_ways(market, form, at_the_opening, opening);
    if (form.extended) {  // no row lies outside the hours, so it reads the same as any other chart
        Form other = form;
        other.extended = false;
        Chart chart;
        ok &= play(market, other, at_the_opening, usual, chart)
            && as_opened(market, form, at_the_opening, chart, chart.bars, opening);
    }
    // Before its rows come nobody tells that such a Friday counts for the next week.
    ok &= *form.feed == 'M' || (form.joined && !form.told) || official(market, form, at_the_opening, usual, opening);
    for (const auto stamped : {at_midnight, at_midnight_utc, inside_the_day, at_the_close, on_the_evening,
                               inside_the_day_before}) {
        // No row shows where January opened. And around the clock nothing lies between two days.
        if (stamped == inside_the_day && (!market.inside || *form.feed == 'M')) continue;
        if (ahead_of_the_day(stamped) && every_day(market)) continue;
        // Months open on any weekday, so their bars don't tell whether they are stamped on the evening before.
        if (stamped == inside_the_day_before && *form.feed == 'M') continue;
        const auto other = data(market, form, stamped);
        // Midnight can be the opening itself.
        if (std::equal(usual.official.begin(), usual.official.end(), other.official.begin(),
                       [](const Bar& one, const Bar& two) { return one.timestamp == two.timestamp; })) continue;
        Chart chart;
        if (!play(market, form, stamped, other, chart)) {
            ok = false;
            continue;
        }
        ok &= with_gaps(market, form, stamped, chart);
        ok &= alone(market, form, stamped, other, chart, by_kernel);
        ok &= both_ways(market, form, stamped, chart);
        // expectation corrected: a bar stamped behind the first rows of its day shows from these rows on, with the
        // opening for a time -> from its stamp on, with that for a time, because TradingView does so (recorded,
        // see above). The bar that joins Friday with Monday is stamped at Friday's opening here, too.
        const bool by_stamp = shows_by_stamp(market, form, stamped);
        if (by_stamp && !form.joined) ok &= official(market, form, stamped, other, chart);
        ok &= as_opened(market, form, stamped, opening,
                        by_stamp ? by_stamps(form, usual, other, opening) : opening.bars, chart);
        ok &= !form.chart || *form.feed != 'D' || own_times(market, form, stamped, other, chart);
    }
    return ok;
}

// The file can hold a bar for a date that doesn't trade, as for a Friday off here. That date leads to
// Monday's session, too, but the session belongs to the bar of its own date.
bool leaves_the_next_session() {
    const auto at = [](int date, int hour) { return utc(date) + hour * 60 * minute; };
    std::vector<Bar> bars;
    for (const int date : {24, 25, 28}) bars.push_back({500, 600, 400, official_close(date), 1, at(date, 0)});
    const std::vector<std::pair<Stamp, Stamp>> list{{at(24, 9), at(24, 15)}, {at(28, 9), at(28, 15)}};
    const auto opened = internal::opened_rows(bars, CalendarPeriod::DAY, "UTC", "0900-1500", list, nullptr, 0, "");
    const Stamp want[]{at(24, 9), at(25, 0), at(28, 9)};
    if (opened.size() == std::size(want) && std::equal(opened.begin(), opened.end(), want,
            [](const Bar& bar, Stamp stamp) { return bar.timestamp == stamp; })) return true;
    std::cerr << "FAIL a bar for a Friday off: expected the stamps " << want[0] << ' ' << want[1] << ' ' << want[2]
              << ", got";
    for (const auto& bar : opened) std::cerr << ' ' << bar.timestamp;
    std::cerr << '\n';
    return false;
}

// A day begins with its night, also where that has no row, as Wednesday's here: a bar stamped where the part
// behind the night opens counts from the evening, since the session holds this stamp (docs/pages/mtf.md).
// Thursday has no night either, and its first row comes an hour late. Its bar keeps its stamp.
bool begins_with_its_night() {
    const auto at = [](int date, int hour, int past) { return utc(date) + (hour * 60 + past) * minute; };
    std::vector<Bar> rows, bars;
    for (const Stamp row : {at(21, 15, 0), at(22, 8, 45), at(23, 8, 45), at(24, 9, 45)})
        rows.push_back({100, 100, 100, 100, 1, row});
    for (const Stamp stamp : {at(21, 15, 0), at(23, 8, 45), at(24, 9, 45)})
        bars.push_back({500, 600, 400, 500, 1, stamp});
    auto opened = internal::opened_rows(bars, CalendarPeriod::DAY, "UTC", "1500-0500,0845-1345", {}, rows.data(),
                                        static_cast<int>(rows.size()), "");
    if (opened.empty()) opened = bars;  // every bar keeps its stamp
    const Stamp want[]{at(21, 15, 0), at(22, 15, 0), at(24, 9, 45)};
    bool ok = true;
    for (std::size_t i = 0; i < std::size(want); ++i) {
        if (opened[i].timestamp == want[i]) continue;
        std::cerr << "FAIL a night without a row, bar " << i + 1 << ": expected the opening " << want[i] << ", got "
                  << opened[i].timestamp << '\n';
        ok = false;
    }
    return ok;
}

// Behind a day off, Thursday the 24th here, the next night can trade on the evening of that day, as recorded
// (test_chart_monday_opens_on_sunday.cpp). A bar stamped on this evening ahead of the night stands for the session
// that opens next, too. Laid on Wednesday's opening, it would show Friday's prices from there on.
bool stands_for_the_day_behind_a_day_off() {
    const auto at = [](int date, int hour, int past) { return utc(date) + (hour * 60 + past) * minute; };
    std::vector<Bar> rows, bars;
    for (const Stamp row : {at(22, 19, 0), at(23, 8, 30), at(24, 19, 0), at(25, 8, 30)})
        rows.push_back({100, 100, 100, 100, 1, row});
    for (const Stamp stamp : {at(22, 18, 0), at(24, 18, 0)}) bars.push_back({500, 600, 400, 500, 1, stamp});
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "1900-0745,0830-1320:23456";
    symbol.session_holidays = {20300124};
    const internal::TradingCalendarScope told(nullptr, nullptr, &symbol);
    auto opened = internal::opened_rows(bars, CalendarPeriod::DAY, symbol.timezone, symbol.session, {}, rows.data(),
                                        static_cast<int>(rows.size()), "");
    if (opened.empty()) opened = bars;  // every bar keeps its stamp
    const Stamp want[]{at(22, 19, 0), at(24, 19, 0)};
    bool ok = true;
    for (std::size_t i = 0; i < std::size(want); ++i) {
        if (opened[i].timestamp == want[i]) continue;
        std::cerr << "FAIL behind a day off, bar " << i + 1 << ": expected the opening " << want[i] << ", got "
                  << opened[i].timestamp << '\n';
        ok = false;
    }
    return ok;
}

// "A file can also stamp each bar where it ends" (docs/pages/mtf.md). A request has the same days from it as from a
// file that stamps their openings. So each one opens behind the bar before it, also where the usual hours would open
// it at another time: with the night in front of a day off or behind a Saturday, with what trades on a day off that
// the run was told, and where a day goes on behind its usual close. But a date that the file leaves out isn't the
// next one's, and neither is a print at the close. Trading on a day off counts for the next trading date, which "can be
// one that the usual hours leave out" (docs/pages/timeframes.md).
bool opens_behind_the_bar_before() {
    struct Day {
        int date;
        std::vector<int> rows;  // in hours from the midnight of the date
        int opens;              // the opening that its bar should have, in the same way
        bool filed = true;      // whether the file has a bar for it
        int closes = 0;         // the hour at which it ends, if that isn't the usual one
    };
    const std::vector<Day> behind_a_night{
        {22, {-7, 9}, -7}, {24, {-31, 9}, -31}, {25, {-7, 9}, -7}, {28, {-55, 9}, -55}};
    const struct {
        const char *name, *hours;
        int closes;  // the hour at which each day ends
        bool told;   // whether the run knows that Wednesday, the 23rd, is off
        std::vector<Day> days;
    } scenes[]{{"a night in front of a day off", "1700-0100,0900-1500", 15, false, behind_a_night},
               {"a night in front of a day off that was told", "1700-0100,0900-1500", 15, true, behind_a_night},
               {"trading on a day off that was told", "1800-1700", 17, true,
                {{21, {-6, 9}, -6}, {22, {-6, 9}, -6}, {24, {-30, -15, -6, 9}, -30}, {25, {-6, 9}, -6}}},
               {"trading on a day off, in front of a date that the hours leave out", "1800-1700:2346", 17, true,
                {{21, {-6, 9}, -6}, {22, {-6, 9}, -6}, {24, {-30, -15, -6, 9}, -30}, {25, {-6, 9}, -6}}},
               {"a Saturday beside a night apart", "1700-0100,0900-1500", 15, false,
                {{24, {-7, 9}, -7}, {25, {-7, 9}, -7}, {26, {-7, 9}, -7}, {28, {-31, 9}, -31}}},
               {"a Saturday, hours over midnight", "1800-1700:23456", 17, false,
                {{24, {-6, 9}, -6}, {25, {-6, 9}, -6}, {26, {-6, 9}, -6}, {28, {-6, 9}, -6}}},
               {"a Saturday, hours by day", "0900-1600:23456", 16, false,
                {{24, {9, 12}, 9}, {25, {9, 12}, 9}, {26, {9, 12}, 9}, {28, {9, 12}, 9}}},
               {"a day that goes on behind its usual close", "0900-1500:23456", 15, false,
                {{21, {9, 12}, 9}, {22, {9, 12}, 9}, {23, {9, 12, 16}, 9, true, 17}, {24, {9, 12}, 9}}},
               {"a date that the file leaves out", "1800-1700", 17, false,
                {{21, {-6, 9}, -6}, {22, {-6, 9}, -6}, {23, {-6, 9}, -6, false}, {24, {-6, 9}, -6}}},
               {"a print at each close", "1800-1700", 17, false,
                {{21, {-6, 9, 17}, -6}, {22, {-6, 9, 17}, -6}, {23, {-6, 9, 17}, -6}}}};
    const auto at = [](int date, int hour) { return utc(date) + hour * 60 * minute; };
    bool ok = true;
    for (const auto& scene : scenes) {
        std::vector<Bar> rows, bars;
        std::vector<Stamp> want;
        for (const auto& day_of : scene.days) {
            for (const int hour : day_of.rows) rows.push_back({100, 100, 100, 100, 1, at(day_of.date, hour)});
            if (!day_of.filed) continue;
            bars.push_back({500, 600, 400, 500, 1, at(day_of.date, day_of.closes ? day_of.closes : scene.closes)});
            want.push_back(at(day_of.date, day_of.opens));
        }
        SymInfo symbol;
        symbol.timezone = "UTC";
        symbol.session = scene.hours;
        if (scene.told) symbol.session_holidays = {20300123};
        const internal::TradingCalendarScope told(nullptr, nullptr, &symbol);
        auto opened = internal::opened_rows(bars, CalendarPeriod::DAY, symbol.timezone, symbol.session, {}, rows.data(),
                                            static_cast<int>(rows.size()), "", internal::RowStamps::own_close);
        if (opened.empty()) opened = bars;  // every bar keeps its stamp
        for (std::size_t i = 0; i < want.size(); ++i) {
            if (opened[i].timestamp == want[i]) continue;
            std::cerr << "FAIL days stamped where they end, " << scene.name << ", bar " << i + 1
                      << ": expected the opening " << want[i] << ", got " << opened[i].timestamp << ", "
                      << (opened[i].timestamp - want[i]) / (60 * minute) << " hours later\n";
            ok = false;
        }
    }
    return ok;
}

// Hours without a close between two days: "There a daily bar stamped at 18:00 lasts from 18:00 to 18:00 [...]. So
// Friday's bar ends with Friday, and the trading of a Sunday from 17:00 on belongs to Monday's" (docs/pages/mtf.md),
// which is that of the 21st here, also where the file begins with it. The row of 17:00 on any other evening stays in
// the bar before it, whether the file stamps each of its bars at 18:00 or this one alone.
bool takes_a_sundays_first_hour() {
    constexpr int dates[]{17, 18, 21, 22, 23};
    const auto at = [](int date, int hour) { return utc(date) + hour * 60 * minute; };
    const struct {
        const char* name;
        int late;  // the date whose bar alone is stamped at 18:00, or 0 for each of them
        bool row;  // whether the run has a row of 17:00 in front of such a stamp
        bool listed;
        int first = 17;  // the date of the first bar on file
    } cases[]{{"each bar at 18:00", 0, true, false},
              {"each bar at 18:00, the days listed", 0, true, true},
              {"each bar at 18:00 and no row in front of it", 0, false, false},
              {"a single bar at 18:00", 22, true, false},
              {"a single bar at 18:00 and no row in front of it", 22, false, false},
              {"each bar at 18:00, the first one a Monday's", 0, true, false, 21},
              {"each bar at 18:00, the first one a Monday's, the days listed", 0, true, true, 21},
              {"each bar at 18:00, the first one a Monday's and no row in front of it", 0, false, false, 21},
              {"each bar at 18:00, the first one a Tuesday's", 0, true, false, 22}};
    bool ok = true;
    for (const auto& one : cases) {
        std::vector<Bar> rows, bars;
        std::vector<int> filed;
        SessionDates list;
        for (const int date : dates) {
            const bool late = !one.late || date == one.late;
            for (const int hour : {17, 18, 34})
                if (hour > 17 || one.row || !late) rows.push_back({100, 100, 100, 100, 1, at(date - 1, hour)});
            if (one.listed) list.emplace_back(at(date - 1, 17), at(date, 17));
            if (date < one.first) continue;
            bars.push_back({500, 600, 400, 500, 1, at(date - 1, late ? 18 : 17)});
            filed.push_back(date);
        }
        auto opened = internal::opened_rows(bars, CalendarPeriod::DAY, "UTC", "1700-1700", list, rows.data(),
                                            static_cast<int>(rows.size()), "");
        if (opened.empty()) opened = bars;  // every bar keeps its stamp
        for (std::size_t i = 0; i < filed.size(); ++i) {
            const Stamp want = filed[i] == 21 && one.row ? at(20, 17) : bars[i].timestamp;
            if (opened[i].timestamp == want) continue;
            std::cerr << "FAIL hours without a close, " << one.name << ", bar " << i + 1 << ": expected the opening "
                      << want << ", got " << opened[i].timestamp << '\n';
            ok = false;
        }
    }
    return ok;
}

// A Saturday behind a night leads into the next date that the hours name, and the week or month on file that begins
// with this date opens with it. The data can end with such a Saturday, and then no row shows what comes next. The next
// bar on file can begin weeks later, with another month or behind a week without trading. If it opened with the
// Saturday, the month in front of it would be over then, too: "With lookahead off, a chart bar sees the last period
// that has ended by the chart bar's end" (docs/pages/mtf.md), and it would see the close from the end of the month.
bool opens_with_a_saturday_in_front_of_it() {
    const auto at = [](int date, int hour, int past) { return utc(date) + (hour * 60 + past) * minute; };
    const struct {
        const char* name;
        CalendarPeriod unit;
        int saturday;     // the last date with rows, behind its Thursday and its Friday
        int dates[2];     // those that the file stamps, each at midnight
        int evenings[2];  // the dates on whose evenings these bars open
    } cases[]{{"a month behind a Saturday in the middle of another one", CalendarPeriod::MONTH, 26, {1, 32}, {0, 31}},
              {"a week behind one without trading", CalendarPeriod::WEEK, 26, {21, 35}, {18, 32}},
              {"a month whose first Monday is off", CalendarPeriod::MONTH, 89, {60, 92}, {59, 88}}};
    bool ok = true;
    for (const auto& one : cases) {
        std::vector<Bar> rows, bars;
        for (int date = one.saturday - 2; date <= one.saturday; ++date)
            for (const Stamp row : {at(date - 1, 15, 0), at(date, 8, 45)}) rows.push_back({100, 100, 100, 100, 1, row});
        for (const int date : one.dates) bars.push_back({500, 600, 400, 500, 1, utc(date)});
        auto opened = internal::opened_rows(bars, one.unit, "UTC", "1500-0500,0845-1345:23456", {}, rows.data(),
                                            static_cast<int>(rows.size()), "");
        if (opened.empty()) opened = bars;  // every bar keeps its stamp
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const Stamp want = at(one.evenings[i], 15, 0), got = opened[i].timestamp;
            if (got == want) continue;
            std::cerr << "FAIL the data end with a Saturday, " << one.name << ", bar " << i + 1
                      << ": expected the opening " << want << ", got " << got << ", " << (want - got) / day
                      << " days ahead of it\n";
            ok = false;
        }
    }
    return ok;
}

// A regular opening, 09:30 here, lies inside the hours, too. The bars for Fridays tell that such stamps lie on
// their own dates, also where the file holds one for a Sunday without a row.
bool keeps_its_own_dates() {
    const auto at = [](int date, int hour, int past) { return utc(date) + (hour * 60 + past) * minute; };
    std::vector<Bar> rows, bars;
    for (const int date : {18, 21, 22, 25})
        for (const int hour : {4, 10}) rows.push_back({100, 100, 100, 100, 1, at(date, hour, 0)});
    constexpr int dates[]{18, 20, 21, 22, 25};
    for (const int date : dates) bars.push_back({500, 600, 400, 500, 1, at(date, 9, 30)});
    auto opened = internal::opened_rows(bars, CalendarPeriod::DAY, "UTC", "0400-2000", {}, rows.data(),
                                        static_cast<int>(rows.size()), "");
    if (opened.empty()) opened = bars;  // every bar keeps its stamp
    bool ok = true;
    for (std::size_t i = 0; i < std::size(dates); ++i) {
        const Stamp want = at(dates[i], 4, 0);
        if (opened[i].timestamp == want) continue;
        std::cerr << "FAIL stamps at the regular opening, bar " << i + 1 << ": expected the opening " << want
                  << ", got " << opened[i].timestamp << '\n';
        ok = false;
    }
    return ok;
}

// So does a file of months, also where one of them begins on a Sunday, as that of the 1st of September does here. Its
// stamp lies on a date that the hours leave out, like the one for a Monday in a file that stamps its bars on the
// evening before. If it counted for one, each of the other months would open with its second day, and the month before
// would be over a day late: "With lookahead off, a chart bar sees the last period that has ended by the chart bar's
// end" (docs/pages/mtf.md).
bool months_keep_their_first_dates() {
    const auto at = [](int date, int minutes) { return utc(date) + minutes * minute; };
    constexpr int firsts[]{182, 213, 244, 274};  // of July to October
    const struct {
        const char *name, *hours;
        int stamped, opens;  // in minutes from the midnight of a first date: the stamp on file and where its bar opens
        int rows[2];         // the run's rows on each date that trades
    } cases[]{{"an hour behind the opening of a night", "1700-1700", -360, -360, {-360, 540}},
              {"at the regular opening", "0400-2000", 570, 240, {240, 600}}};
    bool ok = true;
    for (const auto& one : cases) {
        std::vector<Bar> rows, bars;
        for (const int date : {182, 183, 213, 214, 245, 246, 274, 275})
            for (const int past : one.rows) rows.push_back({100, 100, 100, 100, 1, at(date, past)});
        for (const int date : firsts) bars.push_back({500, 600, 400, 500, 1, at(date, one.stamped)});
        auto opened = internal::opened_rows(bars, CalendarPeriod::MONTH, "UTC", one.hours, {}, rows.data(),
                                            static_cast<int>(rows.size()), "");
        if (opened.empty()) opened = bars;  // every bar keeps its stamp
        for (std::size_t i = 0; i < std::size(firsts); ++i) {
            const Stamp want = at(firsts[i], one.opens);
            if (opened[i].timestamp == want) continue;
            std::cerr << "FAIL months stamped " << one.name << ", bar " << i + 1 << ": expected the opening " << want
                      << ", got " << opened[i].timestamp << ", " << (opened[i].timestamp - want) / (60 * minute)
                      << " hours later\n";
            ok = false;
        }
    }
    return ok;
}

// The exchange's own daily bars have the regular hours alone. So one for a Saturday, which these hours leave
// out, says that it traded in them, and a file without it says that it didn't, whatever the rows show
// (docs/pages/mtf.md). With lookahead a week that the script asks for while it runs has the close of the last
// one, the Saturday's or the Friday's.
// expectation corrected: the close of that date's last row in these hours -> the exchange's own close, because
// "the prices of such a week or month are those of whole chart bars, unless you hand in the exchange's own bars
// of that timeframe or of a day" (the same page), whichever way the script asks.
bool saturday_by_the_file() {
    const Market& market = markets[1];  // told its regular hours
    constexpr int saturday = 26, tuesday = 22;
    const Form form{", a Saturday beside named days", "D", false, false, false, false, nullptr, last_date, 0, 0,
                    saturday};
    const std::size_t request = requests + 3;  // that week
    bool ok = true;
    for (const bool held : {true, false}) {
        auto all = data(market, form, at_the_opening);
        if (!held)
            all.official.erase(std::find_if(all.official.begin(), all.official.end(),
                [](const Bar& bar) { return bar.close == official_close(saturday); }));
        Chart chart;
        if (!play(market, form, at_the_opening, all, chart)) return false;
        std::size_t at = 0;  // the first chart bar of that week's Tuesday
        while (all.dates[at] < tuesday) ++at;
        const double want = official_close(held ? saturday : saturday - 1), got = chart.bars[at][request].close;
        if (got == want) continue;
        std::cerr << "FAIL " << market.name << form.name << (held ? "" : " that the exchange's file leaves out") << ", "
                  << named(request) << " on Tuesday: expected the close " << want << ", got " << got << '\n';
        ok = false;
    }
    return ok;
}

// Monday's night can trade on Sunday's evening. A requested day or week that begins with it opens there
// (test_periods_open_on_the_mondays_evening.cpp), and so do two days that begin with it, also on a chart of
// days with the exchange's own bars beside it.
bool two_days_from_sundays_evening() {
    constexpr int evening = -300;  // 19:00 on the date before
    const Market market{"a night on Sunday's evening", "America/Chicago", "1900-0745,0830-1320", 360, 120,
                        {{evening, 465, false}, {510, 800, false}}, 510, nullptr};
    const Form form{", on a chart of days", "D", false, false, false, false, "1D"};
    const auto all = data(market, form, at_midnight);
    Chart chart;
    if (!play(market, form, at_midnight, all, chart)) return false;
    // The first one of its two days. They count from the year's first trading date on.
    const auto first_of = [](int date) {
        int dates = 0, before = 0;
        for (int other = 1; other < date; ++other) {
            if (other % 7 > 4) continue;
            ++dates;
            before = other;
        }
        return dates % 2 ? before : date;
    };
    bool ok = true;
    for (const std::size_t request : {std::size_t{6}, std::size_t{7}, requests + 6, requests + 7}) {
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const int date = all.traded[i], now = first_of(date);
            const int over = now != date ? now : i ? first_of(all.traded[i - 1]) : 0;
            const int first = looks_ahead(request) ? now : over;
            // Two days that began before the chart don't show.
            const Stamp want = first < first_date ? 0 : utc(first) + (market.behind_utc + evening) * minute;
            const Stamp got = chart.bars[i][request].time;
            if (got == want) continue;
            fail(market, form, at_midnight) << named(request) << " on chart bar " << i + 1 << ": expected the opening "
                                            << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// A chart that has one request with lookahead, known before the run and, if `makes`, once more made during it.
struct Ahead final : source::PineStrategyHost {
    struct Asked final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Stamp time = 0;

        explicit Asked(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) { time = bar.timestamp; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    std::vector<std::pair<Stamp, Stamp>> times;  // of the bar that both kinds show on each chart bar, or 0

    Ahead(const char* asked, bool makes) : asked_(asked), makes_(makes) { runtime_contexts().enable_history(); }

private:
    const std::string asked_;
    const bool makes_;
    Stamp known_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { known_ = bar.timestamp; }
    void on_source_bar(const Bar&) override {
        auto made = known_;
        if (makes_) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, asked_, service.active_context()}, [&] {
                return std::make_unique<Asked>(make_runtime_security_cursor(asked_, true, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            made = dynamic_cast<const Asked&>(service.published(handle)).time;
        }
        times.emplace_back(known_, made);
    }
};

// A chart of weeks or of months goes by the stamps as well: with lookahead the last requested bar shows that isn't
// stamped behind the chart bar's own opening (docs/pages/mtf.md). Recorded on TradingView for US shares: on a daily
// chart the hour shows that opens with the chart's bar, a requested day shows from its stamp on, and weekly bars are
// stamped at 09:30. So such a week shows Monday's day. One that opens at 04:00 is a made form. By the same rule the
// last day before it shows there, whether the exchange stamps the week so or the run joins it from rows that begin
// then. A longer bar goes by the stamp of its first day: the week that began before the month shows.
bool charts_of_weeks_go_by_the_stamps() {
    const struct {
        const char *name, *rows, *chart, *asked;
        int week, day;           // the minutes at which weekly rows and the exchange's days are stamped
        int until;               // the last date: the last one of a week or of February
        std::vector<int> dates;  // the first date of the bar that shows on each chart bar, or 0
    } scenes[]{
        {"weekly rows stamped at 09:30", "1W", "1W", "D", 570, 570, 39, {14, 21, 28, 35}},
        {"weekly rows stamped at 04:00", "1W", "1W", "D", 240, 570, 39, {0, 18, 25, 32}},
        {"weeks joined from 04:00 on", "120", "1W", "D", 0, 570, 39, {0, 18, 25, 32}},
        {"weeks joined from 04:00 on, days stamped there", "120", "1W", "D", 0, 240, 39, {14, 21, 28, 35}},
        {"months joined from 04:00 on", "120", "1M", "W", 0, 570, 59, {0, 28}}};
    bool ok = true;
    for (const auto* market : {&markets[0], &markets[1]}) {
        for (const auto& scene : scenes) {
            const Form form{"", "D", false, false, false, false, nullptr, scene.until};
            const auto all = data(*market, form, scene.day == market->inside ? inside_the_day : at_the_opening);
            std::vector<Bar> weeks;
            for (std::size_t i = 0; i < all.traded.size(); ++i)
                if (!i || week(all.traded[i]) != week(all.traded[i - 1]))
                    weeks.push_back({100, 100, 100, 100, 1,
                                     utc(all.traded[i]) + (market->behind_utc + scene.week) * minute});
            const auto& rows = scene.week ? weeks : all.rows;
            Ahead chart(scene.asked, !scene.week);  // nobody has rows for one made beside weekly rows
            chart.set_syminfo_timezone(market->zone);
            chart.set_syminfo_session(market->hours);
            const auto days = static_cast<int>(all.official.size());
            bool played = chart.set_native_security_feed("D", all.official.data(), days);
            if (market->regular)
                played = played && chart.set_syminfo_string("session_kind", "extended")
                    && chart.set_syminfo_string("regular_hours", market->regular);
            if (played) chart.run(rows.data(), static_cast<int>(rows.size()), scene.rows, scene.chart);
            if (!played || !chart.last_error().empty() || chart.times.size() != scene.dates.size()) {
                std::cerr << "NOT COMPARED " << market->name << ", " << scene.name << ": got " << chart.times.size()
                          << " chart bars and '" << chart.last_error() << "'\n";
                ok = false;
                continue;
            }
            const auto date_of = [](Stamp time) { return time ? static_cast<int>((time - utc(0)) / day) : 0; };
            for (std::size_t i = 0; i < scene.dates.size(); ++i) {
                const int known = date_of(chart.times[i].first), made = date_of(chart.times[i].second);
                if (known == scene.dates[i] && made == scene.dates[i]) continue;
                std::cerr << "FAIL " << market->name << ", " << scene.name << ", \"" << scene.asked
                          << "\" with lookahead on chart bar " << i + 1 << ": expected the date " << scene.dates[i]
                          << ", got " << known << " and " << made << " made during the run\n";
                ok = false;
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = leaves_the_next_session();
    ok &= begins_with_its_night();
    ok &= stands_for_the_day_behind_a_day_off();
    ok &= opens_behind_the_bar_before();
    ok &= takes_a_sundays_first_hour();
    ok &= opens_with_a_saturday_in_front_of_it();
    ok &= keeps_its_own_dates();
    ok &= months_keep_their_first_dates();
    ok &= saturday_by_the_file();
    ok &= two_days_from_sundays_evening();
    ok &= charts_of_weeks_go_by_the_stamps();
    int by_kernel = 0;
    for (const auto& market : markets)
        for (const auto& form : forms)
            if (plays(market, form)) ok &= check(market, form, by_kernel);
    if (!by_kernel) {
        std::cerr << "NOT PLAYED: the kernel served no request by itself\n";
        ok = false;
    }
    return ok ? 0 : 1;
}

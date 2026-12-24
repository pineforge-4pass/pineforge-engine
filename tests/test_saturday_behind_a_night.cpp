#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// Where the hours put a night in front of the day, as in 1500-0500,0845-1345, Friday's evening opens
// Monday's day. A market can trade on a Saturday all the same, to make up for a day off. Recorded on
// TradingView around eight of them: one daily bar runs from Friday's evening over the Saturday to Monday's
// close, with Monday's date, and the new week and the new month open with it. So where nobody tells the run of
// the date, its rows count for Monday's day, week and month, whether or not the hours name their days. Where the
// list of all trading days has the date, or the run lists hours for it, Friday's evening and the Saturday's
// day part are one trading day of its own, and its week and its month are those of the Saturday. A requested
// day, week or month holds all of its rows, like those of every other date (docs/pages/mtf.md), and so do several
// weeks, whether a request is known before the run or made during it, and with lookahead. "If Monday is off, by
// the rows or by the run's days off", its bars "are a `D` of their own" (the same page), in its own week and
// month: the night in front of a day off counts for the next date that trades, as recorded on TradingView. With
// Friday off that is the Saturday, and it goes on into Monday's day with Thursday's evening, on a chart of the
// rows themselves and on one that is joined from them. A live run hears of a day of its own from the list or
// from hours of its own, and then says the same as one over all rows. So does one whose history holds the
// Saturday and the dates around it. Where the hours have no night such a Saturday "is a day like the others"
// (docs/pages/mtf.md), beside these days off, too.
// Friday's evening is Monday's in every week, and a few rows between them change nothing: neither on the morning of a
// Saturday nor on that of a Sunday, within the day and on a chart of days. Around whole Saturdays that is recorded, as
// above.
// A run can be told both, the list and the days off by their dates. With
// Thursday and Friday off Wednesday's evening is the Saturday's, as the list says, and not Monday's. Another
// market trades on Sunday's evening for Monday. That one counts, too, where the named days leave it shut.
// Data can begin with the evening in front of the Saturday. A week or a month "that began before your data"
// reads `na` then (docs/pages/upgrading-2.0.md), as on every other date, and what opens with it is whole. The
// dates and the prices are made up. So are the Saturday's rows by day: within the day TradingView has no bar
// there, and Monday's date is the only one that fits those on both sides.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

// Dates in days since 1970. November 2030 begins on a Friday.
constexpr Stamp first = native_calendar::native_civil_days(2030, 11, 1), last = first + 42;
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

// The Saturday that trades. One ends November and the first of two weeks. Another one is the last day of
// two weeks and of three, and the market trades on its evening as well, for Monday. Behind the third one
// Monday is off, and the run lists it so. Its evening is Tuesday's, and the day off changes nothing for it.
// Ahead of the fourth one Friday is off in the same way, so its night comes on Thursday's evening.
struct Weekend {
    Stamp saturday;
    std::int32_t name;  // the date as 20301130
    bool evening;
    int off;            // the day off that the run lists, counted from the Saturday, or 0
    bool one_row = false;  // it trades for an hour in the morning alone
};
constexpr Weekend weekends[]{{first + 29, 20301130, false, 0}, {first + 36, 20301207, true, 0},
                             {first + 22, 20301123, true, 2}, {first + 15, 20301116, true, -1}};
// The last one is a Sunday.
constexpr Weekend mornings[]{{first + 29, 20301130, false, 0, true}, {first + 30, 20301201, false, 0, true}};

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    bool sunday = false;                    // Monday's night comes on Sunday's evening, and no Saturday trades
};
constexpr Market markets[]{{"1700-0100,0900-1500", 1020, 1500, 540, 900}, {"1500-0500,0845-1345", 900, 1740, 525, 825},
                           {"1900-0745,0830-1320", 1140, 1905, 510, 800, true}};
constexpr Market day_alone{"0930-1600", 0, 0, 570, 960};  // it has no night

// How the run hears of the Saturday. An entry of its own is the usual text, with or without days. The hours
// leave the Saturday out by themselves, so a list that has it as a day off says nothing new. Beside all
// trading days the run can be told the days off, here with the two dates ahead of the Saturday. Or nobody
// tells of the day off beside it either, and the rows show both.
enum Told { Nothing, DayOff, AllDays, AllDaysAndDaysOff, OwnHours, OwnHoursAndDays, NothingAtAll };
constexpr const char* words[]{"nothing said", "a day off", "all trading days listed",
                              "all trading days listed and the days off by their dates", "hours of its own",
                              "hours of its own on any day", "nothing said, not of the day off beside it either"};

// Rows of an hour, on a chart of an hour. Each trades at its number.
struct Tape {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;                     // the trading date of each row
    std::vector<std::pair<Stamp, Stamp>> listed;  // when each trading day opens and closes
};
Tape tape_of(const Market& market, const Weekend& weekend, bool two_off) {
    Tape tape;
    Stamp before = first - 1;  // the trading date before
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 5 && (market.sunday || date != weekend.saturday)) continue;
        if (two_off && (date == weekend.saturday - 2 || date == weekend.saturday - 1)) continue;
        if (weekend.off && date == weekend.saturday + weekend.off) continue;
        const auto add = [&](Stamp on, int from, int until) {
            for (int at = from; at < until; at += 60) {
                const double price = 100 + static_cast<double>(tape.rows.size());
                tape.rows.push_back({price, price, price, price, 1, (on * 1440 + at) * minute});
                tape.dates.push_back(date);
            }
        };
        const auto begins = tape.rows.size();
        // The night comes on the evening of the date before.
        if (before != weekend.saturday || weekend.evening)
            add(market.sunday ? date - 1 : before, market.evening, market.night_end);
        if (weekend.one_row && date == weekend.saturday) add(date, market.opens + 60, market.opens + 120);
        else add(date, market.opens, market.closes);
        tape.listed.emplace_back(tape.rows[begins].timestamp, (date * 1440 + market.closes) * minute);
        before = date;
    }
    return tape;
}

// The same rows from the first one of `date` on. The list of all trading days stays whole.
Tape from_date(Tape tape, Stamp date) {
    const auto ahead = std::find(tape.dates.begin(), tape.dates.end(), date) - tape.dates.begin();
    tape.rows.erase(tape.rows.begin(), tape.rows.begin() + ahead);
    tape.dates.erase(tape.dates.begin(), tape.dates.begin() + ahead);
    return tape;
}

struct Request {
    const char* timeframe;
    bool ahead;
};
constexpr Request requests[]{{"D", false}, {"W", false}, {"2W", false}, {"3W", false}, {"M", false},
                             {"D", true},  {"W", true},  {"2W", true},  {"3W", true},  {"M", true}};

// The day, the week, the weeks or the month of a trading date, as a number that grows. Several weeks are
// counted from the first Monday of the year.
Stamp period_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "D") return date;
    if (timeframe == "M") {
        const auto civil = native_calendar::native_civil_date(date);
        return civil.year * 12 + civil.month;
    }
    constexpr Stamp first_monday = native_calendar::native_civil_days(2030, 1, 7);
    return timeframe == "W" ? (date + 3) / 7 : (date - first_monday) / 7 / (timeframe[0] - '0');
}

// A requested bar as one number: its last price and how many rows it holds.
double number_of(double close, double rows) { return close * 1000 + rows; }
std::string words_of(double number) {
    if (std::isnan(number)) return "nothing";
    const auto whole = static_cast<long>(number);
    return std::to_string(whole / 1000) + " of " + std::to_string(whole % 1000) + " rows";
}

// What each row reads: with lookahead the period that holds it, to its end or as far as its rows have
// come, else the last one that is over. `known` rows come at once. One that began before the rows reads
// nothing. A date that `goes_on` counts for Monday.
// expectation corrected: a week and a month of its own, on hours that name no days a day of its own, too ->
// Monday's, because one daily bar over both dates that opens the new week and the new month is recorded.
std::vector<double> expected(const Tape& tape, const Request& request, std::size_t known, bool goes_on) {
    const auto count = tape.rows.size();
    const std::string timeframe = request.timeframe;
    const auto period = [&](Stamp date) {
        return period_of(timeframe, goes_on && weekday(date) > 5 ? date + 8 - weekday(date) : date);
    };
    std::vector<std::size_t> ends(count);  // the last row of the period of each row
    for (std::size_t i = count; i-- > 0;)
        ends[i] = i + 1 < count && period(tape.dates[i]) == period(tape.dates[i + 1]) ? ends[i + 1] : i;
    const auto begun_before = [&](std::size_t row) {
        return period(tape.dates[row]) == period(tape.dates.front() - 1);
    };
    std::vector<double> reads(count, none);
    std::size_t begins = 0;  // the first row of the period of row i
    double over = none;      // the last period that is over
    for (std::size_t i = 0; i < count; ++i) {
        if (i && period(tape.dates[i]) != period(tape.dates[i - 1])) begins = i;
        const auto up_to = [&](std::size_t row) {
            return begun_before(row) ? none : number_of(tape.rows[row].close, static_cast<double>(row - begins + 1));
        };
        // The Monday behind the last row can go on with its period.
        if (ends[i] == i && (i + 1 < count || period(last) != period(last + 3))) over = up_to(i);
        reads[i] = request.ahead ? up_to(std::min(ends[i], std::max(known - 1, i))) : over;
    }
    return reads;
}

// Reads each request twice: known before the run, and made during it, where each row is a chart bar. Or it
// has one alone, known before the run. That one can be a series of the engine itself, which knows nothing of
// the script. Or it has those of a day.
class Script final : public source::PineStrategyHost {
public:
    const std::vector<Request> asks;
    std::vector<std::vector<double>> reads;  // of each chart bar
    std::vector<double> chart;               // the chart bars themselves

    explicit Script(const Request* alone = nullptr, bool joined = false, bool days = false)
        : asks(alone ? std::vector<Request>{*alone} : days ? std::vector<Request>{{"D", false}, {"D", true}}
               : std::vector<Request>(std::begin(requests), std::end(requests))),
          during_(!alone && !joined), current_(asks.size(), none), selected_(asks.size(), none),
          made_(asks.size(), none) {
        set_syminfo_timezone("UTC");
        set_syminfo_type("futures");
        if (during_) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto i = static_cast<std::size_t>(id);
        current_[i] = number_of(bar.close, bar.volume);
        if (current_request_delivery(id).eligible) selected_[i] = current_[i];
    }
    void on_source_bar(const Bar& bar) override {
        auto read = current_;
        for (std::size_t i = 0; i < asks.size(); ++i)
            if (current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                read[i] = selected_[i];
        if (during_) {
            ask_now(bar);
            read.insert(read.end(), made_.begin(), made_.end());
        }
        reads.push_back(std::move(read));
        chart.push_back(number_of(bar.close, bar.volume));
    }
    void ask_now(const Bar& bar) {
        if (cursors_.empty()) {
            cursors_.reserve(asks.size());
            for (const Request& request : asks)
                cursors_.push_back(make_runtime_security_cursor(request.timeframe, request.ahead, false, false));
        }
        RuntimeContextEvent event{};
        event.bar = bar;
        event.index = reads.size();
        event.frontier = event.index + 1;
        for (std::size_t i = 0; i < asks.size(); ++i)
            cursors_[i].feed(event, [&](const Bar& value, bool) { made_[i] = number_of(value.close, value.volume); },
                             [] {});
    }

    const bool during_;
    std::vector<double> current_, selected_, made_;
    std::vector<source::PineRuntimeSecurityCursor> cursors_;
};

std::string text(Stamp at) {
    const auto date = native_calendar::native_civil_date(at / minute / 1440);
    const auto of_day = at / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + ' ' + std::to_string(of_day / 60) + ':'
        + std::to_string(of_day % 60);
}

enum Play { AllRowsAtOnce, ChartOfFourHours, ChartOfDays, LiveRun, LiveBehindIt, RowsFromTheSaturday };

bool check(const Market& market, const Weekend& weekend, bool named, Told told, Play play,
           const Request* alone = nullptr) {
    const bool two_off = told == AllDaysAndDaysOff, behind_it = play == LiveBehindIt;
    const bool live = play == LiveRun || behind_it, from_there = play == RowsFromTheSaturday;
    const bool of_days = play == ChartOfDays, joined = of_days || play == ChartOfFourHours;
    const auto all = tape_of(market, weekend, two_off);
    const auto tape = from_there ? from_date(all, weekend.saturday) : all;
    const std::string hours = market.hours, session = hours + (named ? ":23456" : "");
    Script run(alone, joined, told == NothingAtAll);
    run.set_syminfo_session(session);
    bool taken = true;
    if (told == DayOff) taken = run.add_session_holiday(weekend.name);
    if (told == AllDays || two_off) taken = run.set_symbol_calendar(tape.listed);
    if (two_off)
        taken = taken && run.add_session_holiday(weekend.name - 2) && run.add_session_holiday(weekend.name - 1);
    if (told == OwnHours || told == OwnHoursAndDays)
        taken = run.add_session_correction(weekend.name, (hours + (told == OwnHours ? "" : ":1234567")).c_str());
    // The list of all days leaves the day off out.
    if (weekend.off && told != AllDays && told != NothingAtAll)
        taken = taken && run.add_session_holiday(weekend.name + weekend.off);
    const int count = static_cast<int>(tape.rows.size());
    // The live run begins two days before the Saturday's evening, or on the day of that evening. Or it begins
    // with the second date behind the Saturday.
    std::size_t known = tape.rows.size();
    if (live) {
        const auto &dates = tape.dates;
        auto begins = std::find(dates.begin(), dates.end(), weekend.saturday - (two_off ? 3 : 2));
        if (behind_it) {
            begins = std::upper_bound(dates.begin(), dates.end(), weekend.saturday);
            begins = std::upper_bound(begins, dates.end(), *begins);
        }
        known = static_cast<std::size_t>(begins - dates.begin());
        taken = taken && run.stream_begin(tape.rows.data(), static_cast<int>(known), "60", "60");
        // The list doesn't tell a live run that a day off has no rows. The feed says so.
        for (auto i = known; taken && i < tape.rows.size(); ++i)
            taken = run.stream_advance_time(tape.rows[i].timestamp) && run.stream_push_bar(tape.rows[i]);
    } else if (taken) {
        run.run(tape.rows.data(), count, "60", of_days ? "1D" : joined ? "240" : "60");
    }
    const auto name = session + (weekday(weekend.saturday) == 7 ? ", Sunday " : ", Saturday ")
        + std::to_string(weekend.name) + (weekend.one_row ? ", one row, " : ", ") + words[told]
        + (behind_it ? ", live behind it" : live ? ", live" : from_there ? ", data from its evening on"
               : of_days ? ", a chart of days" : joined ? ", a chart of four hours" : "")
        + (alone ? ", alone" : "");
    // The places of the first and the last row of each chart bar. It holds as many as its volume says.
    std::vector<std::pair<std::size_t, std::size_t>> held;
    for (const double bar : run.chart) {
        const std::size_t from = held.empty() ? 0 : held.back().second + 1;
        held.emplace_back(from, from + static_cast<std::size_t>(bar) % 1000 - 1);
    }
    if (!taken || run.last_run_status() || !run.last_error().empty() || held.empty()
        || held.back().second + 1 != tape.rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected chart bars of " << count << " rows without error, got "
                  << (held.empty() ? 0 : held.back().second + 1) << " and '" << run.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto kinds = run.asks.size();
    // With Monday off there is no day for it to go on into.
    const bool goes_on = market.evening && weekend.off != 2 && (told <= DayOff || told == NothingAtAll);
    for (std::size_t i = 0; i < run.reads.front().size(); ++i) {
        const Request& request = run.asks[i % kinds];
        const auto want = expected(tape, request, known, goes_on);
        // With lookahead a chart bar reads what its first row does, else what its last one does.
        const auto wanted = [&](std::size_t bar) { return want[request.ahead ? held[bar].first : held[bar].second]; };
        std::size_t wrong = 0, at = 0;
        for (std::size_t bar = 0; bar < held.size(); ++bar) {
            const double got = run.reads[bar][i];
            if (std::isnan(wanted(bar)) ? !from_there || std::isnan(got) : got == wanted(bar)) continue;
            if (wrong++ == 0) at = bar;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", " << request.timeframe << (request.ahead ? ", lookahead" : "")
                  << (i < kinds ? "" : ", made during the run") << ": " << wrong << " chart bars, the first at "
                  << text(tape.rows[held[at].first].timestamp) << ": expected " << words_of(wanted(at)) << ", got "
                  << words_of(run.reads[at][i]) << '\n';
    }
    return ok;
}

// On a chart of weeks the data begin where the first chart bar's week does. So a request of a week shows
// that bar at once, as the chart does, also when its rows begin with the Saturday.
// expectation corrected: not without lookahead beside named days -> there, too, because the Saturday counts for
// Monday's week, which is the chart's first (recorded, as above).
bool shows_the_first_week(const Market& market, const Weekend& weekend, bool named) {
    const auto tape = from_date(tape_of(market, weekend, false), weekend.saturday);
    const auto session = std::string(market.hours) + (named ? ":23456" : "");
    Script run;
    run.set_syminfo_session(session);
    run.run(tape.rows.data(), static_cast<int>(tape.rows.size()), "60", "W");
    const auto name = session + ", Saturday " + std::to_string(weekend.name) + ", on a chart of weeks";
    if (run.last_run_status() || run.reads.empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected chart bars, got " << run.reads.size() << " and '"
                  << run.last_error() << "'\n";
        return false;
    }
    // The ones that are known before the run. One made during it would want the input rows here.
    bool ok = true;
    for (std::size_t i = 0; i < run.asks.size(); ++i) {
        const Request& request = run.asks[i];
        const double got = run.reads.front()[i], want = run.chart.front();
        if (std::string(request.timeframe) != "W" || got == want) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", W" << (request.ahead ? ", lookahead" : "") << ": expected the first"
                  << " chart bar, " << words_of(want) << ", got " << words_of(got) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Weekend& weekend : weekends)
            for (const bool named : {false, true})
                for (const Told told : {Nothing, DayOff, AllDays, AllDaysAndDaysOff, OwnHours, OwnHoursAndDays}) {
                    // No Saturday trades there, so one tape is enough.
                    if (market.sunday && ((told != Nothing && told != AllDays) || weekend.evening)) continue;
                    // The two dates off ahead of the Saturday hold this one.
                    if (weekend.off < 0 && told == AllDaysAndDaysOff) continue;
                    ok = check(market, weekend, named, told, AllRowsAtOnce) && ok;
                    if (told == Nothing) ok = check(market, weekend, named, told, ChartOfFourHours) && ok;
                    // With lookahead a request is never a series of the engine itself.
                    for (const Request& request : requests) {
                        if (request.ahead || !(told == Nothing || told == AllDays || told == OwnHours)) continue;
                        ok = check(market, weekend, named, told, AllRowsAtOnce, &request) && ok;
                        if (!market.sunday)
                            ok = check(market, weekend, named, told, RowsFromTheSaturday, &request) && ok;
                    }
                    // A stream takes a weekend's bars where the hours name no days (docs/pages/native-engine.md).
                    if (!named && told >= AllDays) ok = check(market, weekend, named, told, LiveRun) && ok;
                    if (market.sunday) continue;
                    ok = check(market, weekend, named, told, RowsFromTheSaturday) && ok;
                    if (told == Nothing) ok = shows_the_first_week(market, weekend, named) && ok;
                }
    // The Saturdays beside a day off once more. The rows alone show them and the day off.
    for (const Market& market : markets)
        for (const Weekend& weekend : weekends)
            for (const bool named : {false, true})
                for (const Play play : {AllRowsAtOnce, ChartOfFourHours})
                    if (!market.sunday && weekend.off) ok = check(market, weekend, named, NothingAtAll, play) && ok;
    for (const Market& market : markets)
        for (const Weekend& weekend : mornings)
            for (const bool named : {false, true})
                for (const Play play : {AllRowsAtOnce, ChartOfFourHours, ChartOfDays})
                    if (!market.sunday) ok = check(market, weekend, named, Nothing, play) && ok;
    // A live run behind them. And the same Saturdays in a market without a night, where Friday's evening and
    // Monday have nothing of them.
    for (const Weekend& weekend : weekends)
        for (const bool named : {false, true}) {
            for (const Market& market : markets)
                if (!market.sunday) ok = check(market, weekend, named, Nothing, LiveBehindIt) && ok;
            ok = check(day_alone, weekend, named, Nothing, AllRowsAtOnce) && ok;
        }
    return ok ? 0 : 1;
}

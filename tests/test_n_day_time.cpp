// The N-day period that holds a bar takes N trading dates, counted from the first
// one of the year: time() reads the opening of its first date, and an offset in
// timeframe bars goes N trading dates on for each of them, to the period that holds
// the date it comes to. On a chart shorter than a day
// time_close() is the opening of the next period, in a one-day request the end of
// the last date's session. All prices, holidays and early closes are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;

// Days since 1970-01-01.
Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}
int year_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).year); }

struct Market {
    const char* name;
    const char* hours;
    const char* zone;
    Stamp behind;         // UTC less the zone's clock on every date compared here.
    Stamp opens, closes;  // From midnight of the trading date, on the zone's clock.
    bool weekends;        // Whether every date trades.
    Stamp first, last;    // The first and the last date of the chart.
    int minutes;          // The length of a chart bar.
    Stamp early;          // How much earlier the hours of "extended" open, 0 without any.
};
constexpr char extended_hours[] = "0400-2000";

// The five-day markets are closed on these dates. Where their days are listed
// one by one, 7 January, the last date of a period of two, ends at 13:00.
const std::vector<Stamp> holidays = {on(2031, 1, 1), on(2031, 1, 8), on(2031, 1, 20)};
const Stamp short_date = on(2031, 1, 7);

bool trades(const Market& market, Stamp date) {
    return market.weekends
        || ((date + 3) % 7 < 5 && std::find(holidays.begin(), holidays.end(), date) == holidays.end());
}
Stamp opening(const Market& market, Stamp date) { return date * day + market.opens + market.behind; }
Stamp ending(const Market& market, Stamp date, bool listed) {
    const bool cut = listed && !market.weekends && date == short_date;
    return date * day + (cut ? 13 * hour : market.closes) + market.behind;
}

struct Period {
    Stamp open, close;
};

// The rule, from the year before the chart to the year after it.
std::vector<Period> count_periods(const Market& market, int days, bool listed, bool on_chart) {
    std::vector<Period> periods;
    for (int year = year_of(market.first) - 1; year <= year_of(market.last) + 1; ++year) {
        int dates = 0;
        for (Stamp date = on(year, 1, 1); date < on(year + 1, 1, 1); ++date) {
            if (!trades(market, date)) continue;
            if (dates++ % days == 0) periods.push_back({opening(market, date), 0});
            periods.back().close = ending(market, date, listed);
        }
    }
    // expectation corrected: on the chart the end of the last date's session -> the
    // opening of the next period, because its bars are shorter than a day.
    for (std::size_t i = 1; on_chart && i < periods.size(); ++i) periods[i - 1].close = periods[i].open;
    return periods;
}

struct Question {
    const char* session;
    int bars_back, periods_back;
};

struct Reader final : source::PineStrategyHost {
    struct Row {
        Stamp at;
        std::vector<Period> answers;  // One for each question.
    };
    std::string timeframe, other;     // Without another symbol the chart's own is requested.
    std::vector<Question> questions;  // The first one is asked in the request too.
    std::vector<Row> chart, requested;

    Period read(Stamp at, const Question& asked) const {
        const auto& zone = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const int bars = asked.bars_back, periods = asked.periods_back;
        if (bars == 0 && periods == 0)
            return {pine_time(at, timeframe, asked.session, "", session_timeframe(), zone, hours),
                    pine_time_close(at, timeframe, asked.session, "", session_timeframe(), zone, hours)};
        return {pine_time_offset(at, bars, timeframe, asked.session, "", periods, false),
                pine_time_offset(at, bars, timeframe, asked.session, "", periods, true)};
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (other.empty()) register_security_eval(0, "1D", input_tf_, false);
        else register_security_eval(0, other, "1D", input_tf_, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        requested.push_back({bar.timestamp, {read(bar.timestamp, questions.front())}});
    }
    void on_source_bar(const Bar& bar) override {
        Row row{bar.timestamp, {}};
        for (const auto& asked : questions) row.answers.push_back(read(bar.timestamp, asked));
        chart.push_back(row);
    }
};

// Reports the first wrong bar of each question. The word "extended" keeps the dates
// of a period, but on the chart both ends come `early`.
bool compare(const std::string& name, const std::vector<Reader::Row>& rows, std::size_t questions,
             const std::vector<Question>& asked, const std::vector<Period>& periods,
             const std::vector<Period>& dates, int days, Stamp early) {
    const auto holding = [](const std::vector<Period>& all, Stamp at) {
        return std::upper_bound(all.begin(), all.end(), at,
            [](Stamp ms, const Period& period) { return ms < period.open; }) - 1;
    };
    bool ok = true;
    for (std::size_t q = 0; q < questions; ++q) {
        const auto bars_back = static_cast<std::size_t>(asked[q].bars_back);
        const Stamp shift = asked[q].session == std::string("extended") ? early : 0;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            // No bar lies before the chart's first one.
            Period want{na<Stamp>(), na<Stamp>()};
            if (i >= bars_back) {
                // expectation corrected: so many periods from the bar's own -> the period N times so many trading dates
                // from the bar's own date, because TradingView counts dates. The two part where a year ends with a
                // shorter period: on 1 January, one step of "2D" back from it is recorded round the clock as 29
                // December, not as the 31st, the one day of the last period. On a share's hours it is the same.
                // With hours written in the call nothing is recorded, and a step goes from period to period there.
                const Stamp at = rows[i - bars_back].at;
                const int back = asked[q].periods_back;
                const bool written = asked[q].session[0] >= '0' && asked[q].session[0] <= '9';
                want = written ? *(holding(periods, at) - back)
                               : *holding(periods, (holding(dates, at) - days * back)->open);
                want.open -= shift;
                want.close -= shift;
            }
            const auto& got = rows[i].answers[q];
            if (got.open == want.open && got.close == want.close) continue;
            std::cerr << name << ", session \"" << asked[q].session << "\", bars_back " << bars_back
                      << ", timeframe_bars_back " << asked[q].periods_back << " FAIL at bar " << i << ", "
                      << rows[i].at << ": expected open/close " << want.open << '/' << want.close
                      << ", got " << got.open << '/' << got.close << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

bool check(const Market& market, int days, bool listed, const Market* other = nullptr) {
    const std::string name = std::string(market.name) + ", " + std::to_string(days) + "D"
        + (listed ? ", listed days" : "") + (other ? ", other symbol" : "");
    Reader reader;
    reader.timeframe = std::to_string(days) + "D";
    // The two words count the market's own dates.
    reader.questions = {{"", 0, 0}, {"", 1, 0}, {"", 0, -1}, {"", 0, 1}, {"", 0, 2}, {"", 0, 3},
                        {"regular", 0, 0}, {"extended", 0, 0}, {"extended", 0, 1}};
    // An always-open session argument changes nothing on a market that never closes.
    if (market.weekends)
        reader.questions.insert(reader.questions.end(),
            {{"24x7", 0, 0}, {"0000-0000:1234567", 0, 0}, {"24x7", 0, 1}});
    reader.set_syminfo_timezone(market.zone);
    reader.set_syminfo_session(market.hours);
    bool ready = reader.set_syminfo_string("tickerid", "TEST:A");
    if (market.early)
        ready = ready && reader.set_syminfo_string("regular_hours", market.hours)
            && reader.set_syminfo_string("extended_hours", extended_hours);
    if (listed) {
        // The year before the chart, whose periods the first bars step back to, and the chart's.
        std::vector<std::pair<Stamp, Stamp>> list;
        for (Stamp date = on(year_of(market.first) - 1, 1, 1); date < on(year_of(market.last) + 1, 1, 1); ++date)
            if (trades(market, date)) list.emplace_back(opening(market, date), ending(market, date, true));
        ready = ready && reader.set_symbol_calendar(list);
    } else if (!market.weekends) {
        for (const Stamp closed : holidays) {
            const auto date = native_calendar::native_civil_date(closed);
            const int key = static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
            ready = ready && strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&reader), key) == 0;
        }
    }

    std::vector<Bar> bars, daily;
    std::vector<Stamp> ends;
    std::size_t dates = 0;
    const auto print = [](Stamp at, std::size_t index) {
        const double price = 50 + static_cast<double>(index);
        return Bar{price, price, price, price, 1, at};
    };
    for (Stamp date = market.first; date <= market.last; ++date) {
        if (trades(market, date)) {
            if (!other) ++dates;
            for (Stamp at = opening(market, date); at < ending(market, date, listed); at += market.minutes * minute)
                bars.push_back(print(at, bars.size()));
        }
        if (other && trades(*other, date)) {
            ++dates;
            daily.push_back(print(opening(*other, date), daily.size()));
            ends.push_back(ending(*other, date, false));
        }
    }
    if (other) {
        reader.other = "TEST:B";
        ready = ready && reader.set_symbol_facts(reader.other, "timezone", other->zone)
            && reader.set_symbol_facts(reader.other, "session", other->hours)
            && reader.set_symbol_facts(reader.other, "session_kind", "regular")
            && reader.set_symbol_feed(reader.other, "1D", daily.data(), ends.data(), static_cast<int>(daily.size()));
    }
    const auto length = std::to_string(market.minutes);
    if (ready) reader.run(bars.data(), static_cast<int>(bars.size()), length, length);
    // The request can leave its last bar open.
    if (!ready || reader.last_run_status() || !reader.last_error().empty()
        || reader.chart.size() != bars.size() || reader.requested.size() + 1 < dates) {
        std::cerr << name << " NOT COMPARED: expected setup 1, status 0, no error, " << bars.size()
                  << " bars and at least " << dates - 1 << " requested; got " << ready << ", "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.chart.size() << " and " << reader.requested.size() << '\n';
        return false;
    }
    const Market& asked = other ? *other : market;
    const bool chart = compare(name, reader.chart, reader.questions.size(), reader.questions,
                               count_periods(market, days, listed, true), count_periods(market, 1, listed, true),
                               days, market.early);
    return compare(name + ", in a one-day request", reader.requested, 1, reader.questions,
                   count_periods(asked, days, listed, false), count_periods(asked, 1, listed, false), days, 0)
        && chart;
}
}  // namespace

int main() {
    const Stamp half = 30 * minute;
    const Market markets[] = {
        // 20 December is the 354th date of 2029, the last one of a period of two
        // and of one of three: both opened before the chart.
        {"round the clock", "24x7", "UTC", 0, 0, day, true, on(2029, 12, 20), on(2030, 1, 10), 240, 0},
        // The first periods of a year: a step back leads into the year before.
        {"by day", "0930-1600", "America/New_York", 5 * hour, 9 * hour + half, 16 * hour, false,
         on(2031, 1, 2), on(2031, 1, 31), 120, 5 * hour + half},
        {"overnight", "1700-1600", "America/New_York", 5 * hour, -7 * hour, 16 * hour, false,
         on(2031, 1, 2), on(2031, 1, 31), 240, 0},
    };
    bool ok = true;
    for (const int days : {2, 3}) {
        for (const auto& market : markets) {
            ok &= check(market, days, false);
            if (!market.weekends) ok &= check(market, days, true);
        }
        // A request counts the dates of its own symbol, weekends and holidays included.
        Market other = markets[0];
        other.first = markets[1].first;
        other.last = markets[1].last;
        ok &= check(markets[1], days, false, &other);
    }
    return ok ? 0 : 1;
}

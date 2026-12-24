#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

// "A stamp can also only date a whole trading day, as the midnight of another place does" (docs/pages/mtf.md). The
// exchange's weeks and months can be dated so, too, each by the date over there on which its first session opens. A
// market that opens on the evening before has that opening on the last date of the month before, and the midnight of
// this date lies inside the last session of that month. The run counted the new month from this session on. So the
// month before was over with the session ahead of it, and a chart of days showed its last price a session too early:
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end. With lookahead on, it
// sees the period that holds the chart bar's start" (the same page). Beside 0400-2000 the midnight that begins the very
// date of the first session lies inside the session before as well. No list tells the run its trading days here.
//
// It is the same where a midnight dates the days as well, each by its own date: the last day of the old month can have
// the very stamp of the new one then. The script goes on to read the stamp on file as the time of such a month.
//
// A month that begins behind a weekend was right, and so is each week: no session lies around such a stamp. Nothing
// moves where a month is stamped at its opening. And a month can really be cut at that midnight, with the trading of
// the evening behind it: its stamp lies inside its own first session then, and it stays as it was.
//
// The dates and the prices are made up: an hour opens at its number and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// From a Monday to a Friday. February, March, May and June begin in the middle of a week, April and July with a Sunday.
constexpr Stamp first_date = in_2029(1, 1), last_date = in_2029(7, 13);
// The Sundays on which the clocks go forward, in America and in London.
constexpr Stamp forward = in_2029(3, 11), forward_there = in_2029(3, 25);

struct Market {
    const char *zone, *hours;
    int opens, closes;  // in hours from the midnight of the date; an evening opens ahead of it
    int behind_utc;     // in winter
};
constexpr Market markets[]{{"America/New_York", "1700-1700", -7, 17, 5},
                           {"America/New_York", "1800-1700", -6, 17, 5},
                           {"America/Chicago", "1700-1600:23456", -7, 16, 6},
                           {"America/New_York", "0400-2000", 4, 20, 5}};
enum class Stamped { dated, at_opening, cut };
// Each day has the stamp of its opening, or of the midnight with which its date begins, in UTC or at the exchange, or
// that of the close an hour ahead of it.
enum class Days { at_openings, by_utc, by_exchange, at_closes };

struct Data {
    std::vector<Bar> days, weeks, months;
    std::set<Stamp> early;  // the stamps of months that lie inside the session before
};
// `london`: the other place is London, else it has the clock of UTC.
Data data_of(const Market& market, bool london, Stamped stamped, Days dated) {
    // The date over there at an hour of UTC, and the hour with which a date begins.
    const auto date_there = [&](Stamp utc) { return (utc + (london && utc > forward_there * 24 ? 1 : 0)) / 24; };
    const auto midnight = [&](Stamp date) { return date * 24 - (london && date > forward_there ? 1 : 0); };
    Data out;
    Stamp day = 0, week = 0, month = 0, traded = 0;
    int number = 0;
    const auto add = [&](std::vector<Bar>& bars, Stamp& before, Stamp its, Stamp stamp) {
        const double opens = number, closes = number + 0.5;
        if (bars.empty() || its != before) bars.push_back({opens, closes, opens, closes, 0, stamp * hour});
        before = its;
        bars.back().high = bars.back().close = closes;
        bars.back().volume += 1;
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        const Stamp monday = date - (date - first_date) % 7;
        if (date - monday > 4) continue;
        const Stamp here = date * 24 + market.behind_utc - (date <= forward ? 0 : 1);
        for (int at = market.opens; at < market.closes; ++at) {
            const auto by_clock = at < 0 ? date - 1 : date;
            const Stamp utc = date * 24 + at + market.behind_utc - (by_clock < forward ? 0 : 1);
            const Stamp there = date_there(utc), stamp = stamped == Stamped::at_opening ? utc : midnight(there);
            const auto civil = native_calendar::native_civil_date(stamped == Stamped::cut ? there : date);
            const Stamp first = native_calendar::native_civil_days(civil.year, civil.month, 1);
            ++number;
            add(out.days, day, date, dated == Days::at_openings ? utc : dated == Days::at_closes ? utc - 1
                                         : dated == Days::by_utc ? date * 24 : here);
            add(out.weeks, week, monday, stamp);
            // A cut at midnight leaves the first hours of the data to the year before.
            if (first >= first_date) {
                if (first != month && stamp <= traded) out.early.insert(stamp * hour);
                add(out.months, month, first, stamped == Stamped::cut ? midnight(first) : stamp);
            }
            traded = utc;
        }
    }
    return out;
}

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};
using Prices = std::pair<double, double>;  // the opening and the close of a bar
using Shown = std::pair<Prices, Stamp>;    // and its time

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<Prices> chart;
    std::vector<std::vector<Shown>> reads;  // of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shows;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) shows = {{bar.open, bar.close}, bar.timestamp};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, const std::vector<Request>& requests, bool made)
        : asked(requests), during(made), shown_(requests.size()) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    std::vector<Shown> shown_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) shown_[place] = {{bar.open, bar.close}, bar.timestamp};
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown_[i] = dynamic_cast<const Made&>(service.published(handle)).shows;
        }
        chart.emplace_back(bar.open, bar.close);
        reads.push_back(shown_);
    }
};

bool check(const Market& market, bool london, Stamped stamped, const std::string& timeframe, bool during,
           Days dated = Days::at_openings) {
    const auto data = data_of(market, london, stamped, dated);
    std::vector<Request> asked{{"M", false}, {"M", true}};
    if (timeframe == "1D") asked.insert(asked.end(), {{"W", false}, {"W", true}});
    const auto name = std::string(market.hours)
        + (stamped == Stamped::at_opening ? ", stamped at the openings"
               : std::string(stamped == Stamped::cut ? ", months cut at midnight" : ", dated by the clock")
                   + (london ? " in London" : " of UTC"))
        + (dated == Days::by_utc ? ", days dated by UTC" : dated == Days::by_exchange ? ", days dated here"
               : dated == Days::at_closes ? ", days stamped at the close ahead of them" : "")
        + ", a chart of " + timeframe + (during ? ", made while the script runs" : "");
    Script script(market, asked, during);
    const auto beside = [&](const char* requested, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(requested, bars.data(), static_cast<int>(bars.size()));
    };
    if (beside("W", data.weeks) && beside("M", data.months))
        script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", timeframe);
    if (!script.last_error().empty() || script.chart.size() < (timeframe == "1M" ? 6u : 25u)) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.chart.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t place = 0; place < asked.size(); ++place) {
        const Request& request = asked[place];
        std::size_t wrong = 0;
        // Nothing tells whether the bars with which the data end go on. The first month that is cut at midnight begins
        // inside the first chart bar.
        for (std::size_t at = stamped == Stamped::cut ? 1 : 0; at + 1 < script.chart.size(); ++at) {
            const auto& [opens, closes] = script.chart[at];
            const auto& [got, time] = script.reads[at][place];
            Prices want{0, 0};
            Stamp its_time = time;  // asked of such a month on a chart of days
            for (const Bar& bar : request.timeframe[0] == 'W' ? data.weeks : data.months) {
                if (request.ahead ? bar.open > opens : bar.close > closes) break;
                want = {bar.open, bar.close};
                its_time = timeframe == "1D" && data.early.count(bar.timestamp) ? bar.timestamp : time;
            }
            if ((got == want && time == its_time) || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << request.timeframe << '"'
                      << (request.ahead ? " with lookahead" : "") << " on the chart bar from " << opens << " to "
                      << closes << ": expected " << want.first << " to " << want.second << " at " << its_time
                      << ", got " << got.first << " to " << got.second << " at " << time;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.chart.size() - 1 << " chart bars\n";
    }
    return ok;
}

// With a night in front of the day Monday's session opens on Friday's evening, and behind days off on that of the last
// date that trades. So a week behind them can open on any day of the one before, and the other place dates it by that
// day. Where nobody told the run of the days off, such an evening counts for the date behind it, and only the price of
// the week tells what it opens. Then a request may wait for it, but it shows nothing early.
//
// The exchange can also date each week by the midnight of its own first date, a Thursday behind some days off. Nothing
// moves there.
enum class Weeks { told, untold, by_their_dates };

bool behind_days_off(Weeks dated, bool during) {
    const std::vector<Request> asked{{"W", false}, {"W", true}};
    Script script({"Etc/GMT-8", "1500-0500,0845-1345:23456", 0, 0, 0}, asked, during);
    const auto is_off = [&](Stamp date) {
        if (dated == Weeks::by_their_dates) return date >= in_2029(5, 14) && date <= in_2029(5, 16);
        return date == in_2029(3, 16) || (date >= in_2029(4, 18) && date <= in_2029(4, 27));
    };
    std::vector<Bar> days, weeks;
    bool ready = true;
    Stamp before = first_date - 3, week = 0;  // the last date that has traded, and the Monday of the last week
    for (Stamp date = first_date; date <= in_2029(6, 8); ++date) {
        const Stamp monday = date - (date - first_date) % 7;
        if (date - monday > 4) continue;
        if (is_off(date)) {
            const auto civil = native_calendar::native_civil_date(date);
            const auto written = static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
            if (dated != Weeks::untold) ready = script.add_session_holiday(written) && ready;
            continue;
        }
        const double opens = static_cast<double>(days.size() + 1), closes = opens + 0.5;
        // The evening opens at 07:00 UTC. In New York its date begins at 05:00 UTC, and from March on at 04:00.
        const Stamp there = before * 24 + (before < forward ? 5 : 4), here = date * 24 - 8;
        days.push_back({opens, closes, opens, closes, 1, (before * 24 + 7) * hour});
        if (weeks.empty() || monday != week)
            weeks.push_back({opens, closes, opens, closes, 0, (dated == Weeks::by_their_dates ? here : there) * hour});
        weeks.back().high = weeks.back().close = closes;
        weeks.back().volume += 1;
        before = date;
        week = monday;
    }
    if (ready && script.set_native_security_feed("W", weeks.data(), static_cast<int>(weeks.size())))
        script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    const auto name = std::string("weeks behind days off")
        + (dated == Weeks::told ? "" : dated == Weeks::untold ? " that nobody told" : ", dated by their first dates")
        + (during ? ", made while the script runs" : "");
    if (!script.last_error().empty() || script.chart.size() != days.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days.size() << " chart bars and no error, got "
                  << script.chart.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t place = 0; place < asked.size(); ++place)
        for (std::size_t at = 0; at + 1 < script.chart.size(); ++at) {
            const auto& [opens, closes] = script.chart[at];
            const auto& [got, time] = script.reads[at][place];
            Prices want{0, 0};
            Stamp its_time = time;
            for (const Bar& bar : weeks) {
                if (asked[place].ahead ? bar.open > opens : bar.close > closes) break;
                want = {bar.open, bar.close};
                if (dated == Weeks::told) its_time = bar.timestamp;
            }
            if (dated == Weeks::untold ? got <= want : got == want && time == its_time) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"W\"" << (asked[place].ahead ? " with lookahead" : "")
                      << " on the chart bar from " << opens << " to " << closes << ": expected " << want.first << " to "
                      << want.second << " at " << its_time << ", got " << got.first << " to " << got.second << " at "
                      << time << '\n';
        }
    return ok;
}

// A place far to the east begins a date still ahead of the last session in front of it: the midnight of Sydney lies at
// 8:00 in New York, and from April on at 10:00, on the date before. So the first two months that begin in the middle of
// a week have stamps around which no session lies, and the next one to open is the last of the month before.
bool dated_far_to_the_east(bool during) {
    const std::vector<Request> asked{{"M", false}, {"M", true}};
    Script script({"America/New_York", "0930-1600", 0, 0, 0}, asked, during);
    std::vector<Bar> days, months;
    int month = 0;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((date - first_date) % 7 > 4) continue;
        const double opens = static_cast<double>(days.size() + 1), closes = opens + 0.5;
        // The clocks go back in Sydney on 1 April.
        const Stamp here = date * 24 + (date < forward ? 14 : 13);
        const Stamp there = date * 24 - (date <= in_2029(4, 1) ? 11 : 10);
        days.push_back({opens, closes, opens, closes, 1, here * hour + hour / 2});
        const int its = native_calendar::native_civil_date(date).month;
        if (its != month) months.push_back({opens, closes, opens, closes, 0, there * hour});
        months.back().high = months.back().close = closes;
        months.back().volume += 1;
        month = its;
    }
    if (script.set_native_security_feed("M", months.data(), static_cast<int>(months.size())))
        script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    const auto name = std::string("0930-1600, dated by the clock in Sydney")
        + (during ? ", made while the script runs" : "");
    if (!script.last_error().empty() || script.chart.size() != days.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << days.size() << " chart bars and no error, got "
                  << script.chart.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t place = 0; place < asked.size(); ++place)
        for (std::size_t at = 0; at + 1 < script.chart.size(); ++at) {
            const auto& [opens, closes] = script.chart[at];
            const auto& got = script.reads[at][place].first;
            Prices want{0, 0};
            for (const Bar& bar : months)
                if (asked[place].ahead ? bar.open <= opens : bar.close <= closes) want = {bar.open, bar.close};
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"M\"" << (asked[place].ahead ? " with lookahead" : "")
                      << " on the chart bar from " << opens << " to " << closes << ": expected " << want.first << " to "
                      << want.second << ", got " << got.first << " to " << got.second << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool during : {false, true}) {
            for (const bool london : {false, true}) {
                for (const char* const timeframe : {"1D", "1W", "1M"})
                    ok &= check(market, london, Stamped::dated, timeframe, during);
                ok &= check(market, london, Stamped::cut, "1D", during);
                for (const Days dated : {Days::by_utc, Days::by_exchange})
                    if (market.opens < 0) ok &= check(market, london, Stamped::dated, "1D", during, dated);
                if (market.opens + 24 == market.closes + 1)
                    ok &= check(market, london, Stamped::dated, "1D", during, Days::at_closes);
            }
            ok &= check(market, false, Stamped::at_opening, "1D", during);
        }
    for (const Weeks dated : {Weeks::told, Weeks::untold, Weeks::by_their_dates})
        for (const bool during : {false, true}) ok &= behind_days_off(dated, during);
    for (const bool during : {false, true}) ok &= dated_far_to_the_east(during);
    return ok ? 0 : 1;
}

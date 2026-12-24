#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The daily bars of a chart can be cut at the midnight of another place, inside the trading of their own market or in
// a pause of it, and the exchange's weeks and months (strategy_set_native_security_feed) with them. "A week or a month
// that opens with the day at its stamp and closes with the one in front of the next stamp lasts from stamp to stamp,
// also on a chart of weeks or months that the run joins from these days" (docs/pages/mtf.md).
//
// Where a night lies apart from the day, a week from Monday noon to Monday noon ends with the bar of Monday's morning,
// which is stamped on the Sunday. The list of all trading days has Friday's evening, the weekend and Monday in one
// stretch. By the list that bar counted for the next week, and Friday's bar, as the last one, showed the week with
// prices from behind the weekend. The exchange's own week opens on Friday's evening. In a file that is cut at 13:00 it
// has the stamp of Friday 13:00, which the hours count for the week before. So a chart of weeks showed the next one.
//
// A place with a summer time cuts at 12:00 then. The day from Friday noon on begins with the last hour of the old week,
// and it is the day in which that week is over. And whole days can have the stamp of such a midnight on the evening
// before their dates. By a list of all trading days each counted for the date of its stamp, and a week waited for the
// day behind its last one.
//
// Nothing on file ends the last bar. The exchange's own August, stamped on 29 July at 13:00, lasts up to its last
// session and not only to the 29th of August. And a week that is cut on Monday "also ends with its own last session,
// such as Friday's, if the data end there and it is made of them" (the same page).
//
// Where a market opens on a Sunday's evening, the week begins with the day that is stamped on this Sunday ahead of the
// evening, or on the Saturday. Hours that name no days have a session around such a stamp, too, but nothing trades
// there. So it cuts none, and each week is over with its Friday. With a pause of an hour such a file can be cut inside
// a session in one half of the year and at the close in the other. There a month is over with its last close and not
// with the opening behind the pause, or a chart of months shows the one before.
//
// The list can begin later than the data, inside a month, and it can end with them, inside a week and a month that go
// on in the file. In front of it and behind it the hours tell the dates. So nothing is over because the list ends.
//
// Nor is anything cut where each day is stamped at its opening. By the hours a Saturday of which nobody has told the
// run counts for the Monday behind it, and so both of them lie in one week, though the week on file ends between them.
//
// The dates and the prices are made up. The market trades in pieces of a quarter of an hour or of an hour, and the k-th
// one trades at k. So the close of a longer bar is the number of its last piece.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first = on(7, 4), last = on(10, 28);  // a Monday and a Friday, and the first of August is a Monday
constexpr Stamp summer = on(8, 14);                   // a Sunday, from which on the other place has another clock
constexpr Stamp whole_day = 1440;                     // in minutes, as every time here
// The exchange's clock is eight hours ahead of UTC.
constexpr Stamp local(Stamp minutes) { return (minutes - 480) * 60'000; }

struct Market {
    const char* hours;
    int evening, night_ends, opens, closes;  // from the midnight of the date on which each part opens
    bool every_day = false;
    bool day_before = false;  // a night opens on the date before its own, and not on the last one that traded
};
constexpr Market markets[]{{"1500-0500,0845-1345:23456", 900, 1740, 525, 825},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825},
                           {"1700-0100,0900-1500:23456", 1020, 1500, 540, 900}};
// Without a night apart.
constexpr Market early{"0400-2000", 0, 0, 240, 1200}, clock_round{"24x7", 0, 0, 0, 1440, true};
// From a Sunday's evening on, with an hour's pause and without one.
constexpr Market from_sunday{"1700-1600:23456", 1020, 2400, 960, 960, false, true};
constexpr Market without_pause{"1700-1700", 1020, 2460, 1020, 1020, false, true};
constexpr int cuts[]{720, 780, 840, 0};  // the time of the day, the third one behind the close of the first market

// What the bars hold. `cut`: a day has what trades between two cuts, and a week has its days, each with the date of
// its stamp. `next_date`: the same, and each day has the date on which it ends. `own_weeks`: such days, but each week
// has the trading of its own dates. `dated`: each day has that, too, and only its stamp is the time of the cut, on the
// evening before its date.
enum class Holds { cut, next_date, own_weeks, dated };
// From which bars the run makes which chart. The days can also come beside weeks, as an auxiliary feed.
enum class From { days, weeks_and_days };
struct Case {
    const Market& market;
    int cut, piece;  // when the days are cut, and the length of a piece of trading
    Holds holds;
    bool listed, days_on_file;
    From from = From::days;
    const char* chart = "1D";
    std::vector<Stamp> off = {};  // the list tells them
    int summer_cut = 0;           // the other cut from that Sunday on
    Stamp lost = 0;               // the Monday of a week for which the chart's rows have no day, though the file has it
    Stamp data_end = last;        // the last date with data
    Stamp listed_from = first;    // the first date on the list
    bool goes_on = false;         // the file goes on behind the data, and the list ends with them
};

struct Piece {
    Stamp time, date;  // when it opens, and the trading day for which it counts
};
// A bar with the numbers of its first piece and its last one.
struct Held {
    Stamp stamp;
    int first_piece, last_piece;
};

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double close = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) close = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const std::vector<Ask> asks;
    std::vector<std::vector<double>> looks;  // by chart bar: the close that each request shows, 0 before its first one
    std::vector<Held> bars;                  // of the chart

    Script(const char* hours, std::vector<Ask> asked) : asks(std::move(asked)), now_(asks.size()) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i)
            if (!asks[i].made)
                register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) now_[at] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (!asks[i].made) continue;
            const std::string timeframe = asks[i].timeframe;
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).close;
        }
        looks.push_back(now_);
        bars.push_back({bar.timestamp, static_cast<int>(bar.open), static_cast<int>(bar.close)});
    }

    std::vector<double> now_;
};

// Which week or month holds this date.
Stamp period_of(char unit, Stamp date) {
    return unit == 'W' ? date - weekday(date) : native_calendar::native_civil_date(date).month;
}

bool check(const Case& run) {
    const auto& market = run.market;
    const auto trades = [&](Stamp date) {
        return (market.every_day || weekday(date) < 5)
            && std::find(run.off.begin(), run.off.end(), date) == run.off.end();
    };
    std::vector<Piece> pieces;
    std::vector<std::pair<Stamp, Stamp>> list;
    // The list goes on behind the data. A night opens on the evening of the last date that traded.
    for (auto date = first, evening = first - 3; date <= run.data_end + 14; ++date) {
        if (!trades(date)) continue;
        const auto opened = (market.day_before ? date - 1 : evening) * whole_day, day = date * whole_day;
        const std::pair<Stamp, Stamp> parts[]{{opened + market.evening, opened + market.night_ends},
                                              {day + market.opens, day + market.closes}};
        const bool night = parts[0].first < parts[0].second;
        if (run.listed_from <= date && (date <= run.data_end || !run.goes_on))
            list.emplace_back(local(parts[night ? 0 : 1].first), local(parts[1].second));
        evening = date;
        if (date > run.data_end && !run.goes_on) continue;
        for (const auto& [opens, closes] : parts)
            for (auto time = opens; time < closes; time += run.piece) pieces.push_back({time, date});
    }
    // The day that holds a piece, by the date of its stamp.
    const auto cut_on = [&](Stamp date) { return run.summer_cut && date >= summer ? run.summer_cut : run.cut; };
    const auto day_of = [&](const Piece& piece) {
        const auto date = piece.time / whole_day;
        if (run.holds == Holds::dated) return piece.date - 1;
        return piece.time % whole_day < cut_on(date) ? date - 1 : date;
    };
    // The bars of the pieces that `period` names alike, each with the stamp of the day that holds its first one.
    const auto joined = [&](const auto& period) {
        std::vector<Held> bars;
        for (std::size_t at = 0; at < pieces.size(); ++at) {
            const int number = static_cast<int>(at) + 1;
            const auto day = day_of(pieces[at]);
            if (!at || period(pieces[at]) != period(pieces[at - 1]))
                bars.push_back({local(day * whole_day + cut_on(day)), number, 0});
            bars.back().last_piece = number;
        }
        return bars;
    };
    const auto longer = [&](char unit) {
        return joined([&, unit](const Piece& piece) {
            return period_of(unit, run.holds == Holds::cut ? day_of(piece)
                                 : run.holds == Holds::next_date ? day_of(piece) + 1 : piece.date);
        });
    };
    const auto bars_of = [](const std::vector<Held>& all) {
        std::vector<Bar> bars;
        for (const auto& [stamp, first_piece, last_piece] : all) {
            const double open = first_piece, close = last_piece;
            bars.push_back({open, close, open, close, close - open + 1, stamp});
        }
        return bars;
    };
    const auto weeks = longer('W'), months = longer('M');
    const auto days = bars_of(joined(day_of));
    auto rows = run.from == From::days ? days : bars_of(weeks);
    if (run.lost)
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Bar& day) {
            return local((run.lost - 1) * whole_day) <= day.timestamp
                && day.timestamp < local((run.lost + 5) * whole_day);
        }), rows.end());
    // The last row ends with the cut on the last date with data.
    if (run.goes_on)
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Bar& day) {
            return local(run.data_end * whole_day + run.cut) <= day.timestamp;
        }), rows.end());
    const char* const input = run.from == From::days ? "1D" : "1W";

    // Beside weeks that are the run's own rows only the months are bars on file.
    std::vector<Ask> asks;
    for (const char* const timeframe : {"W", "M"})
        for (const bool ahead : {false, true})
            for (const bool made : {false, true}) {
                const std::string asked = timeframe, chart = run.chart;
                const bool on_file = run.from != From::weeks_and_days || asked == "M";
                // A chart of months has no request of weeks, and one of two weeks only asks which of them is over.
                const bool fits = asked == "M" || (chart != "1M" && (chart != "2W" || !ahead));
                // A chart of weeks counts the day that is stamped on a Sunday ahead of the evening for the week before,
                // and one of months the last day of a month that begins ahead of its close. There only the plainest
                // request of the chart's own timeframe asks which bar on file is over.
                const bool alike = chart != "1" + asked || !market.day_before || (!ahead && !made);
                if (on_file && fits && alike) asks.push_back({timeframe, ahead, made});
            }
    auto name = std::string("[") + market.hours + ", cut at " + std::to_string(run.cut / 60) + ":00"
        + (run.summer_cut ? " and " + std::to_string(run.summer_cut / 60) + ":00 in summer, " : ", ")
        + (run.holds == Holds::cut ? "weeks of these days, "
           : run.holds == Holds::next_date ? "weeks of the days by their ends, "
           : run.holds == Holds::own_weeks ? "the exchange's own weeks, " : "whole days with that stamp, ")
        + (run.listed ? "told of all trading days" : "nothing told") + (run.days_on_file ? ", days on file" : "")
        + ", chart " + run.chart + " of " + input + (run.from == From::weeks_and_days ? " beside days" : "")
        + (run.off.empty() ? "" : ", with days off") + (run.lost ? ", without the days of one week" : "")
        + (run.listed_from == first ? "" : ", the list from a Thursday on")
        + (run.data_end == last ? "" : run.goes_on ? ", the list up to a Wednesday" : ", up to the end of August")
        + "] ";
    Script script(market.hours, asks);
    const auto hand_in = [&](const char* timeframe, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    if ((!run.listed || script.set_symbol_calendar(list)) && (!run.days_on_file || hand_in("D", days))
        && (run.from != From::weeks_and_days
            || script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        && (run.from == From::weeks_and_days || hand_in("W", bars_of(weeks))) && hand_in("M", bars_of(months)))
        script.run(rows.data(), static_cast<int>(rows.size()), input, run.chart);
    if (!script.last_error().empty() || script.looks.size() < 3) {
        std::cerr << "NOT COMPARED " << name << "expected chart bars and no error, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const bool of_weeks = run.chart != std::string("1D");
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        const auto& all = ask.timeframe == std::string("M") ? months : weeks;
        // Nothing tells whether the last chart bar ends its week and its month, if the file ends there. The first week
        // or month of a chart can open ahead of the data, and with lookahead it shows what is there at its opening.
        // But a week on file that goes on up to its cut is over with its Friday, if the data end there.
        const bool ends_there = run.holds == Holds::cut && run.listed && !of_weeks && !ask.ahead
            && ask.timeframe == std::string("W") && weekday(run.data_end) == 4
            && std::string(market.hours).find(':') != std::string::npos;
        const auto asked = script.looks.size() - (run.goes_on || ends_there ? 0 : 1);
        for (std::size_t bar = of_weeks && ask.ahead ? 1 : 0; bar < asked; ++bar) {
            // Without lookahead the last bar that is over by the end of the chart bar, else the one that holds its
            // first piece.
            const Held& chart = script.bars[bar];
            std::size_t found = 0;
            for (const Held& held : all)
                found += ask.ahead ? held.first_piece <= chart.first_piece : held.last_piece <= chart.last_piece;
            // The data begin with an evening, and in weeks of such days that is the end of one from before. What is
            // shown of that one isn't asked here.
            if (ask.ahead && found == 1 && run.holds == Holds::cut) continue;
            const auto close_of = [&](std::size_t count) { return count ? double(all[count - 1].last_piece) : 0.0; };
            // A chart of weeks can begin with the day from ahead of a Sunday's evening alone. While no week on file is
            // over, that chart bar shows itself.
            const bool itself = !found && market.day_before && run.chart == std::string("1") + ask.timeframe;
            const double got = script.looks[bar][request], want = itself ? chart.last_piece : close_of(found);
            if (got == want) continue;
            std::cerr << "FAIL " << name << '"' << ask.timeframe << '"' << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", first on chart bar " << bar << " of the pieces "
                      << chart.first_piece << " to " << chart.last_piece << ": expected " << want << ", got " << got
                      << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// Days with the stamps of their openings, among them the one of Saturday, 9 July, on Friday's evening. The next one
// opens at `next`: with that Saturday's evening in front of a Monday off, or on a Monday without a night.
bool cuts_none_behind_a_saturday(Stamp next) {
    std::vector<Bar> days;
    for (const Stamp date : {on(7, 1), on(7, 4), on(7, 5), on(7, 6), on(7, 7), on(7, 8), Stamp{0}, on(7, 12), on(7, 13),
                             on(7, 14), on(7, 15)}) {
        const double open = 2.0 * static_cast<double>(days.size()) + 1, close = open + 1;
        days.push_back({open, close, open, close, 1, local(date ? date * whole_day + 900 : next)});
    }
    const auto week = [&](std::size_t from, std::size_t until) {
        const double open = days[from].open, close = days[until - 1].close;
        return Bar{open, close, open, close, double(until - from), days[from].timestamp};
    };
    const std::vector<Bar> weeks{week(0, 6), week(6, 10), week(10, 11)};
    const auto cut = internal::cut_with_days(weeks, weeks, CalendarPeriod::WEEK, days.data(), days.size(), "Etc/GMT-8",
                                             markets[0].hours);
    if (cut.begins.empty()) return true;
    std::cerr << "FAIL days that are stamped at their openings count as cut behind a Saturday\n";
    return false;
}
}  // namespace

int main() {
    const std::vector<Stamp> off{on(7, 15), on(8, 22)};  // a Friday and a Monday
    const auto &night = markets[0];
    constexpr auto own = Holds::own_weeks;
    bool ok = true;
    for (const bool listed : {false, true})
        for (const bool days_on_file : {false, true}) {
            for (const Market& market : markets)
                for (const int cut : cuts) {
                    ok &= check({market, cut, 15, Holds::cut, listed, days_on_file});
                    if (listed) ok &= check({market, cut, 15, Holds::cut, listed, days_on_file, From::days, "1D", off});
                }
            // The last hour of a day begins at 12:45. So a cut at 13:00 has all hours of a trading day on one side.
            for (const char* const chart : {"1D", "1W", "2W", "1M"})
                ok &= check({night, 780, 60, own, listed, days_on_file, From::days, chart});
            for (const char* const chart : {"1D", "1W"})
                ok &= check({night, 780, 60, own, listed, days_on_file, From::days, chart, {}, 720});
        }
    for (const bool listed : {false, true}) {
        ok &= check({night, 780, 60, own, listed, false, From::weeks_and_days, "1W"});
        ok &= check({night, 780, 60, own, listed, false, From::days, "1D", {}, 720, on(8, 22)});
        ok &= check({night, 780, 60, own, listed, false, From::days, "1D", {}, 0, 0, on(8, 31)});
        for (const char* const chart : {"1D", "1W"}) {
            ok &= check({from_sunday, 900, 60, Holds::next_date, listed, false, From::days, chart});
            ok &= check({without_pause, 960, 60, Holds::next_date, listed, false, From::days, chart});
        }
        ok &= check({without_pause, 1080, 60, own, listed, false, From::days, "1W"});
        ok &= check({from_sunday, 960, 60, Holds::next_date, listed, false, From::days, "1M", {}, 900});
    }
    ok &= check({night, 780, 60, own, true, false, From::days, "1W", off});
    ok &= check({night, 780, 15, Holds::cut, true, false, From::days, "1D", {}, 0, 0, last, on(8, 11)});
    ok &= check({night, 780, 15, Holds::cut, true, false, From::days, "1D", {}, 0, 0, on(8, 17), first, true});
    for (const Stamp next : {on(7, 9) * whole_day + 900, on(7, 11) * whole_day + 525})
        ok &= cuts_none_behind_a_saturday(next);
    // The midnight of a place ahead of the market.
    ok &= check({early, 1080, 60, Holds::dated, true, false});
    ok &= check({clock_round, 1380, 60, Holds::dated, true, false});
    return ok ? 0 : 1;
}

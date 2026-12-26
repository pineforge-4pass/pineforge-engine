#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

// A Friday closes at 12:30 instead of 15:30, and its file goes on behind that close with the rows of
// 12:30, 12:45, 14:45 and 15:00. The chart bar that reaches the close ends every requested bar that
// opened before it. One of whole hours has all rows of its hours, also those behind the close, and
// later ones follow, each over at the end of its hours. So do bars of 15 minutes. A bar of any other
// length, a day, several days and a week have only rows that open before the close, and none of 30, 45
// or 90 minutes follows (docs/pages/timeframes.md, "Holidays and dates with hours of their own"). That
// rule was recorded on TradingView for regular hours in one piece within one date. On other hours a bar
// of whole hours ends at the close as well, unless it has lookahead (the same page). The tables are
// worked out from these rules for a market, dates, rows and prices that are made up: how many minutes
// the requested bar opens and ends from the chart bar's opening, and the row whose close it has. A
// price names its row: 151215 is that of the 15th at 12:15.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int friday = 15, monday = 18;  // of June 2035
constexpr int opens = 540, early = 750, closes = 930;

constexpr Stamp at(int date, int time) {
    return (native_calendar::native_civil_days(2035, 6, date) * 1440 + time) * minute;
}

// Rows of `width` minutes from `first` on, and Friday's late ones. The file begins with a whole week.
// This Friday is the 120th weekday of its year, so two days and three days end with it as well. With
// `prints` each other date has one more row at its close.
std::vector<Bar> rows_of(int width, int first, const std::vector<int>& late, bool prints = false) {
    std::vector<Bar> rows;
    for (const int date : {4, 5, 6, 7, 8, 11, 12, 13, 14, friday, monday}) {
        std::vector<int> times;
        for (int time = first; time < (date == friday ? early : closes); time += width) times.push_back(time);
        if (date == friday) times.insert(times.end(), late.begin(), late.end());
        else if (prints) times.push_back(closes);
        for (const int time : times) {
            const double price = date * 10'000 + time / 60 * 100 + time % 60;
            rows.push_back({price, price, price, price, 1, at(date, time)});
        }
    }
    return rows;
}
const std::vector<int> late_quarters{750, 765, 885, 900};

// Rows of 5 minutes for those of 15, at the same prices. Without `late` they end at Friday's close.
std::vector<Bar> thirds_of(const std::vector<Bar>& quarters, bool late) {
    std::vector<Bar> thirds;
    for (const Bar& row : quarters)
        for (int part = 0; part < 3; ++part) {
            if (!late && row.timestamp >= at(friday, early) && row.timestamp < at(monday, 0)) continue;
            thirds.push_back(row);
            thirds.back().timestamp += part * 5 * minute;
        }
    return thirds;
}

struct Ask {
    const char* timeframe;
    bool ahead = false;  // lookahead
    bool array = false;
    bool ends = false;   // the table has its end, too
    bool gaps = false;
};

// The opening of a chart bar, how long it lasts where that is asked, and what each request shows there.
struct Line {
    int date, time, lasts;
    std::vector<std::string> shows;
};

struct Script final : source::PineStrategyHost {
    struct Shown {
        Stamp opens, ends;
        double close;
    };
    struct Read {
        Stamp ends;
        std::vector<std::string> shows;
    };
    const std::vector<Ask>& asks;
    const std::vector<Bar>& rows;           // the run's input
    std::vector<std::vector<Shown>> shown;  // by request, and those made during the run behind these
    std::vector<std::optional<source::PineRuntimeSecurityCursor>> made;
    std::uint64_t fed = 0;
    std::map<Stamp, Read> reads;  // by the chart bar's opening

    Script(const std::vector<Ask>& list, const std::vector<Bar>& input)
        : asks(list), rows(input), shown(2 * list.size()), made(list.size()) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1530");
        runtime_contexts().enable_history();
    }
    void take(std::size_t place, const Ask& ask, int element, const Bar& bar, bool complete) {
        auto& bars = shown[place];
        // A generated script puts whatever comes for an array into it.
        if (ask.array ? element == 0 : complete || ask.ahead) bars.clear();
        else if (!ask.array) return;
        bars.push_back({bar.timestamp, time_close(), bar.close});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (asks[i].array) register_security_lower_tf_eval(static_cast<int>(i), asks[i].timeframe, input_tf_);
            else register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, asks[i].gaps);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        take(i, asks[i], security_lower_tf_sub_bar_index(id), bar, complete);
    }
    void clear_security(int id) override { shown[static_cast<std::size_t>(id)].clear(); }
    void on_source_bar(const Bar& bar) override {
        const auto given = std::min<std::uint64_t>(runtime_security_frontier(), rows.size());
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            auto& cursor = made[i];
            if (!cursor)
                cursor.emplace(make_runtime_security_cursor(ask.timeframe, ask.ahead, ask.gaps, ask.array, false));
            const auto place = asks.size() + i;
            const auto takes = [&](const Bar& requested, bool complete) {
                take(place, ask, cursor->sub_bar_index, requested, complete);
            };
            const auto begins = [&] { if (ask.array || ask.gaps) shown[place].clear(); };
            for (auto row = fed; row < given; ++row) cursor->feed({rows[row], row, row + 1}, takes, begins);
            // A chart bar can have no row. The event behind the rows tells the request of it.
            cursor->feed({{}, given, given, false}, takes, begins);
        }
        fed = given;
        auto& read = reads[bar.timestamp];
        read.ends = chart_time_close();
        for (std::size_t i = 0; i < shown.size(); ++i)
            read.shows.push_back(told(asks[i % asks.size()], shown[i], bar.timestamp));
    }
    static std::string told(const Ask& ask, const std::vector<Shown>& bars, Stamp from) {
        std::string text = ask.array ? std::to_string(bars.size()) : "";
        for (const auto& bar : bars) {
            if (!text.empty()) text += ' ';
            text += std::to_string((bar.opens - from) / minute) + '/';
            if (ask.ends) text += std::to_string((bar.ends - from) / minute) + '/';
            text += std::to_string(static_cast<long long>(bar.close));
        }
        return text;
    }
};

// Who says that Friday closes at 12:30: hours of its own, the list of all trading days, or both.
enum class Told { hours, list, both };
const char* name_of(Told told) {
    return told == Told::hours ? "its own hours" : told == Told::list ? "the list of all trading days"
                                                                      : "its own hours and the list";
}

bool tell(Script& script, Told told, const char* own = "0900-1230", int until = early) {
    if (told != Told::list && !script.add_session_correction(20350615, own)) return false;
    if (told == Told::hours) return true;
    SessionDates days;
    for (const int date : {4, 5, 6, 7, 8, 11, 12, 13, 14, 15, 18, 19, 20, 21, 22})
        days.emplace_back(at(date, opens), at(date, date == friday ? until : closes));
    return script.set_symbol_calendar(days);
}

bool same(const std::string& name, const Script& script, bool played, const std::vector<Line>& want) {
    if (!played || script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run without an error, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    // When the requested bar of a column opens that a line shows.
    const auto opening = [](const Line& line, std::size_t column) {
        return at(line.date, line.time) + std::atoi(line.shows[column].c_str()) * minute;
    };
    bool ok = true;
    for (std::size_t n = 0; n < want.size(); ++n) {
        const Line& line = want[n];
        const auto where = name + ", chart bar " + std::to_string(line.date) + " June "
            + std::to_string(line.time / 60) + ':' + (line.time % 60 < 10 ? "0" : "") + std::to_string(line.time % 60);
        const auto read = script.reads.find(at(line.date, line.time));
        if (read == script.reads.end()) {
            std::cerr << "FAIL [" << where << "]: expected this chart bar, got none\n";
            ok = false;
            continue;
        }
        const auto lasts = (read->second.ends - read->first) / minute;
        if (line.lasts && lasts != line.lasts) {
            std::cerr << "FAIL [" << where << "]: expected it to last " << line.lasts << " minutes, got " << lasts
                      << '\n';
            ok = false;
        }
        for (std::size_t i = 0; i < read->second.shows.size(); ++i) {
            const auto request = i % script.asks.size(), column = request % line.shows.size();
            const Ask& ask = script.asks[request];
            const auto& got = read->second.shows[i];
            auto wanted = line.shows[column];
            // With gaps on only the chart bar that takes a requested bar first shows it. The lines
            // stand for chart bars that follow each other, so the one before tells which that is.
            if (ask.gaps && n == 0) continue;
            if (ask.gaps && opening(line, column) == opening(want[n - 1], column)) wanted.clear();
            if (got == wanted) continue;
            std::cerr << "FAIL [" << where << "] " << ask.timeframe << (ask.ahead ? ", lookahead" : "")
                      << (ask.gaps ? ", gaps" : "") << (ask.array ? ", array" : "")
                      << (i < script.asks.size() ? "" : ", made during the run")
                      << ": expected '" << wanted << "', got '" << got << "'\n";
            ok = false;
        }
    }
    return ok;
}

// Longer requests on the chart of 15 minutes, where each late row is a chart bar. The one of 12:15
// reaches the close and shows the hour with the rows of 12:30 and 12:45 already. A live run can't: it
// shows what has come by then (docs/pages/mtf.md), and each later row of the hour as it comes.
const std::vector<Ask> longer{{"30", false, false, true}, {"60", false, false, true}, {"90", false, false, true},
                              {"240", false, false, true}, {"D", false, false, true}, {"60", true, false, true},
                              {"240", true, false, true}, {"W"}, {"2D"}, {"3D"}};
// The same once more with gaps on.
std::vector<Ask> and_with_gaps(std::vector<Ask> asks) {
    for (std::size_t i = 0, plain = asks.size(); i < plain; ++i) {
        asks.push_back(asks[i]);
        asks.back().gaps = true;
    }
    return asks;
}
const std::vector<Ask> longer_and_gaps = and_with_gaps(longer);

const std::vector<Line> on_quarters{
    {friday, 720, 15, {"-30/0/151145", "-60/0/151145", "-90/0/151145", "-1380/-1230/141515", "-1620/-1230/141515",
                       "0/30/151245", "-180/30/151245", "-16020/81515", "-4500/131515", "-10260/121515"}},
    {friday, 735, 15, {"-15/15/151215", "-15/15/151245", "-15/15/151215", "-195/15/151245", "-195/15/151215",
                       "-15/15/151245", "-195/15/151245", "-5955/151215", "-1635/151215", "-3075/151215"}},
    {friday, 750, 15, {"-30/0/151215", "-30/0/151245", "-30/0/151215", "-210/0/151245", "-210/0/151215",
                       "-30/0/151245", "-210/0/151245", "-5970/151215", "-1650/151215", "-3090/151215"}},
    {friday, 765, 15, {"-45/-15/151215", "-45/-15/151245", "-45/-15/151215", "-225/-15/151245", "-225/-15/151215",
                       "-45/-15/151245", "-225/-15/151245", "-5985/151215", "-1665/151215", "-3105/151215"}},
    {friday, 885, 15, {"-165/-135/151215", "-45/15/151445", "-165/-135/151215", "-345/-135/151245",
                       "-345/-135/151215", "-45/15/151445", "-105/135/151500", "-6105/151215", "-1785/151215",
                       "-3225/151215"}},
    {friday, 900, 15, {"-180/-150/151215", "-60/0/151445", "-180/-150/151215", "-360/-150/151245",
                       "-360/-150/151215", "0/60/151500", "-120/120/151500", "-6120/151215", "-1800/151215",
                       "-3240/151215"}},
    {monday, 540, 15, {"-4140/-4110/151215", "-3960/-3900/151500", "-4140/-4110/151215", "-4080/-3840/151500",
                       "-4320/-4110/151215", "0/60/180945", "0/240/181245", "-10080/151215", "-5760/151215",
                       "-7200/151215"}},
};
const std::vector<Line> on_live_quarters{
    {friday, 720, 15, {"-30/0/151145", "-60/0/151145", "-90/0/151145", "-1380/-1230/141515", "-1620/-1230/141515",
                       "0/30/151200", "-180/30/151200", "-16020/81515", "-4500/131515", "-10260/121515"}},
    {friday, 735, 15, {"-15/15/151215", "-15/15/151215", "-15/15/151215", "-195/15/151215", "-195/15/151215",
                       "-15/15/151215", "-195/15/151215", "-5955/151215", "-1635/151215", "-3075/151215"}},
    {friday, 750, 15, {"-30/0/151215", "-30/0/151230", "-30/0/151215", "-210/0/151230", "-210/0/151215",
                       "-30/0/151230", "-210/0/151230", "-5970/151215", "-1650/151215", "-3090/151215"}},
    {friday, 765, 15, {"-45/-15/151215", "-45/-15/151245", "-45/-15/151215", "-225/-15/151245", "-225/-15/151215",
                       "-45/-15/151245", "-225/-15/151245", "-5985/151215", "-1665/151215", "-3105/151215"}},
    {friday, 885, 15, {"-165/-135/151215", "-45/15/151445", "-165/-135/151215", "-345/-135/151245",
                       "-345/-135/151215", "-45/15/151445", "-105/135/151445", "-6105/151215", "-1785/151215",
                       "-3225/151215"}},
    {friday, 900, 15, {"-180/-150/151215", "-60/0/151445", "-180/-150/151215", "-360/-150/151245",
                       "-360/-150/151215", "0/60/151500", "-120/120/151500", "-6120/151215", "-1800/151215",
                       "-3240/151215"}},
    {monday, 540, 15, {"-4140/-4110/151215", "-3960/-3900/151500", "-4140/-4110/151215", "-4080/-3840/151500",
                       "-4320/-4110/151215", "0/60/180900", "0/240/180900", "-10080/151215", "-5760/151215",
                       "-7200/151215"}},
};

// The chart's bars are the run's input, over history or live, or they are handed in beside an input of
// 5 minutes (strategy_set_chart_bars in pineforge.h), or a feed of 5 minutes lies beside them. The
// finer rows go on behind the close like the chart's bars, or they end there. "A chart bar for which the
// run holds no finer bar counts as one bar itself in every request of a longer timeframe": beside a feed,
// and beside an input with the bar magnifier on (docs/pages/mtf.md).
enum class Quarters { history, live, handed_in, without_input, beside, without_rows };

bool longer_requests(Told told, Quarters way) {
    constexpr const char* names[]{"", ", live", ", handed in beside a finer input",
                                  ", handed in beside a finer input that ends at the close",
                                  " and a finer feed beside it",
                                  " and a finer feed beside it that ends at the close"};
    const auto rows = rows_of(15, opens, late_quarters);
    const bool live = way == Quarters::live, own = way == Quarters::handed_in || way == Quarters::without_input;
    const auto finer = thirds_of(rows, way == Quarters::handed_in || way == Quarters::beside);
    const auto& input = own ? finer : rows;
    Script script(longer_and_gaps, input);
    bool played = tell(script, told);
    if (own) played = played && script.set_chart_bars(rows.data(), static_cast<int>(rows.size()));
    if (way == Quarters::beside || way == Quarters::without_rows)
        played = played && script.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5");
    if (!live) {
        if (played) script.run(input.data(), static_cast<int>(input.size()), own ? "5" : "15", "15", own ? 1 : -1);
    } else {
        const std::size_t known = 9 * (closes - opens) / 15;  // up to Thursday
        played = played && script.stream_begin(rows.data(), static_cast<int>(known), "15", "15");
        for (auto i = known; played && i < rows.size(); ++i) played = script.stream_push_bar(rows[i]);
        played = played && script.stream_end(false);
    }
    return same(std::string("a chart of 15 minutes") + names[static_cast<int>(way)] + ", told by " + name_of(told),
                script, played, live ? on_live_quarters : on_quarters);
}

// "With hours over midnight a bar of whole hours holds the later bars of its hours only with lookahead. Without it
// the chart bar that reaches the close ends it as well, as recorded on TradingView for two futures and ten early
// closes, and the rest of its hours is in no bar. The bars of whole hours behind that follow, and the last bar of
// the day ends the last of them. By the same ground it is so with a break or with a night apart, and on a chart
// with `session_kind` `extended`" (docs/pages/timeframes.md). The recordings have the hours
// 1800-1700 and ask for "240" on 60 minutes and for "60" on 15. The bars behind the close go on showing that bar,
// and the requested day turns on the same chart bar. So with lookahead the requests show what the chart above
// shows, and without it no chart bar has a price from behind its own end.
const std::vector<Ask> whole_hours{{"60"}, {"240"}}, whole_hours_ahead{{"60", true}, {"240", true}};

const std::vector<Line> up_to_the_close{
    {friday, 720, 0, {"-60/151145", "-1380/141515"}},
    {friday, 735, 0, {"-15/151215", "-195/151215"}},
    {friday, 750, 0, {"-30/151215", "-210/151215"}},
    {friday, 765, 0, {"-45/151215", "-225/151215"}},
    {friday, 885, 0, {"-45/151445", "-345/151215"}},
    {friday, 900, 0, {"0/151500", "-120/151500"}},
    {monday, 540, 0, {"-3960/151500", "-4080/151500"}},
};
// With a break from 12:00 to 12:30 this Friday closes where the break begins. The count of hours goes on over
// it, so the bar of 240 minutes from 09:00 would last until 13:00, or it begins anew behind it.
const std::vector<Line> up_to_the_break{
    {friday, 705, 0, {"-45/151145", "-165/151145"}},
    {friday, 750, 0, {"-90/151145", "-210/151145"}},
    {friday, 765, 0, {"-45/151245", "-225/151145"}},
    {friday, 885, 0, {"-45/151445", "-345/151145"}},
    {friday, 900, 0, {"0/151500", "-120/151500"}},
    {monday, 540, 0, {"-3960/151500", "-4080/151500"}},
};
const std::vector<Line> up_to_the_other_part{
    {friday, 705, 0, {"-45/151145", "-165/151145"}},
    {friday, 750, 0, {"-90/151145", "-210/151145"}},
    {friday, 765, 0, {"-105/151145", "-225/151145"}},
    {friday, 885, 0, {"-135/151245", "-345/151145"}},
    {friday, 900, 0, {"-30/151500", "-150/151500"}},
    {monday, 540, 0, {"-3990/151500", "-4110/151500"}},
};

// The hours of a market and those of this Friday, from 09:00 to 15:30 in UTC. "A live run can't know" the day's last
// bar. "There the last of them ends with its hours or with the next day's first bar" (the same page). So at 15:00
// it shows the requested bar before the one that Friday's last row lies in.
struct OtherHours {
    const char *name, *zone, *usual, *own;
    int closes;  // Friday
    const std::vector<Line>& shows;
    std::vector<std::string> live;  // at 15:00 on Friday
};
const OtherHours other_hours[]{
    {"with extended hours", "UTC", "0900-1530", "0900-1230", 750, up_to_the_close, {"-60/151445", "-360/151215"}},
    {"with hours over midnight", "Etc/GMT+11", "2200-0430", "2200-0130", 750, up_to_the_close,
     {"-60/151445", "-360/151215"}},
    {"with a break", "UTC", "0900-1200U1230-1530", "0900-1200", 720, up_to_the_break, {"-60/151445", "-360/151145"}},
    {"with two parts", "UTC", "0900-1200,1230-1530", "0900-1200", 720, up_to_the_other_part,
     {"-150/151245", "-360/151145"}},
};

// The rows up to Thursday are the warmup of a live run, and the others come to it one by one.
bool go_live(Script& script, const std::vector<Bar>& rows) {
    const auto known = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(),
        [](const Bar& row) { return row.timestamp < at(friday, 0); }));
    bool taken = script.stream_begin(rows.data(), static_cast<int>(known), "15", "15");
    for (auto i = known; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
    return taken && script.stream_end(false);
}

bool ends_at_the_close(Told told, const OtherHours& market, bool live) {
    auto rows = rows_of(15, opens, late_quarters);
    if (market.closes < early)
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Bar& row) {
            const auto time = row.timestamp / minute % 1440;
            return market.closes <= time && time < early;
        }), rows.end());
    Script script(whole_hours, rows);
    script.set_syminfo_timezone(market.zone);
    script.set_syminfo_session(market.usual);
    const bool extended = &market == other_hours;
    bool played = tell(script, told, market.own, market.closes)
        && (!extended || script.set_syminfo_string("session_kind", "extended"));
    auto want = market.shows;
    if (live) {
        want[want.size() - 2].shows = market.live;
        played = played && go_live(script, rows);
    } else if (played) {
        script.run(rows.data(), static_cast<int>(rows.size()), "15", "15");
    }
    return same(std::string("a chart of 15 minutes ") + market.name + (live ? ", live" : "") + ", told by "
                    + name_of(told),
                script, played, want);
}

const std::vector<Line> ahead_with_extended_hours{
    {friday, 720, 0, {"0/151245", "-180/151245"}},
    {friday, 735, 0, {"-15/151245", "-195/151245"}},
    {friday, 750, 0, {"-30/151245", "-210/151245"}},
    {friday, 765, 0, {"-45/151245", "-225/151245"}},
    {friday, 885, 0, {"-45/151445", "-105/151500"}},
    {friday, 900, 0, {"0/151500", "-120/151500"}},
    {monday, 540, 0, {"0/180945", "0/181245"}},
};

bool ahead_on_extended_hours(Told told) {
    const auto rows = rows_of(15, opens, late_quarters);
    Script script(whole_hours_ahead, rows);
    const bool played = tell(script, told) && script.set_syminfo_string("session_kind", "extended");
    if (played) script.run(rows.data(), static_cast<int>(rows.size()), "15", "15");
    return same(std::string("a chart of 15 minutes with extended hours, told by ") + name_of(told), script, played,
                ahead_with_extended_hours);
}

// Shorter requests, arrays and the chart's own bars on the chart of 60 minutes. The run cuts its bars
// from the rows, or has the rows in a feed beside them. A chart bar that opens before the close reads
// and holds only bars that open before it, and one that opens behind it has its own. It lasts its full
// hour. With lookahead a chart bar without a row at its opening keeps the last bar before that.
const std::vector<Ask> shorter{{"30"}, {"15"}, {"45"}, {"30", true}, {"15", true}, {"30", false, true},
                               {"15", false, true}, {"45", false, true}, {"60", false, false, true}};

const std::vector<Line> on_hours{
    {friday, 720, 30, {"0/151215", "15/151215", "0/151215", "0/151215", "0/151200", "1 0/151215",
                       "2 0/151200 15/151215", "1 0/151215", "0/30/151245"}},
    {friday, 840, 60, {"-120/151215", "45/151445", "-120/151215", "-120/151215", "-75/151245", "0", "1 45/151445",
                       "0", "0/60/151445"}},
    {friday, 900, 60, {"-180/151215", "0/151500", "-180/151215", "-180/151215", "0/151500", "0", "1 0/151500", "0",
                       "0/60/151500"}},
    {monday, 540, 60, {"30/180945", "45/180945", "0/180930", "0/180915", "0/180900", "2 0/180915 30/180945",
                       "4 0/180900 15/180915 30/180930 45/180945", "1 0/180930", "0/60/180945"}},
};
// Without the row of 14:45 the chart bar of 14:00 has none, and is one all the same where the chart's
// bars were handed in. No finer bar lies in it, but those of 12:30 and 12:45 come before it.
const std::vector<Line> an_hour_without_rows{
    on_hours[0],
    {friday, 840, 60, {"-120/151215", "-75/151245", "-120/151215", "-120/151215", "-75/151245", "0", "0", "0",
                       "0/60/151445"}},
    on_hours[2],
    on_hours[3],
};

// The chart's bars are cut from the rows, are the input beside a feed of them, or were handed in and
// lack a row, without such a feed or with one.
enum class Hours { cut, beside, handed_in, handed_in_beside };

bool shorter_requests(Told told, Hours way) {
    constexpr const char* names[]{"", " with the rows beside it", " handed in beside the rows",
                                  " handed in, with a feed beside it"};
    auto rows = rows_of(15, opens, late_quarters);
    std::vector<Bar> hours;
    for (const Bar& row : rows) {
        const auto time = row.timestamp / minute % 1440;
        const auto opening = row.timestamp - (time - opens) % 60 * minute;
        if (hours.empty() || hours.back().timestamp != opening) {
            hours.push_back(row);
            hours.back().timestamp = opening;
            continue;
        }
        Bar& hour = hours.back();
        hour.high = std::max(hour.high, row.high);
        hour.low = std::min(hour.low, row.low);
        hour.close = row.close;
        hour.volume += row.volume;
    }
    const bool own = way == Hours::handed_in || way == Hours::handed_in_beside, beside = way == Hours::beside;
    if (own) rows.erase(std::find_if(rows.begin(), rows.end(),
                                     [](const Bar& row) { return row.timestamp == at(friday, 885); }));
    const auto& input = beside ? hours : rows;
    Script script(shorter, input);
    bool played = tell(script, told);
    if (own) played = played && script.set_chart_bars(hours.data(), static_cast<int>(hours.size()));
    if (beside || way == Hours::handed_in_beside)
        played = played && script.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), "15");
    if (played) script.run(input.data(), static_cast<int>(input.size()), beside ? "60" : "15", "60", own ? 1 : -1);
    return same(std::string("a chart of 60 minutes") + names[static_cast<int>(way)] + ", told by " + name_of(told),
                script, played, own ? an_hour_without_rows : on_hours);
}

// The row of 12:30 alone is trading behind the close like several rows, unless the day before ended with a print.
// Then a bar within the day goes by its length: the one of whole hours has the row, and comes with the chart bar that
// reaches the close, because "one of whole hours holds every bar of its hours" and one of any other length only "bars
// that open before the close" (docs/pages/timeframes.md).
const std::vector<Ask> ending = and_with_gaps({{"60", false, false, true}, {"90", false, false, true},
                                               {"240", false, false, true}, {"60", true, false, true},
                                               {"240", true, false, true}});

const std::vector<Line> one_late_row{
    {friday, 720, 15, {"-60/0/151145", "-90/0/151145", "-1380/-1230/141515", "0/30/151230", "-180/30/151230"}},
    {friday, 735, 15, {"-15/15/151230", "-15/15/151215", "-195/15/151230", "-15/15/151230", "-195/15/151230"}},
    {friday, 750, 15, {"-30/0/151230", "-30/0/151215", "-210/0/151230", "-30/0/151230", "-210/0/151230"}},
    {monday, 540, 15, {"-4140/-4110/151230", "-4140/-4110/151215", "-4320/-4110/151230", "0/60/180945",
                       "0/240/181245"}},
};
const std::vector<Line> one_live_row{
    {friday, 720, 15, {"-60/0/151145", "-90/0/151145", "-1380/-1230/141515", "0/30/151200", "-180/30/151200"}},
    {friday, 735, 15, {"-15/15/151215", "-15/15/151215", "-195/15/151215", "-15/15/151215", "-195/15/151215"}},
    one_late_row[2],
    {monday, 540, 15, {"-4140/-4110/151230", "-4140/-4110/151215", "-4320/-4110/151230", "0/60/180900",
                       "0/240/180900"}},
};

// If each day ends with a print, so does this Friday. As at the usual close every bar within the day that this close
// cuts short has it and comes with its own chart bar. Thursday's last hours end with 141530, the print there.
// expectation corrected: the one of whole hours had it one chart bar before it came, and the one of 90 minutes never
// -> this rule, which 1.16.0 kept as well, because the print "belongs to the day that ends [...] and to each requested
// bar within the day that this close cuts short, whatever its length" (docs/pages/timeframes.md).
const std::vector<Line> one_print{
    {friday, 720, 15, {"-60/0/151145", "-90/0/151145", "-1380/-1230/141530", "0/30/151230", "-180/30/151230"}},
    {friday, 735, 15, {"-75/-15/151145", "-105/-15/151145", "-1395/-1245/141530", "-15/15/151230",
                       "-195/15/151230"}},
    {friday, 750, 15, {"-30/0/151230", "-30/0/151230", "-210/0/151230", "-30/0/151230", "-210/0/151230"}},
    {monday, 540, 15, {"-4140/-4110/151230", "-4140/-4110/151230", "-4320/-4110/151230", "0/60/180945",
                       "0/240/181245"}},
};
// With lookahead a live run shows what has come by then.
const std::vector<Line> one_live_print{
    {friday, 720, 15, {"-60/0/151145", "-90/0/151145", "-1380/-1230/141530", "0/30/151200", "-180/30/151200"}},
    {friday, 735, 15, {"-75/-15/151145", "-105/-15/151145", "-1395/-1245/141530", "-15/15/151215",
                       "-195/15/151215"}},
    one_print[2],
    {monday, 540, 15, {"-4140/-4110/151230", "-4140/-4110/151230", "-4320/-4110/151230", "0/60/180900",
                       "0/240/180900"}},
};

bool one_row_at_the_close(Told told, bool prints, bool live) {
    const auto rows = rows_of(15, opens, {early}, prints);
    Script script(ending, rows);
    bool played = tell(script, told);
    if (!live) {
        if (played) script.run(rows.data(), static_cast<int>(rows.size()), "15", "15");
    } else {
        played = played && go_live(script, rows);
    }
    const auto& want = prints ? (live ? one_live_print : one_print) : (live ? one_live_row : one_late_row);
    return same(std::string(prints ? "one row at the close" : "one row at the close and none the day before")
                    + (live ? ", live" : "") + ", told by " + name_of(told),
                script, played, want);
}

// Thursday has one more row at the usual close, 15:30, as every day before it: the print there. The bars within the day
// that this close cuts short have it, with the list as without one, and come with its own chart bar.
// expectation corrected: with the list they were over one chart bar earlier and had no print -> this rule, because the
// chart's last bar in front of such a close "holds the print [...] So does a requested bar that holds it, also where
// the print makes a chart bar of its own" (docs/pages/streaming.md).
const std::vector<Ask> within_a_day = and_with_gaps({{"60", false, false, true}, {"90", false, false, true},
                                                     {"240", false, false, true}});

const std::vector<Line> at_the_usual_close{
    {friday - 1, 900, 15, {"-60/0/141445", "-90/0/141445", "-360/-120/141245"}},
    {friday - 1, 915, 15, {"-75/-15/141445", "-105/-15/141445", "-375/-135/141245"}},
    {friday - 1, 930, 0, {"-30/0/141530", "-30/0/141530", "-150/0/141530"}},
    {friday, 540, 15, {"-1080/-1050/141530", "-1080/-1050/141530", "-1200/-1050/141530"}},
};

bool listed_usual_close(Told told) {
    const auto rows = rows_of(15, opens, {early}, true);
    Script script(within_a_day, rows);
    const bool played = tell(script, told);
    if (played) script.run(rows.data(), static_cast<int>(rows.size()), "15", "15");
    return same(std::string("one row at the usual close, told by ") + name_of(told), script, played,
                at_the_usual_close);
}

// A chart of 60 minutes whose own rows open on the half hour. The one of 11:30 reaches the close, and
// the one of 12:30 opens there. By the same rule the bar of 240 minutes is over at 12:30 and has that
// row, and the day hasn't, with lookahead or without. So it is where that hour is Friday's last one.
const std::vector<Ask> on_half_hours{{"120", false, false, true}, {"240", false, false, true},
                                     {"D", false, false, true}, {"D", true, false, true}};

const std::vector<Line> half_hours{
    {friday, 570, 0, {"-1230/-1110/141430", "-1230/-1080/141430", "-1470/-1080/141430", "-30/180/151130"}},
    {friday, 690, 0, {"-30/60/151230", "-150/60/151230", "-150/60/151130", "-150/60/151130"}},
    {friday, 750, 0, {"-90/0/151230", "-210/0/151230", "-210/0/151130", "-210/0/151130"}},
    {friday, 810, 0, {"-150/-60/151230", "-270/-60/151230", "-270/-60/151130", "-270/-60/151130"}},
    {monday, 570, 0, {"-4110/-3990/151330", "-4110/-3870/151330", "-4350/-4140/151130", "-30/360/181430"}},
};
const std::vector<Line> one_half_hour{
    half_hours[0],
    half_hours[1],
    half_hours[2],
    {monday, 570, 0, {"-4230/-4140/151230", "-4350/-4140/151230", "-4350/-4140/151130", "-30/360/181430"}},
};

bool rows_on_the_half_hour(Told told, bool alone) {
    const auto rows = alone ? rows_of(60, 570, {750}) : rows_of(60, 570, {750, 810});
    Script script(on_half_hours, rows);
    const bool played = tell(script, told);
    if (played) script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    return same(std::string(alone ? "one row on the half hour" : "rows on the half hour") + ", told by "
                    + name_of(told),
                script, played, alone ? one_half_hour : half_hours);
}

// Each run goes by its own list. The same host has played another one before, with a short Wednesday and a whole
// Friday. The file of the second run begins with the short Friday.
bool the_next_run() {
    const std::vector<Ask> asks{{"60", false, false, true}};
    const auto file = rows_of(15, opens, late_quarters);
    std::vector<Bar> input;
    const auto add = [&](int of, int date) {
        for (Bar row : file) {
            if (row.timestamp < at(of, 0) || row.timestamp >= at(of + 1, 0)) continue;
            row.timestamp += at(date, 0) - at(of, 0);
            input.push_back(row);
        }
    };
    Script script(asks, input);
    const auto play = [&](int short_date) {
        SessionDates days;
        for (const int date : {13, 14, friday, monday, 19})
            days.emplace_back(at(date, opens), at(date, date == short_date ? early : closes));
        if (!script.set_symbol_calendar(days)) return false;
        script.run(input.data(), static_cast<int>(input.size()), "15", "15");
        return !script.last_run_status() && script.last_error().empty();
    };
    add(friday, 13);
    add(14, 14);
    add(14, friday);
    bool played = play(13);
    input.clear();
    add(friday, friday);
    add(monday, monday);
    script.shown.assign(2, {});
    script.made.clear();
    script.made.resize(1);
    script.fed = 0;
    script.reads.clear();
    played = played && play(friday);
    return same("the next run of a host", script, played,
                {{friday, 720, 15, {"-60/0/151145"}},
                 {friday, 735, 15, {"-15/15/151245"}},
                 {friday, 750, 15, {"-30/0/151245"}},
                 {friday, 765, 15, {"-45/-15/151245"}},
                 {friday, 885, 15, {"-45/15/151445"}},
                 {friday, 900, 15, {"-60/0/151445"}},
                 {monday, 540, 15, {"-3960/-3900/151500"}}});
}
}  // namespace

int main() {
    bool ok = true;
    for (const Told told : {Told::hours, Told::list, Told::both}) {
        for (const auto way : {Quarters::history, Quarters::handed_in, Quarters::without_input, Quarters::beside,
                               Quarters::without_rows})
            ok &= longer_requests(told, way);
        // The list alone says of no bar that it may be missing.
        if (told != Told::list) ok &= longer_requests(told, Quarters::live);
        ok &= ahead_on_extended_hours(told);
        for (const auto& market : other_hours) {
            ok &= ends_at_the_close(told, market, false);
            if (told != Told::list) ok &= ends_at_the_close(told, market, true);
        }
        for (const auto way : {Hours::cut, Hours::beside, Hours::handed_in, Hours::handed_in_beside})
            ok &= shorter_requests(told, way);
        for (const bool alone : {false, true}) ok &= rows_on_the_half_hour(told, alone);
        for (const bool prints : {true, false}) {
            ok &= one_row_at_the_close(told, prints, false);
            if (told != Told::list) ok &= one_row_at_the_close(told, prints, true);
        }
        if (told != Told::hours) ok &= listed_usual_close(told);
    }
    ok &= the_next_run();
    return ok ? 0 : 1;
}

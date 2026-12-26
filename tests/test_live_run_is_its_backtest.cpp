#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A live run shows its script what the finished run on the same rows shows it: at every chart bar the bar itself and
// the last whole bar of each request, and in the end the same trades; and a chart bar comes with its own last row,
// never with the first one behind it. The hours have one part, a night apart from the day that it opens (written in
// front of it or behind it), an evening in front of the day, a break at noon, over which the bars can count on (U), or
// they go round the clock until the weekend. The feed sends closing prints (one trade stamped at the close of each
// trading day, or at the weekend alone where the hours go round the clock, and the run is told of them), one at the end
// of every part of the hours (told with 2, the word `all`), or none. The live run begins right behind a close or a
// break, or inside a part of a day. The requests are plain, or they look ahead and read close[1]. A close or a break
// can cut the last bar of a request short, and what the history has finished there is finished when the live rows
// begin.
// The third week has a day off, and a day that closes early. The rows are of 15 minutes and the dates are made up.
// The prices jump, so that a wrong bar shows in the trades.
// By itself the program plays 28 live runs on the second and the third week (`scenes`). With the word `all` behind its
// name it plays each market with every kind of prints, of requests and of charts from every beginning, on four weeks:
// 679 live runs, which take half a minute in Release. Play them when you change how a live run reads its rows.
// LEFT OUT:
// - requests that the script makes while it runs, but for those that a start behind a close or a break, or a print,
//   could make wrong: with lookahead, on a chart within the day.
// - lookahead beside a print at every part's end where the hours have one part. It is the print at the last close.
// - rows that end with a print in front of a break inside the trading day. A live run gives the chart bar that has
//   this print alone at once, a finished run only when a later row shows that the bar is over.
// NOT ASKED YET:
// - a closing print on a day that closes early. A finished chart bar in front of it already has the print's price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int live_from = 9, day_off = 16, short_day = 18, step = 15;
constexpr int written(int day) { return 20250106 + day; }  // all of them lie in January

struct Part {
    int opens, closes;  // in minutes of the day
};
struct Market {
    const char *name, *hours, *short_hours;
    std::vector<Part> parts, short_parts;
    bool night_of_the_next_day = false;  // then there is none on the evening before a day off
    bool has_day_off = true;
    std::size_t ends_with = 0;  // the part whose close is the trading day's
    bool prints_at_the_weekend_alone = false;
    bool careful = true;  // the requests with lookahead and close[1], too
    int last_day = 25;    // a Friday
};
const Market markets[]{
    {"one part", "0930-1600", "0930-1300", {{570, 960}}, {{570, 780}}},
    {"a night in front of the day", "1500-0500,0845-1345:23456", nullptr, {{525, 825}, {900, 1740}}, {}, true},
    // expectation corrected: a day ends with the night behind it -> with its day part, and it has a day off now, too,
    // because "a part over midnight ends on its trading date, wherever it stands in the text"
    // (docs/pages/native-engine.md, "Session strings").
    {"a night written behind the day", "0845-1345,1500-0500:23456", nullptr, {{525, 825}, {900, 1740}}, {}, true},
    {"a break at noon", "0930-1200,1300-1600", "0930-1200", {{570, 720}, {780, 960}}, {{570, 720}}, false, true, 1},
    {"a night in front of the day, written with a U", "1500-0500U0845-1345:23456", nullptr,
     {{525, 825}, {900, 1740}}, {}, true, true, 0, false, false},
    {"an evening in front of the day", "1900-0745,0830-1315", nullptr, {{-300, 465}, {510, 795}}, {}, false, false, 1,
     false, true, 18},  // the Friday that ends a bar of two days
    {"round the clock until the weekend", "1700-1700", nullptr, {{-420, 1020}}, {}, false, false, 0, true},
    // The bar in front of the break can go on in it, or one can open in it and go on behind it.
    {"a break at noon, written with a U", "0930-1200U1300-1600", nullptr, {{570, 720}, {780, 960}}, {}, false, true, 1,
     false, false},
    {"a break at noon, written with a U and counted from 9:00 on", "0930-1200A0900U1300-1600", nullptr,
     {{570, 720}, {780, 960}}, {}, false, true, 1, false, false}};
enum Which { one_part, night_before, night_behind, noon, night_with_u, evening, weekend, noon_with_u, from_nine };
// These are the markets, in their order.

constexpr const char* charts[]{"15", "45", "60", "1D", "2D"};
constexpr const char* asked[]{"30", "45", "60", "120", "240", "1D", "2D", "1W"};
std::vector<std::string> requests_on(const std::string& chart) {
    const auto shortest = std::find(std::begin(asked), std::end(asked),
                                    std::string(chart == "15" ? "30" : chart == "90" ? "120" : chart));
    return {shortest, std::end(asked)};
}

enum Prints { none, last_close, every_part };  // told as 1 and as 2, the word `all`
struct Play {
    Prints prints;
    bool ahead, made;  // `made`: the script makes its requests while it runs
    int first_day = 0, last_day = 25;  // of the rows
};
// The first live row: the first one of a day, or of its second part, or one inside a part.
enum Begin { first_part, second_part, inside };
constexpr const char* begin_names[]{", from the first row of a day", ", from the second part of a day",
                                    ", from the middle of a day"};

enum Asks { plain, looking_ahead, made_while_it_runs };  // the last ones look ahead, too
struct Scene {
    Which market;
    Prints prints;
    Asks asks;
    const char* chart;
    std::vector<Begin> begins;
};
const Scene scenes[]{
    {one_part, last_close, plain, "15", {first_part}},
    {one_part, last_close, made_while_it_runs, "45", {first_part}},
    {one_part, none, looking_ahead, "60", {first_part, inside}},
    {night_before, every_part, plain, "60", {first_part}},
    {night_before, last_close, looking_ahead, "60", {second_part}},
    {night_before, every_part, made_while_it_runs, "45", {second_part}},
    {night_behind, none, plain, "2D", {first_part, inside}},
    {night_behind, last_close, plain, "60", {second_part}},
    {night_behind, every_part, looking_ahead, "45", {first_part}},
    {night_behind, none, made_while_it_runs, "60", {first_part, second_part}},
    {noon, last_close, plain, "60", {inside}},
    {noon, every_part, plain, "15", {first_part}},
    {noon, none, looking_ahead, "45", {second_part}},
    {noon, every_part, made_while_it_runs, "15", {first_part, second_part}},
    {night_with_u, every_part, plain, "45", {second_part}},
    {night_with_u, last_close, plain, "1D", {inside}},
    {evening, none, plain, "2D", {first_part}},
    {evening, every_part, looking_ahead, "15", {first_part}},
    {evening, last_close, made_while_it_runs, "60", {second_part}},
    {weekend, last_close, plain, "45", {first_part}},
    {weekend, last_close, made_while_it_runs, "60", {first_part}},
    {noon_with_u, every_part, plain, "60", {first_part}},
    {from_nine, last_close, plain, "90", {first_part}},
    {from_nine, every_part, plain, "90", {first_part}},
};

pf_strategy_t handle(BacktestEngine& engine) { return static_cast<pf_strategy_t>(&engine); }

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Bar>> reads;  // at each chart bar: its own, then the last whole one of each request
    std::vector<std::size_t> came_with;   // the row that was given when the chart bar came
    std::size_t row = 0;
    bool taken = true;                    // the day off and the short day

    Script(const Market& market, const Play& play, std::vector<std::string> requests)
        : requests_(std::move(requests)), now_(requests_.size()), whole_(requests_.size()), ahead_(play.ahead),
          made_(play.made) {
        if (made_) runtime_contexts().enable_history();
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        if (play.prints) set_syminfo_metadata("closing_prints", play.prints);
        if (market.has_day_off) taken = strategy_add_syminfo_session_holiday(handle(*this), written(day_off)) == 0;
        if (const char* const hours = play.prints ? nullptr : market.short_hours)
            taken &= strategy_add_syminfo_session_correction(handle(*this), written(short_day), hours) == 0;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !made_ && i < requests_.size(); ++i)
            register_security_eval(static_cast<int>(i), requests_[i], input_tf_, ahead_, false);
    }
    // As the converter writes it: a bar is put away when it is whole, and close[1] is the close of the last of these.
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        const auto i = static_cast<std::size_t>(id);
        if (ahead_) now_[i] = whole_[i];
        if (whole) (ahead_ ? whole_ : now_)[i] = bar;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; made_ && i < requests_.size(); ++i) now_[i] = made(i);
        std::vector<Bar> read{bar};
        read.insert(read.end(), now_.begin(), now_.end());
        reads.push_back(std::move(read));
        came_with.push_back(row);
        long long key = 0;
        for (std::size_t i = 0; i < now_.size(); ++i)
            key += static_cast<long long>(i + 1) * std::llround(now_[i].close);
        const bool up = key % 2 == 0;
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry(up ? "L" : "S", up, none, none, static_cast<double>(1 + key % 5));
    }
    // Each closed trade by itself. The last bar of a finished run can close one that the live run still has open.
    std::map<std::tuple<Stamp, bool, double, double>, int> own_trades(Stamp before) const {
        std::map<std::tuple<Stamp, bool, double, double>, int> all;
        for (int i = 0; i < trade_count(); ++i) {
            const auto one = closed_trade(static_cast<std::size_t>(i));
            if (one.open_at_end || one.exit_time >= before) continue;
            ++all[{one.entry_time, one.is_long, one.entry_price, one.qty}];
        }
        return all;
    }

private:
    // What evaluate_security does with lookahead, for a request that the script makes while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar now{}, last_whole{};

        explicit Made(source::PineRuntimeSecurityCursor request) : cursor(std::move(request)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool whole) {
                now = last_whole;
                if (whole) last_whole = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    Bar made(std::size_t i) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({i, requests_[i], service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(requests_[i], ahead_, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).now;
    }

    std::vector<std::string> requests_;
    std::vector<Bar> now_, whole_;
    bool ahead_, made_;
};

struct Rows {
    std::vector<pf_bar_t> all;
    std::size_t known[3]{};  // so many come before the live run begins, for each Begin
};
Rows rows_of(const Market& market, const Play& play) {
    Rows rows;
    int k = 0;
    const auto price = [&] {
        ++k;
        return 1000.0 + (k * 7919LL + k / 7 * 131) % 997;
    };
    const int last = std::min(market.last_day, play.last_day);
    for (int day = play.first_day; day <= last; ++day) {
        if (day % 7 > 4 || (day == day_off && market.has_day_off)) continue;
        const bool closes_early = day == short_day && market.short_hours && !play.prints;
        const auto& parts = closes_early ? market.short_parts : market.parts;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (day == live_from) rows.known[i] = rows.all.size();
            // Such a night goes into no day off, and on a Friday alone the rows can end with it (LEFT OUT).
            if (market.night_of_the_next_day && i && (day + 1 == day_off || (day == last && day % 7 != 4))) continue;
            for (int time = parts[i].opens; time < parts[i].closes; time += step) {
                const double p = price();
                rows.all.push_back({p, p + 1, p - 1, p + 0.5, 1.0 + k % 7, monday + day * whole_day + time * minute});
            }
            if (!play.prints) continue;
            if (play.prints == last_close && i != std::min(market.ends_with, parts.size() - 1)) continue;
            if (market.prints_at_the_weekend_alone && day % 7 != 4) continue;
            const double p = price();
            rows.all.push_back({p, p, p, p, 1, monday + day * whole_day + parts[i].closes * minute});
        }
        if (day == live_from) rows.known[inside] = (rows.known[first_part] + rows.all.size()) / 2;
    }
    return rows;
}

bool alike(const Bar& one, const Bar& other) {
    return one.timestamp == other.timestamp && one.open == other.open && one.high == other.high
        && one.low == other.low && one.close == other.close && one.volume == other.volume;
}
std::string told(Stamp time) {
    if (time == 0) return "no bar";
    const auto day = (time - monday) / whole_day, minutes = (time - monday) % whole_day / minute;
    return "day " + std::to_string(day) + ", " + std::to_string(minutes / 60) + (minutes % 60 < 10 ? ":0" : ":")
        + std::to_string(minutes % 60);
}
std::string told(const Bar& bar) { return told(bar.timestamp) + " with close " + std::to_string(bar.close); }

// The live run that begins so, beside the finished one on the same rows.
bool check(const Market& market, const Play& play, const char* chart, Begin begin, const Rows& rows,
           const std::vector<std::string>& requests, const Script& finished) {
    const auto say = [&](const std::string& what) {
        std::cerr << market.name
                  << (play.prints == every_part ? ", a print at every part's end" : play.prints ? ", closing prints" : "")
                  << (play.ahead ? ", lookahead with close[1]" : "") << (play.made ? ", made while it runs" : "")
                  << begin_names[begin] << ", chart " << chart << ": " << what << '\n';
        return false;
    };
    const auto known = rows.known[begin];
    Script live(market, play, requests);
    if (!finished.taken || !live.taken) return say("the run doesn't take the day off or the short day");
    if (!finished.last_error().empty()) return say("the finished run stops: " + finished.last_error());
    const auto stream = handle(live);
    bool goes = strategy_stream_begin(stream, rows.all.data(), static_cast<int>(known),
                                      std::to_string(step).c_str(), chart) == 0;
    for (live.row = known; goes && live.row < rows.all.size(); ++live.row)
        goes = strategy_stream_push_bar(stream, &rows.all[live.row]) == 0;
    if (!goes || strategy_stream_end(stream, 0) != 0)
        return say(std::string("the live run stops: ") + strategy_get_last_error(stream));

    // The rows can end inside the last chart bar. Only the finished run shows it.
    const auto all = finished.reads.size(), got = live.reads.size();
    if (got == 0 || (all != got && all != got + 1))
        return say(std::to_string(all) + " finished bars and " + std::to_string(got) + " live ones");
    for (std::size_t i = 0; i < got; ++i) {
        for (std::size_t j = 0; j <= requests.size(); ++j) {
            const Bar &want = finished.reads[i][j], &is = live.reads[i][j];
            if (alike(want, is)) continue;
            return say((j ? "\"" + requests[j - 1] + "\"" : std::string("the chart's own bar")) + " on "
                       + told(finished.reads[i][0].timestamp) + ": the finished run has the bar of " + told(want)
                       + ", the live one that of " + told(is));
        }
    }
    for (std::size_t i = 0, behind = 0; i < got; ++i) {
        // the first row that belongs to the next chart bar
        while (behind < rows.all.size()
               && (i + 1 == all || rows.all[behind].timestamp < finished.reads[i + 1][0].timestamp)) ++behind;
        if (live.came_with[i] >= behind && live.came_with[i] >= known)
            return say("the bar of " + told(live.reads[i][0].timestamp) + " comes late, "
                       + (live.came_with[i] < rows.all.size()
                              ? "with the row of " + told(rows.all[live.came_with[i]].timestamp)
                              : std::string("when the run is ended")));
    }
    const auto before = live.reads.back()[0].timestamp;
    return finished.own_trades(before) == live.own_trades(before) || say("other trades");
}

// The live runs of a play that begin so, beside its one finished run: how many, and how many are unlike.
std::pair<int, int> compare(const Market& market, const Play& play, const char* chart,
                            const std::vector<Begin>& begins) {
    const auto rows = rows_of(market, play);
    const auto requests = requests_on(chart);
    std::vector<Bar> bars;
    for (const auto& row : rows.all)
        bars.push_back({row.open, row.high, row.low, row.close, row.volume, row.timestamp});
    Script finished(market, play, requests);
    finished.run(bars.data(), static_cast<int>(bars.size()), std::to_string(step), chart);
    std::pair<int, int> found{0, 0};
    for (const Begin begin : begins) {
        if ((begin == second_part && market.parts.size() < 2) || (begin == inside && play.made)) continue;
        ++found.first;
        found.second += !check(market, play, chart, begin, rows, requests, finished);
    }
    return found;
}
}  // namespace

int main(int argc, char** argv) {
    int plays = 0, unlike = 0;
    const auto play = [&](const Market& market, const Play& what, const char* chart, const std::vector<Begin>& begins) {
        const auto [some, others] = compare(market, what, chart, begins);
        plays += some;
        unlike += others;
    };
    if (argc < 2 || std::string(argv[1]) != "all") {
        for (const Scene& one : scenes)
            play(markets[one.market], {one.prints, one.asks != plain, one.asks == made_while_it_runs, 7, 21}, one.chart,
                 one.begins);
    } else {
        for (const Market& market : markets)
            for (const Prints prints : {none, last_close, every_part})
                for (const bool ahead : {false, true})
                    for (const bool made : {false, true})
                        for (const char* chart : charts) {
                            const bool one_close = prints == every_part && market.parts.size() < 2;
                            if (ahead && (!market.careful || one_close)) continue;
                            if (made && (!ahead || std::string(chart).back() == 'D')) continue;
                            play(market, {prints, ahead, made}, chart, {first_part, second_part, inside});
                        }
    }
    std::cout << plays << " live runs beside their finished runs, " << unlike << " unlike\n";
    return unlike != 0;
}

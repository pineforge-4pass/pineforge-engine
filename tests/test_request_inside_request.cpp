#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A request inside another request runs on the bars of the outer one, as if the script
// stood on a chart of that timeframe:
//   inner() => request.security(syminfo.tickerid, "240", close)
//   request.security(syminfo.tickerid, "60", inner())
// Recorded on TradingView. The hours and the prices here are made up. A live run gives
// for an outer bar that is over what the run over all rows gives.

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 1'704'067'200'000;  // in UTC, of the first day of a year

struct Request {
    std::string timeframe;  // empty: the timeframe of the bar that asks
    bool ahead = false, gaps = false, array = false;
};

// Without a timeframe the outer request is the chart itself. Each outer bar reads the
// close of the inner bar and the closes before it, or every close of an array.
struct Case {
    const char* name;
    Request outer, inner;
    std::vector<std::string> reads;  // the last one of each outer bar
    std::size_t depth = 2;           // how many closes, the newest first
    bool every = false;              // each change of a read instead
};

struct Feed {
    std::vector<Bar> rows;
    const char* timeframe = "15";
    const char* hours = "24x7";
    std::vector<Bar> fives{};  // rows of five minutes beside the chart
    int known = 3;             // the rows that a live run on finished bars begins with
    std::vector<Bar> minutes{};  // rows of one minute beside those of five
    const char* beside = "5";    // the timeframe of `fives`, where it is another one
    const char* chart = nullptr;  // the chart's timeframe, where its bars are joined from the rows
};

// A live run begins inside the first outer bar. Then each row comes as a finished bar, as
// one trade at its opening, or as two: the first is 100 above the row's close.
enum class Way { Batch, FormingEnd, Bars, Trades, TwoTrades };

// The k-th bar closes at k times `step`.
std::vector<Bar> bars_of(int count, int minutes, int step = 1) {
    std::vector<Bar> out;
    for (int k = 1; k <= count; ++k) {
        const double close = k * step;
        out.push_back({close, close, close, close, 1, midnight + (k - 1) * minutes * minute});
    }
    return out;
}

// Half hours of days that trade from 9:30 to 16:00, 13 of them a day.
std::vector<Bar> half_hours(int count) {
    auto out = bars_of(count, 30);
    int k = 0;
    for (auto& bar : out) {
        bar.timestamp = midnight + (k / 13 * 1440 + 570 + k % 13 * 30) * minute;
        ++k;
    }
    return out;
}

// Without `count` rows from the k-th on. A live run refuses such a gap between finished
// bars, so it begins behind it.
Feed without(Feed feed, int k, int count = 1) {
    const auto gap = feed.rows.begin() + k - 1;
    feed.rows.erase(gap, gap + count);
    feed.known = k + 1;
    return feed;
}

// What generated code builds for a request that is known only during the run.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::size_t depth;
    std::vector<std::string> closes;  // the newest first
    std::string shown;

    Inner(source::PineRuntimeSecurityCursor made, std::size_t shows) : cursor(std::move(made)), depth(shows) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        const auto deliver = [&](const Bar& bar, bool) {
            const auto close = std::to_string(static_cast<int>(bar.close));
            if (cursor.lower_array) {
                shown += (shown.empty() ? "" : " ") + close;
                return;
            }
            // The bar that it has already can come again with later prices.
            if (cursor.slot_new) closes.insert(closes.begin(), close);
            else closes.front() = close;
            shown.clear();
            for (std::size_t i = 0; i < depth; ++i)
                shown += (i ? " " : "") + (i < closes.size() ? closes[i] : std::string("na"));
        };
        cursor.feed(event, deliver, [&] { if (cursor.lower_array || cursor.gaps_on) shown.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    const std::vector<Case>& cases;
    // By case: the opening of each outer bar, and what it read.
    std::vector<std::vector<std::pair<std::int64_t, std::string>>> reads;

    Host(const std::vector<Case>& asked, const char* hours) : cases(asked), reads(asked.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < cases.size(); ++i) {
            const Request& outer = cases[i].outer;
            if (!outer.timeframe.empty())
                register_security_eval(static_cast<int>(i), outer.timeframe, input_tf_, outer.ahead, outer.gaps);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool) override { ask(static_cast<std::size_t>(id), bar); }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < cases.size(); ++i)
            if (cases[i].outer.timeframe.empty()) ask(i, bar);
    }
    void ask(std::size_t i, const Bar& bar) {
        const Request& inner = cases[i].inner;
        auto& service = runtime_contexts();
        // Every case has the same request here, so only the bar that asks tells two apart.
        const auto handle = service.get_or_create({100, inner.timeframe, service.active_context()}, [&] {
            return std::make_unique<Inner>(make_runtime_security_cursor(
                inner.timeframe, inner.ahead, inner.gaps, inner.array), cases[i].depth);
        });
        service.advance(handle, runtime_security_frontier());
        const auto& shown = dynamic_cast<Inner&>(service.published(handle)).shown;
        auto& own = reads[i];
        if (own.empty() || own.back().first != bar.timestamp || (cases[i].every && own.back().second != shown))
            own.emplace_back(bar.timestamp, shown);
        else own.back().second = shown;
    }
};

bool play(Host& host, const Feed& feed, Way way) {
    const auto& rows = feed.rows;
    const int count = static_cast<int>(rows.size());
    if (!feed.fives.empty()
        && !host.set_aux_security_feed(feed.fives.data(), static_cast<int>(feed.fives.size()), feed.beside)) return false;
    if (!feed.minutes.empty() && !host.set_aux_security_finer_feed(
            feed.minutes.data(), static_cast<int>(feed.minutes.size()), "1")) return false;
    if (way == Way::Batch || way == Way::FormingEnd) {
        if (way == Way::FormingEnd) host.set_realtime_tail(true, count);
        host.run(rows.data(), count, feed.timeframe, feed.chart ? feed.chart : feed.timeframe);
        return true;
    }
    std::size_t at = way == Way::Bars ? static_cast<std::size_t>(feed.known) : 3;
    const auto width = rows[1].timestamp - rows[0].timestamp;
    std::uint64_t number = 0;
    bool ok = host.stream_begin(rows.data(), static_cast<int>(at), feed.timeframe, feed.timeframe);
    for (; ok && at < rows.size(); ++at) {
        const Bar& row = rows[at];
        auto time = row.timestamp;
        if (way == Way::Bars) {
            ok = host.stream_push_bar(row);
            continue;
        }
        if (way == Way::TwoTrades) {
            ok = host.stream_push_tick({time, ++number, row.close + 100, 1});
            time += minute;
        }
        ok = ok && host.stream_push_tick({time, ++number, row.close, 1})
            && host.stream_advance_time(row.timestamp + width);
    }
    return ok && host.stream_end();
}

// One run in which the script has all the cases.
bool check(const std::vector<Case>& cases, const Feed& feed, Way way) {
    Host host(cases, feed.hours);
    const bool played = play(host, feed, way);
    bool ok = true;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        std::vector<std::string> got;
        for (const auto& read : host.reads[i]) got.push_back(read.second);
        if (played && host.last_error().empty() && got == cases[i].reads) continue;
        ok = false;
        std::cerr << "FAIL " << cases[i].name << ", way " << static_cast<int>(way) << ": expected";
        for (const auto& value : cases[i].reads) std::cerr << " [" << value << ']';
        std::cerr << ", got";
        for (const auto& value : got) std::cerr << " [" << value << ']';
        std::cerr << ", error '" << host.last_error() << "'\n";
    }
    return ok;
}
}  // namespace

int main() {
    const Request hour{"60"}, hour_ahead{"60", true};
    // Bars of 15 minutes: the first hour has the closes 1 to 4, the second 5 to 8.
    const Feed quarters{bars_of(12, 15)}, two_hours{bars_of(8, 15)}, eight_hours{bars_of(32, 15)};
    bool ok = true;
    const auto run = [&](const Case& one, const Feed& feed, Way way) { ok &= check({one}, feed, way); };
    const auto each_way = [&](const Case& one, const Feed& feed) {
        for (const auto way : {Way::Batch, Way::Bars, Way::Trades}) run(one, feed, way);
    };

    each_way({"the outer bar's own timeframe", hour, {""}, {"4 na", "8 4", "12 8"}}, quarters);
    each_way({"its own timeframe with lookahead", hour, {"", true}, {"4 na", "8 4", "12 8"}}, quarters);
    each_way({"a finer timeframe", hour, {"15"}, {"4 3", "8 7", "12 11"}}, quarters);
    each_way({"an array of a finer timeframe", hour, {"15", false, false, true},
              {"1 2 3 4", "5 6 7 8", "9 10 11 12"}}, quarters);
    each_way({"an array of its own timeframe", hour, {"60", false, false, true}, {"4", "8", "12"}}, quarters);
    each_way({"an array that names no timeframe", hour, {"", false, false, true}, {"4", "8", "12"}}, quarters);
    // Eight hours, so two bars of four hours.
    each_way({"a longer timeframe", hour, {"240"},
              {"", "", "", "16 na", "16 na", "16 na", "16 na", "32 16"}}, eight_hours);
    each_way({"a longer timeframe with gaps", hour, {"240", false, true},
              {"", "", "", "16 na", "", "", "", "32 16"}}, eight_hours);
    // A live run cannot know the end of these four hours.
    run({"a longer timeframe with lookahead", hour_ahead, {"240", true},
         {"16 na", "16 na", "16 na", "16 na", "32 16", "32 16", "32 16", "32 16"}}, eight_hours, Way::Batch);

    // With lookahead the hour is there at its first chart bar, with all its rows. The inner
    // request shows the bar in which the hour opens. The others follow with the next hour.
    each_way({"a finer timeframe, both with lookahead", hour_ahead, {"15", true},
              {"1 na", "5 4", "9 8"}}, quarters);
    each_way({"a finer timeframe in an hour with lookahead", hour_ahead, {"15"},
              {"4 3", "8 7", "12 11"}}, quarters);
    each_way({"an array in an hour with lookahead", hour_ahead, {"15", false, false, true},
              {"1 2 3 4", "5 6 7 8", "9 10 11 12"}}, quarters);

    // Four days of 96 quarters. A bar of two days closes with the second one.
    const Request days{"2D"};
    const Feed four_days{bars_of(384, 15)};
    each_way({"a day in two days", days, {"D"}, {"192 96", "384 288"}}, four_days);
    each_way({"an array of days in two days", days, {"D", false, false, true}, {"96 192", "288 384"}}, four_days);

    // Without a last row the second hour, or the second day, ends all the same.
    each_way({"its own timeframe without a last row", hour, {""}, {"4 na", "7 4", "12 7"}}, without(quarters, 8));
    each_way({"a finer timeframe without a last row", hour, {"15"}, {"4 3", "7 6", "12 11"}}, without(quarters, 8));
    each_way({"a day without a last row", days, {"D"}, {"191 96", "384 288"}}, without(four_days, 192));
    // Here the hour's last row ends two half hours. The first of them comes once.
    each_way({"half hours without two rows", hour, {"30"},
              {"4 2 na na na", "8 5 4 2 na", "12 10 8 5 4"}, 5}, without(quarters, 6, 2));
    each_way({"an array of half hours without two rows", hour, {"30", false, false, true},
              {"2 4", "5 8", "10 12"}}, without(quarters, 6, 2));
    // January and February of a leap year on a daily chart.
    each_way({"an array of a month in a month", {"1M"}, {"1M", false, false, true}, {"31", "60"}},
             {bars_of(60, 1440), "D"});
    const auto count_up = [](int from, int to) {
        auto text = std::to_string(from);
        while (from < to) text += " " + std::to_string(++from);
        return text;
    };
    each_way({"an array of a month's days", {"1M"}, {"D", false, false, true}, {count_up(1, 31), count_up(32, 60)}},
             {bars_of(60, 1440), "D"});
    // A shorter unit fits, whatever its count. The first of these days was a Monday, and the
    // months end with the days 31, 60 and 91. An inner bar belongs to the outer one it ends in.
    run({"fourteen days in a week", {"1W"}, {"14D", false, false, true}, {"", "14", "", "28", ""}},
        {bars_of(35, 1440), "D"}, Way::Batch);
    run({"six weeks in a month", {"1M"}, {"6W", false, false, true}, {"", "42", "84"}},
        {bars_of(91, 1440), "D"}, Way::Batch);
    run({"forty days in a month", {"1M"}, {"40D", false, false, true}, {"", "40", "80"}},
        {bars_of(91, 1440), "D"}, Way::Batch);

    // The day's seventh hour is half an hour long.
    const Request hours{"60", false, false, true};
    each_way({"the hours of a day", {"D"}, hours, {"2 4 6 8 10 12 13", "15 17 19 21 23 25 26"}},
             {half_hours(26), "30", "0930-1600"});
    // The third day has an hour and a half so far.
    each_way({"the hours of a day in progress", {"D", true}, hours,
              {"2 4 6 8 10 12 13", "15 17 19 21 23 25 26", "28"}}, {half_hours(29), "30", "0930-1600"});
    each_way({"an array of three rows each", hour, {"15", false, false, true}, {"3 6 9 12", "15 18 21 24"}},
             {bars_of(24, 5), "5"});

    // On a chart of hours the rows end inside the eighth hour, which the script doesn't run on.
    // Its two rows belong to the second four hours, and the run ends without an error.
    run({"rows that end inside a chart bar", {"240", true}, {"15", false, false, true},
         {count_up(1, 16), count_up(17, 30)}},
        {bars_of(30, 15), "15", "24x7", {}, 3, {}, "5", "60"}, Way::Batch);

    // A live run knows its first three rows from the start. From then on it shows what has
    // come of a bar with lookahead, and takes every trade. An array cannot change what it
    // holds, so it takes a row when the row is over.
    for (const auto way : {Way::Bars, Way::Trades})
        run({"an hour in progress", hour_ahead, {"", true}, {"3 na", "4 na", "5 4", "6 4", "7 4", "8 4"}, 2, true},
            two_hours, way);
    run({"an hour in progress, trade by trade", hour_ahead, {"", true},
         {"3 na", "104 na", "4 na", "105 4", "5 4", "106 4", "6 4", "107 4", "7 4", "108 4", "8 4"}, 2, true},
        two_hours, Way::TwoTrades);
    run({"an array in progress", hour_ahead, {"15", false, false, true},
         {"1 2 3", "1 2 3 4", "5", "5 6", "5 6 7", "5 6 7 8"}, 2, true}, two_hours, Way::Bars);
    run({"an array in progress, trade by trade", hour_ahead, {"15", false, false, true},
         {"1 2 3", "1 2 3 4", "", "5", "5 6", "5 6 7", "5 6 7 8"}, 2, true}, two_hours, Way::TwoTrades);

    // Rows of five minutes beside the chart: the first hour has 1 to 12.
    const Request fives{"5", false, false, true};
    const std::vector<std::string> whole_hours{"1 2 3 4 5 6 7 8 9 10 11 12", "13 14 15 16 17 18 19 20 21 22 23 24"};
    const Feed split{bars_of(8, 15, 3), "15", "24x7", bars_of(24, 5)};
    run({"an array of finer rows", hour, fives, whole_hours}, split, Way::Batch);
    run({"an array of three finer rows each", hour, {"15", false, false, true}, {"3 6 9 12", "15 18 21 24"}},
        split, Way::Batch);
    // The last chart bar is still forming. The bars before it do not know its rows.
    run({"an array of finer rows, the last bar still forming", hour_ahead, fives,
         {whole_hours[0], "13 14 15 16 17 18 19 20 21", whole_hours[1]}, 2, true}, split, Way::FormingEnd);
    run({"finer rows", hour, {"5"}, {"12 11", "24 23"}}, split, Way::Batch);
    run({"finer rows, both with lookahead", hour_ahead, {"5", true}, {"1 na", "13 12"}}, split, Way::Batch);
    // Two hours are no multiple of a chart bar of 45 minutes. The finer rows end them on time.
    run({"two hours in an hour and a half", {"90"}, {"120"}, {"", "24 na", "48 24", "72 48"}},
        {bars_of(8, 45, 9), "45", "24x7", bars_of(72, 5)}, Way::Batch);
    // Two quarters of a leap year have 91 days each. Their months end on days 31, 60 and 91,
    // and on days 121, 152 and 182.
    const Feed half_year{bars_of(2, 91 * 1440, 91), "3M", "24x7", bars_of(182, 1440), 3, {}, "1D"};
    run({"a quarter's months beside days", {"3M"}, {"1M"}, {"91 60", "182 152"}}, half_year, Way::Batch);
    run({"an array of a quarter's months beside days", {"3M"}, {"1M", false, false, true},
         {"31 60 91", "121 152 182"}}, half_year, Way::Batch);

    // Twenty minutes later the finer rows begin, so the first chart bar has none.
    auto late = split;
    late.fives.erase(late.fives.begin(), late.fives.begin() + 4);
    for (const auto& outer : {hour, hour_ahead}) {
        run({"an array of late finer rows", outer, fives, {"5 6 7 8 9 10 11 12", whole_hours[1]}}, late, Way::Batch);
        run({"late finer rows", outer, {"5"}, {"12 11", "24 23"}}, late, Way::Batch);
        run({"late finer rows with lookahead", outer, {"5", true}, {"", "13 12"}}, late, Way::Batch);
    }

    // Rows of one minute beside those of five: the first hour has 1 to 60, or 21 to 60 when
    // they begin twenty minutes later. They serve what the rows of five minutes don't divide.
    const Request minutes{"1", false, false, true};
    auto both = split;
    both.minutes = bars_of(120, 1);
    run({"an array of the finest rows", hour, minutes, {count_up(1, 60), count_up(61, 120)}}, both, Way::Batch);
    run({"an array of the rows between", hour, fives, whole_hours}, both, Way::Batch);
    run({"the finest rows", hour, {"1"}, {"60 59", "120 119"}}, both, Way::Batch);
    run({"the finest rows, both with lookahead", hour_ahead, {"1", true}, {"1 na", "61 60"}}, both, Way::Batch);
    both.minutes.erase(both.minutes.begin(), both.minutes.begin() + 20);
    run({"an array of the finest rows, late", hour, minutes, {count_up(21, 60), count_up(61, 120)}}, both, Way::Batch);

    // On a chart of hours each outer bar is a quarter of one.
    const Request quarter{"15"};
    const Feed on_hours{bars_of(2, 60, 12), "60", "24x7", bars_of(24, 5)};
    const std::vector<std::string> own{"3 na", "6 3", "9 6", "12 9", "15 12", "18 15", "21 18", "24 21"};
    for (const bool ahead : {false, true})
        run({"a quarter's own timeframe on a longer chart", quarter, {"", ahead}, own}, on_hours, Way::Batch);
    run({"an array in a quarter", quarter, fives,
         {"1 2 3", "4 5 6", "7 8 9", "10 11 12", "13 14 15", "16 17 18", "19 20 21", "22 23 24"}},
        on_hours, Way::Batch);
    run({"finer rows in a quarter", quarter, {"5"},
         {"3 2", "6 5", "9 8", "12 11", "15 14", "18 17", "21 20", "24 23"}}, on_hours, Way::Batch);
    run({"finer rows in a quarter with lookahead", quarter, {"5", true},
         {"1 na", "4 3", "7 6", "10 9", "13 12", "16 15", "19 18", "22 21"}}, on_hours, Way::Batch);
    run({"half hours in a quarter", quarter, {"30"},
         {"", "6 na", "6 na", "12 6", "12 6", "18 12", "18 12", "24 18"}}, on_hours, Way::Batch);
    run({"half hours in a quarter with lookahead", quarter, {"30", true},
         {"6 na", "6 na", "12 6", "12 6", "18 12", "18 12", "24 18", "24 18"}}, on_hours, Way::Batch);
    run({"the chart's hours in a quarter", quarter, {"60"},
         {"", "", "", "12 na", "12 na", "12 na", "12 na", "24 12"}}, on_hours, Way::Batch);
    run({"the chart's hours in a quarter with lookahead", quarter, {"60", true},
         {"12 na", "12 na", "12 na", "12 na", "24 12", "24 12", "24 12", "24 12"}}, on_hours, Way::Batch);

    // One request in two outer ones and on the chart: each of them has its own.
    const Request quarters_of{"15", false, false, true};
    for (const auto way : {Way::Batch, Way::Bars, Way::Trades})
        ok &= check({{"shared, in an hour", hour, quarters_of, {"1 2 3 4", "5 6 7 8"}},
                     {"shared, in half an hour", {"30"}, quarters_of, {"1 2", "3 4", "5 6", "7 8"}},
                     {"shared, on the chart", {""}, quarters_of, {"1", "2", "3", "4", "5", "6", "7", "8"}}},
                    two_hours, way);

    // The outer bar decides which timeframes are finer, and the unit before the count.
    const auto refuses = [&](const std::vector<Case>& wrong, const Feed& feed) {
        Host refused(wrong, "24x7");
        play(refused, feed, Way::Batch);
        if (refused.last_error().find(
                "request.security_lower_tf: requested timeframe must be finer than the chart timeframe")
            != std::string::npos) return;
        ok = false;
        std::cerr << "FAIL " << wrong.front().name << ": got '" << refused.last_error() << "'\n";
    };
    refuses({{"an hour inside half an hour", {"30"}, hours, {}}}, quarters);
    refuses({{"a week inside ten days", {"10D"}, {"1W", false, false, true}, {}}}, {bars_of(35, 1440), "D"});
    return ok ? 0 : 1;
}

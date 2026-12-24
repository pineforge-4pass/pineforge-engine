#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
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
// for an outer bar that is over what the run over all rows gives. The script can know the
// outer request before the run or make both of them during it: they read the same.

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 1'704'067'200'000;  // in UTC, of the first day of a year

const std::string chart_symbol = "TEST:CHART", other_symbol = "TEST:OTHER";

struct Request {
    std::string timeframe;  // empty: the timeframe of the bar that asks
    bool ahead = false, gaps = false, array = false;
    std::string symbol = chart_symbol;
};

// Without a timeframe the outer request is the chart itself. Each outer bar reads the
// close of the inner bar and the closes before it, or every close of an array.
struct Case {
    std::string name;
    Request outer, inner;
    std::vector<std::string> reads;  // the last one of each outer bar
    std::size_t depth = 2;           // how many closes, the newest first
    bool every = false;              // each change of a read instead
    std::vector<Request> between{};  // from the outer request to the inner one

    const Request& request(std::size_t level) const {
        return !level ? outer : level <= between.size() ? between[level - 1] : inner;
    }
};

// Bars of the other symbol. The k-th one closes at `before` + k.
struct Others {
    int minutes, count, before;
    int late = 0;  // so many minutes after midnight the first one opens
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
    std::vector<Bar> own{};       // the chart's bars, where they are handed in beside such rows
    std::vector<Others> others{};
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
struct Made final : RuntimeContextEvaluator {
    using Asks = std::function<bool(Made&, const Bar&)>;
    source::PineRuntimeSecurityCursor cursor;
    std::size_t depth;
    Asks asks;  // true: the expression is another request, else it reads the closes
    std::vector<std::string> closes;  // the newest first
    std::string shown;

    Made(source::PineRuntimeSecurityCursor its, std::size_t shows, Asks expression)
        : cursor(std::move(its)), depth(shows), asks(std::move(expression)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        const auto deliver = [&](const Bar& bar, bool) {
            if (asks(*this, bar)) return;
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
    const bool during;  // whether the outer requests are made during the run as well
    // By case: the opening of each outer bar, and what it read.
    std::vector<std::vector<std::pair<std::int64_t, std::string>>> reads;
    bool two_symbols = false;
    std::string strayed;  // with two symbols: a bar that saw another symbol or end than its own

    Host(const std::vector<Case>& asked, const char* hours, bool made_during_run)
        : cases(asked), during(made_during_run), reads(asked.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_string("tickerid", chart_symbol);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < cases.size(); ++i) {
            const Request& outer = cases[i].outer;
            const int id = static_cast<int>(i);
            if (outer.timeframe.empty()) continue;
            if (outer.symbol == chart_symbol)
                register_security_eval(id, outer.timeframe, input_tf_, outer.ahead, outer.gaps);
            else
                register_security_eval(id, outer.symbol, outer.timeframe, input_tf_, outer.ahead, outer.gaps);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto i = static_cast<std::size_t>(id);
        look(i, 0, bar);
        ask(i, bar);
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < cases.size(); ++i) {
            if (cases[i].outer.timeframe.empty()) ask(i, bar);
            else if (during) read(i, 0);
        }
    }
    void look(std::size_t i, std::size_t level, const Bar& bar) {
        if (!two_symbols) return;
        const auto& symbol = cases[i].request(level).symbol;
        while (level && cases[i].request(level).timeframe.empty()) --level;
        const auto& timeframe = cases[i].request(level).timeframe;
        if (syminfo_.tickerid != symbol || time_close() != bar.timestamp + std::stoi(timeframe) * minute)
            strayed = symbol + ' ' + timeframe + " saw " + syminfo_.tickerid + " until " + std::to_string(time_close());
    }
    // What the bar that asks reads of the request at this level. The outer one has level 0.
    const std::string& read(std::size_t i, std::size_t level) {
        const Request& asked = cases[i].request(level);
        auto& service = runtime_contexts();
        // The cases can have the same request inside, so there only the bar that asks tells two apart.
        const auto handle = service.get_or_create(
            {level ? 1000 + level : i + 1, asked.symbol + ' ' + asked.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked.symbol, asked.timeframe, asked.ahead, asked.gaps, asked.array),
                    cases[i].depth, [this, i, level](Made& of, const Bar& bar) { return asks(i, level, of, bar); });
            });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).shown;
    }
    bool asks(std::size_t i, std::size_t level, Made& of, const Bar& bar) {
        const source::PineRuntimeSecurityScope body(*this, of.cursor);
        look(i, level, bar);
        if (level > cases[i].between.size()) return false;
        if (level) of.shown = read(i, level + 1);
        else ask(i, bar);
        return true;
    }
    void ask(std::size_t i, const Bar& bar) {
        const auto& shown = read(i, 1);
        auto& own = reads[i];
        if (own.empty() || own.back().first != bar.timestamp || (cases[i].every && own.back().second != shown))
            own.emplace_back(bar.timestamp, shown);
        else own.back().second = shown;
    }
};

bool play(Host& host, const Feed& feed, Way way) {
    const auto& rows = feed.rows;
    const int count = static_cast<int>(rows.size());
    const char* const chart = feed.chart ? feed.chart : feed.timeframe;
    if (!feed.fives.empty()
        && !host.set_aux_security_feed(feed.fives.data(), static_cast<int>(feed.fives.size()), feed.beside)) return false;
    if (!feed.minutes.empty() && !host.set_aux_security_finer_feed(
            feed.minutes.data(), static_cast<int>(feed.minutes.size()), "1")) return false;
    if (!feed.own.empty() && !host.set_chart_bars(feed.own.data(), static_cast<int>(feed.own.size()))) return false;
    for (const auto& bars : feed.others) {
        host.two_symbols = true;
        auto handed = bars_of(bars.count, bars.minutes);
        std::vector<std::int64_t> closes;
        for (auto& bar : handed) {
            bar.open = bar.high = bar.low = bar.close += bars.before;
            bar.timestamp += bars.late * minute;
            closes.push_back(bar.timestamp + bars.minutes * minute);
        }
        if (!host.set_symbol_feed(other_symbol, std::to_string(bars.minutes), handed.data(), closes.data(),
                                  static_cast<int>(handed.size()))) return false;
    }
    if (way == Way::Batch || way == Way::FormingEnd) {
        if (way == Way::FormingEnd) host.set_realtime_tail(true, count);
        const int magnifier = feed.own.empty() ? -1 : 1;  // -1: nobody says
        host.run(rows.data(), count, feed.timeframe, chart, magnifier);
        return true;
    }
    std::size_t at = way == Way::Bars ? static_cast<std::size_t>(feed.known) : 3;
    const auto width = rows[1].timestamp - rows[0].timestamp;
    std::uint64_t number = 0;
    bool ok = host.stream_begin(rows.data(), static_cast<int>(at), feed.timeframe, chart);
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
bool check_run(const std::vector<Case>& cases, const Feed& feed, Way way, bool during) {
    Host host(cases, feed.hours, during);
    const bool played = play(host, feed, way);
    bool ok = true;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        std::vector<std::string> got;
        for (const auto& read : host.reads[i]) got.push_back(read.second);
        if (played && host.last_error().empty() && host.strayed.empty() && got == cases[i].reads) continue;
        ok = false;
        std::cerr << "FAIL " << cases[i].name << (during ? ", both made during the run" : "") << ", way "
                  << static_cast<int>(way) << ": expected";
        for (const auto& value : cases[i].reads) std::cerr << " [" << value << ']';
        std::cerr << ", got";
        for (const auto& value : got) std::cerr << " [" << value << ']';
        std::cerr << ", error '" << host.last_error() << "' " << host.strayed << '\n';
    }
    return ok;
}

// A script makes a request when it calculates, once for each row here. So it doesn't see the first
// of two trades.
bool check(const std::vector<Case>& cases, const Feed& feed, Way way) {
    const bool known = check_run(cases, feed, way, false);
    return (way == Way::TwoTrades || check_run(cases, feed, way, true)) && known;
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
    // Nothing trades in the first half of the second hour. "Where no requested bar holds the opening,
    // lookahead on keeps the last one before it" (docs/pages/mtf.md), here the opening of that hour.
    for (const auto& outer : {hour, hour_ahead}) {
        each_way({"a finer timeframe with lookahead without two first rows", outer, {"15", true},
                  {"1 na", "4 3", "9 8"}}, without(quarters, 5, 2));
        each_way({"half hours with lookahead without two first rows", outer, {"30", true},
                  {"2 na", "4 2", "10 8"}}, without(quarters, 5, 2));
    }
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

    // The bars of a day begin at 8:00, beside the hours 0930-1600: 16 half hours a day. A week ends
    // with Friday's last bar. The hours in it are those of the chart, also the early ones: the bar
    // of 8:00 alone, those of 8:30 and 9:00, and from 9:30 on two each.
    Feed early{bars_of(160, 30), "30", "0930-1600"};
    std::vector<std::string> week_hours(2);
    for (int k = 0; k < 160; ++k) {
        early.rows[static_cast<std::size_t>(k)].timestamp =
            midnight + ((k / 16 + k / 80 * 2) * 1440 + 480 + k % 16 * 30) * minute;
        if (k % 2 == 0 || k % 16 == 15)
            week_hours[static_cast<std::size_t>(k / 80)] += (k % 80 ? " " : "") + std::to_string(k + 1);
    }
    each_way({"an hour in a week with early bars", {"W"}, {"60"}, {"80 79", "160 159"}}, early);
    each_way({"the hours of a week with early bars", {"W"}, hours, week_hours}, early);

    // Six hours a day, and on Saturday the rows 31 and 32, two hours in the evening alone. "Such an evening is
    // that date's own trading" (docs/pages/mtf.md), so an hour in that day is one of them, also in a live run.
    // By trades the last hour is still open when the day is read, and no hours say that the day ends with it.
    Feed evening{bars_of(38, 60), "60", "0900-1500:23456"};
    for (int k = 0; k < 38; ++k) {
        const int hour = k < 30 ? k / 6 * 24 + 9 + k % 6 : k < 32 ? 5 * 24 + 18 + k - 30 : 7 * 24 + 9 + k - 32;
        evening.rows[static_cast<std::size_t>(k)].timestamp = midnight + hour * 60 * minute;
    }
    for (const auto way : {Way::Batch, Way::Bars})
        run({"an hour in a day that trades in the evening alone", {"D", true}, {"60"},
             {"6 5", "12 11", "18 17", "24 23", "30 29", "32 31", "38 37"}}, evening, way);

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

    // The chart's own hours, of which the k-th closes at 100 times k, alone and beside rows of 15
    // minutes. The first, the fourth and the last hour have no row. With the bar magnifier on they
    // are chart bars all the same (strategy_set_chart_bars in pineforge.h). So a request that whole
    // hours fill reads one thing both times, on the chart and inside another request.
    Feed hours_alone{bars_of(8, 60, 100), "60"};
    Feed beside_rows{bars_of(32, 15), "15", "24x7", {}, 3, {}, "5", "60", bars_of(8, 60, 100)};
    for (const int first : {28, 12, 0})
        beside_rows.rows.erase(beside_rows.rows.begin() + first, beside_rows.rows.begin() + first + 4);
    const std::vector<Case> whole_ones{
        {"the chart's own hour", {""}, {"60"},
         {"100 na", "200 100", "300 200", "400 300", "500 400", "600 500", "700 600", "800 700"}},
        {"an array of the chart's own hour", {""}, {"60", false, false, true},
         {"100", "200", "300", "400", "500", "600", "700", "800"}},
        {"two hours on the chart", {""}, {"120"},
         {"", "200 na", "200 na", "400 200", "400 200", "600 400", "600 400", "800 600"}},
        {"two hours on the chart with lookahead", {""}, {"120", true},
         {"200 na", "200 na", "400 200", "400 200", "600 400", "600 400", "800 600", "800 600"}},
        {"four hours on the chart with gaps", {""}, {"240", false, true}, {"", "", "", "400 na", "", "", "", "800 400"}},
        {"four hours in an hour", {"60"}, {"240"},
         {"", "", "", "400 na", "400 na", "400 na", "400 na", "800 400"}},
        {"an hour in four", {"240"}, {"60"}, {"400 300", "800 700"}},
        {"an array of the hours in four", {"240"}, {"60", false, false, true}, {"100 200 300 400", "500 600 700 800"}},
        {"an hour in four, both with lookahead", {"240", true}, {"60", true}, {"100 na", "500 400"}},
        {"two hours in four, both with lookahead", {"240", true}, {"120", true}, {"200 na", "600 400"}},
    };
    for (const Case& one : whole_ones)
        for (const Feed* feed : {&hours_alone, &beside_rows}) run(one, *feed, Way::Batch);
    // A shorter one is made of the rows, and an hour without any has none of it.
    run({"half hours on the chart", {""}, {"30"},
         {"", "8 6", "12 10", "12 10", "20 18", "24 22", "28 26", "28 26"}}, beside_rows, Way::Batch);
    run({"an array of the rows on the chart", {""}, {"15", false, false, true},
         {"", "5 6 7 8", "9 10 11 12", "", "17 18 19 20", "21 22 23 24", "25 26 27 28", ""}}, beside_rows, Way::Batch);
    run({"an array of the rows in four hours", {"240"}, {"15", false, false, true},
         {"5 6 7 8 9 10 11 12", count_up(17, 28)}}, beside_rows, Way::Batch);

    // One request in two outer ones and on the chart: each of them has its own.
    const Request quarters_of{"15", false, false, true};
    for (const auto way : {Way::Batch, Way::Bars, Way::Trades})
        ok &= check({{"shared, in an hour", hour, quarters_of, {"1 2 3 4", "5 6 7 8"}},
                     {"shared, in half an hour", {"30"}, quarters_of, {"1 2", "3 4", "5 6", "7 8"}},
                     {"shared, on the chart", {""}, quarters_of, {"1", "2", "3", "4", "5", "6", "7", "8"}}},
                    two_hours, way);

    // Bars of so many rows: every pair of an outer and an inner one, each with and without
    // lookahead, the inner one also with gaps and as an array. Row k closes at k. An outer bar of
    // four rows ends with row 4, 8 and so on, and its inner bars of two rows close at 2 and 4, at 6
    // and 8. With lookahead the first of them shows, else the last one.
    struct Bars {
        const char* timeframe;
        int rows;
    };
    const auto pairs = [&](const std::vector<Bars>& outers, const std::vector<Bars>& inners, const Feed& feed) {
        std::vector<Case> cases;
        const int count = static_cast<int>(feed.rows.size());
        for (const Bars& outer : outers)
            for (const bool ahead : {false, true})
                for (const Bars& inner : inners)
                    for (const Request& asked : {Request{inner.timeframe}, Request{inner.timeframe, true},
                                                 Request{inner.timeframe, false, true},
                                                 Request{inner.timeframe, false, false, true}}) {
                        const int step = inner.rows ? inner.rows : outer.rows;  // none: the outer one's own
                        Case one{std::string("\"") + inner.timeframe + (asked.ahead ? "\" with lookahead" : "\"")
                                     + (asked.gaps ? " with gaps" : "") + (asked.array ? " as an array" : "")
                                     + " in \"" + outer.timeframe + (ahead ? "\" with lookahead" : "\""),
                                 {outer.timeframe, ahead}, asked, {}, 1};
                        for (int last = outer.rows; last <= count; last += outer.rows) {
                            const int first = last - outer.rows + step;
                            std::string all = std::to_string(first);
                            for (int close = first + step; asked.array && close <= last; close += step)
                                all += " " + std::to_string(close);
                            one.reads.push_back((asked.array || asked.ahead) ? all : std::to_string(last));
                        }
                        cases.push_back(one);
                    }
        for (const auto way : {Way::Batch, Way::Bars, Way::Trades}) ok &= check(cases, feed, way);
    };
    // A chart of 60 minutes that is joined from its rows. An outer bar of its own timeframe, or of
    // one that no whole number of chart bars fills, has all of its rows, whichever of them brings it.
    pairs({{"60", 4}, {"90", 6}, {"240", 16}}, {{"15", 1}, {"30", 2}, {"", 0}},
          {bars_of(96, 15), "15", "24x7", {}, 3, {}, "5", "60"});
    // Days from Monday, 1 January on: thirteen pairs of weeks.
    pairs({{"2W", 14}}, {{"D", 1}, {"1W", 7}, {"", 0}}, {bars_of(182, 1440), "D"});

    // The same days are the first two quarters of a leap year, with 91 days each. Their months end
    // on days 31, 60 and 91, and on days 121, 152 and 182.
    const Feed half{bars_of(182, 1440), "D"};
    for (const bool ahead : {false, true}) {
        const Request three_months{"3M", ahead};
        each_way({"a month in a quarter", three_months, {"1M"}, {"91 60", "182 152"}}, half);
        each_way({"a month in a quarter with lookahead", three_months, {"1M", true}, {"31 na", "121 91"}}, half);
        each_way({"a month in a quarter with gaps", three_months, {"1M", false, true}, {"91 60", "182 152"}}, half);
        each_way({"an array of a quarter's months", three_months, {"1M", false, false, true},
                  {"31 60 91", "121 152 182"}}, half);
        each_way({"a day in a quarter", three_months, {"D"}, {"91 90", "182 181"}}, half);
        each_way({"a day in a quarter with lookahead", three_months, {"D", true}, {"1 na", "92 91"}}, half);
        each_way({"an array of a quarter's days", three_months, {"D", false, false, true},
                  {count_up(1, 91), count_up(92, 182)}}, half);
    }
    // The last week of June has no row, so the first row of July ends the second quarter and the
    // thirteenth pair of weeks. It is no row of theirs.
    const auto week_missing = without({bars_of(196, 1440), "D"}, 176, 7);
    std::vector<std::string> pairs_end;
    for (int last = 14; last <= 196; last += 14) pairs_end.push_back(std::to_string(last == 182 ? 175 : last));
    each_way({"a day in a quarter without its last week", {"3M"}, {"D"}, {"91 90", "175 174"}}, week_missing);
    each_way({"an array of the days of such a quarter", {"3M"}, {"D", false, false, true},
              {count_up(1, 91), count_up(92, 175)}}, week_missing);
    each_way({"a day in two weeks without the second", {"2W"}, {"D"}, pairs_end, 1}, week_missing);
    each_way({"a week in two weeks without the second, with gaps", {"2W"}, {"1W", false, true}, pairs_end, 1},
             week_missing);

    // The outer request, the inner one or both can be of another symbol. Here the other
    // symbol's quarters close at 101 to 116, its half hours at 401 to 408, its hours at 201 to
    // 204, its two hours at 301 and 302.
    const auto of_other = [](std::string timeframe, bool ahead = false, bool array = false) {
        return Request{std::move(timeframe), ahead, false, array, other_symbol};
    };
    const auto batch = [&](const Case& one, const Feed& feed) { run(one, feed, Way::Batch); };
    Feed four_hours{bars_of(16, 15)};
    four_hours.others = {{15, 16, 100}, {30, 8, 400}, {60, 4, 200}, {120, 2, 300}};
    const std::vector<std::string> elements{"101 102 103 104", "105 106 107 108", "109 110 111 112", "113 114 115 116"};
    for (const auto& symbol : {chart_symbol, other_symbol}) {
        const Request asks{"60", false, false, false, symbol}, ahead{"60", true, false, false, symbol};
        batch({"another symbol", asks, of_other("15"), {"104 103", "108 107", "112 111", "116 115"}}, four_hours);
        batch({"another symbol, both with lookahead", ahead, of_other("15", true),
               {"101 na", "105 104", "109 108", "113 112"}}, four_hours);
        batch({"another symbol in the outer timeframe", asks, of_other(""),
               {"201 na", "202 201", "203 202", "204 203"}}, four_hours);
        batch({"an array of another symbol", asks, of_other("15", false, true), elements}, four_hours);
        batch({"an array of another symbol in an hour with lookahead", ahead, of_other("15", false, true), elements},
              four_hours);
        // These are longer than the chart's bars, not than the outer ones.
        batch({"an array of another symbol's half hours", asks, of_other("30", false, true),
               {"401 402", "403 404", "405 406", "407 408"}}, four_hours);
        batch({"another symbol's two hours", asks, of_other("120"), {"", "301 na", "301 na", "302 301"}}, four_hours);
        batch({"another symbol's two hours with gaps", asks, {"120", false, true, false, other_symbol},
               {"", "301 na", "", "302 301"}}, four_hours);
        batch({"another symbol's two hours, both with lookahead", ahead, of_other("120", true),
               {"301 na", "301 na", "302 301", "302 301"}}, four_hours);
    }
    batch({"the chart in another symbol", of_other("60"), {"15"}, {"4 3", "8 7", "12 11", "16 15"}}, four_hours);
    batch({"the chart in another symbol, both with lookahead", of_other("60", true), {"15", true},
           {"1 na", "5 4", "9 8", "13 12"}}, four_hours);
    batch({"the chart in another symbol's timeframe", of_other("60"), {""}, {"4 na", "8 4", "12 8", "16 12"}},
          four_hours);
    batch({"an array of the chart in another symbol", of_other("60"), quarters_of,
           {"1 2 3 4", "5 6 7 8", "9 10 11 12", "13 14 15 16"}}, four_hours);
    batch({"the chart's two hours in another symbol", of_other("60"), {"120"}, {"", "8 na", "8 na", "16 8"}},
          four_hours);
    batch({"the chart's two hours in another symbol, both with lookahead", of_other("60", true), {"120", true},
           {"8 na", "8 na", "16 8", "16 8"}}, four_hours);

    // Quarters that open five minutes late: three close in the first hour, four in the second.
    auto late_quarters = two_hours;
    late_quarters.others = {{15, 8, 100, 5}};
    batch({"another symbol's late quarters", hour, of_other("15"), {"103 102", "107 106"}}, late_quarters);
    batch({"an array of another symbol's late quarters", hour, of_other("15", false, true),
           {"101 102 103", "104 105 106 107"}}, late_quarters);
    // Hours that open at half past: the chart's bars count that are over when such an hour is.
    auto half_past = quarters;
    half_past.others = {{60, 2, 200, 30}};
    batch({"quarters in an hour from half past", of_other("60"), {"15"}, {"6 5", "10 9"}}, half_past);
    batch({"quarters in an hour from half past, both with lookahead", of_other("60", true), {"15", true},
           {"3 2", "7 6"}}, half_past);
    batch({"an array in an hour from half past", of_other("60"), quarters_of, {"3 4 5 6", "7 8 9 10"}}, half_past);
    batch({"hours in an hour from half past", of_other("60"), {"60"}, {"4 na", "8 4"}}, half_past);
    Feed chart_of_hours{bars_of(3, 60), "60"};
    chart_of_hours.others = half_past.others;
    batch({"a chart of hours in an hour from half past", of_other("60"), {"60"}, {"1 na", "2 1"}}, chart_of_hours);

    // Each row of this chart of hours brings four quarters that ask, one after the other.
    Feed four_a_row{bars_of(2, 60), "60", "24x7", bars_of(24, 5)};
    four_a_row.others = {{15, 8, 100}};
    const std::vector<std::string> each_quarter{"101 na", "102 101", "103 102", "104 103",
                                                "105 104", "106 105", "107 106", "108 107"};
    for (const auto& outer : {quarter, of_other("15")})
        batch({"another symbol's quarters, four a row", outer, of_other(""), each_quarter}, four_a_row);
    batch({"the chart's hours in quarters, four a row", of_other("15"), {"60"},
           {"", "", "", "1 na", "1 na", "1 na", "1 na", "2 1"}}, four_a_row);
    batch({"an array of finer rows in quarters, four a row", of_other("15"), fives,
           {"1 2 3", "4 5 6", "7 8 9", "10 11 12", "13 14 15", "16 17 18", "19 20 21", "22 23 24"}}, four_a_row);

    // Three requests, one inside the other. Two hours read the last hour in them.
    const std::vector<std::string> last_hours{"5 6 7 8", "13 14 15 16"};
    batch({"another symbol between two of the chart", {"120"}, quarters_of, last_hours, 2, false, {of_other("60")}},
          four_hours);
    batch({"the chart between two of another symbol", of_other("120"), of_other("15", false, true),
           {"105 106 107 108", "113 114 115 116"}, 2, false, {hour}}, four_hours);
    batch({"the chart in two of another symbol", of_other("120"), quarters_of, last_hours, 2, false, {of_other("60")}},
          four_hours);
    batch({"two of the chart in another symbol", of_other("120"), quarters_of, last_hours, 2, false, {hour}},
          four_hours);
    // With lookahead they read the first quarter, and the third hour's in the second two hours.
    batch({"three requests with lookahead", of_other("120", true), of_other("15", true), {"101 na", "109 108"},
           2, false, {hour_ahead}}, four_hours);

    // The outer bar decides which timeframes are finer, and the unit before the count.
    // expectation corrected: "requested timeframe must be finer than the chart timeframe" -> the
    // sentence below, because the outer request is the bound here, whatever the chart is
    // (docs/pages/mtf.md, "Validation rules").
    const auto refuses = [&](const std::vector<Case>& wrong, const Feed& feed, std::string said = {}) {
        if (said.empty()) said = "request.security_lower_tf: requested timeframe '"
            + wrong.front().inner.timeframe + "' must not be larger than '" + wrong.front().outer.timeframe
            + "', the timeframe of the request around it. The unit decides before the number.";
        for (const bool during : {false, true}) {
            Host refused(wrong, "24x7", during);
            play(refused, feed, Way::Batch);
            if (refused.last_error().find(said) != std::string::npos) continue;
            ok = false;
            std::cerr << "FAIL " << wrong.front().name << ": got '" << refused.last_error() << "'\n";
        }
    };
    refuses({{"an hour inside half an hour", {"30"}, hours, {}}}, quarters);
    refuses({{"a week inside ten days", {"10D"}, {"1W", false, false, true}, {}}}, {bars_of(35, 1440), "D"});
    refuses({{"a day inside 1440 minutes", {"1440"}, {"D", false, false, true}, {}}}, four_days);
    refuses({{"another symbol's hour inside half an hour", {"30"}, of_other("60", false, true), {}}}, four_hours);
    refuses({{"another symbol without bars of the outer timeframe", {"240"}, of_other(""), {}}}, four_hours,
            "no feed is installed for symbol '" + other_symbol + "' at timeframe '240'");
    return ok ? 0 : 1;
}

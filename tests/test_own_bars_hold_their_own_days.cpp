#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart can be run from its own bars of days, weeks or months, and a file can stamp them in several ways: at the
// opening of the first day, at midnight of its date, by the exchange's clock or by UTC, at the close in front of it,
// or at the bar's own close, as Friday's at 17:00 on Friday beside 1800-1700. Each of them holds the trading of its
// own days, from the first one's opening to the last one's close. "With lookahead off, a chart bar sees the last
// period that has ended by the chart bar's end" (docs/pages/mtf.md), and that close is the end. So Monday's bar shows
// none of Tuesday's prices, and a week none of the next one's: not in a request for shorter bars of the chart's own
// symbol or of another one, not in one for longer bars, and not in a request inside another one. An array of shorter
// bars has all of the chart bar's own ones, from its opening on, and no other. `time_close` is that close, too, and
// `time` is the stamp. The dates and the prices are made up: the rows of half an hour count from 1 on, and each trades
// at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Minutes from the midnight of a date, by the exchange's clock.
struct Part {
    int from, until;
    constexpr int rows() const { return (until - from) / 30; }
};
// The hours: a night on the date before that trades, or none, and the day itself, which can open on the evening before.
struct Market {
    const char *hours, *type, *zone;
    int behind_utc;  // in minutes; the clocks of these zones never change
    Part night, day;
    constexpr int rows() const { return night.rows() + day.rows(); }
};
constexpr Market futures{"1800-1700", "futures", "America/Bogota", 300, {0, 0}, {-360, 1020}};
constexpr Market named{"1800-1700:23456", "futures", "America/Bogota", 300, {0, 0}, {-360, 1020}};
constexpr Market earlier{"1700-1600", "futures", "America/Bogota", 300, {0, 0}, {-420, 960}};
constexpr Market unbroken{"1700-1700", "futures", "America/Bogota", 300, {0, 0}, {-420, 1020}};
constexpr Market split{"1500-0500,0845-1345", "futures", "Asia/Taipei", -480, {900, 1740}, {525, 825}};
constexpr Market share{"0930-1600", "stock", "America/Bogota", 300, {0, 0}, {570, 960}};

enum class Stamped { own_close, close_before, opening, own_midnight, utc_midnight };
constexpr const char* stamp_names[]{"their own close", "the close in front of them", "their opening",
                                    "midnight of the exchange", "midnight in UTC"};
struct File {
    const Market* market;
    Stamped stamped;
};
constexpr File files[]{
    {&futures, Stamped::own_close},    {&futures, Stamped::close_before}, {&futures, Stamped::opening},
    {&futures, Stamped::own_midnight}, {&futures, Stamped::utc_midnight}, {&named, Stamped::own_close},
    {&earlier, Stamped::own_close},    {&earlier, Stamped::own_midnight}, {&earlier, Stamped::utc_midnight},
    {&split, Stamped::own_close},      {&split, Stamped::opening},        {&split, Stamped::own_midnight},
    {&split, Stamped::utc_midnight},   {&share, Stamped::own_close},      {&share, Stamped::own_midnight},
    {&share, Stamped::utc_midnight},
};

// Date 0 is Monday, 1 January 2029, and the days are the weekdays from it on.
constexpr std::int64_t first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int date_of(int day) { return day / 5 * 7 + day % 5; }
constexpr Stamp at(const Market& market, int date, int minutes) {
    return ((first_date + date) * 1440 + minutes + market.behind_utc) * 60'000;
}
// The opening of a row of a day, and the end of the last one.
Stamp opens(const Market& market, int day, int row) {
    const int date = date_of(day), nights = market.night.rows();
    if (row < nights) return at(market, date - (day % 5 ? 1 : 3), market.night.from + row * 30);
    return at(market, date, market.day.from + (row - nights) * 30);
}
Stamp closes(const Market& market, int day) { return at(market, date_of(day), market.day.until); }

// Which week, month, quarter or year holds a day.
int period(const std::string& timeframe, int day) {
    if (timeframe == "D" || timeframe == "1D") return day;
    if (timeframe == "W" || timeframe == "1W") return day / 5;
    const auto date = native_calendar::native_civil_date(first_date + date_of(day));
    const int month = static_cast<int>(date.year) * 12 + date.month - 1;
    return timeframe == "3M" ? month / 3 : timeframe == "12M" ? month / 12 : month;
}
// The days of the last bar of a timeframe that is over when `day` ends. Below zero there is none.
struct Days {
    int first, last;
};
Days last_over(const std::string& timeframe, int day) {
    while (day >= 0 && period(timeframe, day + 1) == period(timeframe, day)) --day;
    Days over{day, day};
    while (over.first > 0 && period(timeframe, over.first - 1) == period(timeframe, day)) --over.first;
    return over;
}

struct Request {
    std::string timeframe, inside;  // the request around it, or nothing
    bool array = false;             // all the bars that a chart bar holds
};

// The first and the last row of what a request shows at the end of `day`, which ends a bar of the chart.
std::string expected(const Market& market, const std::string& chart, const Request& request, int day) {
    if (request.array) {
        const Days own = last_over(chart, day);
        return std::to_string(own.first * market.rows() + 1) + '-' + std::to_string((own.last + 1) * market.rows());
    }
    if (!request.inside.empty()) day = last_over(request.inside, day).last;
    const bool within = request.timeframe == "60" || request.timeframe == "240";
    const Days over = within ? Days{day, day} : last_over(request.timeframe, day);
    if (over.last < 0) return "nothing";
    const int last = (over.last + 1) * market.rows(), width = request.timeframe == "60" ? 2 : 8;
    const int left = market.day.rows() % width;  // of the day's last bar, which its close cuts
    const int first = within ? last - (left ? left : width) + 1 : over.first * market.rows() + 1;
    return std::to_string(first) + '-' + std::to_string(last);
}
std::string rows_of(const Bar& bar) {
    if (bar.volume <= 0) return "nothing";
    return std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close));
}
// An array with one more element: the open of its first one and the close of its last one.
Bar with(const Bar& array, const Bar& next) {
    if (array.volume <= 0) return next;
    Bar all = array;
    all.close = next.close;
    return all;
}

// The bars of the file itself.
struct Chart {
    std::string timeframe;
    std::vector<Bar> bars;
    std::vector<int> ends;  // the last day of each
};
Chart chart_of(const File& file, const std::string& timeframe, int days) {
    const Market& market = *file.market;
    const auto stamp = [&](int first, int last) {
        switch (file.stamped) {
            case Stamped::own_close: return closes(market, last);
            case Stamped::close_before: return at(market, date_of(first) - 1, market.day.until);
            case Stamped::opening: return opens(market, first, 0);
            case Stamped::own_midnight: return at(market, date_of(first), 0);
            default: return at(market, date_of(first), -market.behind_utc);
        }
    };
    Chart chart{timeframe, {}, {}};
    for (int first = 0; first < days; first = chart.ends.back() + 1) {
        int last = first;
        while (period(timeframe, last + 1) == period(timeframe, first)) ++last;
        const double open = first * market.rows() + 1, close = (last + 1) * market.rows();
        chart.bars.push_back({open, close, open, close, 1, stamp(first, last)});
        chart.ends.push_back(last);
    }
    return chart;
}

// The rows beside the chart, and the hours and the days of another symbol that trades like it.
struct Beside {
    std::vector<Bar> rows, hours, days;
    std::vector<Stamp> hour_ends, day_ends;
};
Beside beside(const Market& market, int days) {
    Beside out;
    const auto take = [&](std::vector<Bar>& bars, std::vector<Stamp>& ends, bool begins) {
        if (begins) {
            bars.push_back(out.rows.back());
            ends.emplace_back();
        }
        bars.back().high = bars.back().close = out.rows.back().close;
        ends.back() = out.rows.back().timestamp + 30 * 60'000;
    };
    for (int day = 0; day < days; ++day)
        for (int row = 0; row < market.rows(); ++row) {
            const auto k = static_cast<double>(out.rows.size() + 1);
            out.rows.push_back({k, k, k, k, 1, opens(market, day, row)});
            take(out.hours, out.hour_ends, row % 2 == 0);
            take(out.days, out.day_ends, row == 0);
        }
    return out;
}

enum class Way { written, made, other };  // in the script's text, while the script runs, or for another symbol
constexpr const char* way_names[]{"written in the script", "made while the script runs", "of another symbol"};

struct Script final : source::PineStrategyHost {
    const std::vector<Request> asked;
    const Way way;
    struct Read {
        Stamp time, closes;
        std::vector<Bar> shown;
    };
    std::vector<Read> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        const std::string inner;  // the timeframe that its expression asks for, or nothing
        Bar shown{};

        Made(Script& host, source::PineRuntimeSecurityCursor made, std::string asks)
            : script(host), cursor(std::move(made)), inner(std::move(asks)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                const Bar value = inner.empty() ? bar : script.make(100, inner, "");
                if (complete) shown = cursor.lower_array ? with(shown, value) : value;
            }, [&] { if (cursor.lower_array) shown = {}; });
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, std::vector<Request> requests, Way how)
        : asked(std::move(requests)), way(how), now_(asked.size()) {
        set_syminfo_type(market.type);
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    Bar make(std::uint64_t place, const std::string& timeframe, const std::string& inner, bool array = false) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe + '/' + inner, service.active_context()}, [&] {
            return std::make_unique<Made>(*this, make_runtime_security_cursor(timeframe, false, false, array), inner);
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const std::string symbol = "TEST:OTHER";
        for (std::size_t i = 0; way != Way::made && i < asked.size(); ++i) {
            const auto id = static_cast<int>(i);
            const auto& timeframe = asked[i].inside.empty() ? asked[i].timeframe : asked[i].inside;
            if (asked[i].array) register_security_lower_tf_eval(id, timeframe, input_tf_);
            else if (way == Way::written) register_security_eval(id, timeframe, input_tf_, false, false);
            else register_security_eval(id, symbol, timeframe, input_tf_, false, false, false);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (asked[place].array) {
            now_[place] = with(security_lower_tf_sub_bar_index(id) == 0 ? Bar{} : now_[place], bar);
            return;
        }
        const Bar value = asked[place].inside.empty() ? bar : make(100, asked[place].timeframe, "");
        if (complete) now_[place] = value;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; way == Way::made && i < asked.size(); ++i)
            now_[i] = asked[i].inside.empty() ? make(i, asked[i].timeframe, "", asked[i].array)
                                              : make(i, asked[i].inside, asked[i].timeframe);
        reads.push_back({bar.timestamp, chart_time_close(), now_});
    }

    std::vector<Bar> now_;
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

// `live`: whether the last fifth of the bars come one by one.
bool check(const File& file, const Chart& chart, const Beside* finer, const std::vector<Request>& asked, Way way,
           bool live = false) {
    const Market& market = *file.market;
    const auto name = std::string(market.hours) + ", bars stamped at " + stamp_names[static_cast<int>(file.stamped)]
        + ", chart " + chart.timeframe + ", requests " + way_names[static_cast<int>(way)] + (live ? ", live" : "");
    Script script(market, asked, way);
    bool taken = true;
    if (way == Way::other) {
        const std::string symbol = "TEST:OTHER";
        taken = script.set_symbol_facts(symbol, "timezone", market.zone)
            && script.set_symbol_facts(symbol, "session", market.hours)
            && script.set_symbol_facts(symbol, "type", market.type)
            && script.set_symbol_feed(symbol, "60", finer->hours.data(), finer->hour_ends.data(), count(finer->hours))
            && script.set_symbol_feed(symbol, "1D", finer->days.data(), finer->day_ends.data(), count(finer->days));
    } else if (finer) {
        taken = script.set_aux_security_feed(finer->rows.data(), count(finer->rows), "30");
    }
    const auto bars = chart.bars.size();
    const int known = count(chart.bars) * 4 / 5;
    if (taken && !live) script.run(chart.bars.data(), count(chart.bars), chart.timeframe, chart.timeframe);
    else if (taken && script.stream_begin(chart.bars.data(), known, chart.timeframe, chart.timeframe))
        for (std::size_t i = static_cast<std::size_t>(known); i < bars; ++i)
            if (!script.stream_push_bar(chart.bars[i])) break;
    if (!taken || !script.last_error().empty() || script.reads.size() != bars) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars << " chart bars and no error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }

    // Says on how many bars something is wrong, and what the first one of them shows.
    bool ok = true;
    const auto compare = [&](const std::string& what, const auto& want, const auto& got) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < bars; ++bar)
            if (want(bar) != got(bar) && !wrong++) first = bar;
        if (!wrong) return;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << what << ": wrong on " << wrong << " of " << bars << " bars, on bar "
                  << first + 1 << " expected " << want(first) << ", got " << got(first) << '\n';
    };
    for (std::size_t i = 0; i < asked.size(); ++i)
        compare('"' + asked[i].timeframe + '"' + (asked[i].inside.empty() ? "" : " inside \"" + asked[i].inside + '"')
                    + (asked[i].array ? ", an array" : ""),
                [&](std::size_t bar) { return expected(market, chart.timeframe, asked[i], chart.ends[bar]); },
                [&](std::size_t bar) { return rows_of(script.reads[bar].shown[i]); });
    compare("time", [&](std::size_t bar) { return chart.bars[bar].timestamp; },
            [&](std::size_t bar) { return script.reads[bar].time; });
    compare("time_close", [&](std::size_t bar) { return closes(market, chart.ends[bar]); },
            [&](std::size_t bar) { return script.reads[bar].closes; });
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // A run can be as short as one day or three, without a Friday's bar. The rows beside them say little of where a day
    // ends, and still none of the next day's shows.
    for (const Market* const market : {&split, &futures, &unbroken})
        for (const int days : {1, 3}) {
            const File file{market, Stamped::own_close};
            const auto finer = beside(*market, days + 1);
            for (const Way way : {Way::written, Way::made})
                ok &= check(file, chart_of(file, "1D", days), &finer, {{"60", ""}, {"60", "", true}}, way);
        }
    for (const File& file : files) {
        // A quarter of 13 weeks, with rows beside it.
        constexpr int quarter = 65;
        const auto finer = beside(*file.market, quarter);
        for (const std::string timeframe : {"1D", "1W", "1M"}) {
            const auto chart = chart_of(file, timeframe, quarter);
            std::vector<Request> asked{{"60", ""}, {"240", ""}, {"D", ""}, {"60", timeframe}, {"60", "", true}};
            if (timeframe == "1D") {
                asked.push_back({"W", ""});
                asked.push_back({"M", ""});
                asked.push_back({"60", "W"});
            }
            ok &= check(file, chart, &finer, asked, Way::made);
            ok &= check(file, chart, &finer, {{"60", ""}, {"D", ""}}, Way::other);
            ok &= check(file, chart, &finer, asked, Way::written);
        }
        // A year and a month, over history and live from December on. Without rows beside them days stamped at 13:45
        // can also be those that open behind it, where a Monday's night is Friday's. Several months are counted for
        // these then (test_requests_on_rows_at_a_close), and a request made in the run waits for the next bar.
        for (const std::string timeframe : {"1D", "1M"}) {
            const auto chart = chart_of(file, timeframe, 284);
            const bool either = file.market == &split && file.stamped == Stamped::own_close && timeframe == "1D";
            auto longer = timeframe == "1M" ? std::vector<Request>{{"3M", ""}, {"12M", ""}}
                                            : std::vector<Request>{{"W", ""}, {"M", ""}, {"3M", ""}, {"12M", ""}};
            if (either) longer.resize(2);
            for (const bool live : {false, true}) {
                if (!either) ok &= check(file, chart, nullptr, longer, Way::made, live);
                ok &= check(file, chart, nullptr, longer, Way::written, live);
            }
        }
    }
    return ok ? 0 : 1;
}

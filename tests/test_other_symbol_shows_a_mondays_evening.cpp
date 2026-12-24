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

// Hours with a night apart from the day that name their days put the night of a Monday on Friday's evening, and a
// market can trade it on Sunday's. A chart of days doesn't show which one it is if they are stamped at midnight or at
// their closes, nor does one of weeks or months at midnight. "There a request for another symbol with lookahead goes by
// the bars of that one, if it trades in the night of these hours and by day, too" (docs/pages/timeframes.md). It shows
// the bar "that opened by the chart bar's open" (docs/pages/mtf.md). So a chart bar that begins with a Monday shows
// that Monday's day and the hour that opens it, on either evening, whether the script's text names the request or the
// script makes it while it runs. Any other date opens on the evening before it.
//
// A symbol that trades from Sunday to Thursday, and in the evening alone, isn't in the market of the chart. It says
// nothing of its Mondays, and where these open on Friday's evening no hour of the Sunday behind that is shown.
// test_other_symbol_where_a_monday_opens_on_sunday.cpp asks where such chart bars end.
//
// The dates and the prices are made up, and each day trades around its number. The clock is UTC.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
// Day 0 is Monday, 6 January 2025. The data go from Thursday, the 2nd, to Friday, 28 February.
constexpr int first_date = -4, last_date = 53;
constexpr Stamp at(int day, int minutes) { return 1'736'121'600'000 + day * 24 * hour + minutes * minute; }
constexpr int weekday(int date) { return (date + 14) % 7; }  // Monday is 0
constexpr bool trades(int date) { return weekday(date) < 5; }
constexpr char hours[] = "1900-0745,0830-1320:23456";

struct Chart {
    const char *timeframe, *rows;
    bool handed_in;  // beside days, with midnight of the first dates
    bool at_closes;  // where the days are stamped, else at midnight
};
constexpr Chart charts[]{{"1D", "1D", false, false}, {"1W", "1D", false, false}, {"1M", "1D", false, false},
                         {"1W", "1D", true, false},  {"1M", "1D", true, false},  {"1W", "1D", true, true},
                         {"1M", "1D", true, true},   {"1W", "1W", false, false}, {"1M", "1M", false, false}};

// Which day, week or month holds a date.
int period(const std::string& timeframe, int date) {
    return timeframe == "1M" ? date >= 26 : timeframe == "1W" ? (date + 7) / 7 : date;
}

struct Asked {
    const char *symbol, *timeframe, *name;
};
constexpr Asked asked[]{{"TEST:B", "60", "the hour"}, {"TEST:C", "1D", "the day"},
                        {"TEST:D", "60", "the hour of the evenings"}};
constexpr std::size_t symbols = std::size(asked), evenings = 2;

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Stamp opened = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { opened = bar.timestamp; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    std::vector<std::array<Stamp, 2 * symbols>> reads;  // by chart bar: all of them in the text, and then made

    Host() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < symbols; ++id)
            register_security_eval(static_cast<int>(id), std::string(asked[id].symbol),
                                   std::string(asked[id].timeframe), input_tf_, true, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        known_[static_cast<std::size_t>(id)] = bar.timestamp;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        auto& read = reads.emplace_back();
        for (std::size_t id = 0; id < symbols; ++id) {
            read[id] = known_[id];
            read[symbols + id] = made(id);
        }
    }

private:
    Stamp made(std::size_t id) {
        auto& service = runtime_contexts();
        const std::string timeframe = asked[id].timeframe;
        const auto handle = service.get_or_create({id + 1, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string(asked[id].symbol), timeframe, true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).opened;
    }

    std::array<Stamp, symbols> known_{};
};

std::string written(Stamp time) {
    const auto minutes = (time - at(-28, 0)) / minute;
    return "day " + std::to_string(minutes / 1440 - 28) + ", " + std::to_string(minutes % 1440 / 60) + ':'
        + std::to_string(minutes % 60);
}

struct Feed {
    std::vector<Bar> bars;
    std::vector<Stamp> closes;
};

bool check(const Chart& chart, bool on_sunday) {
    const auto evening = [&](int date) {
        return at(date - (weekday(date) == 0 && !on_sunday ? 3 : 1), 19 * 60);
    };
    std::vector<Bar> rows, bars;
    std::array<Feed, symbols> feeds;
    std::vector<int> first;  // the first date of each chart bar
    double number = 0;
    for (int date = first_date - 7; date <= last_date; ++date) {
        if (!trades(date)) continue;
        ++number;
        const auto bar_at = [&](Stamp stamp) { return Bar{number, number + 0.5, number - 0.5, number, 1, stamp}; };
        const auto add = [&](Feed& feed, Stamp opens, Stamp closes) {
            feed.bars.push_back(bar_at(opens));
            feed.closes.push_back(closes);
        };
        const Stamp opens = evening(date), closes = at(date, 13 * 60 + 20);
        // The night, up to 7:45, and the day from 8:30 on.
        for (const auto& [begins, lasts] : {std::pair{opens, 765}, std::pair{at(date, 8 * 60 + 30), 290}})
            for (int from = 0; from < lasts; from += 60)
                add(feeds[0], begins + from * minute, begins + std::min(from + 60, lasts) * minute);
        add(feeds[1], opens, closes);
        for (int from = 19; from < 23; ++from)
            add(feeds[evenings], at(date - 1, from * 60), at(date - 1, from * 60 + 60));
        if (date < first_date) continue;
        rows.push_back(bar_at(chart.at_closes ? closes : at(date, 0)));
        if (first.empty() || period(chart.timeframe, first.back()) != period(chart.timeframe, date)) {
            first.push_back(date);
            bars.push_back(bar_at(at(date, 0)));
        } else {
            Bar& bar = bars.back();
            bar.high = number + 0.5;
            bar.close = number;
            bar.volume += 1;
        }
    }
    const bool own = std::string(chart.rows) != "1D";
    const auto name = std::string("[") + chart.timeframe + (own ? " alone" : chart.handed_in ? " handed in" : "")
        + (own ? ", at midnight" : chart.at_closes ? ", days at their closes" : ", days at midnight")
        + ", a Monday opens on " + (on_sunday ? "Sunday" : "Friday") + "] ";
    Host host;
    bool taken = !chart.handed_in || host.set_chart_bars(bars.data(), static_cast<int>(bars.size()));
    for (std::size_t id = 0; id < symbols; ++id)
        taken = taken && host.set_symbol_feed(asked[id].symbol, asked[id].timeframe, feeds[id].bars.data(),
                                              feeds[id].closes.data(), static_cast<int>(feeds[id].bars.size()));
    const auto& input = own ? bars : rows;
    if (taken) host.run(input.data(), static_cast<int>(input.size()), chart.rows, chart.timeframe);
    if (!taken || !host.last_error().empty() || host.reads.size() != first.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << first.size() << " chart bars, got " << host.reads.size()
                  << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // The evening that opens the first chart bar can lie ahead of the data, so nothing is asked of that bar.
    for (std::size_t bar = 1; bar < first.size(); ++bar)
        for (std::size_t place = 0; place < host.reads[bar].size(); ++place) {
            const auto id = place % symbols;
            // Where nothing tells of Sunday's evening the script reads an older hour. That isn't asked.
            if (id == evenings && on_sunday && weekday(first[bar]) == 0) continue;
            // The last bar that has opened by the opening of the chart bar's first date.
            const auto& held = feeds[id].bars;
            const auto behind = std::upper_bound(held.begin(), held.end(), evening(first[bar]),
                [](Stamp ms, const Bar& one) { return ms < one.timestamp; });
            const auto got = host.reads[bar][place], expected = std::prev(behind)->timestamp;
            if (got == expected) continue;
            ok = false;
            std::cerr << "FAIL " << name << "chart bar from day " << first[bar] << ", " << asked[id].name
                      << (place < symbols ? "" : ", requested during the run") << ": expected " << written(expected)
                      << ", got " << written(got) << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Chart& chart : charts)
        for (const bool on_sunday : {true, false}) ok &= check(chart, on_sunday);
    return ok ? 0 : 1;
}

#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A date can trade behind its hours alone, as India's exchanges do for an hour in the evening of Diwali. "Such an
// evening is that date's own trading: a requested day, week or month takes it, and is over with the last of its
// bars" (docs/pages/mtf.md). A chart of days has a bar for it. The exchange's own bars of days can have that date,
// too, stamped at the usual opening, at midnight or when the evening opens. Then a requested day is that bar, with
// the exchange's prices: "Bars installed for this timeframe with `strategy_set_native_security_feed` go first" (the
// same page). Where the exchange has no bar of that date, the day is the chart bar itself; with lookahead it stays
// the one before.
//
// All of this holds on each day of the week, listed as a day off or not, and whether the request is known before the
// run or the script makes it. On a Saturday a made one showed the day before, on a Friday one with lookahead showed
// the evening, and one stamped when the evening opens had the prices of the rows or came a chart bar later.
//
// A chart of weeks is over with the hours of its last day. There a requested day without lookahead is the evening at
// the end of a week only where the exchange stamps it inside them, or hands in no days at all. A made one showed one
// that is stamped behind them as well.
//
// On a chart within the day a requested day comes with its last chart bar, or with lookahead with its first one. No
// day holds an evening that the exchange lacks. There the day before it came with that evening, a chart bar late. It
// still did so where the next date opens early, by hours of its own.
//
// The exchange's bars can also end before that date. The later days are made of the rows then, and such an evening is
// one of them, as without any bars of the exchange, also at the end of a week. The day before it held the evening's
// rows where the first of them lies in a chart bar that opens inside the hours, and with lookahead it showed their
// price from its opening on.
//
// The k-th row trades at k. The exchange's own days close a quarter above theirs. The dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 30;  // of a row, in minutes
constexpr int opening = 540, closing = 900, evening_from = 1080;  // in minutes of the date
constexpr int early = 480;                                        // an earlier opening
constexpr int two_hours = 120;                                    // the length of that evening
constexpr int first_evening = 9, all_dates = 24;  // date 0 is Monday, 10 March 2031
constexpr double quarter = 0.25;
constexpr const char* weekdays[]{"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};

constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 3, 10) + date; }
constexpr Stamp instant(int date, int at) { return (day_of(date) * 1440 + at) * minute; }

// The bars of days that the exchange gives itself.
struct File {
    const char* name;
    bool given, holds;  // whether there are any, and whether that date is among them,
    int stamp;          // with this stamp, in minutes of the date
    int until = all_dates;    // the first date that they no longer have
    bool next_early = false;  // the trading date behind it opens early
};
const std::vector<File> files{{"no bars of the exchange", false, false, 0},
                              {"the exchange's bars without that date", true, false, 0},
                              {"the exchange's bars without that date, the next one opens early", true, false, 0,
                               all_dates, true},
                              {"the exchange's bars, stamped at the opening", true, true, opening},
                              {"the exchange's bars, stamped at midnight", true, true, 0},
                              {"the exchange's bars, stamped when the evening opens", true, true, evening_from}};
// The rows give that date its usual opening.
const File ends_before{"the exchange's bars, which end before that date", true, true, opening, first_evening - 2};

struct Ask {
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
const std::vector<Ask> asks{{false, false}, {true, false}, {false, true}, {true, true}};
constexpr const char* names[]{"known before the run", "known before the run, with lookahead", "made while it runs",
                              "made while it runs, with lookahead"};

// What a request shows: the close of its last bar, and how many of its bars have come.
struct Shown {
    double close = 0;
    int bars = 0;
};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Shown shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) {
                        if (complete || cursor.lookahead_on) shown.close = bar.close;
                        if (complete) ++shown.bars;
                    },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Shown> shown = std::vector<Shown>(asks.size());
    std::vector<std::pair<double, std::vector<Shown>>> reads;  // with the chart bar's close

    Script() {
        runtime_contexts().enable_history();
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i)
            if (!asks[i].made) register_security_eval(static_cast<int>(i), "D", input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at].close = bar.close;
        if (complete) ++shown[at].bars;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (!asks[i].made) continue;
            const bool ahead = asks[i].ahead;
            const auto handle = service.get_or_create({100 + i, "D", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("D", ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.emplace_back(bar.close, shown);
    }
};

bool check(int evening, bool listed, const File& file, const std::string& chart, int begins = evening_from) {
    std::vector<Bar> input, days;
    std::vector<int> dates;  // of each row
    int next = evening + 1;
    while (next % 7 > 4) ++next;
    for (int date = 0; date < all_dates; ++date) {
        const bool alone = date == evening;
        if (date % 7 > 4 && !alone) continue;
        const int from = alone ? begins : file.next_early && date == next ? early : opening;
        for (int at = from; at < (alone ? begins + two_hours : closing); at += length) {
            const auto price = static_cast<double>(input.size() + 1);
            input.push_back({price, price, price, price, 1, instant(date, at)});
            dates.push_back(date);
            if ((alone && !file.holds) || date >= file.until) continue;
            if (at == from) {
                days.push_back(input.back());
                days.back().timestamp = instant(date, alone ? file.stamp : from);
            }
            days.back().high = days.back().close = price + quarter;
        }
    }
    Script script;
    const auto written = [](int date) {
        const auto civil = native_calendar::native_civil_date(day_of(date));
        return civil.year * 10000 + civil.month * 100 + civil.day;
    };
    bool ready = !listed || script.add_session_holiday(written(evening));
    if (file.next_early) ready = script.add_session_correction(written(next), "0800-1500") && ready;
    // A run mostly lists other days off as well.
    if (file.until < all_dates) ready = script.add_session_holiday(20310501) && ready;
    if (file.given) ready = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size())) && ready;
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length), chart);
    const std::string name = std::string("the evening of a ") + weekdays[evening % 7] + " from "
        + std::to_string(begins / 60) + ":00 on" + (listed ? ", listed as a day off, " : ", ") + file.name
        + ", chart " + chart;
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.reads.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    const bool weeks = chart == "W", within_day = chart == "240";
    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        if (weeks && asks[request].ahead) continue;
        Shown expected;
        std::size_t begin = 0;
        for (const auto& [close, shown] : script.reads) {
            const auto end = static_cast<std::size_t>(close);
            const int its = dates[end - 1];
            const bool lacks = file.given && !file.holds && its == evening;
            const auto above = [&](int its_date) { return file.given && its_date < file.until ? quarter : 0; };
            if (weeks) {
                const bool in_hours = !file.given || (file.holds && file.stamp < closing);
                for (; begin < end; ++begin)
                    if (dates[begin] != evening || in_hours)
                        expected.close = static_cast<double>(begin + 1) + above(dates[begin]);
            } else if (within_day) {
                auto last = end;
                while (last < dates.size() && dates[last] == its) ++last;
                if (!lacks && (asks[request].ahead || last == end))
                    expected.close = static_cast<double>(last) + above(its);
            } else if (!lacks || !asks[request].ahead) {
                // Each chart bar is one day, but with lookahead not the evening that the exchange lacks.
                expected = {close + (lacks ? 0 : above(its)), expected.bars + 1};
            }
            const Shown& got = shown[request];
            if (weeks || within_day) expected.bars = got.bars;
            if (got.close == expected.close && got.bars == expected.bars) continue;
            std::cerr << "FAIL [" << name << "] \"D\", " << names[request] << ", on the chart bar that ends with row "
                      << close << ", of a " << weekdays[its % 7] << ": expected the close " << expected.close
                      << " as day " << expected.bars << ", got " << got.close << " as day " << got.bars << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (int evening = first_evening; evening < first_evening + 7; ++evening)
        for (const bool listed : {false, true}) {
            for (const File& file : files)
                for (const char* chart : {"D", "W", "240"}) ok &= check(evening, listed, file, chart);
            for (const int begins : {evening_from, closing})
                for (const char* chart : {"D", "W", "240"}) ok &= check(evening, listed, ends_before, chart, begins);
        }
    return ok ? 0 : 1;
}

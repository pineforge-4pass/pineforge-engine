#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The list of all trading days can open a date at another time than the usual hours do, and the exchange's own bars
// of days can open one later. A request counts its bars of minutes from that opening. The bars of a chart that the
// run joins from shorter ones "count from the usual opening on it" (docs/pages/timeframes.md). So a requested bar
// that is shorter than the chart's can lie across the end of a chart bar.
//
// "A bar belongs to the chart bar in which it closes, even if it opens earlier" (docs/pages/mtf.md). So each row is
// in one of the finished bars and in no other, and a requested bar comes whole, with the chart bar that reaches its
// end. An array has all that close in the chart bar, and a request reads one of them: "with lookahead on the one at
// the chart bar's opening, with lookahead off the last". Such a bar was given out at the end of the chart bar
// before, and the rest of its rows was in no bar.
//
// "Where no requested bar holds the opening, lookahead on keeps the last one before it" (the same page). So does a
// chart bar in which a date opens, unless the list says so and the first requested bar of the date closes in it.
//
// The k-th row trades at k. So a requested bar shows the number of its last row, and its volume how many it holds.
// The dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 5, opening = 540, closing = 900;  // of a row, and the usual hours, in minutes
constexpr int all_dates = 12;                            // date 0 is Monday, 10 March 2031, the last one a Friday

constexpr Stamp instant(int date, int at) {
    return ((native_calendar::native_civil_days(2031, 3, 10) + date) * 1440 + at) * minute;
}

struct Date {
    int opens = opening, closes = closing;       // in minutes of the date
    std::vector<std::pair<int, int>> quiet = {};  // no row opens from the first to the second
};
using Dates = std::map<int, Date>;  // all others have the usual hours and every row

// Openings inside a chart bar of an hour. On one of the dates rows are missing around the end of a chart bar, and
// later on for longer than a chart bar.
const Dates later{{2, {585}}, {8, {620}}, {10, {585, closing, {{655, 685}, {725, 820}}}}};
const Dates every{{2, {585}}, {4, {465}}, {8, {620, 815}}, {9, {515, 985}},
                  {10, {585, closing, {{655, 685}, {725, 820}}}}};

struct Kind {
    const char* name;
    bool listed, on_file;  // who tells of them: the list of all trading days, the exchange's own bars of days
    const Dates& dates;
};
const std::vector<Kind> kinds{{"by the list", true, false, every},
                              {"by the exchange's own days", false, true, later},
                              {"by both", true, true, later}};

struct Row {
    int date, at;
};
// Rows that lie next to each other, in a bar from `open` to `end`.
struct Span {
    std::size_t first = 0, last = 0;
    Stamp open = 0, end = 0;
};

enum class Form { value, ahead, array };  // without lookahead, with it, and all bars of the chart bar
struct Ask {
    int width;
    Form form;
    bool made;  // by the script while it runs, else known before
};
std::string name_of(const Ask& ask) {
    return "\"" + std::to_string(ask.width) + "\"" + (ask.form == Form::ahead ? " with lookahead" : "")
        + (ask.form == Form::array ? " as an array" : "") + (ask.made ? ", made while it runs" : "");
}

// The last row of a bar and how many it holds.
struct Held {
    int last, count;
    bool operator==(const Held& other) const { return last == other.last && count == other.count; }
    bool operator!=(const Held& other) const { return !(*this == other); }
};
Held held_by(const Bar& bar) { return {static_cast<int>(bar.close), static_cast<int>(bar.volume)}; }
std::string words(const std::vector<Held>& bars) {
    std::string text = bars.empty() ? "nothing" : "";
    for (const Held& bar : bars)
        text += (text.empty() ? "row " : ", row ") + std::to_string(bar.last) + " as the last of "
            + std::to_string(bar.count);
    return text;
}

// What a request has shown so far.
struct Reads {
    std::vector<Held> now;       // on this chart bar
    std::vector<Held> finished;  // each finished bar, in turn

    void take(const Ask& ask, const Bar& bar, bool complete, bool begins) {
        if (ask.form == Form::array ? begins : complete || ask.form == Form::ahead) now.clear();
        if (complete || ask.form != Form::value) now.push_back(held_by(bar));
        if (complete && (finished.empty() || finished.back() != held_by(bar))) finished.push_back(held_by(bar));
    }
};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const Ask& ask;
    Reads reads;

    Made(source::PineRuntimeSecurityCursor made, const Ask& asked) : cursor(std::move(made)), ask(asked) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { reads.take(ask, bar, complete, cursor.sub_bar_index == 0); },
                    [&] { if (ask.form == Form::array) reads.now.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const std::vector<Ask>& asks;
    std::vector<Reads> known;
    std::vector<std::vector<std::vector<Held>>> shown;  // on each chart bar, by each request
    std::vector<std::vector<Held>> finished;            // at the end

    explicit Script(const std::vector<Ask>& asked) : asks(asked), known(asked.size()), finished(asked.size()) {
        runtime_contexts().enable_history();
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const int id = static_cast<int>(i);
            const auto timeframe = std::to_string(asks[i].width);
            if (asks[i].made) continue;
            if (asks[i].form == Form::array) register_security_lower_tf_eval(id, timeframe, input_tf_);
            else register_security_eval(id, timeframe, input_tf_, asks[i].form == Form::ahead, false);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        const bool array = asks[at].form == Form::array;
        known[at].take(asks[at], bar, complete, array && security_lower_tf_sub_bar_index(id) == 0);
    }
    void clear_security(int id) override { known[static_cast<std::size_t>(id)].now.clear(); }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        auto& now = shown.emplace_back();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            const Reads* reads = &known[i];
            if (ask.made) {
                const auto timeframe = std::to_string(ask.width);
                const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                    return std::make_unique<Made>(make_runtime_security_cursor(
                        timeframe, ask.form == Form::ahead, false, ask.form == Form::array), ask);
                });
                service.advance(handle, runtime_security_frontier());
                reads = &dynamic_cast<Made&>(service.published(handle)).reads;
            }
            now.push_back(reads->now);
            finished[i] = reads->finished;
        }
    }
};

bool check(const Kind& kind, int width) {
    const auto date_of = [&](int date) {
        const auto found = kind.dates.find(date);
        return found == kind.dates.end() ? Date{} : found->second;
    };
    std::vector<Row> rows;
    std::vector<Bar> input, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (int date = 0; date < all_dates; ++date) {
        if (date % 7 > 4) continue;
        const Date its = date_of(date);
        list.emplace_back(instant(date, its.opens), instant(date, its.closes));
        for (int at = its.opens; at < its.closes; at += length) {
            if (std::any_of(its.quiet.begin(), its.quiet.end(),
                            [&](const auto& none) { return none.first <= at && at < none.second; })) continue;
            rows.push_back({date, at});
            const auto price = static_cast<double>(rows.size());
            input.push_back({price, price, price, price, 1, instant(date, at)});
            if (at == its.opens) {
                days.push_back(input.back());
            } else {
                days.back().high = days.back().close = price;
                days.back().volume += 1;
            }
        }
    }
    // The bars of `minutes`, counted from the opening of each date. Those of the chart count from the usual one,
    // which begins the count anew.
    const auto bars_of = [&](int minutes, bool of_chart) {
        std::vector<Span> bars;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto [date, at] = rows[i];
            const Date its = date_of(date);
            const int from = !of_chart ? its.opens : at < opening ? opening - 1440 : opening;
            const int open = from + (at - from) / minutes * minutes;
            const int end = of_chart ? open + minutes : std::min(open + minutes, its.closes);
            if (bars.empty() || bars.back().open != instant(date, open))
                bars.push_back({i, i, instant(date, open), instant(date, end)});
            bars.back().last = i;
        }
        return bars;
    };
    const auto rows_in = [](const Span& bar) {
        return Held{static_cast<int>(bar.last + 1), static_cast<int>(bar.last - bar.first + 1)};
    };

    std::vector<Ask> asks;
    for (const int requested : {30, 45, 90})
        for (const Form form : {Form::value, Form::ahead, Form::array})
            for (const bool made : {false, true})
                if (requested < width) asks.push_back({requested, form, made});
    Script script(asks);
    bool ready = !kind.listed || script.set_symbol_calendar(list);
    if (kind.on_file) ready = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size())) && ready;
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length), std::to_string(width));
    const auto chart = bars_of(width, true);
    const std::string name = std::string("openings told ") + kind.name + ", chart " + std::to_string(width);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.shown.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars, got "
                  << script.shown.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        const auto periods = bars_of(ask.width, false);
        for (std::size_t bar = 0; bar < chart.size(); ++bar) {
            const Row& row = rows[chart[bar].first];
            const auto opens = instant(row.date, date_of(row.date).opens);
            // One that opens in the usual hours begins with the date where the list opens that later.
            auto start = chart[bar].open;
            if (kind.listed && start >= instant(row.date, opening)) start = std::max(start, opens);
            std::vector<Held> want;
            for (const Span& period : periods) {
                if (period.end > chart[bar].end || (ask.form == Form::ahead && period.open > start)) break;
                if (ask.form != Form::array) want.clear();
                else if (bar > 0 && period.end <= chart[bar - 1].end) continue;
                want.push_back(rows_in(period));
            }
            const auto& got = script.shown[bar][request];
            if (want == got) continue;
            const auto clock = std::to_string(10000 + row.at / 60 * 100 + row.at % 60).substr(1);
            std::cerr << "FAIL [" << name << "] " << name_of(ask) << ", on the chart bar that begins with day "
                      << row.date << " at " << clock << ": expected " << words(want) << ", got " << words(got) << '\n';
            ok = false;
            break;
        }
        // With lookahead the last chart bar can leave some behind that only a later one would bring.
        for (std::size_t i = 0; i < periods.size() && periods[i].end <= instant(all_dates - 1, 0); ++i) {
            const auto& finished = script.finished[request];
            const auto want = rows_in(periods[i]);
            if (i < finished.size() && finished[i] == want) continue;
            std::cerr << "FAIL [" << name << "] " << name_of(ask) << ", finished bar " << i + 1 << ": expected "
                      << words({want}) << ", got "
                      << words(i < finished.size() ? std::vector<Held>{finished[i]} : std::vector<Held>{}) << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Kind& kind : kinds)
        for (const int width : {60, 120, 240}) ok &= check(kind, width);
    return ok ? 0 : 1;
}

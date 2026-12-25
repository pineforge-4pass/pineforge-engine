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

// The exchange's own bars of days, and a list of all trading days, can open a date later than the usual hours do. A
// request counts its bars of minutes from that opening. The bars of a chart that the run joins from shorter ones
// still "count from the usual opening on it" (docs/pages/timeframes.md). So a requested bar can open inside a chart
// bar. "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end. With lookahead on,
// it sees the period that holds the chart bar's start" (docs/pages/mtf.md), whether the request is known before the
// run or the script makes it. One that it makes, with lookahead, had the period that opens inside the chart bar.
//
// The k-th row trades at k. So a requested bar shows the number of its last row, and its volume how many it holds. The
// dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 15, opening = 540, closing = 900;  // of a row, and the hours, in minutes
constexpr int all_dates = 12;                             // date 0 is Monday, 10 March 2031

constexpr Stamp instant(int date, int at) {
    return ((native_calendar::native_civil_days(2031, 3, 10) + date) * 1440 + at) * minute;
}
// Two of the dates open later, the first of them inside a chart bar of half an hour, both inside one of an hour.
constexpr int opens(int date) { return date == 3 ? 585 : date == 8 ? 630 : opening; }

struct Row {
    int date, at;  // in minutes of the date
};
std::vector<Row> rows_of() {
    std::vector<Row> rows;
    for (int date = 0; date < all_dates; ++date)
        for (int at = opens(date); date % 7 < 5 && at < closing; at += length) rows.push_back({date, at});
    return rows;
}

// Rows that lie next to each other, in a bar that is over at `end`.
struct Span {
    std::size_t first = 0, last = 0;
    Stamp end = 0;
};
// The bars of `width` minutes, counted from each date's opening or, for the chart, from the usual one.
std::vector<Span> bars_of(const std::vector<Row>& rows, int width, bool chart) {
    std::vector<Span> bars;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto [date, at] = rows[i];
        const int from = chart ? opening : opens(date);
        const auto end = instant(date, std::min(from + ((at - from) / width + 1) * width, closing));
        if (bars.empty() || bars.back().end != end) bars.push_back({i, i, end});
        bars.back().last = i;
    }
    return bars;
}

struct Ask {
    int width;
    bool ahead, gaps, made;  // with lookahead, with gaps; made while the script runs, else known before
};
std::string name_of(const Ask& ask) {
    return "\"" + std::to_string(ask.width) + "\"" + (ask.ahead ? " with lookahead" : "")
        + (ask.gaps ? " with gaps" : "") + (ask.made ? ", made while it runs" : "");
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) shown = bar; },
                    [&] { if (cursor.gaps_on) shown = Bar{}; });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps what each request shows on each chart bar, a bar without rows where it shows nothing.
struct Script final : source::PineStrategyHost {
    const std::vector<Ask>& asks;
    std::vector<Bar> shown;
    std::vector<std::vector<Bar>> reads;

    explicit Script(const std::vector<Ask>& asked) : asks(asked), shown(asked.size(), Bar{}) {
        runtime_contexts().enable_history();
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i)
            if (!asks[i].made)
                register_security_eval(static_cast<int>(i), std::to_string(asks[i].width), input_tf_, asks[i].ahead,
                                       asks[i].gaps);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = bar;
    }
    void clear_security(int id) override { shown[static_cast<std::size_t>(id)] = Bar{}; }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto timeframe = std::to_string(ask.width);
            const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ask.ahead, ask.gaps, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.push_back(shown);
    }
};

std::string words(double last, double held) {
    return held == 0 ? "nothing" : "row " + std::to_string(static_cast<int>(last)) + " as the last of "
        + std::to_string(static_cast<int>(held));
}

// `listed`: the list of all trading days names the late openings, too.
bool check(int width, bool listed) {
    const auto rows = rows_of();
    std::vector<Bar> input, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto price = static_cast<double>(i + 1);
        input.push_back({price, price, price, price, 1, instant(rows[i].date, rows[i].at)});
        if (i == 0 || rows[i].date != rows[i - 1].date) {
            days.push_back(input.back());
            list.emplace_back(instant(rows[i].date, opens(rows[i].date)), instant(rows[i].date, closing));
        } else {
            days.back().high = days.back().close = price;
            days.back().volume += 1;
        }
    }
    std::vector<Ask> asks;
    for (const int requested : {60, 120, 240})
        for (const bool ahead : {false, true})
            for (const bool gaps : {false, true})
                for (const bool made : {false, true})
                    if (requested > width) asks.push_back({requested, ahead, gaps, made});

    Script script(asks);
    bool ready = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    ready = (!listed || script.set_symbol_calendar(list)) && ready;
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length), std::to_string(width));
    const auto chart = bars_of(rows, width, true);
    const std::string name = "chart " + std::to_string(width) + (listed ? ", with a list of all trading days" : "");
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars, got "
                  << script.reads.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        const auto periods = bars_of(rows, ask.width, false);
        std::size_t before = periods.size();  // the one that the chart bar before shows, or none
        for (std::size_t bar = 0; bar < chart.size(); ++bar) {
            auto now = before;
            for (std::size_t i = 0; i < periods.size(); ++i)
                if (ask.ahead ? periods[i].first <= chart[bar].first : periods[i].end <= chart[bar].end) now = i;
            const bool none = now == periods.size() || (ask.gaps && now == before);
            before = now;
            const auto want = none ? words(0, 0)
                : words(static_cast<double>(periods[now].last + 1),
                        static_cast<double>(periods[now].last - periods[now].first + 1));
            const Bar& shown = script.reads[bar][request];
            const auto got = words(shown.close, shown.volume);
            if (want == got) continue;
            const Row& row = rows[chart[bar].first];
            const auto clock = std::to_string(10000 + row.at / 60 * 100 + row.at % 60).substr(1);
            std::cerr << "FAIL [" << name << "] " << name_of(ask) << ", on the chart bar that begins with day "
                      << row.date << " at " << clock << ": expected " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int width : {30, 60})
        for (const bool listed : {false, true}) ok &= check(width, listed);
    return ok ? 0 : 1;
}

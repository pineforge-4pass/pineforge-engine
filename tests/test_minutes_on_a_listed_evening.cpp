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

// The list of all trading days can name a date that trades behind the usual hours alone, such as a Saturday with
// two hours in the evening. "Such an evening is that date's own trading" (docs/pages/mtf.md). The list opens the
// date with it, so the bars of a request in minutes count from there, and every row of the evening is in one of
// them. A request ended its bar with the first row of the evening, and the others were in no finished bar. On a
// chart of days it was so, too, where nobody tells the run of the evening. Its bars count from the usual opening
// then.
//
// With lookahead a request shorter than the chart's shows the bar "at the chart bar's opening" (docs/pages/mtf.md).
// TradingView's daily chart has a bar of its own for such a date, and that opens with the evening
// (test_request_over_an_evening_alone.cpp). So a chart of days shows the evening's first requested bar on it. It
// kept the last one of the day before where nobody told the run. What it shows on other dates isn't asked here.
//
// The k-th row trades at k. So a bar opens with the number of its first row and closes with that of its last one.
// The dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int day_minutes = 1440;

struct Market {
    const char* name;
    const char* hours;
    const char* regular;  // on a chart with early and late trading, "" where nobody tells them
    int opens, closes;    // in minutes of the date
};
const std::vector<Market> markets{
    {"early and late trading", "0600-1800:23456", "0900-1500:23456", 360, 1080},
    {"early and late trading, regular hours untold", "0600-1800:23456", "", 360, 1080},
    {"early and late trading from four to eight", "0400-2000:23456", "0930-1600:23456", 240, 1200},
    {"regular hours alone", "0600-1800:23456", nullptr, 360, 1080}};

constexpr int saturday = 5, dates = 12;  // day 0 is Monday, 10 March 2031

constexpr Stamp midnight(int date) {
    return (native_calendar::native_civil_days(2031, 3, 10) + date) * day_minutes * minute;
}

struct Row {
    int date, at, opens, closes;  // the minute of the row, the one from which its date counts, and the close
};
std::vector<Row> rows_of(const Market& market, int evening, int length, bool listed) {
    std::vector<Row> rows;
    for (int date = 0; date < dates; ++date) {
        const bool alone = date == saturday;
        if (date % 7 > 4 && !alone) continue;
        const int from = alone ? market.closes : market.opens, closes = alone ? from + evening : market.closes;
        for (int at = from; at < closes; at += length)
            rows.push_back({date, at, alone && listed ? from : market.opens, closes});
    }
    return rows;
}

struct Cell {
    int date;
    std::size_t first, last;  // the numbers of its rows
};
// The bars of `width` minutes. They count from the opening of each date.
std::vector<Cell> cells_of(const std::vector<Row>& rows, int width) {
    std::vector<Cell> cells;
    int place = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const int at = (rows[i].at - rows[i].opens) / width;
        if (cells.empty() || cells.back().date != rows[i].date || at != place)
            cells.push_back({rows[i].date, i + 1, i + 1});
        cells.back().last = i + 1;
        place = at;
    }
    return cells;
}

struct Ask {
    int width;
    bool ahead, made;  // with lookahead; by the script while it runs, else it is known before
};

struct Seen {
    std::vector<Bar> finished;
    Bar shown{};
    void take(const Bar& bar, bool complete, bool ahead) {
        if (complete) finished.push_back(bar);
        if (complete || ahead) shown = bar;
    }
};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Seen seen;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { seen.take(bar, complete, cursor.lookahead_on); },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Ask> asks;  // those that are known before the run come first
    std::vector<Seen> seen;
    std::vector<std::pair<std::size_t, std::vector<Bar>>> reads;  // the chart bar's last row, and what each ask shows

    explicit Script(std::vector<Ask> all) : asks(std::move(all)), seen(asks.size()) {
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), std::to_string(asks[i].width), input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        seen[at].take(bar, complete, asks[at].ahead);
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        std::vector<Bar> shown;
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (ask.made) {
                const auto timeframe = std::to_string(ask.width);
                const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                    return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ask.ahead, false, false));
                });
                service.advance(handle, runtime_security_frontier());
                seen[i] = dynamic_cast<Made&>(service.published(handle)).seen;
            }
            shown.push_back(seen[i].shown);
        }
        reads.emplace_back(static_cast<std::size_t>(bar.close), std::move(shown));
    }
};

std::string told(std::size_t first, std::size_t last) {
    return last ? "rows " + std::to_string(first) + " to " + std::to_string(last) : "none";
}
std::string told(const Bar& bar) {
    return told(static_cast<std::size_t>(bar.open), static_cast<std::size_t>(bar.close));
}
std::string told(const Cell* cell) { return cell ? told(cell->first, cell->last) : "none"; }

// `length`: of the rows, `width`: of the chart's bars, in minutes. `listed`: whether a list names the evening.
bool check(const Market& market, int evening, int length, int width, bool listed) {
    const auto rows = rows_of(market, evening, length, listed);
    std::vector<Bar> input;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (const Row& row : rows) {
        const auto price = static_cast<double>(input.size() + 1);
        input.push_back({price, price, price, price, 1, midnight(row.date) + row.at * minute});
        const auto opens = midnight(row.date) + row.opens * minute;
        if (!list.empty() && list.back().first == opens) continue;
        list.emplace_back(opens, midnight(row.date) + row.closes * minute);
    }
    const bool of_days = width == day_minutes;
    std::vector<Ask> asks;
    for (const bool made : {false, true})
        for (const bool ahead : {false, true})
            for (const int asked : {30, 60, 90, 120, 240, 480, 1440})
                if (asked > length && asked % length == 0) asks.push_back({asked, ahead, made});
    Script script(asks);
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    bool ready = !listed || script.set_symbol_calendar(list);
    if (market.regular) {
        ready = script.set_syminfo_string("session_kind", "extended") && ready;
        ready = script.set_syminfo_string("extended_hours", market.hours) && ready;
        if (*market.regular) ready = script.set_syminfo_string("regular_hours", market.regular) && ready;
    }
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length),
               of_days ? "D" : std::to_string(width));
    const std::string name = std::string(market.name) + ", " + (listed ? "a listed" : "an untold") + " evening of "
        + std::to_string(evening) + " minutes, chart " + (of_days ? "D" : std::to_string(width)) + " of "
        + std::to_string(length);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.reads.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    // What the last date brings depends on rows that aren't there.
    const auto decided = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [&](const Row& row) {
        return row.date != rows.back().date;
    }));
    bool ok = true;
    for (std::size_t i = 0; i < asks.size(); ++i) {
        const Ask& ask = asks[i];
        const auto fail = [&](const std::string& what, const std::string& want, const std::string& got) {
            std::cerr << "FAIL [" << name << "] " << ask.width << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", " << what << ": expected " << want << ", got "
                      << got << '\n';
            ok = false;
        };
        auto cells = cells_of(rows, ask.width);
        while (cells.back().last > decided) cells.pop_back();
        std::vector<Bar> finished;
        for (const Bar& bar : script.seen[i].finished)
            if (bar.open <= static_cast<double>(decided)) finished.push_back(bar);
        const bool first_alone = ask.ahead && of_days;
        for (std::size_t at = 0; !first_alone && at < std::max(cells.size(), finished.size()); ++at) {
            const auto want = told(at < cells.size() ? &cells[at] : nullptr);
            const auto got = at < finished.size() ? told(finished[at]) : "none";
            if (want == got) continue;
            fail("finished bar " + std::to_string(at + 1), want, got);
            break;
        }
        std::size_t begins = 1;  // the chart bar's first row
        for (const auto& [ends, shown] : script.reads) {
            if (ends > decided) break;
            if (first_alone) {
                if (rows[ends - 1].date != saturday) continue;
                while (rows[begins - 1].date != saturday) ++begins;
            }
            // With lookahead the first row tells the bar. Without it each one that is over does.
            const Cell* cell = nullptr;
            for (const Cell& one : cells)
                if (ask.ahead ? one.first <= begins : one.last <= ends) cell = &one;
            begins = ends + 1;
            const auto want = told(cell), got = told(shown[i]);
            // A shorter request that doesn't divide the chart's bars can begin and end inside them.
            if (want == got || (ask.ahead && !of_days && ask.width % width && width % ask.width)) continue;
            fail("on the chart bar up to row " + std::to_string(ends), want, got);
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int evening : {60, 120}) {
            for (const int length : {5, 30, 60})
                for (const bool listed : {true, false}) ok &= check(market, evening, length, day_minutes, listed);
            for (const int width : {30, 60, 240}) ok &= check(market, evening, 30, width, true);
        }
    return ok ? 0 : 1;
}

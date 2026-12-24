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

// "A week or a month that shows the exchange's own bars (strategy_set_native_security_feed) ends with
// the last chart bar that these cover, so no script sees a price before its chart has it"
// (docs/pages/mtf.md), also where it is a Saturday that the hours leave out, a day off or a date with
// hours of its own. Such a week was handed over with Friday's last bar, and the exchange's prices had
// Saturday's in them. So it was on a chart of days that had no bar of the Saturday. A Saturday that
// trades behind the hours alone, in the evening, has such a bar, too, and the week ends with it. Where
// only the exchange's bars have the Saturday, Monday's chart bar carries its stamp. A requested day shows
// Monday there all the same, as in 1.16.0.
//
// The k-th row of a run trades at k. So the close of a chart bar is the number of the newest row
// that the chart has, and a greater number is one of the future. The hours, the dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 60;  // of a row, in minutes

// Days since 1970-01-01, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2026, month, date); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }

// The rows go from a Thursday to a Tuesday. Two Saturdays trade, and the second one ends January.
constexpr Stamp first = on(1, 1), last = on(2, 3);
constexpr Stamp saturdays[]{on(1, 17), on(1, 31)};

struct Part {
    bool behind_last;  // it lies on the trading date before its own, else on that date
    int from, until;   // in minutes of it
    bool held;         // in the exchange's own bars, else it is early trading
};
struct Market {
    const char* name;
    const char* hours;
    std::vector<Part> parts;
    std::vector<Part> on_saturdays = {};  // where they trade at other times
};
enum class Kind {
    untold,  // nobody tells the run of the Saturdays
    told,    // both have hours of their own
    cut,     // the last row of the second Friday never came
    off,     // the Monday behind the first Saturday is a named day off
    bare,    // the exchange's own bars have the Saturdays, and the run has no row of them
};
constexpr const char* kinds[]{"", ", told", ", a Friday without its last row", ", a named day off behind it",
                              ", in the exchange's bars alone"};

struct Row {
    Stamp at, date;
    bool held;
};
std::vector<Row> rows_of(const Market& market, Kind kind) {
    std::vector<Row> rows;
    Stamp before = first - 1;
    for (Stamp date = first; date <= last; ++date) {
        const bool trades = weekday(date) <= 5 ? !(kind == Kind::off && date == on(1, 19))
                                               : date == saturdays[0] || date == saturdays[1];
        if (!trades) continue;
        for (const Part& part : weekday(date) == 6 && !market.on_saturdays.empty() ? market.on_saturdays : market.parts)
            for (int at = part.from; at < part.until; at += length)
                rows.push_back({((part.behind_last ? before : date) * 1440 + at) * minute, date, part.held});
        if (kind == Kind::cut && date == on(1, 30)) rows.pop_back();
        before = date;
    }
    return rows;
}

// The first date of the period that holds `date`. Weeks are paired from the year's first Monday on.
Stamp period(const std::string& timeframe, Stamp date) {
    if (timeframe == "D") return date;
    if (timeframe == "M") return date < on(2, 1) ? on(1, 1) : on(2, 1);
    const Stamp week = date - weekday(date) + 1;
    return timeframe == "W" ? week : week - (week - on(1, 5) + 14) % 14;
}

// The bars that the exchange gives itself hold the rows inside its hours.
std::vector<Bar> own_bars(const std::vector<Row>& rows, const std::string& timeframe) {
    std::vector<Bar> bars;
    Stamp name = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!rows[i].held) continue;
        const auto price = static_cast<double>(i + 1);
        if (bars.empty() || period(timeframe, rows[i].date) != name)
            bars.push_back({price, price, price, price, 0, rows[i].at});
        name = period(timeframe, rows[i].date);
        bars.back().high = bars.back().close = price;
        bars.back().volume += 1;
    }
    return bars;
}

struct Ask {
    std::string timeframe;
    bool made = false;  // by the script while it runs, else it is known before
    bool gaps = false;
};
std::string words(const Ask& ask) {
    return ask.timeframe + (ask.made ? ", made while it runs" : "") + (ask.gaps ? ", gaps" : "");
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) value = bar.close; },
                    [&] { if (cursor.gaps_on) value = 0; });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps the close that each request shows on each chart bar, 0 where it shows nothing.
struct Chart final : source::PineStrategyHost {
    const std::vector<Ask>& asks;
    std::vector<std::size_t> known;  // the places of those that are known before the run
    std::vector<double> shown;
    std::vector<std::pair<double, std::vector<double>>> reads;  // with the chart bar's close

    explicit Chart(const std::vector<Ask>& list) : asks(list), shown(list.size(), 0) {
        if (std::any_of(asks.begin(), asks.end(), [](const Ask& ask) { return ask.made; }))
            runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        known.clear();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (asks[i].made) continue;
            register_security_eval(static_cast<int>(known.size()), asks[i].timeframe, input_tf_, false,
                                   asks[i].gaps);
            known.push_back(i);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown[known[static_cast<std::size_t>(id)]] = bar.close;
    }
    void clear_security(int id) override { shown[known[static_cast<std::size_t>(id)]] = 0; }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, false, ask.gaps, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(bar.close, shown);
    }
};

bool check(const Market& market, Kind kind, const std::string& own, const std::string& timeframe,
           const std::vector<Ask>& asks) {
    const auto rows = rows_of(market, kind);
    const auto official = own_bars(rows, own);
    std::vector<Bar> input;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (kind == Kind::bare && weekday(rows[i].date) == 6) continue;
        const auto price = static_cast<double>(i + 1);
        input.push_back({price, price, price, price, 1, rows[i].at});
    }
    Chart chart(asks);
    chart.set_syminfo_type("futures");
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(market.hours);
    bool ready = chart.set_native_security_feed(own, official.data(), static_cast<int>(official.size()));
    if (kind == Kind::told)
        for (const std::int32_t date : {20260117, 20260131})
            ready = ready && chart.add_session_correction(date, "1700-1600");
    if (kind == Kind::off) ready = ready && chart.add_session_holiday(20260119);
    if (ready) chart.run(input.data(), static_cast<int>(input.size()), std::to_string(length), timeframe);
    const std::string name = std::string(market.name) + kinds[static_cast<int>(kind)] + ", own bars " + own
        + ", chart " + timeframe + (asks.size() == 1 ? ", alone" : "");
    // The last date is there with its first chart bar at least.
    const double least = static_cast<double>(rows.size()) - 23;
    if (!ready || chart.last_run_status() || !chart.last_error().empty() || chart.reads.empty()
        || chart.reads.back().first <= least) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run up to row " << rows.size() << ", got "
                  << chart.reads.size() << " chart bars, status " << chart.last_run_status() << ", error '"
                  << chart.last_error() << "'\n";
        return false;
    }

    // Whether the period of the row at `i` is over with it: the next row inside the hours lies in
    // another one. The last row ends the hours of its day, and more is not known behind it.
    const auto ends = [&](const std::string& asked, std::size_t i) {
        if (!rows[i].held) return false;
        for (std::size_t next = i + 1; next < rows.size(); ++next)
            if (rows[next].held) return period(asked, rows[next].date) != period(asked, rows[i].date);
        return asked == "D";
    };
    // What a period shows that began before the rows is not compared.
    constexpr double skipped = -1;
    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        std::size_t i = 0;
        double expected = 0;
        for (const auto& [close, shown] : chart.reads) {
            if (ask.gaps) expected = 0;
            for (; i < static_cast<std::size_t>(close); ++i)
                if (ends(ask.timeframe, i))
                    expected = period(ask.timeframe, rows[i].date) < first ? skipped : static_cast<double>(i + 1);
            if (expected == skipped || shown[request] == expected) continue;
            const auto date = native_calendar::native_civil_date(rows[i - 1].date);
            std::cerr << "FAIL [" << name << "] " << words(ask) << ", on the chart bar that ends with row " << close
                      << ", of " << date.month << '-' << date.day << ": expected the period up to row " << expected
                      << ", got " << shown[request] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const Market named{"hours that name their days", "1700-1600:23456", {{false, -420, 960, true}}};
    // The night lies on the evening of the last trading date. No Saturday is named here either.
    const Market nights{"a night apart from its day", "1500-0500,0845-1345",
                        {{true, 900, 1740, true}, {false, 525, 825, true}}};
    // Hours within a date hold a Saturday anyway. Monday's early rows lie ahead of the next own bar.
    // They don't keep the week open, and Saturday's own bar doesn't count for their date.
    const Market early{"hours within a date, early rows", "0900-1500:23456",
                       {{false, 420, 540, false}, {false, 540, 900, true}}};
    // Each Saturday trades from 18:00 to 20:00 alone.
    const Market evening{"hours within a date, a Saturday's evening", "0900-1500:23456",
                         {{false, 540, 900, true}}, {{false, 1080, 1200, true}}};

    // A week, two weeks and a month without own bars are put together from the daily ones, also by a
    // request that is made while the script runs.
    const std::vector<Ask> of_days{{"W"}, {"2W"}, {"M"}, {"W", false, true},
                                   {"W", true}, {"2W", true}, {"M", true}, {"W", true, true}};
    const std::vector<Ask> of_weeks{{"W"}, {"W", false, true}, {"W", true}, {"W", true, true}};
    const std::vector<Ask> of_months{{"M"}, {"M", true}};

    bool ok = true;
    const auto play = [&](const Market& market, Kind kind, const char* own, const char* timeframe,
                          const std::vector<Ask>& asks) {
        ok &= check(market, kind, own, timeframe, asks);
        // Alone it can be a series of the engine itself, which knows nothing of the script.
        ok &= check(market, kind, own, timeframe, {asks.front()});
    };
    for (const char* timeframe : {"60", "240", "D"}) {
        for (const Kind kind : {Kind::untold, Kind::told, Kind::cut, Kind::off}) {
            play(named, kind, "D", timeframe, of_days);
            play(named, kind, "W", timeframe, of_weeks);
        }
        play(named, Kind::untold, "M", timeframe, of_months);
        for (const Kind kind : {Kind::untold, Kind::off}) {
            play(early, kind, "D", timeframe, of_days);
            play(early, kind, "W", timeframe, of_weeks);
        }
    }
    play(named, Kind::bare, "D", "D", {{"D"}, {"D", true}});
    // Beside the exchange's own days a request that is made while the script runs hands the week of such
    // an evening over one chart bar later, as it always has. So it isn't asked there.
    play(evening, Kind::untold, "D", "D", {{"W"}, {"2W"}, {"M"}, {"W", false, true}});
    play(evening, Kind::untold, "W", "D", of_weeks);
    play(evening, Kind::untold, "M", "D", of_months);
    // Beside a named Monday off the usual hours count Friday's night and the Saturday for the Tuesday
    // behind it. The exchange's own bars say that they lie in the week before.
    for (const Kind kind : {Kind::untold, Kind::off})
        play(nights, kind, "D", "60", {{"W"}, {"M"}, {"W", false, true}});
    // Without a day off those hours count them for the Monday. The exchange's own week and month end
    // with the Saturday all the same. They were taken for one with the next, and had its prices.
    for (const char* timeframe : {"60", "240"}) {
        play(nights, Kind::untold, "W", timeframe, of_weeks);
        play(nights, Kind::untold, "M", timeframe, of_months);
    }
    return ok ? 0 : 1;
}

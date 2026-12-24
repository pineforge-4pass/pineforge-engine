#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A file can also stamp each bar where it ends, Friday's day or its week on Friday at 17:00. Where the prices of the
// run's own bars show it, the bar is that of the day, the week or the month that ends there", and so it is "where a
// week or a month is stamped at the close of its first day" (docs/pages/mtf.md). Such a stamp doesn't say where the
// bar opens. That is the first of its days that trades, and where nobody has told the run of a day off or of a
// Saturday, the usual hours don't know it. The run's own rows do.
//
// With a night in front of the day, the night ahead of a day off opens the next date that trades, as recorded on
// TradingView. So behind a Friday off a week opens on Thursday's evening, behind a whole week off on the evening of
// the last Friday that traded, and a month whose first weekday comes behind a day off on the evening ahead of that. A
// Saturday that trades is Monday's there, as recorded, too, but with Monday off it is a date by itself, as it is on
// hours without a night. Then its week ends with it, and it can be the first date of a month.
//
// On hours without a night a Monday off leaves no row that tells anything. Then the usual opening stands, for the run
// "opens each bar on its first weekday, also if no bar came on it" (docs/pages/timeframes.md). But if the exchange's
// own days lie beside the file and have no bar for that Monday, the week opens with the first of them.
//
// So what a script asks inside the exchange's week or month ends with the last row of that bar and holds no row of
// the next one. The dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * 60'000; }

constexpr Stamp first_date = on(4, 1), last_date = on(10, 31);  // the first one is a Monday
const std::vector<Stamp> days_off{on(4, 12), on(4, 30), on(6, 28), on(8, 1),  on(8, 5),  on(9, 23),
                                  on(10, 7), on(10, 8), on(10, 9), on(10, 10), on(10, 11)};
const std::vector<Stamp> saturdays{on(6, 1), on(9, 21)};  // the Monday behind the second one is off
bool among(const std::vector<Stamp>& dates, Stamp date) {
    return std::find(dates.begin(), dates.end(), date) != dates.end();
}

struct Market {
    const char* hours;
    int evening, night_end;  // in minutes of the date in front of the night. Without a night both are 0
    int opens, closes;       // in minutes of the date
};
constexpr Market markets[]{{"1700-0100,0900-1500", 1020, 1500, 540, 900},
                           {"1700-0100,0900-1500:23456", 1020, 1500, 540, 900},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825},
                           {"0900-1500", 0, 0, 540, 900},
                           {"0900-1500:23456", 0, 0, 540, 900}};

struct Row {
    Bar bar;
    Stamp date;  // the trading date that it belongs to
};
std::vector<Row> rows_of(const Market& market) {
    std::vector<Row> rows;
    Stamp before = first_date - 3;
    for (Stamp day = first_date; day <= last_date; ++day) {
        const bool saturday = among(saturdays, day);
        if (weekday(day) > 4 ? !saturday : among(days_off, day)) continue;
        const bool with_monday = saturday && market.night_end && !among(days_off, day + 2);
        const auto trade = [&](Stamp on_day, int from, int until) {
            for (int time = from; time < until; time += 60) {
                const auto k = static_cast<double>(rows.size() + 1);
                rows.push_back({{k, k, k, k, 1, at(on_day, time)}, with_monday ? day + 2 : day});
            }
        };
        trade(before, market.evening, market.night_end);
        trade(day, market.opens, market.closes);
        before = day;
    }
    return rows;
}

// The first date by which a week or a month is known. A single day is known by itself.
Stamp period_of(const std::string& unit, Stamp date) {
    if (unit == "W") return date - weekday(date);
    const auto civil = native_calendar::native_civil_date(date);
    return unit == "M" ? date - civil.day : date;
}

// The exchange's own bars, each stamped at the close of its last date, or of its first one.
std::vector<Bar> on_file(const Market& market, const std::vector<Row>& rows, const std::string& unit,
                         bool first_close) {
    std::vector<Bar> bars;
    for (std::size_t k = 0; k < rows.size(); ++k) {
        const Row& row = rows[k];
        if (!k || period_of(unit, rows[k - 1].date) != period_of(unit, row.date)) {
            bars.push_back(row.bar);
            bars.back().timestamp = at(row.date, market.closes);
            continue;
        }
        Bar& bar = bars.back();
        bar.high = bar.close = row.bar.close;
        bar.volume += 1;
        if (!first_close) bar.timestamp = at(row.date, market.closes);
    }
    return bars;
}

// What generated code builds for a request that is made while the script runs.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double newest = 0;

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) newest = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Look {
    Stamp opens = 0;     // `time` of the week or the month
    double outer = 0;    // its close
    double inside = 0;   // the newest hour that a request inside of it shows
};
constexpr const char* ways[]{"lookahead", "", "lookahead, made while it runs", "made while it runs"};

struct Script final : source::PineStrategyHost {
    struct Read {
        Bar chart;
        std::array<Look, 4> looks;  // by `ways`
    };
    std::vector<Read> reads;

    Script(const char* hours, std::string unit) : unit_(std::move(unit)) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    void ask(std::size_t way, const Bar& outer, bool complete) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({10 + way, "60", service.active_context()}, [&] {
            return std::make_unique<Inner>(make_runtime_security_cursor("60", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        if (complete || way % 2 == 0)
            now_[way] = {outer.timestamp, outer.close, dynamic_cast<const Inner&>(service.published(handle)).newest};
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int way : {0, 1}) register_security_eval(way, unit_, input_tf_, way == 0, false);
    }
    void evaluate_security(int way, const Bar& bar, bool complete) override {
        ask(static_cast<std::size_t>(way), bar, complete);
    }
    void on_source_bar(const Bar& bar) override {
        make(2);
        make(3);
        reads.push_back({bar, now_});
    }
    void make(std::size_t way);

    const std::string unit_;
    std::array<Look, 4> now_{};
};

struct Outer final : RuntimeContextEvaluator {
    Script& script;
    const std::size_t way;
    source::PineRuntimeSecurityCursor cursor;

    Outer(Script& host, std::size_t which, source::PineRuntimeSecurityCursor made)
        : script(host), way(which), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            script.ask(way, bar, complete);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Script::make(std::size_t way) {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({way, unit_, service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, way, make_runtime_security_cursor(unit_, way == 2, false, false));
    });
    service.advance(handle, runtime_security_frontier());
}

std::string text(Stamp ms) {
    const auto day = ms / 86'400'000;
    const auto date = native_calendar::native_civil_date(day);
    const auto minutes = (ms - day * 86'400'000) / 60'000;
    return std::to_string(date.day) + '.' + std::to_string(date.month) + ". " + std::to_string(minutes / 60) + ':'
        + (minutes % 60 < 10 ? "0" : "") + std::to_string(minutes % 60);
}

bool check(const Market& market, const std::string& unit, bool first_close, bool with_days, const char* chart) {
    const auto tape = rows_of(market);
    const auto count = tape.size();
    std::vector<Bar> rows;
    for (const Row& row : tape) rows.push_back(row.bar);
    // The number of the first row and of the last one in the period of each row, and of the newest one in a period
    // that is over with that row.
    std::vector<std::size_t> first(count), last(count), over(count);
    const auto same = [&](std::size_t a, std::size_t b) {
        return period_of(unit, tape[a].date) == period_of(unit, tape[b].date);
    };
    for (std::size_t k = 0; k < count; ++k) first[k] = k && same(k - 1, k) ? first[k - 1] : k + 1;
    for (std::size_t k = count; k-- > 0;) last[k] = k + 1 < count && same(k, k + 1) ? last[k + 1] : k + 1;
    for (std::size_t k = 0; k < count; ++k) over[k] = last[k] == k + 1 ? k + 1 : k ? over[k - 1] : 0;
    // Where the period opens that ends with this row.
    const auto opening_of = [&](std::size_t newest) {
        const Row& row = tape[first[newest - 1] - 1];
        if (market.night_end || with_days) return row.bar.timestamp;
        Stamp date = unit == "M" ? period_of(unit, row.date) + 1 : period_of(unit, row.date);
        while (weekday(date) > 4) ++date;
        return std::min(row.bar.timestamp, at(date, market.opens));
    };

    const auto name = std::string(market.hours) + ", \"" + unit + "\" stamped at the close of its "
        + (first_close ? "first" : "last") + " day" + (with_days ? ", the days beside it" : "") + ", on " + chart;
    const auto file = on_file(market, tape, unit, first_close), days = on_file(market, tape, "D", false);
    Script script(market.hours, unit);
    const bool taken = script.set_native_security_feed(unit, file.data(), static_cast<int>(file.size()))
        && (!with_days || script.set_native_security_feed("D", days.data(), static_cast<int>(days.size())));
    if (taken) script.run(rows.data(), static_cast<int>(count), "60", chart);
    if (!taken || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: " << script.reads.size() << " chart bars and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < std::size(ways); ++way) {
        std::size_t wrong = 0;
        std::string shown;
        for (const auto& read : script.reads) {
            // With lookahead the period of the chart bar's first row, else the last one that is over by its end.
            const auto from = static_cast<std::size_t>(read.chart.open) - 1;
            const auto until = static_cast<std::size_t>(read.chart.close) - 1;
            const auto newest = way % 2 == 0 ? last[from] : over[until];
            if (!newest || newest == count) continue;  // none yet, and the one with which the data end
            const auto opens = opening_of(newest);
            const auto& look = read.looks[way];
            const auto number = static_cast<double>(newest);
            if (look.outer == number && look.inside == number && look.opens == opens) continue;
            if (wrong++) continue;
            shown = "on the bar of " + text(read.chart.timestamp) + " expected the one from " + text(opens)
                + " that ends with row " + std::to_string(newest) + ", got the one from " + text(look.opens)
                + " that ends with " + std::to_string(static_cast<int>(look.outer)) + " and shows "
                + std::to_string(static_cast<int>(look.inside)) + " inside";
        }
        if (!wrong) continue;
        std::cerr << "FAIL [" << name << "] " << ways[way] << ": " << wrong << " bars, " << shown << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char* const unit : {"W", "M"})
            for (const bool first_close : {false, true})
                for (const bool with_days : {false, true})
                    for (const char* const chart : {"60", "3D"})
                        ok &= check(market, unit, first_close, with_days, chart);
    return ok ? 0 : 1;
}

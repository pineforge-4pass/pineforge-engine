#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A week or a month that shows the exchange's own bars (strategy_set_native_security_feed) ends with the
// last chart bar that these cover, so no script sees a price before its chart has it" (docs/pages/mtf.md). On
// a chart of months a week can go on into the next chart bar where the hours don't say so: a Saturday that they
// leave out trades, nobody has told the run of it, and it is the first of the month. The week was handed over
// with Friday's close, and the exchange's close had Saturday's in it. Now it waits for the next chart bar, as in
// 1.16.0, which showed the week before there. Where such a Saturday ends the month, its chart bar has it, and
// the week is over with it. So it is without the Friday's last row, for a week that the run makes of its rows
// behind the last bar on file, with gaps, and for a request that the script makes while it runs.
//
// The k-th row of a run trades at k, so a close is the number of the newest row that it knows. The dates, the
// hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 60;  // of a row, in minutes

// Days since 1970-01-01, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2026, month, date); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }

struct Market {
    const char* hours;
    int opens, closes;  // in minutes of the trading date
};

// Two months, and a few days more that end the second one.
struct Scene {
    const char* name;
    Stamp first, last;
    Stamp saturday;  // the one that trades, or 0
    Stamp short_of;  // the date without its last row, or 0
    int missing;     // the last bars that the file doesn't have
};

struct Row {
    Stamp at, date;
};
std::vector<Row> rows_of(const Market& market, const Scene& scene) {
    std::vector<Row> rows;
    for (Stamp date = scene.first; date <= scene.last; ++date) {
        if (weekday(date) > 5 && date != scene.saturday) continue;
        for (int at = market.opens; at < market.closes; at += length)
            rows.push_back({(date * 1440 + at) * minute, date});
        if (date == scene.short_of) rows.pop_back();
    }
    return rows;
}

constexpr Stamp week(Stamp date) { return date - weekday(date) + 1; }
int month(Stamp date) { return native_calendar::native_civil_date(date).month; }

struct Ask {
    const char* name;
    bool made, gaps;
};
constexpr Ask asks[]{{"written", false, false}, {"written, with gaps", false, true},
                     {"made during the run", true, false}, {"made during the run, with gaps", true, true}};
constexpr std::size_t count = std::size(asks);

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

// Keeps the close of the week that each request shows on each chart bar, 0 where it shows none.
struct Chart final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(count, 0);
    std::vector<std::pair<double, std::vector<double>>> reads;  // with the chart bar's close

    Chart() { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i)
            if (!asks[i].made)
                register_security_eval(static_cast<int>(i), std::string("W"), input_tf_, false, asks[i].gaps);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int id) override { shown[static_cast<std::size_t>(id)] = 0; }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < count; ++i) {
            if (!asks[i].made) continue;
            const auto handle = service.get_or_create({100 + i, "W", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("W", false, asks[i].gaps, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(bar.close, shown);
    }
};

bool check(const Market& market, const Scene& scene) {
    const auto rows = rows_of(market, scene);
    std::vector<Bar> input, official;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto price = static_cast<double>(i + 1);
        input.push_back({price, price, price, price, 1, rows[i].at});
        if (i == 0 || week(rows[i].date) != week(rows[i - 1].date)) official.push_back(input.back());
        official.back().high = official.back().close = price;
    }
    official.resize(official.size() - static_cast<std::size_t>(scene.missing));

    // By the last row of each chart bar the newest week that is over with it.
    std::vector<std::pair<double, double>> expected;
    double over = 0;
    for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
        const auto price = static_cast<double>(i + 1);
        if (week(rows[i].date) != week(rows[i + 1].date)) over = price;
        if (month(rows[i].date) != month(rows[i + 1].date)) expected.emplace_back(price, over);
    }

    Chart chart;
    chart.set_syminfo_type("futures");
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(market.hours);
    const bool ready = chart.set_native_security_feed("W", official.data(), static_cast<int>(official.size()));
    if (ready) chart.run(input.data(), static_cast<int>(input.size()), std::to_string(length), "1M");
    const std::string name = std::string("[") + market.hours + "] " + scene.name;
    if (!ready || chart.last_run_status() || !chart.last_error().empty() || chart.reads.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << expected.size() << " chart bars, got "
                  << chart.reads.size() << ", status " << chart.last_run_status() << ", error '" << chart.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < expected.size(); ++bar) {
        const auto& [close, shown] = chart.reads[bar];
        if (close != expected[bar].first) {
            std::cerr << "NOT COMPARED " << name << ", chart bar " << bar + 1 << ": expected its last row "
                      << expected[bar].first << ", got " << close << '\n';
            return false;
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (shown[i] == expected[bar].second) continue;
            std::cerr << "FAIL " << name << ", " << asks[i].name << ", on the chart bar that ends with row " << close
                      << ": expected the week up to row " << expected[bar].second << ", got " << shown[i] << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const Market markets[]{{"1700-1600:23456", -420, 960}, {"1700-1600", -420, 960}, {"0900-1500:23456", 540, 900}};
    // The 1st of August and the 31st of October are Saturdays. The weeks from Monday, 27 July, on are the last six
    // of the first data.
    const Scene scenes[]{
        {"a Saturday that opens a month", on(7, 1), on(9, 3), on(8, 1), 0, 0},
        {"a Saturday that opens a month, a Friday without its last row", on(7, 1), on(9, 3), on(8, 1), on(7, 31), 0},
        {"a Saturday that opens a month, a file that ends before", on(7, 1), on(9, 3), on(8, 1), 0, 6},
        {"a Saturday that ends a month", on(10, 1), on(12, 3), on(10, 31), 0, 0},
        {"a Saturday that ends a month, without its last row", on(10, 1), on(12, 3), on(10, 31), on(10, 31), 0},
        {"no Saturday", on(7, 1), on(9, 3), 0, 0, 0},
    };
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& scene : scenes) ok = check(market, scene) && ok;
    return ok ? 0 : 1;
}

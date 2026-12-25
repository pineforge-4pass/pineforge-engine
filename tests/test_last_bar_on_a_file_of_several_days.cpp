#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The last bar in a file of the exchange's own bars of two or three days (strategy_set_native_security_feed) has no
// stamp behind it. Like every other one it "has so many trading days from its own stamp on" (docs/pages/mtf.md). "With
// lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (the same page). So it comes
// with the last of its days, on a chart of hours, of days or of weeks, whether the data end there or the chart goes on
// behind the file. With its first day it would show a price from a day or two behind the chart bar. Where the data end
// ahead of its last day it isn't over, and the bar before it stays.
//
// The dates and the prices are made up. Each day trades at its number, and the exchange's bars close half a point
// higher. Nobody has told the run of a Monday off that lies ahead of these last bars.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char *hours = "0930-1600", *zone = "Etc/GMT+5";  // five hours behind UTC

constexpr Stamp january(int day) { return native_calendar::native_civil_days(2033, 1, day); }
constexpr Stamp first = january(3), off = january(17);  // two Mondays
constexpr bool trades(Stamp date) { return (date - first) % 7 < 5 && date != off; }
constexpr double price_of(Stamp date) { return static_cast<double>(date - first + 1); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes + 300) * 60'000; }

struct Run {
    const char *rows, *chart, *file;
    Stamp data_end, file_end;  // the last date of each
};

struct Filed {
    Bar bar;
    Stamp last;  // its last date
    bool whole;  // whether it has all of its days
};

std::vector<Filed> file_of(const Run& run) {
    const int days = run.file[0] - '0';
    // Beside rows of a week a bar that closes at the week's price could pass for one that is over with it.
    const double above = std::string(run.rows) == "1W" ? 0 : 0.5;
    std::vector<Filed> file;
    int place = 0;
    for (Stamp date = first; date <= run.file_end; ++date) {
        if (!trades(date)) continue;
        const double close = price_of(date) + above;
        if (place % days == 0) file.push_back({{close, close, close, close, 1, at(date, 570)}, date, false});
        auto& its = file.back();
        its.bar.high = its.bar.close = close;
        its.last = date;
        its.whole = ++place % days == 0;
    }
    return file;
}

struct ChartBar {
    Stamp last;   // the last date that it holds
    bool closes;  // whether that date ends with it
};

struct Data {
    std::vector<Bar> rows;
    std::vector<ChartBar> chart;

    explicit Data(const Run& run) {
        const bool of_hours = std::string(run.rows) == "60", of_weeks = std::string(run.rows) == "1W";
        const bool weeks = std::string(run.chart) == "1W";
        for (Stamp date = first; date <= run.data_end; ++date) {
            if (!trades(date)) continue;
            const double price = price_of(date);
            const bool same_week = !chart.empty() && (chart.back().last - first) / 7 == (date - first) / 7;
            for (int hour = 0; hour < (of_hours ? 7 : 1); ++hour) {
                if (of_weeks && same_week) rows.back().high = rows.back().close = price;
                else rows.push_back({price, price, price, price, 1, at(date, 570 + 60 * hour)});
                if (!weeks || !same_week) chart.push_back({});
                chart.back() = {date, !of_hours || hour == 6};
            }
        }
    }
};

struct Read {
    double close = 0;
    Stamp time = 0;
};

// What a compiled script builds for a request that it makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Read shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) shown = {bar.close, bar.timestamp};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<Read, 2>> looks;  // by chart bar: what each request shows

    explicit Script(const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

private:
    Read made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known_ = {bar.close, bar.timestamp};
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_, made()}); }

    const std::string asked_;
    Read known_;
};
constexpr const char* requests[]{"in the script's text", "made while it runs"};

bool check(const Run& run) {
    const auto file = file_of(run);
    const Data data(run);
    const auto name = std::string("a chart of ") + run.chart + " from rows of " + run.rows + ", the exchange's bars of "
        + run.file + (run.file_end < run.data_end ? " end ahead of it" : "") + ", the last one "
        + (file.back().whole ? "whole" : "cut short");
    std::vector<Bar> bars;
    for (const auto& one : file) bars.push_back(one.bar);
    Script script(run.file);
    if (script.set_native_security_feed(run.file, bars.data(), static_cast<int>(bars.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), run.rows, run.chart);
    if (!script.last_error().empty() || script.looks.size() != data.chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << data.chart.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request) {
        std::size_t over = 0;  // so many bars of the file have ended by the chart bar's end
        for (std::size_t bar = 0; bar < data.chart.size(); ++bar) {
            const auto& its = data.chart[bar];
            if (its.last > run.file_end) break;  // behind the file the run goes on with a count of its own
            while (over < file.size() && file[over].whole
                   && (file[over].last < its.last || (file[over].last == its.last && its.closes))) ++over;
            const Read want = over ? Read{file[over - 1].bar.close, file[over - 1].bar.timestamp} : Read{};
            const Read got = script.looks[bar][request];
            if (got.close != want.close || got.time != want.time) {
                ok = false;
                std::cerr << "FAIL [" << name << "] " << requests[request] << ", first on bar " << bar + 1 << " of "
                          << data.chart.size() << ": expected " << want.close << " of " << want.time << ", got "
                          << got.close << " of " << got.time << '\n';
                break;
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    const struct {
        const char *rows, *chart;
    } charts[]{{"60", "60"}, {"1D", "1D"}, {"1D", "1W"}, {"1W", "1W"}};
    bool ok = true;
    for (const auto& one : charts) {
        for (const char* file : {"2D", "3D"}) {
            // The data end with a whole bar of the file, or on a Friday with the first day of one.
            ok &= check({one.rows, one.chart, file, january(35), january(35)});
            ok &= check({one.rows, one.chart, file, january(28), january(28)});
            // The chart goes on behind the file, whose last bar has that Friday and the first days of the next week.
            ok &= check({one.rows, one.chart, file, january(35), january(file[0] == '2' ? 31 : 32)});
        }
        // The data end with two days of three.
        ok &= check({one.rows, one.chart, "3D", january(21), january(21)});
    }
    return ok ? 0 : 1;
}

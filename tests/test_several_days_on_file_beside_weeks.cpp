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

// A chart of weeks or months beside the exchange's own bars of two or three days (strategy_set_native_security_feed).
// The exchange counts the days that traded, anew in each year. Nobody has told the run its days off, so behind the
// first one the run's own count begins its pairs on other days. "With lookahead off, a chart bar sees the last period
// that has ended by the chart bar's end" (docs/pages/mtf.md): the bar of a Friday and the Monday behind it comes with
// the Monday's week, whatever the run counts.
//
// The dates and the prices are made up: each day trades at its number, and the exchange's bars close half a point
// higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char *hours = "0930-1600", *zone = "Etc/GMT+5";  // five hours behind UTC

// From the first Monday of a year to a Friday in the next one, with which pairs, threes, weeks and a chart's last month
// end. A Monday off behind a pair, a Friday off inside of one, one that leaves the year's last pair a single day, and
// the first Monday of the next year.
constexpr Stamp first = native_calendar::native_civil_days(2033, 1, 3);
constexpr Stamp last = native_calendar::native_civil_days(2034, 2, 3);
constexpr Stamp off[]{native_calendar::native_civil_days(2033, 1, 17), native_calendar::native_civil_days(2033, 4, 15),
                      native_calendar::native_civil_days(2033, 12, 26), native_calendar::native_civil_days(2034, 1, 2)};
constexpr Stamp year_ends = native_calendar::native_civil_days(2033, 12, 30);

constexpr bool weekday(Stamp date) { return (date - first) % 7 < 5; }
bool trades(Stamp date) {
    for (const Stamp one : off)
        if (one == date) return false;
    return weekday(date);
}
constexpr double price_of(Stamp date) { return static_cast<double>(date - first + 1); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes + 300) * 60'000; }

// How the chart's bars are stamped: at midnight or at the opening of their first day that traded, or at the opening of
// their first weekday, also if it was off.
enum class Stamped { midnight, opening, weekday };
constexpr const char* stamped_at[]{"at midnight", "at their openings", "at the opening of their first weekday"};

struct Run {
    const char *chart, *file;
    Stamped stamped;
    Stamp file_ends = last;
};

struct Bars {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> dates;  // the first and the last one of each

    void add(Stamp date, bool begins, Stamp stamp, double close) {
        if (begins) {
            rows.push_back({close, close, close, close, 1, stamp});
            dates.emplace_back(date, date);
        }
        rows.back().high = rows.back().close = close;
        dates.back().second = date;
    }
};

Bars chart_of(const Run& run) {
    Bars bars;
    const bool weeks = std::string(run.chart) == "1W";
    const auto number = [&](Stamp date) {
        const auto day = native_calendar::native_civil_date(date);
        return weeks ? (date - first) / 7 : day.year * 12 + day.month;
    };
    for (Stamp date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        Stamp named = date;
        for (Stamp before = date; run.stamped == Stamped::weekday && before >= first
             && number(before) == number(date); --before)
            if (weekday(before)) named = before;
        bars.add(date, bars.rows.empty() || number(bars.dates.back().first) != number(date),
                 at(named, run.stamped == Stamped::midnight ? 0 : 570), price_of(date));
    }
    return bars;
}

// The exchange's own bars. A week that carries the stamp of a day off differs by its price alone from one that opens
// with a trading day. So there they close at the chart's prices, but for the last one of the year: it ends with the
// year, whatever the prices say.
Bars file_of(const Run& run) {
    Bars bars;
    const int days = run.file[0] - '0';
    int place = 0;
    Stamp year = 0;
    for (Stamp date = first; date <= run.file_ends; ++date) {
        if (!trades(date)) continue;
        const auto its = native_calendar::native_civil_date(date).year;
        if (std::exchange(year, its) != its) place = 0;
        const double above = run.stamped == Stamped::weekday && date != year_ends ? 0 : 0.5;
        bars.add(date, place++ % days == 0, at(date, 570), price_of(date) + above);
    }
    return bars;
}

// What a compiled script builds for a request that it makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) shown = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 2>> looks;  // by chart bar: what each request shows

    explicit Script(const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

private:
    double made() {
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
        if (complete) known_ = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_, made()}); }

    const std::string asked_;
    double known_ = 0;
};
constexpr const char* requests[]{"in the script's text", "made while it runs"};

bool check(const Run& run) {
    const Bars chart = chart_of(run), file = file_of(run);
    const auto name = std::string("a chart of ") + run.chart + " stamped " + stamped_at[static_cast<int>(run.stamped)]
        + ", the exchange's bars of " + run.file + (run.file_ends == last ? "" : " that end early");
    Script script(run.file);
    if (script.set_native_security_feed(run.file, file.rows.data(), static_cast<int>(file.rows.size())))
        script.run(chart.rows.data(), static_cast<int>(chart.rows.size()), run.chart, run.chart);
    if (!script.last_error().empty() || script.looks.size() != chart.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.rows.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request) {
        std::size_t over = 0;  // so many bars of the file have ended by the chart bar's last day
        for (std::size_t bar = 0; bar < script.looks.size(); ++bar) {
            while (over < file.rows.size() && file.dates[over].second <= chart.dates[bar].second) ++over;
            const double want = over ? file.rows[over - 1].close : 0, got = script.looks[bar][request];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << requests[request] << ", first on bar " << bar + 1 << " of "
                      << script.looks.size() << ": expected " << want << ", got " << got << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"1W", "1M"})
        for (const char* file : {"2D", "3D"})
            for (const Stamped stamped : {Stamped::midnight, Stamped::opening, Stamped::weekday})
                ok &= check({chart, file, stamped});
    // Its last bar has a Friday and the Monday behind it.
    ok &= check({"1W", "2D", Stamped::opening, native_calendar::native_civil_days(2033, 1, 31)});
    return ok ? 0 : 1;
}

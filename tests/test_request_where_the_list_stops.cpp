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

// The run's list of all trading days can stop inside a requested week, and doesn't tell the end of
// that week then. On hours with a night, Friday's evening trades for Monday and opens its week, as
// measured on TradingView (test_issue_1454_two_leg_week_end.cpp), or for Tuesday where Monday is
// off. So this week isn't over with the night, nor with a row that is missing in it: Monday's rows
// are still to come. That holds where the bars stop with this evening, too, and in a live run, which
// never knows the next one. A request that the script makes while it runs says so like one that is
// known before the run. The run joins the chart's bars from shorter ones. The dates and the volumes
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;

struct Case {
    const char* name;
    std::vector<int> off;  // dates of January 2030 without trading, which the list leaves out
    int missing;           // the date whose row of 19:30 never came, or 0
};

enum Way { whole_file, stops_there, live, ways };
constexpr const char* way_names[]{"", ", the bars stop with that evening", ", live from that evening on"};

// A request that the script makes while it runs, in the form of a generated one.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double volume = 0;  // of its last whole bar

    explicit Made(source::PineRuntimeSecurityCursor request) : cursor(std::move(request)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) volume = bar.volume;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Chart final : source::PineStrategyHost {
    const std::string timeframe;
    double known = 0;  // the volume of the last whole bar of the request known before the run
    std::vector<std::pair<double, double>> shown;  // on each chart bar, by it and by the other one

    explicit Chart(std::string asked) : timeframe(std::move(asked)) { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known = bar.volume;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto made = service.get_or_create({1, timeframe, service.active_context()},
            [&]() -> std::unique_ptr<RuntimeContextEvaluator> {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, false, false, false));
            });
        service.advance(made, runtime_security_frontier());
        shown.emplace_back(known, dynamic_cast<Made&>(service.published(made)).volume);
    }
};

bool check(const Case& c, const std::string& timeframe, int weeks, Way way) {
    // From Monday, 7 January, the first one of its year, to Wednesday, 30 January. Each date has
    // the evening of the one before it that trades, 17:00 to 01:00, and its own 09:00 to 15:00.
    const Stamp december = native_calendar::native_civil_days(2030, 1, 1) * day - day;
    const int friday = weeks == 1 ? 25 : 18;  // its evening opens the period in which the list stops
    struct ChartBar {
        Stamp open;
        int period, rows;
    };
    std::vector<Bar> rows;
    std::vector<ChartBar> bars;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::size_t before_the_evening = 0;
    int before = 4;
    for (int date = 7; date <= 30; ++date) {
        if (date % 7 > 4 || std::find(c.off.begin(), c.off.end(), date) != c.off.end()) continue;
        const Stamp evening = december + before * day + 17 * hour, morning = december + date * day + 9 * hour;
        list.emplace_back(evening, morning + 6 * hour);
        const auto add = [&](Stamp at) {
            rows.push_back({100, 101, 99, 100, 1, at});
            if (bars.empty() || bars.back().open != at / hour * hour)
                bars.push_back({at / hour * hour, (date - 7) / (7 * weeks), 0});
            ++bars.back().rows;
        };
        const bool stopped = way == stops_there && before >= friday;
        if (before == friday) before_the_evening = rows.size();
        for (int n = 0; n != 16; ++n)
            if (!(stopped && before > friday) && (before != c.missing || n != 5)) add(evening + n * 30 * minute);
        for (int n = 0; n != 12; ++n)
            if (!stopped) add(morning + n * 30 * minute);
        before = date;
    }
    Chart chart(timeframe);
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("1700-0100,0900-1500");
    bool ok = chart.set_symbol_calendar(list);
    if (way != live) {
        chart.run(rows.data(), static_cast<int>(rows.size()), "30", "60");
        ok = ok && !chart.last_run_status();
    } else {
        ok = ok && chart.stream_begin(rows.data(), static_cast<int>(before_the_evening), "30", "60");
        for (auto i = before_the_evening; ok && i < rows.size(); ++i) ok = chart.stream_push_bar(rows[i]);
        ok = ok && chart.stream_end(false);
    }
    const auto name = std::string(c.name) + ", " + timeframe + way_names[way];
    if (!ok || !chart.last_error().empty() || chart.shown.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " chart bars without an error, got "
                  << chart.shown.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    int running = 0, whole = 0;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (i && bars[i].period != bars[i - 1].period) running = 0;
        running += bars[i].rows;
        if (i + 1 < bars.size() && bars[i + 1].period != bars[i].period) whole = running;
        const auto [known, made] = chart.shown[i];
        if (known == whole && made == whole) continue;
        const auto at = (bars[i].open - december) / hour;
        std::cerr << "FAIL " << name << ", on the chart bar of " << at / 24 << " January, " << at % 24
                  << ":00: expected the volume " << whole << ", got " << known
                  << " from the request known before the run and " << made << " from the one made during it\n";
        return false;
    }
    return true;
}
}  // namespace

int main() {
    const std::vector<Case> cases = {
        {"every weekday trades", {}, 0},
        {"two Mondays off", {21, 28}, 0},
        {"a row missing on the evening of Friday, 18 January", {}, 18},
        {"a row missing on the evening of Friday, 25 January", {}, 25},
    };
    bool ok = true;
    for (const auto& c : cases) {
        for (int way = whole_file; way != ways; ++way) {
            // A live run stops where a row of the usual hours never came, also on a Monday that
            // only the list leaves out.
            if (way == live && (c.missing || !c.off.empty())) continue;
            ok &= check(c, "W", 1, static_cast<Way>(way));
            ok &= check(c, "2W", 2, static_cast<Way>(way));
        }
    }
    return ok ? 0 : 1;
}

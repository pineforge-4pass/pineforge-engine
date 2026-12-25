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

// The month of another symbol can be cut on a Saturday, at the midnight of UTC or of a third place. "A file can also
// cut its bars while the hours of the other symbol are shut, such as at midnight of a Sunday. Such a bar opens when
// they open next" (docs/pages/mtf.md). So this month opens on Sunday's evening, and with lookahead the script sees it
// from there on.
//
// If the days of that symbol are on file, too, the month "opens with the first of its days there. So a holiday at its
// beginning that you have not named shows no price ahead of its time" (the same page). But such a day can be dated by a
// midnight that lies inside its session: here by that of a place an hour ahead of the exchange, at 23:00 on the evening
// before. The month waited for this stamp, four or six hours behind the opening of the session, though nothing but the
// weekend lay in between.
//
// It still waits where a Monday is off and nobody has told the run: the first day on file is Tuesday's then, and
// nothing tells since when that one trades. And where the days are really cut at that midnight, Sunday's evening is a
// day of its own on file, or Monday's evening the first trade behind a day off. The month opens with either.
//
// Hours with a night apart from the day that name their days "put the night of a Monday on Friday's evening"
// (docs/pages/timeframes.md). If the market trades it on Sunday's evening instead, as that of corn does, the month
// opens there all the same.
//
// The dates and the prices are made up: February and March of 2025 begin with a Saturday, and each row of a quarter of
// an hour trades at its number. One chart never closes, the other one has the very hours of the other symbol.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, quarter = 15 * minute, hour = 60 * minute, whole_day = 24 * hour;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2025, month, day); }
constexpr Stamp january = on(1, 1), first_date = january, last_date = on(3, 14), day_off = on(2, 3);
constexpr Stamp chart_begins = on(1, 29), chart_ends = on(3, 5);
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // Monday is 0

// The exchange's clock is five hours behind UTC, and the midnight of the third place is at four in UTC.
constexpr const char* zone = "Etc/GMT+5";
constexpr Stamp behind_utc = 5 * hour, third_place = 4 * hour;

struct Hours {
    const char* text;
    std::vector<std::pair<int, int>> spans;  // in minutes from the midnight of the date
};
const Hours two_spans{"1900-0745,0830-1320", {{-300, 465}, {510, 800}}};
const Hours two_spans_named{"1900-0745,0830-1320:23456", two_spans.spans};
const Hours one_span{"1700-1600", {{-420, 960}}};
const Hours one_span_named{"1700-1600:23456", one_span.spans};

struct Scene {
    const Hours& hours;
    Stamp months;             // when in UTC a new month begins
    bool cut = false;         // whether the days are cut at the midnight of the third place, else only dated by it
    bool monday_off = false;  // the first Monday in February
    bool ends_told = true;    // or each day on file ends a whole day behind its stamp
};

struct Row {
    Bar bar;
    Stamp date, ends;
};
std::vector<Row> rows_of(const Hours& hours, bool monday_off) {
    std::vector<Row> rows;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4 || (monday_off && date == day_off)) continue;
        for (const auto& [from, until] : hours.spans)
            for (Stamp at = from * minute; at < until * minute; at += quarter) {
                const auto price = static_cast<double>(rows.size() + 1);
                const Stamp time = date * whole_day + behind_utc + at;
                const Stamp ends = time + std::min(quarter, until * minute - at);
                rows.push_back({{price, price, price, price, 1, time}, date, ends});
            }
    }
    return rows;
}

struct Period {
    Bar bar;
    Stamp begins, ends;  // when its first row opens, and when it is over
};
void add(std::vector<Period>& periods, const Row& row, Stamp stamp) {
    if (periods.empty() || periods.back().bar.timestamp != stamp) {
        periods.push_back({row.bar, row.bar.timestamp, 0});
        periods.back().bar.timestamp = stamp;
    }
    Bar& bar = periods.back().bar;
    bar.high = bar.close = row.bar.close;
    periods.back().ends = row.ends;
}
std::vector<Period> days_on_file(const std::vector<Row>& rows, const Scene& scene) {
    std::vector<Period> days;
    for (const Row& row : rows) {
        const Stamp date = scene.cut ? (row.bar.timestamp - third_place) / whole_day : row.date;
        add(days, row, date * whole_day + third_place);
    }
    for (Period& day : days)
        if (!scene.ends_told) day.ends = day.bar.timestamp + whole_day;
    return days;
}
std::vector<Period> months_on_file(const std::vector<Row>& rows, const Scene& scene) {
    std::vector<Period> months;
    for (const Row& row : rows) {
        const auto date = native_calendar::native_civil_date((row.bar.timestamp - scene.months) / whole_day);
        // The data begin on the evening before January.
        const int month = date.year < 2025 ? 1 : static_cast<int>(date.month);
        add(months, row, on(month, 1) * whole_day + scene.months);
        months.back().ends = on(month + 1, 1) * whole_day + scene.months;
    }
    return months;
}

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { shown = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for the month with lookahead: in the script's text, and by a request that it makes while it runs.
struct Chart final : source::PineStrategyHost {
    std::array<double, 2> now{};
    std::vector<std::array<double, 2>> reads;

    explicit Chart(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone(hours ? zone : "UTC");
        set_syminfo_session(hours ? hours : "24x7");
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first bars of the other symbol count.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>((january - 7) * whole_day));
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("1M"), input_tf_, true, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { now[0] = bar.close; }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, std::string("1M"), service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string("TEST:B"), std::string("1M"), true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        now[1] = dynamic_cast<Made&>(service.published(handle)).shown;
        reads.push_back(now);
    }
};

std::string told(Stamp time) {
    const auto date = native_calendar::native_civil_date(time / whole_day);
    const auto minutes = time % whole_day / minute;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return "month " + std::to_string(date.month) + ", day " + std::to_string(date.day) + ", " + two(minutes / 60) + ':'
        + two(minutes % 60) + " UTC";
}

bool check(const Scene& scene, bool own_hours) {
    const auto rows = rows_of(scene.hours, scene.monday_off);
    const auto days = days_on_file(rows, scene);
    auto months = months_on_file(rows, scene);
    // The month whose Monday is off waits for the stamp of the first day that is only dated.
    if (scene.monday_off && !scene.cut)
        for (const Period& day : days)
            if (day.begins == months[1].begins) months[1].begins = day.bar.timestamp;
    std::vector<Bar> chart;
    const auto inside = [](Stamp date) { return chart_begins <= date && date < chart_ends; };
    if (own_hours) {
        for (const Row& row : rows_of(scene.hours, false))
            if (inside(row.date)) chart.push_back({1, 1, 1, 1, 1, row.bar.timestamp});
    } else {
        for (Stamp time = chart_begins * whole_day; inside(time / whole_day); time += hour)
            chart.push_back({1, 1, 1, 1, 1, time});
    }
    const std::string timeframe = own_hours ? "15" : "60";
    const auto name = std::string(scene.hours.text) + ", months cut at " + std::to_string(scene.months / hour)
        + ":00 UTC, days " + (scene.cut ? "cut" : "dated") + " at 4:00 UTC"
        + (scene.ends_told ? "" : " without their ends") + (scene.monday_off ? ", a Monday off" : "")
        + (own_hours ? ", a chart of the same hours" : ", a chart round the clock");

    Chart host(own_hours ? scene.hours.text : nullptr);
    const auto given = [&](const char* unit, const std::vector<Period>& periods) {
        std::vector<Bar> bars;
        std::vector<Stamp> ends;
        for (const Period& period : periods) {
            bars.push_back(period.bar);
            ends.push_back(period.ends);
        }
        const auto count = static_cast<int>(bars.size());
        return host.set_symbol_feed("TEST:B", std::string(unit), bars.data(), ends.data(), count);
    };
    const bool taken = host.set_symbol_facts("TEST:B", "timezone", zone)
        && host.set_symbol_facts("TEST:B", "session", scene.hours.text) && given("1D", days) && given("1M", months);
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    if (!taken || !host.last_error().empty() || host.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars and no error, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < 2; ++request) {
        std::size_t wrong = 0, early = 0;
        for (std::size_t at = 0; at < chart.size(); ++at) {
            double expected = 0;
            for (const Period& month : months)
                if (month.begins <= chart[at].timestamp) expected = month.bar.close;
            const double got = host.reads[at][request];
            if (got == expected) continue;
            early += got > expected;
            if (wrong++) continue;
            std::cerr << "FAIL [" << name << (request ? ", made while the script runs" : "") << "] chart bar of "
                      << told(chart[at].timestamp) << ": expected the month that closes at " << expected << ", got "
                      << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << chart.size() << " chart bars, on " << early
                  << " of them ahead of its time\n";
    }
    return ok;
}
}  // namespace

int main() {
    const Scene scenes[]{
        {two_spans, 0},
        {one_span, third_place},
        {one_span_named, third_place},
        {one_span, third_place, false, false, false},
        {two_spans_named, 0},
        {one_span, 0},
        {one_span, third_place, true},
        {one_span, third_place, true, true},
        {one_span, third_place, false, true},
        {two_spans, 0, false, true},
    };
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const bool own_hours : {false, true}) ok &= check(scene, own_hours);
    return ok ? 0 : 1;
}

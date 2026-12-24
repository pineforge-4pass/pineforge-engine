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

// The files of one symbol can come from different places. Its days are whole trading days here, each stamped with its
// date at a midnight behind the opening: the market opens at 18:00 in New York on the evening before, 23:00 UTC in
// winter, and the stamps are the midnights of UTC or of the exchange. Each day ends ahead of the next opening, so with
// lookahead it "opens with the trading of its date, also beside such a chart. So does a week, a month or a bar of
// several days that begins with a day on file" (docs/pages/mtf.md).
//
// But the weeks and the months can be cut at this very midnight. Then they have the same stamps, but nothing of the
// evening ahead of it: "Where one of these opens at another price than the day with the same stamp, their own file is
// cut at that midnight, and each of them shows from its stamp on" (the same page). Shown from the evening on, such a
// week was hours early, and what the script then had for the week before was a price that nobody knew yet.
//
// A Monday is off, and nobody has told the run. The week that is cut begins with that Monday's evening then, as the
// Tuesday does, and shows from there on. February begins with a Thursday. The chart is one of a market that never
// closes, and a request that the script makes while it runs shows the same as a written one.
//
// The dates and the prices are made up: each row of a quarter of an hour trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, quarter = 15 * minute, hour = 60 * minute, whole_day = 24 * hour;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2024, month, day); }
// The market has data from a Tuesday to a Friday. The chart begins with a Sunday and ends with a Friday.
constexpr Stamp january = on(1, 1), february = on(2, 1), first_date = on(1, 2), last_date = on(2, 16);
constexpr Stamp day_off = on(1, 22), chart_begins = on(1, 14) * whole_day, chart_ends = on(2, 10) * whole_day;
constexpr Stamp evening_open = -hour, day_close = 22 * hour;  // from the midnight in UTC that begins a date
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // Monday is 0

constexpr const char* units[]{"1D", "1W", "1M"};
constexpr std::size_t asked = std::size(units);

struct Row {
    Bar bar;
    Stamp date;  // for which it trades
};
std::vector<Row> rows_of_the_market() {
    std::vector<Row> rows;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4 || date == day_off) continue;
        for (Stamp time = date * whole_day + evening_open; time < date * whole_day + day_close; time += quarter) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({{price, price, price, price, 1, time}, date});
        }
    }
    return rows;
}

struct Period {
    Bar bar;
    Stamp begins, ends;  // when its first row opens, and when its last one closes
};
// The bars of one unit on file. Each is stamped `cut` behind midnight in UTC, on its first date by the calendar. Whole
// ones hold the trading of their dates, and the others what trades from one such stamp to the next.
std::vector<Period> on_file(const std::vector<Row>& rows, std::size_t unit, Stamp cut, bool whole) {
    std::vector<Period> periods;
    for (const Row& row : rows) {
        const Stamp date = whole ? row.date : (row.bar.timestamp - cut) / whole_day;
        const Stamp first = unit == 0 ? date : unit == 1 ? date - weekday(date) : date < february ? january : february;
        const Stamp stamp = first * whole_day + cut;
        if (periods.empty() || periods.back().bar.timestamp != stamp) {
            periods.push_back({row.bar, row.bar.timestamp, 0});
            periods.back().bar.timestamp = stamp;
        }
        auto& period = periods.back();
        period.bar.high = period.bar.close = row.bar.close;
        period.ends = row.bar.timestamp + quarter;
    }
    return periods;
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

// Asks for the day, the week and the month with lookahead: first those in the script's text, then those that it makes
// during the run.
struct Chart final : source::PineStrategyHost {
    std::array<double, 2 * asked> now{};
    std::vector<std::array<double, 2 * asked>> reads;

    Chart() {
        set_syminfo_type("crypto");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first bars of the other symbol count.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>((january - 7) * whole_day));
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t unit = 0; unit < asked; ++unit)
            register_security_eval(static_cast<int>(unit), std::string("TEST:B"), std::string(units[unit]), input_tf_,
                                   true, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { now[static_cast<std::size_t>(id)] = bar.close; }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t unit = 0; unit < asked; ++unit) {
            const std::string timeframe = units[unit];
            const auto handle = service.get_or_create({1 + unit, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(std::string("TEST:B"), timeframe, true, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now[asked + unit] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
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

// `whole`: whether the weeks and the months are, too.
bool check(Stamp cut, bool whole, Stamp step) {
    const auto rows = rows_of_the_market();
    std::vector<Bar> chart;
    for (Stamp time = chart_begins; time < chart_ends; time += step) chart.push_back({1, 1, 1, 1, 1, time});
    const auto minutes = std::to_string(step / minute);
    const auto name = "a chart of " + minutes + " minutes beside whole days that are stamped at "
        + std::to_string(cut / hour) + ":00 UTC, the weeks and the months " + (whole ? "whole, too" : "cut there");

    Chart host;
    bool taken = host.set_symbol_facts("TEST:B", "timezone", "America/New_York")
        && host.set_symbol_facts("TEST:B", "session", "1800-1700");
    std::array<std::vector<Period>, asked> files;
    for (std::size_t unit = 0; unit < asked; ++unit) {
        files[unit] = on_file(rows, unit, cut, whole || unit == 0);
        std::vector<Bar> bars;
        std::vector<Stamp> ends;
        for (const Period& period : files[unit]) {
            bars.push_back(period.bar);
            ends.push_back(period.ends);
        }
        taken = taken && host.set_symbol_feed("TEST:B", std::string(units[unit]), bars.data(), ends.data(),
                                              static_cast<int>(bars.size()));
    }
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), minutes, minutes);
    if (!taken || !host.last_error().empty() || host.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars and no error, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < 2 * asked; ++request) {
        std::size_t wrong = 0, early = 0;
        for (std::size_t at = 0; at < chart.size(); ++at) {
            double expected = 0;
            for (const Period& period : files[request % asked])
                if (period.begins <= chart[at].timestamp) expected = period.bar.close;
            const double got = host.reads[at][request];
            if (got == expected) continue;
            early += got > expected;
            if (wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << units[request % asked] << '"'
                      << (request < asked ? "" : ", made while the script runs") << ", chart bar of "
                      << told(chart[at].timestamp) << ": expected the one that closes at " << expected << ", got "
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
    bool ok = true;
    for (const Stamp cut : {Stamp{0}, 5 * hour})
        for (const bool whole : {false, true})
            for (const Stamp step : {quarter, hour}) ok &= check(cut, whole, step);
    return ok ? 0 : 1;
}

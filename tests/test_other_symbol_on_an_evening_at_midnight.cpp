#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A day off can trade in its evening alone, and a list of all trading days names it then. Four hours behind UTC eight
// in the evening is midnight in UTC, by which a daily bar can also name the next date. But here a listed day opens at
// this very time. So on the chart bar of that evening a request with lookahead for shorter bars of another symbol
// "shows the last bar that isn't stamped behind the chart bar's own opening" (docs/pages/mtf.md), and none of the next
// day that trades. It is the same for a request that the script makes while it runs, and for one inside a request of
// the chart's own day.
//
// One chart is run from daily bars at their openings. Another one, with early and late trading, is joined from bars of
// an hour. Such a bar mostly counts from the usual opening of its date, but where a listed day has two dates, as a day
// off that trades for the next one, the list itself says where each bar opens. In a file of daily bars that carry their
// dates alone every stamp stays a date. The other symbol trades round the clock in bars of an hour, so each request
// shows the bar that opens with the chart bar. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// A time on a day of January 2029, which begins on a Monday. The exchange's clock is four hours behind UTC all year.
constexpr Stamp at(int day, int hours) {
    return (native_calendar::native_civil_days(2029, 1, day) * 24 + hours + 4) * hour;
}
constexpr int first_day = 8, last_day = 19;
constexpr bool off(int day) { return (day - 1) % 7 > 4; }
constexpr int two_dates = 9;  // this one and the next one, where the list has such a day
constexpr int saturday = 13;
static_assert(off(saturday) && at(saturday, 20) % (24 * hour) == 0);

struct Chart {
    const char *name, *hours, *regular;  // the regular hours where there is early and late trading
    const char* rows;                    // the timeframe of the bars that come in
    bool long_day;                       // the list has a day of two dates
    bool by_dates;                       // stamped at midnight in UTC
    int opens, closes;                   // a usual day, in hours of its date
};
constexpr Chart charts[]{{"joined from hours", "0400-2000:23456", "0930-1600:23456", "60", true, false, 4, 20},
                         {"of days at their openings", "0800-1600:23456", nullptr, "1D", false, false, 8, 16},
                         {"of days by their dates", "0800-1600:23456", nullptr, "1D", false, true, 8, 16}};

struct Day {
    Stamp opens, closes, date;  // the date is midnight in UTC
};
std::vector<Day> trading_days(const Chart& chart) {
    std::vector<Day> days;
    for (int day = first_day; day <= last_day; ++day) {
        const Stamp date = at(day, -4);
        if (day == saturday) days.push_back({at(day, 20), at(day, 22), date});
        else if (chart.long_day && day == two_dates + 1) days.back().closes = at(day, chart.closes);
        else if (!off(day)) days.push_back({at(day, chart.opens), at(day, chart.closes), date});
    }
    return days;
}

enum Ask { Known, Made, InsideOwnDay, asks };
constexpr const char* ask_names[asks]{"known before the run", "made while the script runs",
                                      "inside the chart's own day"};
using Shown = std::array<Stamp, asks>;

struct Script final : source::PineStrategyHost {
    std::vector<Shown> looks;  // by chart bar: the opening of the bar that each request shows

    struct Request final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        const bool around;  // the chart's own day around the other symbol's hours
        Stamp shown = 0;

        Request(Script& host, source::PineRuntimeSecurityCursor made, bool own)
            : script(host), cursor(std::move(made)), around(own) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                const Stamp value = around ? script.make(2, false) : bar.timestamp;
                if (complete || !around) shown = value;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Chart& chart) {
        set_syminfo_type("stock");
        set_syminfo_timezone("Etc/GMT+4");
        set_syminfo_session(chart.hours);
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }

private:
    Stamp make(std::uint64_t place, bool own_day) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, own_day ? "1D" : "60", service.active_context()}, [&] {
            return std::make_unique<Request>(*this, own_day
                ? make_runtime_security_cursor(std::string("1D"), false, false, false)
                : make_runtime_security_cursor(std::string("TEST:B"), std::string("60"), true, false, false), own_day);
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Request&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("60"), input_tf_, true, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { known_ = bar.timestamp; }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override { looks.push_back({known_, make(1, false), make(3, true)}); }

    Stamp known_ = 0;
};

std::string text(Stamp time) {
    if (!time) return "nothing";
    const auto hours = (time - at(1, 0)) / hour + 24;
    return "day " + std::to_string(hours / 24) + ", " + std::to_string(hours % 24) + ":00";
}

bool check(const Chart& chart) {
    const auto days = trading_days(chart);
    std::vector<Bar> rows, others;
    std::vector<Stamp> ends;
    SessionDates listed;
    for (const Day& day : days) {
        listed.emplace_back(day.opens, day.closes);
        if (std::string(chart.rows) == "1D") {
            rows.push_back({1, 1, 1, 1, 1, chart.by_dates ? day.date : day.opens});
            continue;
        }
        for (Stamp time = day.opens; time < day.closes; time += hour) {
            // Nobody trades between the two dates of a long day.
            const auto local = (time / hour - 4) % 24;
            if (day.closes - day.opens < 24 * hour || (chart.opens <= local && local < chart.closes))
                rows.push_back({1, 1, 1, 1, 1, time});
        }
    }
    for (Stamp time = at(first_day - 2, 0); time < at(last_day + 2, 0); time += hour) {
        others.push_back({1, 1, 1, 1, 1, time});
        ends.push_back(time + hour);
    }
    const std::string name = std::string("[a chart ") + chart.name + "] ";
    Script script(chart);
    const bool taken = (!chart.regular || (script.set_syminfo_string("session_kind", "extended")
                                           && script.set_syminfo_string("regular_hours", chart.regular)))
        && script.set_symbol_calendar(listed)
        && script.set_symbol_feed("TEST:B", "60", others.data(), ends.data(), static_cast<int>(others.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), chart.rows, "1D");
    if (!taken || !script.last_error().empty() || script.looks.size() != days.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << days.size() << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < days.size(); ++bar)
        for (std::size_t ask = 0; ask < asks; ++ask) {
            const Stamp got = script.looks[bar][ask], expected = days[bar].opens;
            if (got == expected) continue;
            ok = false;
            std::cerr << "FAIL " << name << ask_names[ask] << ": expected on the chart bar of " << text(expected)
                      << " the bar that opens with it, got that of " << text(got) << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Chart& chart : charts) ok &= check(chart);
    return ok ? 0 : 1;
}

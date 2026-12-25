#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A quarter or a year can end inside a week. A chart of weeks can't tell its last price then: the week goes on into the
// next one. The exchange's own monthly bars on file (strategy_set_native_security_feed) can: "3M" "ends with the last
// day of its third month, if the file has all three" (docs/pages/mtf.md). With lookahead a week shows the quarter in
// which it opens, to the end of that, and without it the last one that has ended by the week's end. The run no longer
// warns that weeks don't make up the request.
//
// "Where one is missing, the chart's bars make it, with the warning" (the same page): of each week that opens in it, up
// to its close. So the file can begin inside the first quarter, and end inside the last one that is over.
//
// In hours with a night apart from the day the night of a Monday can lie on Friday's evening. A month whose first
// Monday this is opens in the month before then, and is none of that one's quarter.
//
// The dates and the prices are made up: each day trades at its number, and the exchange's bars close half a point
// higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

struct Market {
    const char *hours, *type;
    int opens;             // in minutes from midnight of the date, by a clock five hours behind UTC
    bool fridays = false;  // whether a Monday opens on Friday's evening

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + minutes + 300) * 60'000; }
};
constexpr Market markets[]{{"0930-1600", "stock", 570}, {"1800-1700", "futures", -360},
                           {"1500-0500,0900-1400:23456", "futures", -540, true}};

// Whole weeks, from the Monday that begins a year on. The first year and its last quarter end on a Monday. So does the
// third quarter of the second year, and that year ends on a Tuesday. The other quarters end with a week.
constexpr Stamp first = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp last = native_calendar::native_civil_days(2031, 1, 31);
constexpr bool trades(Stamp date) { return (date - first) % 7 < 5; }
constexpr double price_of(Stamp date) { return static_cast<double>(date - first + 1); }
Stamp month_of(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<Stamp>(day.year) * 12 + day.month - 1;
}

enum class Stamped { opening, own_midnight, utc_midnight };
constexpr const char* stamp_names[]{"their openings", "midnight of the exchange", "midnight in UTC"};
Stamp stamp_of(const Market& market, Stamped stamped, Stamp date) {
    if (stamped == Stamped::utc_midnight) return date * 86'400'000;
    if (stamped == Stamped::own_midnight) return market.at(date, 0);
    return market.at(market.fridays && (date - first) % 7 == 0 ? date - 2 : date, market.opens);
}

// What a compiled script builds for a request that it makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by chart bar: the close that each request shows

    Script(const Market& market, const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    double made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 3;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, asked_, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    const std::string asked_;
    std::array<double, 2> known_{};
};
constexpr const char* requests[]{"in the script's text, lookahead", "in the script's text",
                                 "made while it runs, lookahead", "made while it runs"};

struct Run {
    const Market& market;
    const char* asked;
    int months;  // so many has a requested bar
    Stamped stamped;
    Stamp from = first, until = last;  // the dates of the monthly file

    Stamp bar_of(Stamp date) const { return month_of(date) / months; }

    // The close of a requested bar, or 0 where the data hold none.
    double close_of(Stamp bar) const {
        const Stamp opens = bar * months, ends = opens + months - 1;
        const bool whole = month_of(from) <= opens && ends <= month_of(until);
        double close = 0;
        for (Stamp date = first; date <= last; ++date) {
            const Stamp counts = whole ? date : date - (date - first) % 7;  // a week counts by its Monday
            if (trades(date) && bar_of(counts) == bar) close = price_of(date) + (whole ? 0.5 : 0);
        }
        return close;
    }
};

bool check(const Run& run) {
    std::vector<Bar> weeks, months;
    const auto add = [&](std::vector<Bar>& rows, bool begins, Stamp date, double close) {
        if (begins) rows.push_back({close, close, close, close, 1, stamp_of(run.market, run.stamped, date)});
        rows.back().high = rows.back().close = close;
    };
    for (Stamp date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        add(weeks, (date - first) % 7 == 0, date, price_of(date));
        if (date < run.from || date > run.until) continue;
        const Stamp before = (date - first) % 7 == 0 ? date - 3 : date - 1;
        add(months, months.empty() || month_of(before) != month_of(date), date, price_of(date) + 0.5);
    }
    const auto name = std::string(run.market.hours) + ", both files at " + stamp_names[static_cast<int>(run.stamped)]
        + (run.from != first ? ", the months from February on" : "")
        + (run.until != last ? ", the months up to October" : "");
    Script script(run.market, run.asked);
    if (script.set_native_security_feed("1M", months.data(), static_cast<int>(months.size())))
        script.run(weeks.data(), static_cast<int>(weeks.size()), "1W", "1W");
    if (!script.last_error().empty() || script.looks.size() != weeks.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << weeks.size() << " weeks and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request) {
        std::size_t worst = 0;
        double want = 0, got = 0;
        for (std::size_t week = 0; week < script.looks.size(); ++week) {
            const Stamp monday = first + static_cast<Stamp>(week) * 7;
            // With lookahead the bar in which the week opens, else the one before that in which the next week does.
            const double right = run.close_of(request % 2 == 0 ? run.bar_of(monday) : run.bar_of(monday + 7) - 1);
            const double shown = script.looks[week][request];
            if (std::abs(shown - right) <= std::abs(got - want)) continue;
            worst = week + 1;
            want = right;
            got = shown;
        }
        if (!worst) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] \"" << run.asked << "\" " << requests[request] << ", farthest off in week "
                  << worst << " of " << script.looks.size() << ": expected " << want << ", got " << got << '\n';
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool warned = said.find("request_timeframe_not_multiple") != std::string::npos;
    if (warned != (run.from != first || run.until != last)) {
        ok = false;
        std::cerr << "FAIL [" << name << "] \"" << run.asked << "\": expected " << (warned ? "no" : "a")
                  << " warning that weeks don't make it up, got " << said << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const auto& [asked, months] : {std::pair{"3M", 3}, std::pair{"12M", 12}})
            for (const Stamped stamped : {Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight})
                ok &= check({market, asked, months, stamped});
    ok &= check({markets[0], "3M", 3, Stamped::own_midnight, native_calendar::native_civil_days(2029, 2, 1)});
    ok &= check({markets[0], "3M", 3, Stamped::own_midnight, first, native_calendar::native_civil_days(2030, 10, 31)});
    return ok ? 0 : 1;
}

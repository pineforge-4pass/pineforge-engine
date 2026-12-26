#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A chart can come in as weeks or months that bear a date and no time. If that is the last date of each, as a table's
// joined rows often have it, some months bear a Saturday or a Sunday, and every week does. Nobody trades there, so the
// run takes such a bar for the week or the month behind it. Beside the exchange's own days a request shows a day of
// that one then, up to a month from the future, and the run says so once (docs/pages/report-schema.md).
//
// Nothing is said where each bar bears its first date, traded or not, or its last one with trading, or the time at
// which it opens, on the evening of a last date, too. Nor is it said round the clock, for there every date trades. A
// week can also bear the Sunday ahead of it, and the run is right there: the exchange's days tell the two apart, for a
// week closes with its own last day.
//
// A request that is made while the script runs hears the same as one in its text. The hours, the dates and the prices
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1),
                last_date = native_calendar::native_civil_days(2029, 12, 31);  // both are Mondays

struct Market {
    const char *zone, *hours, *type;
    int opens;  // of a trading day, in minutes from the midnight in UTC of its own date
};
// The first two lie five hours behind UTC. The second one opens on the evening before.
const Market by_day{"Etc/GMT+5", "0930-1600", "stock", 870}, with_evenings{"Etc/GMT+5", "1800-1700", "futures", -60},
    round_the_clock{"UTC", "24x7", "crypto", 0};

enum class Dated { last_date, last_day, first_date, first_day, date_ahead, opening };
const char* const names[]{"by its last date", "by its last day with trading", "by its first date",
                          "by its first day with trading", "by the date ahead of it", "where it opens"};

struct Script final : source::PineStrategyHost {
    bool made = false;

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    std::optional<source::PineRuntimeSecurityCursor> cursor_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!made) register_security_eval(0, "1D", input_tf_, false, false);
    }
    void on_source_bar(const Bar&) override {
        if (made && !cursor_) cursor_.emplace(make_runtime_security_cursor("1D", false, false, false));
    }
};

bool check(const Market& market, bool months, Dated dated, bool rings) {
    const bool every_day = &market == &round_the_clock;
    const auto period_of = [&](Stamp date) {
        return months ? static_cast<Stamp>(native_calendar::native_civil_date(date).month) : (date + 3) / 7;
    };
    std::vector<Bar> days, chart;
    std::vector<std::pair<Stamp, Stamp>> traded;  // the first and the last day of each bar with trading
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!every_day && (date + 3) % 7 > 4) continue;
        const double opens = 100 + 2 * static_cast<double>(days.size());
        days.push_back({opens, opens + 1.5, opens - 0.5, opens + 1, 1, date * whole_day + market.opens * minute});
        if (chart.empty() || period_of(traded.back().second) != period_of(date)) {
            chart.push_back(days.back());
            traded.emplace_back(date, date);
        }
        chart.back().high = days.back().high;
        chart.back().close = days.back().close;
        traded.back().second = date;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto [opens, closes] = traded[i];
        Stamp first = opens, last = closes;
        while (period_of(first - 1) == period_of(opens)) --first;
        while (period_of(last + 1) == period_of(closes)) ++last;
        const Stamp dates[]{last, closes, first, opens, first - 1};
        if (dated != Dated::opening) chart[i].timestamp = dates[static_cast<int>(dated)] * whole_day;
    }
    const std::string timeframe = months ? "1M" : "1W";
    const std::string expected = !rings ? ""
        : std::string(market.hours) + ", " + timeframe + ": These results can't be trusted. The chart's bars carry"
            " dates and no times, and two or more of these dates end a week or a month without any trading on them, as"
            " a Sunday does. The run takes such a bar for the week or the month behind it. So the script could see"
            " prices too early or too late. Date each bar by its first day.";
    bool ok = true;
    for (const bool made : {false, true}) {
        const auto name = std::string("[") + market.hours + ", chart " + timeframe + ", each bar stamped "
            + names[static_cast<int>(dated)] + (made ? ", the request made while the script runs] " : "] ");
        Script script(market);
        script.made = made;
        const bool taken = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
        if (taken) script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
        if (!taken || script.last_run_status() != 0 || !script.last_error().empty()) {
            std::cerr << "NOT COMPARED " << name << "expected a run to its end, got '" << script.last_error() << "'\n";
            ok = false;
            continue;
        }
        std::string got;
        const auto warnings = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
        for (const auto& warning : warnings.items) {
            if (warning.at("code").text() != "chart_bars_stamped_ahead") continue;
            const auto& args = warning.at("args");
            got += args.at("session").text() + ", " + args.at("timeframe").text() + ": " + args.at("hint").text();
        }
        if (got == expected) continue;
        std::cerr << "FAIL " << name << "expected '" << expected << "', got '" << got << "'\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool months : {true, false}) {
        for (const Market* const market : {&by_day, &with_evenings}) {
            ok &= check(*market, months, Dated::last_date, true);
            for (const auto dated : {Dated::last_day, Dated::first_date, Dated::first_day, Dated::opening})
                ok &= check(*market, months, dated, false);
        }
        for (const auto dated : {Dated::last_date, Dated::first_date})
            ok &= check(round_the_clock, months, dated, false);
    }
    for (const Market* const market : {&by_day, &with_evenings}) ok &= check(*market, false, Dated::date_ahead, false);
    return ok ? 0 : 1;
}

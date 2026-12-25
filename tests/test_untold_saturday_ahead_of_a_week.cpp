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

// Beside hours with a night apart from the day, such as 1500-0500,0845-1345, a Saturday that trades and that nobody
// told has Monday's date, also as a bar of a file of days (docs/pages/mtf.md). A chart of the exchange opens the new
// week and the new month with it, on Friday's evening. But a file can open them behind the Saturday: "A chart's own
// week or month that opens behind the Saturday's close leaves that day of an auxiliary feed to the bar before" (the
// same page). Each chart bar then shows its own first day with lookahead and its own last one without it, whether the
// script's text names the request or the script makes it while it runs. A bar that is stamped at midnight of Monday's
// date doesn't tell how the file does it, and so it has the Saturday, as on a chart of the exchange.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
// From a Monday to a Friday. The second Saturday is the last day of its month.
constexpr Stamp first = on(3, 3), last = on(6, 13), saturdays[]{on(3, 15), on(5, 31)};
constexpr bool is_saturday(Stamp date) { return date == saturdays[0] || date == saturdays[1]; }
constexpr int evening = 900, morning = 525;  // when a night and a day open, in minutes from midnight in Taiwan
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 - 480 + minutes) * 60'000; }

// Where a chart bar behind such a Saturday opens. The first two leave the Saturday to the bar before.
enum class Opens { saturday_evening, monday_morning, friday_evening, midnight };
constexpr const char* names[]{"on Saturday's evening", "on Monday's morning", "on Friday's evening", "at midnight"};

struct Files {
    std::vector<Bar> chart, days;
};
Files files(bool weeks, Opens opens, int monday) {
    Files made;
    const bool holds = opens == Opens::friday_evening || opens == Opens::midnight;
    Stamp before = first - 3, held = -1;  // the last date that traded, and the newest chart bar
    double number = 0;
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4 && !is_saturday(date)) continue;
        ++number;
        // Every date opens on the evening of the one before it, but Monday can open by day behind such a Saturday.
        const auto opening = [&](int behind) {
            return is_saturday(before) && behind == morning ? at(date, morning) : at(before, evening);
        };
        made.days.push_back({number, number, number, number, 1, opening(monday)});
        const Stamp counted = holds && is_saturday(date) ? date + 2 : date;
        const Stamp bar = weeks ? (counted - first) / 7 : native_calendar::native_civil_date(counted).month;
        if (std::exchange(held, bar) != bar)
            made.chart.push_back({number, number, number, number, 1, opens == Opens::midnight ? at(counted, 0)
                                      : opening(opens == Opens::monday_morning ? morning : evening)});
        made.chart.back().high = made.chart.back().close = number;
        before = date;
    }
    return made;
}

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) price = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for "D" with lookahead and without it, first in its text and then while it runs.
struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by chart bar

    Script() {
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345");
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(bool ahead) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({ahead ? 2u : 3u, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("D", ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, "D", input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    std::array<double, 2> known_{};
};

bool shows_its_own_days(bool weeks, Opens opens, int monday) {
    const auto given = files(weeks, opens, monday);
    const std::string timeframe = weeks ? "1W" : "1M";
    const auto name = "a chart of " + timeframe + " that opens " + names[static_cast<int>(opens)]
        + " behind such a Saturday, Monday's bar in the feed " + (monday == morning ? names[1] : names[0]);
    Script script;
    if (script.set_aux_security_feed(given.days.data(), static_cast<int>(given.days.size()), "1D"))
        script.run(given.chart.data(), static_cast<int>(given.chart.size()), timeframe, timeframe);
    if (!script.last_error().empty() || script.looks.size() != given.chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < given.chart.size(); ++bar)
        for (std::size_t request = 0; request < 4; ++request) {
            const bool ahead = request % 2 == 0;
            const double right = ahead ? given.chart[bar].open : given.chart[bar].close;
            const double got = script.looks[bar][request];
            if (got == right) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"D\"" << (ahead ? " with lookahead" : "")
                      << (request < 2 ? "" : ", made while it runs") << " on chart bar " << bar + 1 << ": expected "
                      << right << ", got " << got << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool weeks : {true, false})
        for (const Opens opens :
             {Opens::saturday_evening, Opens::monday_morning, Opens::friday_evening, Opens::midnight})
            for (const int monday : {evening, morning}) {
                // Monday's bar doesn't open behind the week or the month that begins with it.
                if (opens == Opens::saturday_evening && monday == morning) continue;
                ok &= shows_its_own_days(weeks, opens, monday);
            }
    return ok ? 0 : 1;
}

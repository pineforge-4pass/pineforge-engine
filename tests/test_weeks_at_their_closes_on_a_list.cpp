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

// A file can stamp each week or month where it ends. With a list of all trading days "a day, several days, a week or a
// month ends with the last listed day in it" (docs/pages/timeframes.md), and it opens with the first one. So a week
// whose Monday is off is the first of its two or four weeks all the same: these are counted "from the year's first
// Monday" (docs/pages/upgrading-2.0.md). It is no part of the two before it. The same goes for a month whose first day
// is off, whether the script's text names the request or the script makes it while it runs, with the exchange's own
// days beside the chart and without them, wherever that file stamps its days.
//
// The dates and the prices are made up. A chart bar trades at its number, and so do all of its days. So a request for
// several bars has the number of the first one for its open and that of the last one for its close.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// Mondays that open two weeks, one of them four as well, and the first days of two months and of three.
constexpr Stamp off[]{on(1, 20), on(4, 1), on(5, 1), on(5, 26)};
bool trades(Stamp date) {
    for (const Stamp one : off)
        if (one == date) return false;
    return weekday(date) < 5;
}

struct Market {
    const char *hours, *zone, *type;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; an evening opens ahead of it
    bool night;         // one apart from the day: it trades behind the last date that did

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const {
        if (!night) return at(date, opens);
        do --date; while (!trades(date));
        return at(date + 1, opens);
    }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", "stock", 300, 570, 960, false},
                           {"1800-1700", "Etc/GMT+5", "futures", 300, -360, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", "futures", -480, -540, 825, true}};

// The weeks begin with the year's first Monday.
struct Chart {
    char unit;
    Stamp first, last;
    int bars;
    std::array<int, 2> together;  // so many of its bars make a requested one

    int bar_of(Stamp date) const {
        return static_cast<int>(unit == 'W' ? (date - first) / 7 : native_calendar::native_civil_date(date).month - 1);
    }
    std::string timeframe(int count) const { return std::to_string(count) + unit; }
};
constexpr Chart charts[]{{'W', on(1, 6), on(6, 20), 24, {2, 4}}, {'M', on(1, 1), on(6, 30), 6, {2, 3}}};

enum class Beside { nothing, days_at_openings, days_at_closes };
constexpr const char* beside_names[]{"nothing", "the exchange's days at their openings",
                                     "the exchange's days at their closes"};

struct Look {
    double open = 0, close = 0;  // zero for none

    bool operator==(const Look& other) const { return open == other.open && close == other.close; }
};
std::ostream& operator<<(std::ostream& out, const Look& look) { return out << look.open << " to " << look.close; }

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Look look;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) look = {bar.open, bar.close};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for both timeframes with lookahead, on the even places, and without it: first in its text, then while it runs.
constexpr std::size_t in_text = 4;
struct Script final : source::PineStrategyHost {
    using Looks = std::array<Look, 2 * in_text>;
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, const Chart& chart)
        : asked_{chart.timeframe(chart.together[0]), chart.timeframe(chart.together[1])} {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    Look made(std::size_t id) {
        const auto& timeframe = asked_[id / 2];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({in_text + id, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).look;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < in_text; ++id)
            register_security_eval(static_cast<int>(id), asked_[id / 2], input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) known_[static_cast<std::size_t>(id)] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; id < in_text; ++id) known_[in_text + id] = made(id);
        looks.push_back(known_);
    }

    const std::array<std::string, 2> asked_;
    Looks known_{};
};

bool check(const Market& market, const Chart& chart, Beside beside) {
    std::vector<Bar> bars, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = chart.first; date <= chart.last; ++date) {
        if (!trades(date)) continue;
        const Stamp opens = market.opening(date), closes = market.at(date, market.closes);
        const double number = chart.bar_of(date) + 1;
        if (bars.empty() || bars.back().close != number) bars.push_back({number, number, number, number, 1, closes});
        bars.back().timestamp = closes;
        days.push_back({number, number, number, number, 1, beside == Beside::days_at_closes ? closes : opens});
        list.emplace_back(opens, closes);
    }
    const auto timeframe = chart.timeframe(1);
    const auto name = std::string("[") + market.hours + ", a chart of " + timeframe + " at its closes, beside it "
        + beside_names[static_cast<int>(beside)] + "] ";
    Script script(market, chart);
    if (script.set_symbol_calendar(list)
        && (beside == Beside::nothing
            || script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()))))
        script.run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe);
    if (!script.last_error().empty() || script.looks.size() != static_cast<std::size_t>(chart.bars)) {
        std::cerr << "NOT COMPARED " << name << "expected " << chart.bars << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t id = 0; id < 2 * in_text; ++id) {
        const int together = chart.together[id % in_text / 2];
        const bool ahead = id % 2 == 0;
        for (int bar = 0; bar < chart.bars; ++bar) {
            // With lookahead the requested bar that holds the chart bar, without it the last one that ends with it.
            const int held = ahead ? bar / together : (bar + 1) / together - 1;
            const Look right = held < 0 ? Look{} : Look{held * together + 1.0, (held + 1.0) * together};
            const Look& shown = script.looks[static_cast<std::size_t>(bar)][id];
            if (shown == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << chart.timeframe(together) << '"' << (ahead ? " with lookahead" : "")
                      << (id < in_text ? "" : ", made while it runs") << ", first on chart bar " << bar + 1
                      << ": expected " << right << ", got " << shown << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const Beside beside : {Beside::nothing, Beside::days_at_openings, Beside::days_at_closes})
                ok &= check(market, chart, beside);
    return ok ? 0 : 1;
}

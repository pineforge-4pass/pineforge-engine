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

// The data of a chart can begin in the middle of a week, as on a Thursday that is the first day of a month. The first
// week's bar holds two days then. A file that stamps each week at its close says nothing of that, and by the hours the
// bar would open on the Monday, ahead of the data. But the exchange's own days beside it begin with that Thursday
// (strategy_set_native_security_feed). So for the requests the bar opens with this day, as in a file that stamps the
// openings: the two weeks or the month to which it belongs go on with the bars behind it. With lookahead the first bar
// shows all of them, up to their last day. Without it the bar shows nothing yet: "a chart bar sees the last period that
// has ended by the chart bar's end" (docs/pages/mtf.md), and none has. It is the same for a chart of months whose data
// begin inside a month, whatever stamps the exchange's days have, whether the run is told all trading days or nothing,
// and whether the script's text names the request or the script makes it while it runs.
//
// "Where the data begin inside a month, TradingView shows nothing for it (recorded)": so does a period here that began
// ahead of the chart's first week or month. A list of all trading days that begins with the data knows no day before
// them, and there such a period begins with the list.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month - 1; }

// Both are Thursdays in the first one of two weeks, which count from the first Monday of the year. The second one lies
// inside its month.
constexpr Stamp begins[]{on(5, 1), on(5, 15)};
constexpr Stamp first_monday = on(1, 6);

struct Market {
    const char *hours, *zone, *type;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; a night opens ahead of it
    bool friday;        // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 2 : 0), opens); }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", "stock", 300, 570, 960, false},
                           {"1700-1600", "Etc/GMT+5", "futures", 300, -420, 960, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", "futures", -480, -540, 825, true}};

struct Chart {
    const char* timeframe;
    Stamp last;  // with it its last bar is over
    std::array<const char*, 3> asked;
};
constexpr Chart charts[]{{"1W", on(7, 18), {"2W", "M", "2M"}}, {"1M", on(7, 31), {"2M", "3M", "6M"}}};

// Tells the bars of a timeframe apart.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "1W" || timeframe == "2W") return (date - first_monday) / (timeframe == "2W" ? 14 : 7);
    const int months = timeframe == "2M" ? 2 : timeframe == "3M" ? 3 : timeframe == "6M" ? 6 : 1;
    return month_of(date) / months;
}

enum class Stamped { opening, midnight, close };
constexpr const char* stamped_names[]{"their openings", "midnight", "their closes"};

// The open, the close and the time of a requested bar, all zero for none.
struct Look {
    double open = 0, close = 0;
    Stamp time = 0;

    bool operator==(const Look& other) const {
        return open == other.open && close == other.close && time == other.time;
    }
};
std::ostream& operator<<(std::ostream& out, const Look& look) {
    return out << look.open << " to " << look.close << " from " << look.time;
}
Look look_at(const Bar& bar) { return {bar.open, bar.close, bar.timestamp}; }

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Look look;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) look = look_at(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for each timeframe with lookahead, on the even places, and without it: first in its text, then while it runs.
constexpr std::size_t in_text = 6;
struct Script final : source::PineStrategyHost {
    using Looks = std::array<Look, 2 * in_text>;
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, const Chart& chart) : asked_(chart.asked.begin(), chart.asked.end()) {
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
        if (complete || id % 2 == 0) known_[static_cast<std::size_t>(id)] = look_at(bar);
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; id < in_text; ++id) known_[in_text + id] = made(id);
        looks.push_back(known_);
    }

    const std::vector<std::string> asked_;
    Looks known_{};
};

struct Result {
    std::vector<Script::Looks> looks;
    std::string error;
};
Result run(const Market& market, const Chart& chart, Stamp first, bool at_closes, Stamped official, bool told) {
    std::vector<Bar> bars, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    Stamp held = -1;
    double number = 0;
    for (Stamp date = first; date <= chart.last; ++date) {
        if (weekday(date) > 4) continue;
        ++number;
        const Stamp opens = market.opening(date), closes = market.at(date, market.closes);
        const Stamp stamps[]{opens, market.at(date, 0), closes};
        days.push_back({number, number, number, number, 1, stamps[static_cast<int>(official)]});
        list.emplace_back(opens, closes);
        const Stamp bar = bar_of(chart.timeframe, date);
        if (std::exchange(held, bar) != bar) bars.push_back({number, number, number, number, 0, opens});
        bars.back().high = bars.back().close = number;
        bars.back().volume += 1;
        if (at_closes) bars.back().timestamp = closes;
    }
    Script script(market, chart);
    if ((!told || script.set_symbol_calendar(list))
        && script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())))
        script.run(bars.data(), static_cast<int>(bars.size()), chart.timeframe, chart.timeframe);
    std::string error = script.last_error();
    if (error.empty() && script.looks.size() != bars.size()) error = "not every chart bar has run";
    return {script.looks, error};
}

bool as_at_openings(const Market& market, const Chart& chart, Stamp first, Stamped official, bool told) {
    const auto civil = native_calendar::native_civil_date(first);
    const auto name = std::string("[") + market.hours + ", a chart of " + chart.timeframe
        + " at its closes, data from the " + std::to_string(civil.day) + "th of a month on, the exchange's days at "
        + stamped_names[static_cast<int>(official)] + (told ? ", all trading days told] " : ", nothing told] ");
    // A bar that is made of the exchange's days shows the stamp of the first one, also midnight. Days at their closes
    // go with a chart at its closes alone.
    const auto beside = official == Stamped::close ? Stamped::opening : official;
    const auto want = run(market, chart, first, false, beside, told);
    const auto got = run(market, chart, first, true, official, told);
    if (!want.error.empty() || !got.error.empty()) {
        std::cerr << "NOT COMPARED " << name << "at the openings '" << want.error << "', at the closes '" << got.error
                  << "'\n";
        return false;
    }
    bool ok = true;
    // The first date of the week or the month in which the data begin.
    const Stamp chart_begins = first - (std::string(chart.timeframe) == "1W" ? weekday(first) : civil.day - 1);
    for (std::size_t id = 0; id < 2 * in_text; ++id) {
        const std::string timeframe = chart.asked[id % in_text / 2];
        const bool ahead = id % 2 == 0;
        // The first bar of all: with lookahead the whole period that begins with the data, and nothing without it.
        const bool shows = told || bar_of(timeframe, chart_begins - 1) != bar_of(timeframe, first);
        Look right;
        if (ahead && shows) {
            right = {1, 0, want.looks[0][id].time};
            for (Stamp date = first; bar_of(timeframe, date) == bar_of(timeframe, first); ++date)
                right.close += weekday(date) < 5;
        }
        for (std::size_t bar = 0; bar < got.looks.size(); ++bar) {
            if (bar) right = want.looks[bar][id];
            const Look &shown = got.looks[bar][id], &reference = want.looks[bar][id];
            if (shown == right && reference == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << timeframe << '"' << (ahead ? " with lookahead" : "")
                      << (id < in_text ? "" : ", made while it runs") << ", first on chart bar " << bar + 1 << " of "
                      << got.looks.size() << ": expected " << right << ", got " << shown << ", at the openings "
                      << reference << '\n';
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
            for (const Stamp first : begins)
                for (const Stamped official : {Stamped::opening, Stamped::midnight, Stamped::close})
                    for (const bool told : {false, true}) ok &= as_at_openings(market, chart, first, official, told);
    return ok ? 0 : 1;
}

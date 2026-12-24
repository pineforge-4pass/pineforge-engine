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

// Hours such as 1500-0500,0845-1345 have a night apart from the day, and each night counts for the next date that
// trades. Behind a Friday off, Monday opens on Thursday's evening. By the hours alone that is Friday's night. A chart
// of weeks or months whose rows carry only dates, at midnight, doesn't show the day off, and nobody has told the run.
// The exchange's own bars beside it do (strategy_set_native_security_feed): a daily bar is of the date in whose evening
// the next one opens, and no week or month has two bars. "With lookahead off, a chart bar sees the last period that has
// ended by the chart bar's end" (docs/pages/mtf.md). So a chart bar that ends ahead of such a Friday shows neither
// Monday's price nor that of the next week or month, also where a bar has several of them. With lookahead Monday's bar
// still shows its own stamp.
//
// A weekday can also lack its bar, as on the day of a storm, while the next day still opens in its evening. Its week or
// month begins with that date all the same. Then the bar ahead of it has the stamps of a Monday's behind a Friday off,
// and the prices of the chart's own bars tell the two apart: the one that holds it closes with it, and the next one
// doesn't open with it. It stays in its week and its month.
//
// A chart of days has a bar of its own for that Monday, which opens on Thursday's evening. The exchange's bar can carry
// the date alone, and by the hours it opens on Friday's evening then. It is this chart bar's day all the same, for
// "each chart bar reads itself, with lookahead on or off" (docs/pages/mtf.md). So "D" has one bar for each chart bar.
//
// The dates and the prices are made up: each day trades at its number, and the exchange's bars close half a point
// higher, but at the same price beside the days without a bar and beside a chart of days.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char *hours = "1500-0500,0845-1345", *zone = "Etc/GMT-8";  // eight hours ahead of UTC

// The trading days of a year, from its first Monday to its last Friday. Bars of two weeks count from that Monday, and
// weeks, such pairs, months and quarters all end with that Friday. One Friday off would end a pair of weeks, the other
// one September and with it a quarter.
constexpr Stamp first = native_calendar::native_civil_days(2033, 1, 3);
constexpr Stamp last = native_calendar::native_civil_days(2033, 12, 30);
constexpr Stamp off[]{native_calendar::native_civil_days(2033, 8, 26),
                      native_calendar::native_civil_days(2033, 9, 30)};

// The first date of a month and a Monday. No day off, but where a scene has `gaps` they lack their bars.
constexpr Stamp without_bar[]{native_calendar::native_civil_days(2033, 11, 1),
                              native_calendar::native_civil_days(2033, 11, 14)};

constexpr bool scheduled(Stamp date) {
    return ((date - first) % 7 + 7) % 7 < 5 && date != off[0] && date != off[1];
}
constexpr bool trades(Stamp date, bool gaps) {
    return scheduled(date) && !(gaps && (date == without_bar[0] || date == without_bar[1]));
}
constexpr double price_of(Stamp date) { return static_cast<double>(date - first + 1); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes - 480) * 60'000; }

// Each day opens in the evening of the date before that is no day off.
Stamp opening(Stamp date) {
    do --date;
    while (!scheduled(date));
    return at(date, 900);
}

// What a script asks for on which chart, beside which bars of the exchange.
struct Ask {
    const char *chart, *file, *asked;
    bool gaps = false;
};
constexpr Ask asks[]{{"1W", "1D", "D"},  {"1W", "1D", "2W"}, {"1W", "1D", "M"},  {"1W", "1W", "W"},  {"1W", "1M", "M"},
                     {"1M", "1D", "D"},  {"1M", "1W", "W"},  {"1M", "1M", "M"},  {"1W", "2W", "2W"}, {"2W", "2W", "2W"},
                     {"1W", "3M", "3M"}, {"3M", "3M", "3M"}, {"1W", "1D", "D", true}, {"1M", "1D", "D", true}};

// The number of the bar that holds a date.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    const Stamp month = native_calendar::native_civil_date(date).month;
    if (timeframe.back() == 'M') return timeframe == "3M" ? (month - 1) / 3 : month;
    return timeframe.back() == 'D' ? date : (date - first) / (timeframe == "2W" ? 14 : 7);
}

// Whether the bar that holds a trading date has none behind it.
bool ends_with(const std::string& timeframe, Stamp date, bool gaps) {
    Stamp next = date + 1;
    while (!trades(next, gaps)) ++next;
    return bar_of(timeframe, next) != bar_of(timeframe, date);
}

struct Look {
    double close = 0;
    Stamp time = 0;
    std::size_t bars = 0;  // how many requested bars have come, of a request in the script's text
};

// What a compiled script builds for a request that it makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Look shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = {bar.close, bar.timestamp};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<Look, 4>> looks;  // by chart bar: what each request shows

    explicit Script(const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    Look made(bool ahead) {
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
        Look& now = known_[static_cast<std::size_t>(id)];
        if (complete || id == 0) now = {bar.close, bar.timestamp, now.bars + (complete ? 1 : 0)};
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    const std::string asked_;
    std::array<Look, 2> known_{};
};
constexpr const char* requests[]{"in the script's text, lookahead", "in the script's text",
                                 "made while it runs, lookahead", "made while it runs"};

// The bars of a timeframe with their first and last trading dates, each closing `above` the price of its last one. One
// is stamped by its first date that is no day off, also if that one trades nothing.
struct Bars {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> dates;

    Bars(const char* timeframe, Stamp (*stamp_of)(Stamp), double above, bool gaps) {
        Stamp begins = first, before = first;
        for (Stamp date = first; date <= last; ++date) {
            if (!scheduled(date)) continue;
            if (bar_of(timeframe, std::exchange(before, date)) != bar_of(timeframe, date)) begins = date;
            if (!trades(date, gaps)) continue;
            const double price = price_of(date);
            if (dates.empty() || bar_of(timeframe, dates.back().first) != bar_of(timeframe, date)) {
                rows.push_back({price, price, price, price, 1, stamp_of(begins)});
                dates.emplace_back(date, date);
            }
            rows.back().high = rows.back().close = price + above;
            dates.back().second = date;
        }
    }
};

// The exchange's bars are stamped at their openings, or as `filed` says, which goes with a chart of days.
bool check(const Ask& ask, const char* where, Stamp (*stamp_of)(Stamp), const char* filed_at = nullptr,
           Stamp (*filed)(Stamp) = opening) {
    const bool own_days = filed_at != nullptr;
    const double above = ask.gaps || own_days ? 0 : 0.5;
    const Bars chart(ask.chart, stamp_of, 0, ask.gaps), file(ask.file, filed, above, ask.gaps);
    Script script(ask.asked);
    const auto name = std::string("a chart of ") + ask.chart + " at " + where + ", the exchange's bars of " + ask.file
        + (own_days ? std::string(" at ") + filed_at : "") + (ask.gaps ? ", two weekdays without a bar" : "");
    if (script.set_native_security_feed(ask.file, file.rows.data(), static_cast<int>(file.rows.size())))
        script.run(chart.rows.data(), static_cast<int>(chart.rows.size()), ask.chart, ask.chart);
    if (!script.last_error().empty() || script.looks.size() != chart.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.rows.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request) {
        const bool ahead = request % 2 == 0;
        if (ahead && (std::string(ask.asked) != "D" || ask.gaps)) continue;
        for (std::size_t bar = 0; bar < script.looks.size(); ++bar) {
            // With lookahead the day with which the chart bar opens, else the last bar that is over with it.
            Stamp date = ahead ? chart.dates[bar].first : chart.dates[bar].second;
            while (!ahead && date >= first && !(trades(date, ask.gaps) && ends_with(ask.asked, date, ask.gaps))) --date;
            const double want = date < first ? 0 : price_of(date) + above;
            const auto& got = script.looks[bar][request];
            const bool one_each = !own_days || request > 1 || got.bars == bar + 1;
            if (got.close == want && (!ahead || got.time == opening(date)) && one_each) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << ask.asked << "\" " << requests[request] << ", first on bar "
                      << bar + 1 << " of " << script.looks.size() << ": expected " << want;
            if (ahead) std::cerr << " at " << opening(date);
            std::cerr << ", got " << got.close;
            if (ahead) std::cerr << " at " << got.time;
            if (!one_each) std::cerr << " as requested bar " << got.bars;
            std::cerr << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Ask& ask : asks) {
        ok &= check(ask, "midnight of the exchange", [](Stamp date) { return at(date, 0); });
        ok &= check(ask, "midnight in UTC", [](Stamp date) { return date * 86'400'000; });
        if (ask.gaps) ok &= check(ask, "its openings", opening);
    }
    constexpr Ask days{"1D", "1D", "D"};
    ok &= check(days, "its openings", opening, "midnight of the exchange", [](Stamp date) { return at(date, 0); });
    ok &= check(days, "its openings", opening, "midnight in UTC", [](Stamp date) { return date * 86'400'000; });
    return ok ? 0 : 1;
}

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

// "Where the list opens a day before its usual hours do, in the pause behind the last close, that day opens there, also
// behind a day off" (docs/pages/timeframes.md). The day in front of it can have begun early as well, with trading on a
// day off that counts for it. In that pause the usual hours still name this day, and the next one was given its
// opening. So the exchange's bar of the next day took the place of the one before, and on the last chart bar of a day
// a request for "D" without lookahead showed the prices of a day that had not begun.
//
// So it was where the day in front has hours of its own, as a short day has: the next one was counted for that day.
//
// On a chart of four hours the last bar of the day in front goes on to the usual opening, and so it holds the first row
// of the early day. With lookahead a request shows the period in which the chart bar opens, and that is the day in
// front. The hours that a short day has of its own put that row into another cell. So a request that the script makes
// while it runs began a chart bar with it, and showed the prices of the whole day to come.
//
// Tuesday, 29 April 2031, is told as off, and its first rows count for Wednesday, or Wednesday closes early by an
// entry of its own, or both, or the list alone says that it does. Thursday opens early, and with it the month of May.
// The k-th row trades at k. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr double exchange_volume = 1000;  // no bar of the run's rows has as much
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp off = on(4, 29), behind_it = off + 1, early = off + 2;

// The usual hours of a date, in minutes from the midnight before it, how much earlier the first of May opens, when the
// trading on the day off stops, and the short hours with their close.
struct Market {
    const char* hours;
    int opens, night_ends, day_opens, closes;
    int ahead, stops;
    const char* short_hours;
    int closes_early;
};
constexpr Market markets[]{{"1800-1700:23456", 1080, 2460, 2460, 2460, 60, 2160, "1800-1500", 2340},
                           {"1900-0745,0830-1320:23456", 1140, 1905, 1950, 2240, 180, 1905, "1900-0745,0830-1130",
                            2130}};

// What the day in front of the early one has: a beginning on a day off, hours of its own, or both. Or the list alone
// closes it early.
enum class Before { day_off, short_day, both, short_by_list };

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
// Those that are known before the run come first.
const std::vector<Ask> asks{{"D", false, false}, {"D", true, false}, {"M", false, false}, {"M", true, false},
                            {"D", false, true}, {"D", true, true}, {"M", false, true}, {"M", true, true}};

// The numbers of the first and the last row of a bar, and a star for the exchange's prices.
std::string written(std::size_t first, std::size_t last, bool exchange) {
    return std::to_string(first) + '-' + std::to_string(last) + (exchange ? "*" : "");
}
std::string written(const Bar& bar) {
    return written(static_cast<std::size_t>(bar.open), static_cast<std::size_t>(bar.close),
                   bar.volume >= exchange_volume);
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string value = "nothing";

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) value = written(bar); },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps each chart bar, and what every request shows on it.
struct Script final : source::PineStrategyHost {
    struct Read {
        Bar bar;
        std::vector<std::string> shown;
    };
    std::vector<std::string> shown = std::vector<std::string>(asks.size(), "nothing");
    std::vector<Read> reads;

    explicit Script(const char* hours) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = written(bar);
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.push_back({bar, shown});
    }
};

// The numbers of the first and the last row of a day or a month.
struct Period {
    std::size_t first, last;
    int month;
};

bool check(const Market& market, Before before, bool exchange, const std::string& chart) {
    const bool is_off = before == Before::day_off || before == Before::both, is_short = before != Before::day_off;
    const bool has_entry = is_short && before != Before::short_by_list;
    std::vector<Bar> rows, file;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Period> days, months;
    Stamp opened = 0;       // the trading on the day off,
    std::size_t begun = 0;  // and its first row
    for (Stamp date = on(1, 1); date < on(7, 1); ++date) {
        if ((date + 3) % 7 > 4) continue;
        const Stamp midnight = (date - 1) * 1440;
        const int opens = market.opens - (date == early ? market.ahead : 0);
        const int closes = is_off && date == off ? market.stops
            : is_short && date == behind_it ? market.closes_early : market.closes;
        auto opening = (midnight + opens) * minute;
        auto first = rows.size() + 1;
        for (int at = opens; date >= on(4, 1) && date < on(6, 10) && at < closes; at += 60) {
            if (at >= market.night_ends) at = std::max(at, market.day_opens);
            const auto number = static_cast<double>(rows.size() + 1);
            rows.push_back({number, number, number, number, 1, (midnight + at) * minute});
        }
        if (is_off && date == off) {
            opened = opening;
            begun = first;
            continue;
        }
        if (is_off && date == behind_it) {
            opening = opened;
            first = begun;
        }
        list.emplace_back(opening, (midnight + closes) * minute);
        const auto last = rows.size();
        if (last < first) continue;  // without rows
        file.push_back({static_cast<double>(first), static_cast<double>(last), static_cast<double>(first),
                        static_cast<double>(last), exchange_volume, opening});
        const int month = native_calendar::native_civil_date(date).month;
        days.push_back({first, last, month});
        if (months.empty() || months.back().month != month) months.push_back(days.back());
        months.back().last = last;
    }

    Script script(market.hours);
    const bool ready = (!is_off || script.add_session_holiday(20310429))
        && (!has_entry || script.add_session_correction(20310430, market.short_hours))
        && script.set_symbol_calendar(list)
        && (!exchange || script.set_native_security_feed("D", file.data(), static_cast<int>(file.size())));
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    const auto name = std::string(market.hours) + (is_off ? ", behind a day off" : "")
        + (is_short ? ", behind a short day" : "") + (is_short && !has_entry ? " by the list alone" : "") + ", chart "
        + chart
        + (exchange ? ", with the exchange's own days" : "");
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.reads.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; chart == "D" && i < days.size(); ++i) {
        const auto want = written(days[i].first, days[i].last, false);
        const auto got = i < script.reads.size() ? written(script.reads[i].bar) : "none";
        if (got == want) continue;
        std::cerr << "FAIL [" << name << "], chart bar " << i << ": expected the rows " << want << ", got " << got
                  << '\n';
        ok = false;
        break;
    }
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        const auto& periods = *ask.timeframe == 'D' ? days : months;
        for (const auto& [bar, shown] : script.reads) {
            // With lookahead the period that holds the chart bar's first row, else the last one that is over.
            const auto row = static_cast<std::size_t>(ask.ahead ? bar.open : bar.close + 1);
            const auto its = std::find_if(periods.begin(), periods.end(),
                                          [&](const Period& period) { return row <= period.last; });
            // The last month goes on behind the rows.
            if (periods.end() - its < (ask.ahead ? 2 : 1)) break;
            const std::string want = ask.ahead ? written(its->first, its->last, exchange)
                : its == periods.begin() ? "nothing" : written(its[-1].first, its[-1].last, exchange);
            if (shown[request] == want) continue;
            std::cerr << "FAIL [" << name << "] " << ask.timeframe << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", on the chart bar with the rows "
                      << written(bar) << ": expected the rows " << want << ", got " << shown[request] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Before before : {Before::day_off, Before::short_day, Before::both, Before::short_by_list})
            for (const bool exchange : {false, true})
                for (const char* chart : {"60", "240", "D"}) ok &= check(market, before, exchange, chart);
    return ok ? 0 : 1;
}

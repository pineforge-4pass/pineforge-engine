#include <pineforge/pineforge.h>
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

// A request can name the currency of its prices. "A week or a month on a shorter chart takes that rate for its open,
// high and low, and for its close the one that stood when its last day opened" (docs/pages/configuration.md), where
// that rate is the one that stood when the requested bar opened. All prices of every other bar take that one: a day,
// a bar of the chart's own timeframe and one that is shorter. Here each date of the calendar has a rate of its own,
// also one without trading, and the k-th row trades at k, a quarter of a point up and down. So the close itself tells
// on which day it lies, for a bar that is over, for one with lookahead and for one that still goes on. One market is
// always open. The other one has a Friday without a row, and nobody tells the run of it. The dates, the hours, the
// prices and the rates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// Date 0 is Monday, 3 February 2031. The rates begin ahead of it, for a first month that opens before its first row.
constexpr int first_rate = -40, last_date = 100, quiet_friday = 11;
constexpr Stamp day_0 = native_calendar::native_civil_days(2031, 2, 3);

struct Market {
    const char* hours;
    int opens, closes;  // in minutes of the date
    bool weekends;
};
constexpr Market markets[]{{"24x7", 0, 1440, true}, {"0900-1500:23456", 540, 900, false}};

struct Case {
    const Market& market;
    int width;  // of a row, in minutes; 0: a row is a day
    const char* chart;
};

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
constexpr Ask asks[]{{"1D", false, false}, {"1D", true, false}, {"1W", false, false}, {"1W", true, false},
                     {"2W", false, false}, {"2W", true, false}, {"1M", false, false}, {"1M", true, false},
                     {"1D", false, true},  {"1D", true, true},  {"1W", false, true},  {"1W", true, true},
                     {"2W", false, true},  {"2W", true, true},  {"1M", false, true},  {"1M", true, true}};
constexpr std::size_t known = 8, all = 16;

constexpr Stamp opening(const Market& market, int date) { return ((day_0 + date) * 1440 + market.opens) * minute; }
// The rate of a date counts from the time at which its trading opens, or would.
constexpr double rate(int date) { return 1 + (date - first_rate) / 256.0; }
int rated_date(const Market& market, Stamp at) {
    return static_cast<int>((at / minute - market.opens) / 1440 - day_0);
}
// How many days a timeframe has at most, for the question which of two is the longer one.
int length(const std::string& timeframe) {
    const int unit = timeframe.back() == 'M' ? 31 : timeframe.back() == 'W' ? 7 : 1;
    return timeframe.back() >= 'A' ? unit * (timeframe.front() - '0') : 0;
}

struct Script;
// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    Script& script;
    std::size_t place;
    source::PineRuntimeSecurityCursor cursor;

    Made(Script& owner, std::size_t at, source::PineRuntimeSecurityCursor made)
        : script(owner), place(at), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override;
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const Case& run_case;
    std::vector<int> dates;                  // of each row
    std::vector<int> compared = std::vector<int>(all);
    std::string wrong;

    explicit Script(const Case& its) : run_case(its) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(its.market.hours);
    }
    bool asked(std::size_t place) const { return length(run_case.chart) <= 1 || length(asks[place].timeframe) > 1; }

    // The prices of the running request's bar in the other currency.
    void compare(std::size_t place, const Bar& raw) {
        const Ask& ask = asks[place];
        const Bar got = request_bar_in_currency(raw, "EUR", "USD");
        // The date whose rate stood when the bar opened, and that of the row that closes it.
        const int opened = rated_date(run_case.market, raw.timestamp);
        const auto row = static_cast<std::size_t>(raw.close);
        if (opened < first_rate || row < 1 || row > dates.size()) {
            wrong += std::string("\n  ") + ask.timeframe + ": a bar without a rate or a row";
            return;
        }
        const bool by_days = length(ask.timeframe) >= 7 && length(ask.timeframe) > length(run_case.chart);
        const int closed = by_days ? dates[row - 1] : opened;
        ++compared[place];
        if (got.open == raw.open * rate(opened) && got.high == raw.high * rate(opened)
            && got.low == raw.low * rate(opened) && got.close == raw.close * rate(closed)) return;
        if (std::count(wrong.begin(), wrong.end(), '\n') > 12) return;
        wrong += std::string("\n  ") + ask.timeframe + (ask.ahead ? " with lookahead" : "")
            + (ask.made ? ", made while it runs" : "") + ", the bar of date " + std::to_string(opened)
            + " that closes on date " + std::to_string(dates[row - 1]) + ": expected the close "
            + std::to_string(raw.close * rate(closed)) + ", got " + std::to_string(got.close) + ", the open "
            + std::to_string(got.open) + " for " + std::to_string(raw.open * rate(opened));
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t place = 0; place < known; ++place)
            if (asked(place))
                register_security_eval(static_cast<int>(place), asks[place].timeframe, input_tf_, asks[place].ahead,
                                       false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { compare(static_cast<std::size_t>(id), bar); }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t place = known; place < all; ++place) {
            if (!asked(place)) continue;
            const Ask& ask = asks[place];
            const auto handle = service.get_or_create({100 + place, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(*this, place,
                                              make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
        }
    }
};

void Made::consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) {
    cursor.feed(event, [&](const Bar& bar, bool) {
        const source::PineRuntimeSecurityScope scope(script, cursor);
        script.compare(place, bar);
    }, [] {});
}

bool check(const Case& its) {
    const Market& market = its.market;
    Script script(its);
    std::vector<Bar> rows;
    std::vector<Stamp> times;
    std::vector<double> rates;
    for (int date = first_rate; date <= last_date; ++date) {
        const Stamp opens = opening(market, date);
        times.push_back(opens);
        rates.push_back(rate(date));
        if (date < 0 || (!market.weekends && (date % 7 > 4 || date == quiet_friday))) continue;
        const int width = its.width ? its.width : market.closes - market.opens;
        for (int at = 0; at < market.closes - market.opens; at += width) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price + 0.25, price - 0.25, price, 1, opens + at * minute});
            script.dates.push_back(date);
        }
    }
    const std::string input = its.width ? std::to_string(its.width) : "1D";
    const auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&script));
    const bool ready = strategy_set_syminfo_string(handle, "currency", "USD") == 0
        && strategy_set_currency_rate_series(handle, "USD", "EUR", times.data(), rates.data(),
                                             static_cast<std::int64_t>(times.size())) == 0;
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), input, its.chart);
    const std::string name = std::string("[") + market.hours + ", a chart of " + its.chart + " from " + input + "] ";
    if (!ready || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << "'" << script.last_error() << "'\n";
        return false;
    }
    // February can open ahead of the data and shows nothing then, so two months are left that are over.
    for (std::size_t place = 0; place < all; ++place)
        if (script.asked(place) && script.compared[place] < 2)
            script.wrong += std::string("\n  ") + asks[place].timeframe + ": only "
                + std::to_string(script.compared[place]) + " bars compared";
    if (script.wrong.empty()) return true;
    std::cerr << "FAIL " << name << script.wrong << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        ok &= check({market, 0, "1D"});
        ok &= check({market, 60, "1D"});
        ok &= check({market, 60, "240"});
        ok &= check({market, 0, "1W"});
        ok &= check({market, 0, "1M"});
    }
    return ok ? 0 : 1;
}

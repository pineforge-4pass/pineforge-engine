#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// On a chart of several days a request of the same length reads the chart's own bar. Both hold the same days, with
// lookahead and without it, whether the request is known before the run or the script makes it while it runs. So it
// never shows a day that the chart hasn't reached. The daily bars of the file are stamped where their day ends, as a
// share's at 16:00, and the market can have a day off, a day that closes early or a Saturday, whether or not the run
// is told of it.
//
// TradingView has no such stamps. The dates are made up, and each day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int day_minutes = 1440, early = 780;  // the short day ends at 13:00

struct Market {
    const char* hours;
    const char* type;
    int opens, closes;  // in minutes of the date, below zero on the evening before
};
constexpr Market markets[]{
    {"0930-1600", "stock", 570, 960},      {"0930-1600", "forex", 570, 960},
    {"0930-1600:23456", "stock", 570, 960}, {"0930-1600:23456", "forex", 570, 960},
    {"1700-1600", "futures", -420, 960},   {"1700-1600", "forex", -420, 960},
    {"1700-1600:23456", "futures", -420, 960}, {"1700-1600:23456", "forex", -420, 960},
    {"1800-1700", "futures", -360, 1020},  {"1800-1700", "forex", -360, 1020},
    {"1800-1700:23456", "futures", -360, 1020}, {"1800-1700:23456", "forex", -360, 1020},
    {"24x7", "crypto", 0, day_minutes},
};

enum class Event { none, day_off, short_day, saturday };
enum class Told { nothing, by_entry, by_list };
constexpr const char* event_names[]{"no other day", "a day off", "a short day", "a Saturday"};
constexpr const char* told_names[]{"nothing told", "told by an entry", "told by the list of all days"};

// Day 1 is Monday, 8 January 2029.
constexpr int short_day = 17, day_off = 18, saturday = 20, last_day = 33;
constexpr Stamp midnight(int day) {
    return (native_calendar::native_civil_days(2029, 1, 7) + day) * day_minutes * minute;
}
std::int32_t date_of(int day) {
    const auto civil = native_calendar::native_civil_date(midnight(day) / (day_minutes * minute));
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// The first and the last day of a bar, and how many it holds.
struct Held {
    int from = 0, to = 0, count = 0;

    bool operator==(const Held& other) const { return from == other.from && to == other.to && count == other.count; }
};
Held held(const Bar& bar) {
    return {static_cast<int>(bar.open), static_cast<int>(bar.close), static_cast<int>(bar.volume)};
}
std::string text(const Held& bar) {
    return std::to_string(bar.from) + '-' + std::to_string(bar.to) + '(' + std::to_string(bar.count) + ')';
}

struct Ask {
    bool ahead, made;  // with lookahead; by the script while it runs, else it is known before
};
constexpr Ask asks[]{{false, false}, {true, false}, {false, true}, {true, true}};  // those known before come first
constexpr std::size_t requests = std::size(asks);

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Held shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) shown = held(bar); },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Held> bars;                // of the chart
    std::vector<std::vector<Held>> reads;  // beside each of them what the requests show

    Script(std::string length, const Market& market) : length_(std::move(length)) {
        set_syminfo_type(market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), length_, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown_[at] = held(bar);
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < requests; ++i) {
            if (!asks[i].made) continue;
            const auto handle = service.get_or_create({100 + i, length_, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(length_, asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown_[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        bars.push_back(held(bar));
        reads.push_back(shown_);
    }

private:
    std::string length_;
    std::vector<Held> shown_ = std::vector<Held>(requests);
};

bool check(const Market& market, const std::string& length, Event event, Told told, int begins) {
    const bool round_the_clock = market.closes - market.opens == day_minutes;
    const auto trades = [&](int day) {
        return event == Event::day_off && day == day_off ? false
            : round_the_clock || (day - 1) % 7 < 5 || (event == Event::saturday && day == saturday);
    };
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (int day = 1; day <= last_day; ++day) {
        if (!trades(day)) continue;
        const bool cut = event == Event::short_day && day == short_day;
        const Stamp ends = midnight(day) + (cut ? early : market.closes) * minute;
        list.emplace_back(midnight(day) + market.opens * minute, ends);
        const double price = day;
        if (day >= begins) rows.push_back({price, price, price, price, 1, ends});
    }

    Script script(length, market);
    const std::string hours = market.hours, usual = hours.substr(0, hours.find(':'));
    const std::string cut_short = (round_the_clock ? "0000" : usual.substr(0, 4)) + "-1300";
    bool ready = true;
    if (told == Told::by_list) ready = script.set_symbol_calendar(list);
    else if (told == Told::by_entry && event == Event::day_off) ready = script.add_session_holiday(date_of(day_off));
    else if (told == Told::by_entry && event == Event::saturday)
        ready = script.add_session_correction(date_of(saturday), usual.c_str());
    else if (told == Told::by_entry && event == Event::short_day)
        ready = script.add_session_correction(date_of(short_day), cut_short.c_str());
    script.run(rows.data(), static_cast<int>(rows.size()), "1D", length);

    const std::string name = length + " on " + hours + ", " + market.type + ", "
        + event_names[static_cast<int>(event)] + ", " + told_names[static_cast<int>(told)] + ", from day "
        + std::to_string(begins);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.bars.size() < 4) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.bars.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i) {
        std::string wrong;
        // The data can end inside the last bar.
        for (std::size_t bar = 0; bar + 1 < script.bars.size(); ++bar) {
            const auto &chart = script.bars[bar], &shown = script.reads[bar][i];
            if (shown == chart) continue;
            wrong += "; " + text(chart) + " the request has " + text(shown)
                + (shown.to > chart.to ? ", a day from later" : "");
        }
        if (wrong.empty()) continue;
        std::cerr << "FAIL [" << name << "] the request" << (asks[i].ahead ? " with lookahead" : "")
                  << (asks[i].made ? ", made while it runs" : "") << ", expected the chart's own bars; beside"
                  << wrong.substr(1) << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const char* length : {"2D", "3D"})
            for (const auto event : {Event::none, Event::day_off, Event::short_day, Event::saturday})
                for (const auto told : {Told::nothing, Told::by_entry, Told::by_list}) {
                    if (event == Event::none && told == Told::by_entry) continue;
                    // Round the clock every Saturday trades.
                    if (event == Event::saturday && std::string(market.hours) == "24x7") continue;
                    for (const int begins : {1, 2, 3}) ok &= check(market, length, event, told, begins);
                }
    return ok ? 0 : 1;
}

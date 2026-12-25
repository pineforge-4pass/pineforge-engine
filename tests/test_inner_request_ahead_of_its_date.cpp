#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Data can have bars ahead of the hours. "On a `regular` chart within the day such a bar is in no requested day,
// week or month", so with lookahead it shows the one before, and the next one shows from its first bar inside the
// hours on. "A request inside the expression of another one runs as on a chart of the outer timeframe"
// (docs/pages/mtf.md), so it shows the same there. By the clock some dates begin ahead of their trading: one with
// hours of its own, and a day off whose trading counts for the next date. Behind a quiet Monday off the new week
// holds Tuesday's early bars, too. None of these shows a price of a day or a week that hasn't opened yet. The dates
// and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Dates of April 2030, whose 1st is a Monday, and times in minutes from midnight UTC. The usual hours are 0930-1600,
// and the first bar of each date is the one of 8:00.
constexpr int first = 1, last = 19, tuesday = 9, monday = tuesday - 1, wednesday = tuesday + 1;
constexpr int early = 480, opens = 570, closes = 960, step = 30;
constexpr bool weekday(int date) { return (date - 1) % 7 < 5; }
constexpr Stamp at(int date, int time) {
    return ((native_calendar::native_civil_days(2030, 4, 1) + date - 1) * 1440 + time) * 60'000;
}

struct Case {
    const char* name;
    int own;            // a date with hours of its own, or 0
    const char* hours;  // these hours
    int opens, closes;  // and when they begin and end
    int off;            // a day off, or 0
    int bars_until;     // until when it has bars all the same, or 0
};
const std::vector<Case> cases{
    {"a Wednesday that opens at 11:00", wednesday, "1100-1600", 660, closes, 0, 0},
    {"a Monday that closes at 13:00", monday, "0930-1300", opens, 780, 0, 0},
    {"a Monday off that trades until 13:00", 0, "", 0, 0, monday, 780},
    {"a Monday off with early bars alone", 0, "", 0, 0, monday, opens},
    {"a quiet Monday off", 0, "", 0, 0, monday, 0},
};

// Each bar trades at the number of its date, so the close of a requested bar is its last date.
std::vector<Bar> bars_of(const Case& c) {
    std::vector<Bar> bars;
    for (int date = first; date <= last; ++date) {
        if (!weekday(date)) continue;
        const int until = date == c.off ? c.bars_until : date == c.own ? c.closes : closes;
        for (int time = early; time < until; time += step) {
            const double price = date;
            bars.push_back({price, price, price, price, 1, at(date, time)});
        }
    }
    return bars;
}

constexpr const char* timeframes[]{"D", "W"};
struct Period {
    Stamp opens;  // with its first bar inside the hours
    int last;     // date
};
std::vector<Period> periods_of(const Case& c, bool weeks) {
    std::vector<Period> all;
    std::optional<Stamp> on_day_off;
    for (int date = first; date <= last; ++date) {
        if (!weekday(date)) continue;
        if (date == c.off) {
            if (c.bars_until > opens) on_day_off = at(date, opens);
            continue;
        }
        if (weeks && !all.empty() && (all.back().last - 1) / 7 == (date - 1) / 7) {
            all.back().last = date;
            continue;
        }
        all.push_back({on_day_off.value_or(at(date, date == c.own ? c.opens : opens)), date});
        on_day_off.reset();
    }
    return all;
}

// What generated code builds for a request that the script makes while it runs.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { shown = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    using Reads = std::array<double, 4>;  // the day and the week, then both inside a request for the chart's own bars
    const std::string chart;
    std::vector<std::pair<Stamp, Reads>> reads;  // by chart bar

    explicit Script(const std::string& timeframe) : chart(timeframe) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
        runtime_contexts().enable_history();
    }

private:
    Reads now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframes[0], input_tf_, true, false);
        register_security_eval(1, timeframes[1], input_tf_, true, false);
        register_security_eval(2, chart, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id < 2) {
            now_[static_cast<std::size_t>(id)] = bar.close;
            return;
        }
        if (!complete) return;
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < 2; ++i) {
            const auto handle = service.get_or_create({100 + i, timeframes[i], service.active_context()}, [&] {
                return std::make_unique<Inner>(make_runtime_security_cursor(timeframes[i], true, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[2 + i] = dynamic_cast<Inner&>(service.published(handle)).shown;
        }
    }
    void on_source_bar(const Bar& bar) override { reads.emplace_back(bar.timestamp, now_); }
};

std::string text(Stamp stamp) {
    const auto time = stamp / 60'000 % 1440;
    const auto date = native_calendar::native_civil_date(stamp / 60'000 / 1440).day;
    return std::to_string(date) + " April " + std::to_string(time / 60) + (time % 60 < 10 ? ":0" : ":")
        + std::to_string(time % 60);
}

bool check(const Case& c, const std::string& chart) {
    const auto bars = bars_of(c);
    const std::string name = std::string(c.name) + ", chart of " + chart + " minutes";
    Script script(chart);
    const bool told = (!c.own || script.add_session_correction(20300400 + c.own, c.hours))
        && (!c.off || script.add_session_holiday(20300400 + c.off));
    if (told) script.run(bars.data(), static_cast<int>(bars.size()), std::to_string(step), chart);
    if (!told || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars without an error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < 4; ++request) {
        const auto periods = periods_of(c, request % 2 == 1);
        for (const auto& [time, shown] : script.reads) {
            int expected = 0;
            for (const Period& period : periods)
                if (period.opens <= time) expected = period.last;
            if (shown[request] == expected) continue;
            std::cerr << "FAIL [" << name << "] \"" << timeframes[request % 2] << '"'
                      << (request < 2 ? "" : " inside another request") << ", chart bar of " << text(time)
                      << ": expected the one that ends on " << expected << " April, got " << shown[request] << '\n';
            ok = false;
            break;  // the first one says it
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Case& c : cases)
        for (const char* const chart : {"30", "60"}) ok &= check(c, chart);
    return ok ? 0 : 1;
}

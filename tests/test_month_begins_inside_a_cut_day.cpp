#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The chart has days that are cut at 0:00 UTC, of a market whose sessions open at 17:00 or 18:00 in New York. The
// exchange's own months are whole sessions. A month that begins in the middle of a week opens inside one of these days,
// some hours ahead of that midnight. One behind a weekend opens with the short day of the Sunday, at its price.
//
// Seven months are on file, four of the second kind and three of the first. So most of them open with the day that
// holds their stamp, and the run took that day for the first one of the other three, too. Then the month in front of
// each was over a chart bar early, and a request without lookahead showed a close that came a day later. "Each week or
// month comes with the day in which it ends" (docs/pages/mtf.md): the day inside which the next month opens.
//
// The weeks on file come with the day in which they end, too.
//
// A file can also stamp each month at the close of its first day. On a chart of whole days such a month begins with
// that day, also where the exchange has an opening of its own, so that the month doesn't open at the price of the day.
//
// The dates and the prices are made up. No two hours have the same price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour_ms = 3'600'000, day_ms = 24 * hour_ms;
constexpr Stamp date_of(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp first_date = date_of(2029, 7, 2), last_date = date_of(2030, 1, 18);  // a Monday and a Friday
constexpr int weekday(Stamp date) { return static_cast<int>((date - first_date) % 7); }  // Monday is 0
// New York is four hours behind UTC up to Sunday, 4 November, and five from then on.
constexpr Stamp in_new_york(Stamp date, int hour) {
    return date * day_ms + (hour + (date < date_of(2029, 11, 4) ? 4 : 5)) * hour_ms;
}

struct Scene {
    const char* hours;
    int opens;      // the hour in New York, on the evening before
    bool cut_days;  // the chart's days are cut at 0:00 UTC, else they are whole and the months are stamped at a close
};

struct Hour {
    Stamp opens, date;  // the date for which it trades
    double price;
};

std::vector<Hour> trade(const Scene& scene) {
    std::vector<Hour> hours;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        for (Stamp time = in_new_york(date - 1, scene.opens); time < in_new_york(date, 17); time += hour_ms) {
            const auto k = static_cast<int>(hours.size());
            hours.push_back({time, date, 1000 + std::abs(k % 700 - 350) + k / 1e5});
        }
    }
    return hours;
}

// Hours that are joined into bars, and by hour the bar that holds it. Each bar is stamped with its first hour.
struct Joined {
    std::vector<Bar> bars;
    std::vector<std::size_t> holds;
};
template<class PeriodOf>
Joined join(const std::vector<Hour>& hours, const PeriodOf& period_of) {
    Joined made;
    std::optional<Stamp> last;
    for (const Hour& hour : hours) {
        const auto price = hour.price;
        const Stamp period = period_of(hour);
        if (last != period) made.bars.push_back({price, price, price, price, 0, hour.opens});
        last = period;
        Bar& bar = made.bars.back();
        bar.high = std::max(bar.high, price);
        bar.low = std::min(bar.low, price);
        bar.close = price;
        bar.volume += 1;
        made.holds.push_back(made.bars.size() - 1);
    }
    return made;
}

Stamp month_of(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month - 1;
}

constexpr std::array<const char*, 2> timeframes{"M", "W"};
constexpr std::size_t asked = timeframes.size();

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 2 * asked>> shown;  // by chart bar the closes that it reads, known and made

    explicit Script(const Scene& scene) {
        set_syminfo_type("forex");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(scene.hours);
        runtime_contexts().enable_history();
        now_.fill(std::nan(""));
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double shown = std::nan("");
        explicit Made(source::PineRuntimeSecurityCursor given) : cursor(std::move(given)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete) shown = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asked; ++i) {
            const std::string timeframe = timeframes[i];
            const auto handle = service.get_or_create({i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[asked + i] = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        shown.push_back(now_);
    }

    std::array<double, 2 * asked> now_{};
};

bool check(const Scene& scene) {
    const auto hours = trade(scene);
    auto chart = join(hours, [&](const Hour& hour) { return scene.cut_days ? hour.opens / day_ms : hour.date; });
    if (scene.cut_days)
        for (Bar& bar : chart.bars) bar.timestamp -= bar.timestamp % day_ms;
    const std::array<Joined, asked> right{
        join(hours, [](const Hour& hour) { return month_of(hour.date); }),
        join(hours, [](const Hour& hour) { return hour.date - weekday(hour.date); })};
    auto months = right[0].bars;
    if (!scene.cut_days) {
        for (std::size_t i = 0; i < months.size(); ++i) {
            // The first day ends a pause ahead of the next opening. Two of the months have an opening of their own.
            months[i].timestamp += (24 - (scene.opens - 17)) * hour_ms;
            if (i == 2 || i == 5) months[i].open += 0.01;
        }
    }
    const std::string name = std::string(scene.hours)
        + (scene.cut_days ? ", days cut at 0:00 UTC" : ", whole days, months stamped at the close of their first day");
    Script script(scene);
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    if (script.set_native_security_feed("M", months.data(), count(months))
        && script.set_native_security_feed("W", right[1].bars.data(), count(right[1].bars)))
        script.run(chart.bars.data(), count(chart.bars), "1D", "1D");
    if (!script.last_error().empty() || script.shown.size() != chart.bars.size()) {
        std::cerr << "NOT PLAYED [" << name << "]: " << script.shown.size() << " chart bars of " << chart.bars.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < 2 * asked; ++way) {
        const auto& bars = right[way % asked];
        for (std::size_t first = 0, last = 0; first < hours.size(); first = last + 1) {
            const auto day = chart.holds[first];
            for (last = first; last + 1 < hours.size() && chart.holds[last + 1] == day;) ++last;
            if (last + 1 == hours.size()) break;  // nothing tells whether the bar goes on with which the data end
            // So many bars are over with this chart bar: those in front of its last hour, and its own if that ends.
            const auto over = bars.holds[last] + (bars.holds[last] != bars.holds[last + 1]);
            const auto got = script.shown[day][way];
            if (!over ? std::isnan(got) : got == bars.bars[over - 1].close) continue;
            std::cerr << "FAIL [" << name << "] \"" << timeframes[way % asked] << '"'
                      << (way < asked ? "" : ", made while it runs,") << " on chart bar " << day + 1 << ": expected "
                      << (over ? std::to_string(bars.bars[over - 1].close) : "none") << ", got " << got << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool cut_days : {true, false})
        for (const Scene& scene : {Scene{"1700-1700", 17, cut_days}, Scene{"1800-1700", 18, cut_days}})
            ok &= check(scene);
    return ok ? 0 : 1;
}

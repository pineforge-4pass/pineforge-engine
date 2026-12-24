#include <pineforge/pineforge.h>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart can be run from a few daily bars, each stamped where its day ends, as at 17:00 beside 1800-1700. The next day
// opens on the same evening, so such a stamp can stand for that one as well. In a longer file a Friday's or a Sunday's
// tells the two apart. From Monday to Thursday nothing does, and there "each day ends at its stamp for the values of
// another symbol" (docs/pages/mtf.md). So a chart bar shows none that comes behind it, with lookahead it shows the bar
// that opens with its first day, and an array has the bars from there up to the stamp. The run warns. It is the same on
// a chart of two days that the run joins from them, for a request that the script makes while it runs, and for one
// inside a request of the chart's own day. A day that the run is told to end early, by hours of its own or by the list
// of all trading days, ends at its stamp, too, also where it is the only one.
//
// The other symbol trades in the usual hours of the chart's, in bars of an hour and of a day, and goes on behind the
// file. The dates are made up. A daily bar has its number for a price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// A time on a day of January 2029, which begins on a Monday. The exchange's clock is five hours behind UTC all year.
constexpr Stamp at(int day, int hours) {
    return (native_calendar::native_civil_days(2029, 1, day) * 24 + hours + 5) * hour;
}
constexpr int last_day = 26;
constexpr bool trades(int day) { return (day - 1) % 7 < 5; }

struct Market {
    const char *hours, *short_hours;
    int opens, closes, closes_early;  // in hours from midnight of the date
};
constexpr Market gold{"1800-1700", "1800-1300", -6, 17, 13}, named{"1800-1700:23456", "1800-1300", -6, 17, 13},
    grain{"1700-1600", "1700-1300", -7, 16, 13}, share{"0900-1600", "0900-1300", 9, 16, 13};

enum class Told { nothing, own_hours, all_days };
struct Scene {
    const Market& market;
    const char* chart;
    int first, count;  // the days on file
    Told told;
    int early = 0;  // the day that ends early

    int close_of(int day) const { return day == early ? market.closes_early : market.closes; }
    std::string name() const {
        return std::string("[") + market.hours + ", chart " + chart + ", " + std::to_string(count) + " from day "
            + std::to_string(first) + (told == Told::all_days ? ", all days listed" : "")
            + (early ? ", day " + std::to_string(early) + " ends early] " : "] ");
    }
};

// The opening of the bar of the other symbol that each request shows.
enum Ask { Hour, Day, HourAhead, DayAhead, FirstElement, LastElement, Made, InsideOwnDay, asks };
constexpr const char* ask_names[asks]{"the last hour", "the last day", "the hour with lookahead",
                                      "the day with lookahead", "the first element", "the last element",
                                      "the last hour, made while the script runs",
                                      "the last hour inside the chart's own day"};
using Shown = std::array<Stamp, asks>;

struct Script final : source::PineStrategyHost {
    struct Look {
        int first, last;  // the numbers of its days on file
        Shown shown;
    };
    std::vector<Look> looks;

    struct Request final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        const bool around;  // the chart's own day around the other symbol's hours
        Stamp shown = 0;

        Request(Script& host, source::PineRuntimeSecurityCursor made, bool own)
            : script(host), cursor(std::move(made)), around(own) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                const Stamp value = around ? script.make(2, false) : bar.timestamp;
                if (complete) shown = value;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Market& market) {
        set_syminfo_type(market.opens < 0 ? "futures" : "stock");
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the bars of the first day count.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(2, 0)));
        runtime_contexts().enable_history();
    }

private:
    Stamp make(std::uint64_t place, bool own_day) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, own_day ? "1D" : "60", service.active_context()}, [&] {
            return std::make_unique<Request>(*this, own_day
                ? make_runtime_security_cursor(std::string("1D"), false, false, false)
                : make_runtime_security_cursor(std::string("TEST:B"), std::string("60"), false, false, false), own_day);
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Request&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {Hour, Day, HourAhead, DayAhead})
            register_security_eval(id, std::string("TEST:B"), std::string(id == Hour || id == HourAhead ? "60" : "1D"),
                                   input_tf_, id == HourAhead || id == DayAhead, false, false);
        register_security_lower_tf_eval(FirstElement, std::string("TEST:B"), std::string("60"), input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == FirstElement) {
            if (!complete) return;
            if (security_lower_tf_sub_bar_index(id) == 0) now_[FirstElement] = bar.timestamp;
            now_[LastElement] = bar.timestamp;
        } else if (complete || id == HourAhead || id == DayAhead) {
            now_[static_cast<std::size_t>(id)] = bar.timestamp;
        }
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        now_[Made] = make(1, false);
        now_[InsideOwnDay] = script_tf_ == "1D" ? make(3, true) : 0;
        looks.push_back({static_cast<int>(bar.open), static_cast<int>(bar.close), now_});
    }

    Shown now_{};
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

std::string text(Stamp time) {
    if (!time) return "nothing";
    const auto hours = (time - at(1, 0)) / hour + 24;
    return "day " + std::to_string(hours / 24) + ", " + std::to_string(hours % 24) + ":00";
}

bool check(const Scene& scene) {
    const Market& market = scene.market;
    std::vector<Bar> file, hours, days;
    std::vector<Stamp> hour_ends, day_ends;
    std::vector<int> dates;
    SessionDates listed;
    for (int day = 1; day <= last_day; ++day) {
        if (!trades(day)) continue;
        listed.emplace_back(at(day, market.opens), at(day, scene.close_of(day)));
        if (day >= scene.first && static_cast<int>(dates.size()) < scene.count) {
            dates.push_back(day);
            const auto number = static_cast<double>(dates.size());
            file.push_back({number, number, number, number, 1, at(day, scene.close_of(day))});
        }
        days.push_back({1, 1, 1, 1, 1, at(day, market.opens)});
        day_ends.push_back(at(day, market.closes));
        for (int time = market.opens; time < market.closes; ++time) {
            hours.push_back({1, 1, 1, 1, 1, at(day, time)});
            hour_ends.push_back(at(day, time + 1));
        }
    }
    Script script(market);
    bool taken = script.set_symbol_feed("TEST:B", "60", hours.data(), hour_ends.data(), count(hours))
        && script.set_symbol_feed("TEST:B", "1D", days.data(), day_ends.data(), count(days));
    if (scene.told == Told::all_days) taken = taken && script.set_symbol_calendar(listed);
    if (scene.told == Told::own_hours)
        taken = taken && script.add_session_correction(20290100 + scene.early, market.short_hours);
    if (taken) script.run(file.data(), count(file), "1D", scene.chart);
    int rows = 0;
    for (const auto& look : script.looks) rows += look.last - look.first + 1;
    if (!taken || !script.last_error().empty() || rows != scene.count) {
        std::cerr << "NOT COMPARED " << scene.name() << "expected " << scene.count << " days on the chart, got " << rows
                  << " and '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (const auto& look : script.looks) {
        const int first = dates[static_cast<std::size_t>(look.first - 1)];
        const int last = dates[static_cast<std::size_t>(look.last - 1)];
        // The other symbol's day goes on behind an early close.
        int ended = last;
        if (last == scene.early) do --ended; while (!trades(ended));
        const Stamp opens = at(first, market.opens), last_hour = at(last, scene.close_of(last) - 1);
        const bool of_days = std::string(scene.chart) == "1D";
        const Shown expected{last_hour, at(ended, market.opens), opens, opens, opens, last_hour, last_hour,
                             of_days ? last_hour : 0};
        for (std::size_t ask = 0; ask < asks; ++ask) {
            if (look.shown[ask] == expected[ask]) continue;
            ok = false;
            std::cerr << "FAIL " << scene.name() << "bar up to day " << last << ", " << ask_names[ask] << ": expected "
                      << text(expected[ask]) << ", got " << text(look.shown[ask]) << '\n';
        }
    }
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool warns = said.find("\"days_stamped_at_a_close\"") != std::string::npos;
    if (warns && said.find("the values of another symbol go by the close and can be a day old") != std::string::npos)
        return ok;
    std::cerr << "FAIL " << scene.name() << "expected a warning of the stamps that names another symbol's value, got "
              << said << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market* const market : {&gold, &named, &grain})
        for (const Told told : {Told::nothing, Told::all_days}) {
            for (int days = 1; days <= 4; ++days) ok &= check({*market, "1D", 8, days, told});
            // The 8th and the 9th make a bar of two days. One that isn't over with the data isn't calculated.
            for (const int days : {2, 4}) ok &= check({*market, "2D", 8, days, told});
        }
    for (const Told told : {Told::own_hours, Told::all_days}) {
        ok &= check({gold, "1D", 10, 1, told, 10});
        ok &= check({gold, "1D", 9, 2, told, 10});
        ok &= check({share, "1D", 10, 1, told, 10});
    }
    return ok ? 0 : 1;
}

#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's own daily bars "can also go on behind the chart's end. With lookahead on, the week and the month in
// which the chart ends then hold those later days, too" (docs/pages/mtf.md). Without lookahead they are still to come.
// Here the data end with a Friday. By the hours the week is over with it, and the file goes on with a bar for the
// Saturday behind it, which nobody has told the run. So a request for the week shows the days up to that Friday, or the
// week before, and never the Saturday's close. It does so written in the script and made while the script runs, on a
// chart of one day, of two days and of an hour, from rows of a day and of 15 minutes, with the file stamped at the
// openings, ahead of them or at midnight.
//
// The dates and the prices are made up. A day trades at its number, and the exchange's bar closes a quarter higher: the
// first week has the days 1 to 5, the second one 6 to 10 and the Saturday 11.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp monday = native_calendar::native_civil_days(2030, 1, 7);  // three weeks from here on
constexpr int friday = 11, saturday = 12, last = 18;

struct Market {
    const char* hours;
    int opens, pause, goes_on, closes;  // in minutes of the trading date
};
constexpr Market markets[]{{"1900-0745,0830-1320:23456", -300, 465, 510, 800},
                           {"1700-1600:23456", -420, 960, 960, 960},
                           {"0930-1600:23456", 570, 960, 960, 960}};

enum Stamped { at_the_openings, ahead_of_them, at_midnight, at_the_closes };
constexpr const char* stamp_names[]{"at the openings", "an hour ahead of them", "at midnight", "at the closes"};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) shown = bar; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    Bar week{};
    double newest = 0;  // the last day of the last chart bar

    Script(const Market& market, bool made) : made_(made) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        if (made) runtime_contexts().enable_history();
    }

private:
    const bool made_;  // while the script runs, or else written in it

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!made_) register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) week = bar;
    }
    void on_source_bar(const Bar& chart) override {
        newest = chart.close;
        if (!made_) return;
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "W", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("W", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        week = dynamic_cast<Made&>(service.published(handle)).shown;
    }
};

// The rows of a day lie at one of the four stamps, or 15 minutes apart in the hours.
bool check(const Market& market, bool by_day, Stamped rows_stamped, Stamped file_stamped, const char* chart) {
    std::vector<Bar> rows, file;
    for (int date = 0; date <= last; ++date) {
        if (date % 7 > 4 && date != saturday) continue;
        const Stamp midnight = (monday + date) * day;
        const auto stamp = [&](Stamped stamped) {
            return midnight + (stamped == at_midnight ? 0 : stamped == at_the_closes ? market.closes
                               : stamped == ahead_of_them ? market.opens - 60 : market.opens) * minute;
        };
        const double number = static_cast<double>(file.size() + 1);
        file.push_back({number, number + 0.5, number, number + 0.25, 10, stamp(file_stamped)});
        if (date > friday) continue;
        if (by_day) rows.push_back({number, number, number, number, 1, stamp(rows_stamped)});
        for (int at = market.opens; !by_day && at < market.closes; at += 15)
            if (at < market.pause || at >= market.goes_on)
                rows.push_back({number, number, number, number, 1, midnight + at * minute});
    }
    bool ok = true;
    for (const bool made : {false, true}) {
        Script script(market, made);
        const bool taken = script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), by_day ? "1D" : "15", chart);
        const Bar& got = script.week;
        const int from = static_cast<int>(got.open), to = static_cast<int>(got.close);  // its first and its last day
        if (taken && script.last_error().empty() && ((from == 6 && to == 10) || (from == 1 && to == 5))) continue;
        std::cerr << "FAIL [" << market.hours << ", rows " << (by_day ? stamp_names[rows_stamped] : "of 15 minutes")
                  << ", the file " << stamp_names[file_stamped] << ", on \"" << chart << "\"] \"W\" "
                  << (made ? "made while the script runs" : "written in the script") << ", on the last chart bar, "
                  << "which ends with the day " << script.newest << ": expected the days 6 to 10, or 1 to 5, got "
                  << got.open << " to " << got.close << ", '" << script.last_error() << "'\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped file : {at_the_openings, ahead_of_them, at_midnight}) {
            for (const Stamped rows : {at_the_openings, at_midnight, at_the_closes})
                for (const char* const chart : {"1D", "2D"}) ok &= check(market, true, rows, file, chart);
            for (const char* const chart : {"60", "1D"}) ok &= check(market, false, at_the_openings, file, chart);
        }
    return ok ? 0 : 1;
}

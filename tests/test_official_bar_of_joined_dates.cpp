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

// The list of all trading days can join two dates: what trades on a day off counts for the next date that trades,
// and that day of the list goes on from the opening of the first date to the close of the second. The exchange has
// one bar for it, with the date of the second.
//
// Beside early and late trading a date can also have a late bar alone, for which the exchange has none. Where the
// run isn't told the regular hours, such a row can't be told from others, and the exchange's bar before it ends with
// its own date. A day of the list is that bar's own all the same, up to its close. So a requested week
// - comes with the last bar of its last trading day, not already with the first of that day's dates;
// - never has the price of a later week, where a Friday is joined with a Monday.
//
// The k-th row, counted from 0, trades at 100 + k. The exchange's own days close at 500 and their date. The dates and
// the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int opens = 6, closes = 18;  // in hours, for early and late trading together
constexpr int late_alone = 21;         // this date has its last hour alone
constexpr int last_date = 24, listed_until = 32;  // date 0 is Monday, 7 April 2031

constexpr Stamp at(int date, int hour) {
    return ((native_calendar::native_civil_days(2031, 4, 7) + date) * 24 + hour) * 3'600'000;
}
// A Friday off counts for the Monday behind it, a Thursday off for the Friday.
constexpr int counts_for(int date) { return date == 4 ? 7 : date == 17 ? 18 : date; }
constexpr int week(int date) { return date / 7; }

struct Data {
    std::vector<Bar> rows, official;
    std::vector<int> dates;  // the trading date of each row
    std::vector<std::pair<Stamp, Stamp>> list;
};

// The exchange stamps its bars at midnight, or on the evening before. `gap`: the second date of such a day opens
// with its third hour.
Data data(bool on_the_evening, bool gap) {
    Data all;
    bool joins = false;  // the date before counts for this one
    for (int date = 0; date <= listed_until; ++date) {
        if (date % 7 > 4) continue;
        if (joins) all.list.back().second = at(date, closes);
        else all.list.emplace_back(at(date, opens), at(date, closes));
        const int from = date == late_alone ? closes - 1 : joins && gap ? opens + 2 : opens;
        joins = counts_for(date) != date;
        if (date > last_date) continue;
        for (int hour = from; hour < closes; ++hour) {
            const double price = 100 + static_cast<double>(all.rows.size());
            all.rows.push_back({price, price, price, price, 1, at(date, hour)});
            all.dates.push_back(counts_for(date));
        }
        if (joins || date == late_alone) continue;
        all.official.push_back({500, 600, 400, 500.0 + date, 1, on_the_evening ? at(date - 1, closes) : at(date, 0)});
    }
    return all;
}

constexpr const char* names[]{"\"W\"", "\"W\" with lookahead"};  // asked for in both ways
constexpr const char* ways[]{"known before the run", "made while it runs"};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double now = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) now = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    using Shown = std::array<double, 2>;  // without lookahead and with it
    std::vector<double> closes;           // of each chart bar
    std::vector<Shown> shown[2];          // in both ways on each chart bar

    Script() { runtime_contexts().enable_history(); }

private:
    Shown known_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int ahead : {0, 1}) register_security_eval(ahead, "W", input_tf_, ahead != 0, false);
    }
    void evaluate_security(int ahead, const Bar& bar, bool complete) override {
        if (complete || ahead) known_[static_cast<std::size_t>(ahead)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        Shown made{};
        auto& service = runtime_contexts();
        for (std::size_t ahead = 0; ahead < 2; ++ahead) {
            const auto handle = service.get_or_create({100 + ahead, "W", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("W", ahead != 0, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            made[ahead] = dynamic_cast<Made&>(service.published(handle)).now;
        }
        closes.push_back(bar.close);
        shown[0].push_back(known_);
        shown[1].push_back(made);
    }
};

bool check(const std::string& chart, bool on_the_evening, bool gap) {
    const auto all = data(on_the_evening, gap);
    const auto name = "on a chart of " + chart + ", the exchange's bars stamped "
        + (on_the_evening ? "on the evening before" : "at midnight")
        + (gap ? ", without the first hours of the second date" : "");
    Script script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0600-1800");
    const bool ready = script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", "0600-1800") && script.set_symbol_calendar(all.list)
        && script.set_native_security_feed("D", all.official.data(), static_cast<int>(all.official.size()));
    if (ready) script.run(all.rows.data(), static_cast<int>(all.rows.size()), "60", chart);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.closes.empty()
        || script.closes.back() != all.rows.back().close) {
        std::cerr << "NOT COMPARED " << name << ": expected a run up to the last row, got " << script.closes.size()
                  << " chart bars and '" << script.last_error() << "'\n";
        return false;
    }
    // The close of the last official bar up to this date, or 0.
    const auto close_by = [&](int date) {
        double close = 0;
        for (const Bar& bar : all.official)
            if (bar.close <= 500.0 + date) close = bar.close;
        return close;
    };
    bool ok = true;
    for (std::size_t way = 0; way < 2; ++way) {
        for (std::size_t ahead = 0; ahead < 2; ++ahead) {
            for (std::size_t bar = 0; bar < script.closes.size(); ++bar) {
                const auto row = static_cast<std::size_t>(script.closes[bar] - 100);
                const int its = all.dates[row], next = row + 1 < all.dates.size() ? all.dates[row + 1] : its;
                const double got = script.shown[way][bar][ahead], end_of_week = close_by(7 * week(its) + 6);
                // With lookahead only the price of a later week is wrong here, and that is a higher one.
                const double want = ahead ? std::min(got, end_of_week)
                    : week(next) != week(its) ? end_of_week : close_by(7 * week(its) - 1);
                if (got == want) continue;
                std::cerr << "FAIL " << name << ": " << names[ahead] << ", " << ways[way]
                          << ", on the chart bar with row " << row << " of the trading date " << its
                          << ": expected the close " << want << ", got " << got << '\n';
                ok = false;
                break;
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"60", "120", "D"})
        for (const bool on_the_evening : {false, true})
            for (const bool gap : {false, true}) ok &= check(chart, on_the_evening, gap);
    return ok ? 0 : 1;
}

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

// Hours that name their days can have a night in front of the day, as 1700-0100,0900-1500:23456 has. A Saturday that
// trades beside them goes on into Monday's `D`, and with lookahead on a chart of days its week and its month are
// Monday's, too. "If Monday is off, by the rows or by the run's days off," the Saturday's bars "are a `D` of their
// own, and the evening behind them is Tuesday's. The Saturday's week and its month stay its own"
// (docs/pages/mtf.md). So on the chart bar of such a Saturday a requested week or month with lookahead closes with the
// Saturday's last row, and not with a later one from Tuesday's week. It is the same whether the run lists Monday as a
// day off or its rows alone show it, for a request that is known before the run and for one that the script makes, and
// inside of a requested day, which "runs as on a chart of the outer timeframe" (the same page).
//
// The dates and the prices are made up: the k-th row trades at k, and its volume is 1.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// November 2030 begins on a Friday and ends on a Saturday. That one trades, and the Monday behind it is off.
constexpr Stamp first = native_calendar::native_civil_days(2030, 11, 1), saturday = first + 29, monday = first + 31,
                last = first + 42, compared_from = first + 17;
constexpr std::int32_t day_off = 20301202;
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
};
constexpr Market markets[]{{"1700-0100,0900-1500:23456", 1020, 1500, 540, 900},
                           {"1500-0500,0845-1345:23456", 900, 1740, 525, 825}};

struct Tape {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;  // the trading date of each row
};
// `evening`: the market trades on the Saturday's evening as well, for Tuesday.
Tape tape_of(const Market& market, bool evening) {
    Tape tape;
    Stamp before = first - 1;  // the trading date before
    for (Stamp date = first; date <= last; ++date) {
        if ((weekday(date) > 5 && date != saturday) || date == monday) continue;
        const auto add = [&](Stamp on, int from, int until) {
            for (int at = from; at < until; at += 60) {
                const auto price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, (on * 1440 + at) * minute});
                tape.dates.push_back(date);
            }
        };
        // The night comes on the evening of the date before.
        if (before != saturday || evening) add(before, market.evening, market.night_end);
        add(date, market.opens, market.closes);
        before = date;
    }
    return tape;
}

constexpr const char* asked[]{"W", "M"};
constexpr std::size_t timeframes = std::size(asked);
constexpr const char* ways[]{"known before the run", "made while it runs", "inside of a \"D\" with lookahead"};
using Shown = std::array<std::array<double, timeframes>, std::size(ways)>;

// The number of the week or of the month that holds a date.
Stamp period_of(std::size_t timeframe, Stamp date) {
    return timeframe == 0 ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double now = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { now = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// All requests are with lookahead.
struct Script final : source::PineStrategyHost {
    std::vector<std::size_t> held;  // the number of rows of each chart bar
    std::vector<Shown> shown;

    explicit Script(const Market& market) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }

private:
    Shown now_{};

    double made(std::size_t site, const char* timeframe) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({site, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).now;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < timeframes; ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, true, false);
        register_security_eval(static_cast<int>(timeframes), "D", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto request = static_cast<std::size_t>(id);
        if (request < timeframes) now_[0][request] = bar.close;
        else
            for (std::size_t i = 0; i < timeframes; ++i) now_[2][i] = made(200 + i, asked[i]);
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < timeframes; ++i) now_[1][i] = made(100 + i, asked[i]);
        held.push_back(static_cast<std::size_t>(bar.volume));
        shown.push_back(now_);
    }
};

bool check(const Market& market, bool evening, bool told, const std::string& chart) {
    const auto tape = tape_of(market, evening);
    const auto name = std::string(market.hours) + ", on a chart of " + chart + ", Monday off "
        + (told ? "by the run's list" : "by the rows") + (evening ? ", with the Saturday's evening" : "");
    Script script(market);
    const bool ready = !told || script.add_session_holiday(day_off);
    script.run(tape.rows.data(), static_cast<int>(tape.rows.size()), "60", chart);
    std::size_t rows = 0;
    for (const auto count : script.held) rows += count;
    if (!ready || script.last_run_status() || !script.last_error().empty() || rows != tape.rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected chart bars of " << tape.rows.size() << " rows, got " << rows
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < std::size(ways); ++way) {
        // On a chart of days a requested day is the chart itself.
        if (way == 2 && chart == "1D") continue;
        for (std::size_t i = 0; i < timeframes; ++i) {
            std::size_t from = 0;  // the first row of the chart bar
            for (std::size_t bar = 0; bar < script.held.size(); from += script.held[bar++]) {
                const auto date = tape.dates[from];
                if (date < compared_from) continue;
                auto until = from;
                while (until + 1 < tape.dates.size() && period_of(i, tape.dates[until + 1]) == period_of(i, date)) ++until;
                const double want = tape.rows[until].close, got = script.shown[bar][way][i];
                if (got == want) continue;
                std::cerr << "FAIL " << name << ": \"" << asked[i] << "\" with lookahead, " << ways[way]
                          << ", on the chart bar with row " << from + 1 << " of the date " << date - first + 1
                          << " of the data: expected the close " << want << ", got " << got << '\n';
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
    for (const Market& market : markets)
        for (const bool evening : {false, true})
            for (const bool told : {false, true})
                for (const char* chart : {"1D", "240"}) ok &= check(market, evening, told, chart);
    return ok ? 0 : 1;
}

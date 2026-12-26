#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Some markets trade from Sunday to Thursday, and their hours name these days (docs/pages/mtf.md). A week on file
// begins with a Sunday there and is over with its Thursday, "with the chart bar that ends it"
// (docs/pages/timeframes.md). The calendar's week from Monday to Sunday is another one: it ends inside the next week on
// file. Behind a week without any trading only its Sunday has bars, and the request would show the whole week that has
// just begun with it.
//
// So the exchange's own weeks are over by their own stamps, with its days beside them and without, on a chart of an
// hour, on one of days and on one that the run joins from hours. The days off can be told or not, or the run can have
// the list of all trading days. With `lookahead` it is the week that holds the chart bar. It is the same with the
// prices of another seller, and where the chart goes on behind the last week on file.
//
// Beside it stands the same market from Monday to Friday, where the calendar's week and the one on file are one.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
namespace nc = native_calendar;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440;
constexpr Stamp from = nc::native_civil_days(2030, 1, 6);    // a Sunday
constexpr Stamp until = nc::native_civil_days(2030, 5, 30);  // a Thursday
constexpr int ahead_of_utc = 180, opens = 600, hours_a_day = 5;  // from 10:00 to 15:00
// Counted from the week's first day on: a first day, a whole week, a last day and the first two behind it.
constexpr int weeks_off[][2]{{5, 0}, {9, 0}, {9, 1}, {9, 2}, {9, 3}, {9, 4}, {15, 4}, {16, 0}, {16, 1}};

struct Market {
    const char *name, *hours;
    int later;  // than a Sunday, in days
};
constexpr Market markets[]{{"from Sunday to Thursday", "1000-1500:12345", 0},
                           {"from Monday to Friday", "1000-1500:23456", 1}};

enum Told { nothing, days_off, all_days };
constexpr const char* tells[]{"nothing told", "the days off told", "all trading days told"};
enum Chart { of_an_hour, of_joined_days, of_days };
constexpr const char* charts[]{"an hour", "days joined from hours", "days"};

struct Week {
    std::size_t begin, end;  // its days
};
struct Tape {
    std::vector<Bar> rows, days;
    std::vector<Week> weeks;
    std::vector<Stamp> off;  // dates
    SessionDates::Values sessions;
};

Bar joined(const std::vector<Bar>& bars, std::size_t begin, std::size_t end) {
    Bar whole = bars[begin];
    for (auto at = begin + 1; at < end; ++at) {
        whole.high = std::max(whole.high, bars[at].high);
        whole.low = std::min(whole.low, bars[at].low);
        whole.close = bars[at].close;
        whole.volume += bars[at].volume;
    }
    return whole;
}

Tape tape_of(const Market& market) {
    Tape tape;
    std::uint64_t seed = 20300106;
    const auto dice = [&seed] {  // from -1 to 1
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(seed >> 40) / static_cast<double>(1 << 23) - 1;
    };
    double price = 300;
    int last_week = -1;
    for (Stamp day = -371; day <= until - from + 60; ++day) {  // the list has days ahead of the data and behind them
        const auto week = static_cast<int>(day / 7), of_week = static_cast<int>(day % 7);
        if (day < 0 ? (of_week + 7) % 7 > 4 : of_week > 4) continue;
        const Stamp date = from + market.later + day, opening = (date * whole_day + opens - ahead_of_utc) * minute;
        const bool off = day >= 0 && std::any_of(std::begin(weeks_off), std::end(weeks_off), [&](const auto& one) {
            return one[0] == week && one[1] == of_week;
        });
        if (off) tape.off.push_back(date);
        else tape.sessions.emplace_back(opening, opening + hours_a_day * 60 * minute);
        if (off || day < 0 || day > until - from) continue;
        const auto begin = tape.rows.size();
        for (int hour = 0; hour < hours_a_day; ++hour) {
            const double open = price + 0.1 * dice();
            price = std::max(50.0, open + dice());
            tape.rows.push_back({open, std::max(open, price) + 0.2 * (dice() + 1),
                                 std::min(open, price) - 0.2 * (dice() + 1), price, 100 + 50 * dice(),
                                 opening + hour * 60 * minute});
        }
        if (week != last_week) tape.weeks.push_back({tape.days.size(), 0});
        last_week = week;
        tape.days.push_back(joined(tape.rows, begin, tape.rows.size()));
        tape.weeks.back().end = tape.days.size();
    }
    return tape;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 2>> looks;  // on each chart bar: without lookahead, and with it

    explicit Script(bool during) : during_(during) {
        if (during) runtime_contexts().enable_history();
    }

private:
    // What generated code builds for a request that a script makes while it runs.
    struct Request final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double close = 0;

        explicit Request(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& now, bool) { close = now.close; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; !during_ && id < 2; ++id) register_security_eval(id, "1W", input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; during_ && id < now_.size(); ++id) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({id + 1, "1W", service.active_context()}, [&] {
                return std::make_unique<Request>(make_runtime_security_cursor("1W", id == 1, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[id] = dynamic_cast<const Request&>(service.published(handle)).close;
        }
        looks.push_back(now_);
    }

    const bool during_;  // whether the requests are made while the script runs
    std::array<double, 2> now_{};
};

struct Case {
    const Market& market;
    Chart chart;
    Told told;
    bool with_days, other_seller, goes_on, during;
};

bool check(const Case& one) {
    const auto tape = tape_of(one.market);
    const std::string name = std::string("[") + one.market.name + ", a chart of " + charts[one.chart] + ", "
        + tells[one.told] + (one.with_days ? ", days beside the weeks" : "")
        + (one.other_seller ? ", another seller" : "") + (one.goes_on ? ", the chart goes on" : "")
        + (one.during ? ", requests made during the run" : "") + "] ";
    const std::size_t on_file = tape.weeks.size() - (one.goes_on ? 3 : 0);
    std::vector<Bar> weeks, days;
    std::map<double, int> place_of;  // which week closes at a price
    for (std::size_t week = 0; week < tape.weeks.size(); ++week) {
        Bar bar = joined(tape.days, tape.weeks[week].begin, tape.weeks[week].end);
        if (week >= on_file) {
            place_of[bar.close] = static_cast<int>(week);  // the rows make this one
            continue;
        }
        if (one.other_seller) {
            for (double* const price : {&bar.open, &bar.high, &bar.low, &bar.close}) *price *= 1.03;
            bar.volume *= 3;
        }
        place_of[bar.close] = static_cast<int>(week);
        weeks.push_back(bar);
        for (auto day = tape.weeks[week].begin; day < tape.weeks[week].end; ++day) days.push_back(tape.days[day]);
    }
    Script script(one.during);
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("Etc/GMT-3");
    script.set_syminfo_session(one.market.hours);
    bool taken = one.told != all_days || script.set_symbol_calendar(SessionDates(tape.sessions));
    for (const Stamp date : tape.off) {
        const auto civil = nc::native_civil_date(date);
        const auto written = static_cast<int>(civil.year) * 10000 + civil.month * 100 + civil.day;
        if (one.told == days_off) taken = script.add_session_holiday(written) && taken;
    }
    const auto file = [&](const char* timeframe, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    taken = taken && (!one.with_days || file("1D", days)) && file("1W", weeks);
    const auto& input = one.chart == of_days ? tape.days : tape.rows;
    const char* const input_tf = one.chart == of_days ? "1D" : "60";
    if (taken) script.run(input.data(), static_cast<int>(input.size()), input_tf, one.chart ? "1D" : "60");
    const std::size_t bars = one.chart ? tape.days.size() : tape.rows.size();
    const std::size_t a_day = one.chart ? 1 : hours_a_day;
    if (!taken || !script.last_error().empty() || script.looks.size() != bars) {
        std::cerr << "NOT COMPARED " << name << '\'' << script.last_error() << "'\n";
        return false;
    }
    std::array<int, 2> late{}, early{};
    std::size_t over = 0, holds = 0;
    for (std::size_t bar = 0; bar < bars; ++bar) {
        while (over < tape.weeks.size() && tape.weeks[over].end * a_day <= bar + 1) ++over;
        while (tape.weeks[holds].end * a_day <= bar) ++holds;
        // Nothing tells the end of the data's last week, and behind the file the run makes the weeks itself.
        if (holds + (one.goes_on ? 0 : 1) >= on_file) break;
        for (const std::size_t ahead : {std::size_t{0}, std::size_t{1}}) {
            const int right = ahead ? static_cast<int>(holds) : static_cast<int>(over) - 1;
            const auto shown = place_of.find(script.looks[bar][ahead]);
            const int got = shown == place_of.end() ? -1 : shown->second;
            if (got != right) ++(got < right ? late : early)[ahead];
        }
    }
    bool ok = true;
    for (const std::size_t ahead : {std::size_t{0}, std::size_t{1}}) {
        if (!late[ahead] && !early[ahead]) continue;
        std::cerr << "FAIL " << name << (ahead ? "with lookahead: " : "") << late[ahead]
                  << " chart bars show an older week and " << early[ahead] << " a later one\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const Chart chart : {of_an_hour, of_joined_days, of_days})
            for (const Told told : {nothing, days_off, all_days})
                for (const bool with_days : {false, true})
                    for (const bool other_seller : {false, true})
                        for (const bool goes_on : {false, true})
                            for (const bool during : {false, true})
                                if (!during || (!other_seller && !goes_on))
                                    ok &= check({market, chart, told, with_days, other_seller, goes_on, during});
    return ok ? 0 : 1;
}

#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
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

// A run can have a list of all trading days that begins later than its data, as the calendar of one year beside data
// that begin in the year before. In front of the list the usual hours date the rows. The list begins on a Thursday
// here, inside a week, inside two weeks that are counted together and inside a month. Each of them is one bar all the
// same, for the chart and for a request: "With lookahead off, a chart bar sees the last period that has ended by the
// chart bar's end. With lookahead on, it sees the period that holds the chart bar's start" (docs/pages/mtf.md). Cut in
// two it was over with the Wednesday. Then a request showed three days for the whole week on the Thursday, or beside
// the exchange's own weeks the price of the Friday to come.
//
// So it is on a chart of days and of hours, from the exchange's file and from the run's own rows, whether the script's
// text names the request or the script makes it while it runs, and for a chart that the run joins from days. Without a
// list every scene shows the same, and with one limit for all stores, where the run copies the list into its share.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// The data begin with a Monday, February's first weekday, and end with a Friday in April.
constexpr Stamp first_date = on(2, 3), listed_from = on(3, 13), last_date = on(4, 25);

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; an evening opens ahead of it
    bool night;         // one apart from the day, up to 5:00. A Monday's opens on Friday's evening

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(night && weekday(date) == 0 ? date - 2 : date, opens); }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", 300, 570, 960, false},
                           {"1800-1700", "Etc/GMT+5", 300, -360, 1020, false},
                           {"1700-1700", "Etc/GMT+5", 300, -420, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, -540, 825, true}};

// Tells the bars of a timeframe apart. Two weeks are counted from the year's first Monday on.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "1M") return static_cast<Stamp>(native_calendar::native_civil_date(date).month);
    return (date - on(1, 6)) / (timeframe == "2W" ? 14 : 7);
}

// The numbers of a bar's first and last day, zero for none.
struct Look {
    double open = 0, close = 0;

    bool operator==(const Look& other) const { return open == other.open && close == other.close; }
};
std::ostream& operator<<(std::ostream& out, const Look& look) { return out << look.open << " to " << look.close; }
using Looks = std::array<Look, 4>;  // without lookahead and with it, in the text and then made while the script runs

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar
    std::vector<Look> bars;    // the chart's own

    Script(const Market& market, std::string asked) : asked_(std::move(asked)) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        if (!asked_.empty()) runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Look look;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) look = {bar.open, bar.close};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Look made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 1;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).look;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asked_.empty()) return;
        for (const int id : {0, 1}) register_security_eval(id, asked_, input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) known_[static_cast<std::size_t>(id)] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar& bar) override {
        bars.push_back({bar.open, bar.close});
        if (!asked_.empty()) looks.push_back({known_[0], known_[1], made(false), made(true)});
    }

    const std::string asked_;
    std::array<Look, 2> known_{};
};

struct Data {
    std::vector<Stamp> dates;
    std::vector<Bar> rows, file;
    std::vector<std::size_t> last_row;  // of each day
    std::vector<std::pair<Stamp, Stamp>> list;

    // The first and the last day of the bar that holds this one, by their numbers.
    Look bar(const std::string& timeframe, std::size_t day) const {
        auto first = day, last = day;
        while (first > 0 && bar_of(timeframe, dates[first - 1]) == bar_of(timeframe, dates[day])) --first;
        while (last + 1 < dates.size() && bar_of(timeframe, dates[last + 1]) == bar_of(timeframe, dates[day])) ++last;
        return {static_cast<double>(first + 1), static_cast<double>(last + 1)};
    }
};

Data data(const Market& market, const std::string& rows_tf, const std::string& asked) {
    Data all;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        const double number = static_cast<double>(all.dates.size() + 1);
        const Stamp opens = market.opening(date), closes = market.at(date, market.closes);
        const auto row = [&](Stamp stamp) { all.rows.push_back({number, number, number, number, 1, stamp}); };
        if (all.dates.empty() || bar_of(asked, all.dates.back()) != bar_of(asked, date))
            all.file.push_back({number, number, number, number, 0, opens});
        all.file.back().high = all.file.back().close = number;
        all.file.back().volume += 1;
        if (rows_tf == "1D") {
            row(opens);
        } else if (market.night) {
            for (int hour = 0; hour < 14; ++hour) row(opens + hour * 3'600'000);
            for (int minutes = 525; minutes < market.closes; minutes += 60) row(market.at(date, minutes));
        } else {
            for (Stamp stamp = opens; stamp < closes; stamp += 3'600'000) row(stamp);
        }
        all.last_row.push_back(all.rows.size() - 1);
        if (date >= listed_from) all.list.emplace_back(opens, closes);
        all.dates.push_back(date);
    }
    return all;
}

enum class List { none, told, told_under_a_limit };
constexpr const char* words[]{"", ", the list from a Thursday on", ", the list from a Thursday on, under a limit"};

bool tell(Script& script, const Data& all, List list) {
    if (list == List::told_under_a_limit) {
        const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, 64 << 20};
        const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &entry, {}};
        if (strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&script), &policy)) return false;
    }
    return list == List::none || script.set_symbol_calendar(all.list);
}

bool requests(const Market& market, const std::string& rows_tf, const std::string& asked, bool on_file, List list) {
    const auto all = data(market, rows_tf, asked);
    const auto name = std::string("[") + market.hours + ", a chart of \"" + rows_tf + "\", \"" + asked
        + (on_file ? "\" on file" : "\" from the rows") + words[static_cast<int>(list)] + "] ";
    Script script(market, asked);
    if (tell(script, all, list)
        && (!on_file || script.set_native_security_feed(asked, all.file.data(), static_cast<int>(all.file.size()))))
        script.run(all.rows.data(), static_cast<int>(all.rows.size()), rows_tf, rows_tf);
    if (!script.last_error().empty() || script.looks.size() != all.rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << all.rows.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < Looks{}.size(); ++way) {
        for (std::size_t day = 0; day < all.dates.size(); ++day) {
            // Without lookahead the last bar that doesn't go on behind this day.
            const Stamp date = all.dates[day], next = date + (weekday(date) == 4 ? 3 : 1);
            auto held = day + 1;
            if (way % 2 == 0)
                while (held > 0 && bar_of(asked, all.dates[held - 1]) == bar_of(asked, next)) --held;
            const Look right = held ? all.bar(asked, held - 1) : Look{};
            const Look& shown = script.looks[all.last_row[day]][way];
            if (shown == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << (way % 2 ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", first on day " << day + 1
                      << ": expected the days " << right << ", got " << shown << '\n';
            break;
        }
    }
    return ok;
}

bool joined_chart(const Market& market, const std::string& timeframe, List list) {
    const auto all = data(market, "1D", timeframe);
    const auto name = std::string("[") + market.hours + ", a chart of \"" + timeframe + "\" from days"
        + words[static_cast<int>(list)] + "] ";
    std::vector<Look> right;
    for (std::size_t day = 0; day < all.dates.size(); ++day)
        if (day == 0 || bar_of(timeframe, all.dates[day - 1]) != bar_of(timeframe, all.dates[day]))
            right.push_back(all.bar(timeframe, day));
    // "Where the data end inside a chart bar, that bar is not calculated" (docs/pages/native-engine.md): April, whose
    // last three days come behind the data.
    if (bar_of(timeframe, last_date + 3) == bar_of(timeframe, last_date)) right.pop_back();
    Script script(market, "");
    if (tell(script, all, list)) script.run(all.rows.data(), static_cast<int>(all.rows.size()), "1D", timeframe);
    if (script.last_error().empty() && script.bars == right) return true;
    std::cerr << "FAIL " << name << "expected " << right.size() << " chart bars, got " << script.bars.size() << " and '"
              << script.last_error() << "'";
    for (std::size_t bar = 0; bar < std::min(right.size(), script.bars.size()); ++bar) {
        if (script.bars[bar] == right[bar]) continue;
        std::cerr << ", first in bar " << bar + 1 << ": expected the days " << right[bar] << ", got "
                  << script.bars[bar];
        break;
    }
    std::cerr << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const List list : {List::none, List::told, List::told_under_a_limit})
            for (const char* const timeframe : {"1W", "2W", "1M"}) {
                for (const char* const rows : {"1D", "60"})
                    for (const bool on_file : {false, true}) ok &= requests(market, rows, timeframe, on_file, list);
                ok &= joined_chart(market, timeframe, list);
            }
    return ok ? 0 : 1;
}

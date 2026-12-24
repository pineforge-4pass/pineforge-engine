#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A day counts as the date on which it trades, whether your file stamps it at its opening or at its close. Its bar
// holds what trades from the one to the other and nothing of the next day, in every request: in shorter and longer
// bars, in an array, for another symbol" (docs/pages/mtf.md). A file that stamps each day at its close shows an early
// close by itself, for the bar of such a day has that time. So a chart of two days, of weeks or of months that the run
// joins from these days is over with its last one, also where that one has closed early and nobody has told the run:
// "a price from behind it is one that nobody could know in that bar" (the same page). The other symbol goes on to the
// usual close. The chart bar shows its day before and, of its quarters of an hour, the one that ends with the early
// close, as if the run had been told of it. That goes for a request in the script's text, for one that the script makes
// while it runs, and for the last element of an array.
//
// The dates, the hours and the prices are made up: each day trades at its number, from 1 on.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first = on(4, 7), last = on(6, 27);  // from a Monday to a Friday, every weekday trades
// The last day of a month, two days of which one ends a chart bar of two days, and the last one of a week.
constexpr Stamp short_days[]{on(4, 30), on(5, 13), on(5, 14), on(5, 23)};
bool is_short(Stamp date) {
    return std::find(std::begin(short_days), std::end(short_days), date) != std::end(short_days);
}
// The date of a day, by its number.
constexpr Stamp date_of(int day) { return first + (day - 1) / 5 * 7 + (day - 1) % 5; }

struct Market {
    const char *hours, *early_hours, *zone, *type;
    int behind_utc;            // in minutes
    int opens, early, closes;  // in minutes from midnight of the date; a night opens ahead of it
    bool friday;               // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * minute; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 2 : 0), opens); }
    Stamp close(Stamp date) const { return at(date, is_short(date) ? early : closes); }
};
constexpr Market markets[]{
    {"0930-1600", "0930-1300", "Etc/GMT+5", "stock", 300, 570, 780, 960, false},
    {"0900-1130,1230-1500", "0900-1130", "Etc/GMT-9", "stock", -540, 540, 690, 900, false},
    {"1800-1700", "1800-1300", "Etc/GMT+5", "futures", 300, -360, 780, 1020, false},
    {"1500-0500,0845-1345", "1500-0500,0845-1200", "Etc/GMT-8", "futures", -480, -540, 720, 825, true}};

enum class Told { nothing, hours, list };
constexpr const char* told_names[]{"nothing told", "told the hours of the short days", "told all trading days"};

constexpr const char *twin = "TEST:TWIN", *clock_symbol = "TEST:CLOCK";
constexpr std::size_t ways = 5;
constexpr const char* way_names[ways]{"its days", "its days, made while it runs", "its quarters of an hour",
                                      "its quarters, made while it runs", "the last quarter of an array"};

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
    struct Look {
        int last;  // the number of the chart bar's last day
        std::array<Bar, ways> shown;
    };
    std::vector<Look> looks;  // by chart bar

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        set_syminfo_string("tickerid", "TEST:OWN");
        runtime_contexts().enable_history();
    }

private:
    Bar made(std::uint64_t place, const char* symbol, const char* timeframe) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string(symbol), std::string(timeframe), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string(twin), std::string("1D"), input_tf_, false, false, false);
        register_security_eval(1, std::string(clock_symbol), std::string("15"), input_tf_, false, false, false);
        register_security_lower_tf_eval(2, std::string(clock_symbol), std::string("15"), input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(id)] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        looks.push_back({static_cast<int>(bar.close),
                         {known_[0], made(1, twin, "1D"), known_[1], made(2, clock_symbol, "15"), known_[2]}});
    }

    std::array<Bar, 3> known_{};
};

bool ends_with_its_last_day(const Market& market, const char* chart, Told told) {
    std::vector<Bar> days, twins, quarters;
    std::vector<Stamp> twin_ends, quarter_ends;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 4) continue;
        const double number = static_cast<double>(days.size() + 1);
        const Bar bar{number, number, number, number, 1, market.opening(date)};
        twins.push_back(bar);
        twin_ends.push_back(market.at(date, market.closes));
        list.emplace_back(bar.timestamp, market.close(date));
        days.push_back(bar);
        days.back().timestamp = market.close(date);
        // They go on behind the usual close.
        for (int from = market.early - 60; from < market.closes + 45; from += 15) {
            quarters.push_back({number, number, number, number, 1, market.at(date, from)});
            quarter_ends.push_back(market.at(date, from + 15));
        }
    }
    const auto count = [](const auto& rows) { return static_cast<int>(rows.size()); };
    Script script(market);
    bool taken = told != Told::list || script.set_symbol_calendar(list);
    if (told == Told::hours)
        for (const Stamp date : short_days) {
            const auto civil = native_calendar::native_civil_date(date);
            taken = taken && script.add_session_correction(
                static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day), market.early_hours);
        }
    taken = taken && script.set_symbol_facts(twin, "timezone", market.zone)
        && script.set_symbol_facts(twin, "session", market.hours)
        && script.set_symbol_facts(twin, "type", market.type)
        && script.set_symbol_facts(clock_symbol, "timezone", "UTC")
        && script.set_symbol_facts(clock_symbol, "session", "24x7")
        && script.set_symbol_feed(twin, "1D", twins.data(), twin_ends.data(), count(twins))
        && script.set_symbol_feed(clock_symbol, "15", quarters.data(), quarter_ends.data(), count(quarters));
    if (taken) script.run(days.data(), count(days), "1D", chart);
    const auto name = std::string("[") + market.hours + ", a chart of " + chart + ", "
        + told_names[static_cast<int>(told)] + "] ";
    // June goes on behind the data, so it gives no chart bar.
    if (!taken || !script.last_error().empty() || script.looks.size() < 2) {
        std::cerr << "NOT COMPARED " << name << script.looks.size() << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < ways; ++way)
        // The data can end inside the last chart bar.
        for (std::size_t bar = 0; bar + 1 < script.looks.size(); ++bar) {
            const auto& look = script.looks[bar];
            const Stamp date = date_of(look.last), end = market.close(date);
            const bool of_days = way < 2;
            const Stamp right = of_days ? look.last - (is_short(date) ? 1 : 0) : end;
            const Bar& shown = look.shown[way];
            const Stamp got = of_days ? static_cast<Stamp>(shown.close) : shown.timestamp + 15 * minute;
            if (got == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << way_names[way] << ", first on chart bar " << bar + 1 << " of "
                      << script.looks.size() << ", which ends with day " << look.last
                      << (is_short(date) ? ", a short one" : "") << ": expected "
                      << (of_days ? "day " : "the one that ends at ") << right << ", got " << got << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char* const chart : {"2D", "1W", "1M"})
            for (const Told told : {Told::nothing, Told::hours, Told::list})
                ok &= ends_with_its_last_day(market, chart, told);
    return ok ? 0 : 1;
}

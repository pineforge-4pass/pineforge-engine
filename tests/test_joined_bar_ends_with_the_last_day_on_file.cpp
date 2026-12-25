#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Without lookahead, a chart bar shows what the other symbol has closed by the time at which the chart's own market
// closes" (docs/pages/mtf.md). A week, a month or a quarter that the run joins from days can end with a day off of
// which nobody has told the run. Most files don't show that. But "one that stamps each day at the last close in front
// of it shows days off as well, if other bars, such as the exchange's own weeks or months, tell the run that it does
// so. A week or a month that the run joins from these days ends with the last of them" (the same page). So the chart
// bar shows the other symbol up to the close of that day, and nothing warns. Before, it showed prices from the day off,
// up to the usual close.
//
// The data can end with the first day behind a day off. No stamp lies behind this one, and by the hours it would have
// the date of the day off. The week or the month on file that opens with it has the right date.
//
// Finer bars tell the same, but only from where they begin. Ahead of them "the run takes the usual close. It warns once
// and goes on" (the same page), for the dates there alone. Of two days off in a row it sees the second one there: by
// the hours the row behind them has the date of the first.
//
// The dates are made up, and each date trades at its number, counted from 1 on over all days of the week. The other
// symbol trades round the clock. Its days close at midnight in UTC, so a chart bar shows the day before its last one.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first = on(4, 7), first_of_coin = first - 7;  // Mondays
// A Thursday with the Friday behind it, a month's last weekday, another Friday inside a month, and a Monday that is the
// last weekday of its quarter.
constexpr bool off(Stamp date) {
    return date == on(4, 17) || date == on(4, 18) || date == on(4, 30) || date == on(5, 23) || date == on(6, 30);
}
constexpr Stamp hours_from = on(5, 5);  // here the finer bars begin
constexpr double number_of(Stamp date) { return static_cast<double>(date - first_of_coin + 1); }

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from midnight of the date, five hours behind UTC
};
constexpr Market markets[]{{"0930-1600", 570, 960}, {"1800-1700", -360, 1020}};
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * 60'000; }

struct Chart {
    const char* timeframe;
    Stamp behind_day_off;  // the first day behind a day off with which one of its bars ends
    Stamp period(Stamp date) const {
        if (timeframe[1] == 'W') return (date - first) / 7;
        const int month = native_calendar::native_civil_date(date).month;
        return timeframe[0] == '3' ? (month - 1) / 3 : month;
    }
};
constexpr Chart charts[]{{"1W", on(5, 26)}, {"1M", on(7, 1)}, {"3M", on(7, 1)}};
constexpr Chart weeks{"1W", 0}, months{"1M", 0};

// What tells the run how its days are stamped.
enum class Told { weeks, months, both, hours };
constexpr const char* told_names[]{"weeks on file", "months on file", "weeks and months on file",
                                   "bars of an hour from May on"};

constexpr const char* other = "TEST:COIN";
constexpr std::size_t looks = 3;
constexpr const char* look_names[looks]{"in the script's text", "made while it runs", "the last of an array"};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    struct Row {
        double last_day;  // the number of the chart bar's last date
        std::array<double, looks> shown;
    };
    std::vector<Row> rows;

    explicit Script(const Market& market) {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        set_syminfo_string("tickerid", "TEST:OWN");
        runtime_contexts().enable_history();
    }

private:
    double made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "1D", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string(other), std::string("1D"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string(other), std::string("1D"), input_tf_, false, false, false);
        register_security_lower_tf_eval(1, std::string(other), std::string("1D"), input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) (id == 0 ? known_ : element_) = bar.close;
    }
    void on_source_bar(const Bar& bar) override { rows.push_back({bar.close, {known_, made(), element_}}); }

    double known_ = 0, element_ = 0;
};

bool ends_with_its_last_day(const Market& market, const Chart& chart, Told told, bool data_end) {
    const Stamp last = data_end ? chart.behind_day_off : on(7, 18);
    std::vector<Bar> days, hours, coin, files[2];
    std::vector<Stamp> ends;
    std::vector<double> last_days;  // of the chart bars that are over
    Stamp before = first - 3;       // the last date that traded
    const Chart* const units[]{&weeks, &months};
    for (Stamp date = first_of_coin; date <= last + 7; ++date) {
        const double number = number_of(date);
        const auto row = [&](Stamp stamp) { return Bar{number, number, number, number, 1, stamp}; };
        coin.push_back(row(date * 86'400'000));
        ends.push_back((date + 1) * 86'400'000);
        if (date < first || date > last || weekday(date) > 4 || off(date)) continue;
        days.push_back(row(at(before, market.closes)));
        for (int minutes = market.opens; date >= hours_from && minutes < market.closes; minutes += 60)
            hours.push_back(row(at(date, minutes)));
        const bool begins = date == first;
        for (std::size_t of = 0; of < 2; ++of) {
            if (begins || units[of]->period(date) != units[of]->period(before))
                files[of].push_back(row(at(date, 0)));
            files[of].back().high = files[of].back().close = number;
        }
        if (!begins && chart.period(date) != chart.period(before)) last_days.push_back(number_of(before));
        before = date;
    }

    Script script(market);
    bool taken = script.set_symbol_facts(other, "timezone", "UTC") && script.set_symbol_facts(other, "session", "24x7")
        && script.set_symbol_facts(other, "type", "crypto")
        && script.set_symbol_feed(other, "1D", coin.data(), ends.data(), static_cast<int>(coin.size()));
    if (told == Told::weeks || told == Told::both)
        taken = taken && script.set_native_security_feed("1W", files[0].data(), static_cast<int>(files[0].size()));
    if (told == Told::months || told == Told::both)
        taken = taken && script.set_native_security_feed("1M", files[1].data(), static_cast<int>(files[1].size()));
    if (told == Told::hours)
        taken = taken && script.set_aux_security_feed(hours.data(), static_cast<int>(hours.size()), "60");
    if (taken) script.run(days.data(), static_cast<int>(days.size()), "1D", chart.timeframe);
    const auto name = std::string("[") + market.hours + ", a chart of " + chart.timeframe + ", "
        + told_names[static_cast<int>(told)] + (data_end ? ", the data end behind the day off" : "") + "] ";
    // The data can end inside one more chart bar.
    if (!taken || !script.last_error().empty() || script.rows.size() < last_days.size()) {
        std::cerr << "FAIL " << name << "expected at least " << last_days.size() << " chart bars, got "
                  << script.rows.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < last_days.size(); ++bar) {
        const auto& row = script.rows[bar];
        const double last_day = last_days[bar], right = last_day - 1;
        if (told == Told::hours && last_day < number_of(hours_from)) continue;
        if (row.last_day != last_day) {
            ok = false;
            std::cerr << "FAIL " << name << "chart bar " << bar + 1 << ": expected its last day to be date " << last_day
                      << ", got " << row.last_day << '\n';
        }
        for (std::size_t look = 0; look < looks; ++look) {
            if (row.shown[look] == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << look_names[look] << ", on chart bar " << bar + 1
                      << ", whose last day is date " << last_day << ": expected " << right << ", got "
                      << row.shown[look] << '\n';
        }
    }
    const std::string warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool warns = warnings.find("\"other_symbol_beside_unlisted_day\"") != std::string::npos;
    const bool names_it = warnings.find("\"days\":1,\"first_day\":\"2031-04-18\"") != std::string::npos;
    if (warns == (told == Told::hours) && names_it == warns) return ok;
    std::cerr << "FAIL " << name << "expected " << (told == Told::hours ? "a warning of 18 April alone" : "no warning")
              << ", got " << warnings << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const Chart& chart : charts)
            for (const bool data_end : {false, true})
                for (const Told told : {Told::weeks, Told::months, Told::both})
                    // A month in progress doesn't tell the date of a day behind a Friday off.
                    if (told != Told::months || !data_end || chart.timeframe[1] == 'M')
                        ok &= ends_with_its_last_day(market, chart, told, data_end);
        ok &= ends_with_its_last_day(market, charts[0], Told::hours, false);
    }
    return ok ? 0 : 1;
}

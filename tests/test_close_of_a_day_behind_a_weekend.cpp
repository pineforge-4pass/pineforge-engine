#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

// With hours such as 1500-0500,0845-1345 a trading day opens in the night in front of it, on the trading
// date before its own. So Monday's day opens on Friday at 15:00, and it closes on Monday at 13:45. On a
// chart of days Monday's bar shows that close, whatever its stamp is. time_close("2D") shows it on both
// bars of a pair of days that ends with a Monday, also asked from the chart bar before or behind, and
// time_close shows it inside a requested "2D". The pairs are counted from 1 January on. A day in front
// of its night, as in 0900-1500,1800-0230, closes with that night. A requested bar that ends with a Monday
// comes with its bar, also where no later one is known: in a live run and at the end of the data. So does
// a week that ends with the day of 25 hours on which the clocks go back, and so does each of them if the
// script asks for it only while it runs. The prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(Stamp year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }

constexpr Stamp new_year = on(2030, 1, 1), last_date = on(2030, 2, 8);  // a Tuesday, a Friday
constexpr Stamp first_read = on(2030, 1, 7);  // a Monday, the bars before it only lead up to it

constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // from Monday to Friday
Stamp next(Stamp date) {
    do ++date;
    while (!trades(date));
    return date;
}
Stamp before(Stamp date) {
    do --date;
    while (!trades(date));
    return date;
}
// The second date of the pair that holds `date`.
Stamp pair_end(Stamp date) {
    int earlier = 0;
    for (Stamp day = new_year; day < date; ++day) earlier += trades(day);
    return earlier % 2 ? date : next(date);
}

struct Market {
    const char* hours;
    bool night_first;   // the night opens the day of the next trading date, else it ends the day before it
    int opens, closes;  // in minutes from the midnight of the date on which it does so

    Stamp opening(Stamp date) const { return local(night_first ? before(date) : date, opens); }
    Stamp closing(Stamp date) const { return local(night_first ? date : date + 1, closes); }
};
constexpr Market markets[]{
    {"1500-0500,0845-1345:23456", true, 15 * 60, 13 * 60 + 45},
    {"1500-0500,0845-1345", true, 15 * 60, 13 * 60 + 45},
    {"1725-2300,0845-1345:23456", true, 17 * 60 + 25, 13 * 60 + 45},
    {"0900-1500,1800-0230:23456", false, 9 * 60, 2 * 60 + 30},
};

enum class Stamped { at_the_opening, at_midnight, at_midnight_utc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};

constexpr const char* names[]{"time_close", "time_close(\"D\")", "time_close(\"D\") one bar back",
                              "time_close(\"2D\")", "time_close(\"2D\") one bar back",
                              "time_close(\"2D\") one bar ahead", "time_close inside a requested \"2D\""};

struct Reader final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> reads;  // by chart bar, in the order of the names

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override {
        if (complete) requested_ = time_close();
    }
    void on_source_bar(const Bar& bar) override {
        const auto close = [&](const char* timeframe, int bars_back) {
            return bars_back ? pine_time_offset(bar.timestamp, bars_back, timeframe, "", "", 0, true)
                : pine_time_close(bar.timestamp, timeframe, "", "", session_timeframe(), syminfo_.timezone,
                                  syminfo_.session);
        };
        reads.push_back({time_close(), close("D", 0), close("D", 1), close("2D", 0), close("2D", 1),
                         close("2D", -1), requested_});
    }

private:
    Stamp requested_ = 0;
};

bool check(const Market& market, Stamped stamped, bool live) {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;
    for (Stamp date = new_year; date <= last_date; ++date) {
        if (!trades(date)) continue;
        const Stamp stamp = stamped == Stamped::at_the_opening ? market.opening(date)
            : stamped == Stamped::at_midnight ? local(date, 0) : date * 1440 * minute;
        const double price = 100 + static_cast<double>(rows.size());
        rows.push_back({price, price, price, price, 1, stamp});
        dates.push_back(date);
    }

    Reader reader;
    reader.set_syminfo_timezone("Etc/GMT-8");
    reader.set_syminfo_session(market.hours);
    bool ok = true;
    if (live) {
        constexpr std::size_t known = 3;
        ok = reader.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto row = known; ok && row < rows.size(); ++row) ok = reader.stream_push_bar(rows[row]);
        ok = ok && reader.stream_end(false);
    } else {
        reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
        ok = !reader.last_run_status();
    }
    const auto name = std::string(market.hours) + ", daily rows " + stamp_names[static_cast<int>(stamped)]
        + (live ? ", live" : ", over history");
    if (!ok || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    // Of a day in front of its night only the close of the day itself.
    const std::size_t compared = market.night_first ? std::size(names) : 3;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Stamp date = dates[i], end = pair_end(date);
        if (date < first_read) continue;
        const Stamp shown[]{date, date, before(date), end, pair_end(before(date)), pair_end(next(date)),
                            end == date ? date : before(date)};
        for (std::size_t n = 0; n < compared; ++n) {
            const Stamp want = market.closing(shown[n]), got = reader.reads[i][n];
            if (got == want) continue;
            ok = false;
            const auto of = native_calendar::native_civil_date(date);
            std::cerr << "FAIL [" << name << "] " << names[n] << " on the bar of " << of.year << '-' << of.month
                      << '-' << of.day << ": expected " << want << ", got " << got << '\n';
        }
    }
    return ok;
}

constexpr const char* periods[]{"W", "M", "3M"};
constexpr std::size_t period_count = std::size(periods);

// Daily rows, the last of which ends one of these periods. The openings are those of the last whole week,
// of the last whole month and of the last three whole ones.
struct Ending {
    const char* zone;
    const char* hours;
    std::vector<Stamp> days;
    std::array<Stamp, period_count> before, after;  // on the last row but one, and on the last one
};

// With a Monday, 30 September, a month ends, and with it three of them. Each opens with its first date
// that trades.
Ending with_a_monday(const Market& market) {
    Ending ending{"Etc/GMT-8", market.hours, {}, {}, {}};
    for (Stamp date = new_year; date <= on(2030, 9, 30); ++date)
        if (trades(date)) ending.days.push_back(market.opening(date));
    const Stamp week = market.opening(on(2030, 9, 23));
    ending.before = {week, market.opening(on(2030, 8, 1)), market.opening(on(2030, 4, 1))};
    ending.after = {week, market.opening(on(2030, 9, 2)), market.opening(on(2030, 7, 1))};
    return ending;
}

// Round the clock in New York a week ends with a Sunday of 25 hours, 3 November. Its rows open at midnight.
Ending with_a_long_day() {
    const auto midnight = [](Stamp date) { return (date * 24 + 4) * 60 * minute; };  // in summer
    Ending ending{"America/New_York", "24x7", {}, {}, {}};
    for (Stamp date = on(2030, 7, 1); date <= on(2030, 11, 3); ++date) ending.days.push_back(midnight(date));
    const Stamp month = midnight(on(2030, 10, 1)), months = midnight(on(2030, 7, 1));
    ending.before = {midnight(on(2030, 10, 21)), month, months};
    ending.after = {midnight(on(2030, 10, 28)), month, months};
    return ending;
}

// The openings of the last whole periods, of requests written in the script and of those made while it runs.
struct Periods final : source::PineStrategyHost {
    using Openings = std::array<Stamp, 2 * period_count>;
    std::vector<Openings> reads;  // by chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t n = 0; n < period_count; ++n)
            register_security_eval(static_cast<int>(n), periods[n], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown_[static_cast<std::size_t>(id)] = bar.timestamp;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t n = 0; n < period_count; ++n) {
            if (!made_[n]) made_[n].emplace(make_runtime_security_cursor(periods[n], false, false, false));
            const auto index = static_cast<std::uint64_t>(reads.size());
            made_[n]->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
                if (complete) shown_[period_count + n] = requested.timestamp;
            }, [] {});
        }
        reads.push_back(shown_);
    }

private:
    Openings shown_{};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, period_count> made_;
};

bool check_ending(const Ending& ending, bool live) {
    std::vector<Bar> rows;
    for (const Stamp opens : ending.days) rows.push_back({100, 100, 100, 100, 1, opens});
    Periods reader;
    reader.set_syminfo_timezone(ending.zone);
    reader.set_syminfo_session(ending.hours);
    bool ok = true;
    if (live) {
        constexpr std::size_t known = 3;
        ok = reader.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto row = known; ok && row < rows.size(); ++row) ok = reader.stream_push_bar(rows[row]);
        ok = ok && reader.stream_end(false);
    } else {
        reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
        ok = !reader.last_run_status();
    }
    const auto name = std::string(ending.hours) + (live ? ", live" : ", at the end of the data");
    if (!ok || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t n = 0; n < 2 * period_count; ++n)
        for (const bool on_last : {false, true}) {
            const Stamp want = (on_last ? ending.after : ending.before)[n % period_count];
            const Stamp got = reader.reads[rows.size() - (on_last ? 1 : 2)][n];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] the last whole \"" << periods[n % period_count] << '"'
                      << (n < period_count ? "" : " made by the script") << " on the last row"
                      << (on_last ? "" : " but one") << ": expected the one that opens at " << want << ", got "
                      << got << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    std::vector<Ending> endings{with_a_long_day()};
    // A Monday that closes with the night behind it can count for the next month.
    for (const Market& market : markets)
        if (market.night_first) endings.push_back(with_a_monday(market));
    bool ok = true;
    for (const Ending& ending : endings)
        for (const bool live : {false, true}) ok &= check_ending(ending, live);
    for (const Market& market : markets)
        for (const Stamped stamped : {Stamped::at_the_opening, Stamped::at_midnight, Stamped::at_midnight_utc}) {
            if (!market.night_first && stamped != Stamped::at_the_opening) continue;
            ok &= check(market, stamped, false);
            // At midnight of the exchange Friday's night still trades, and a stream would ask for a bar there.
            if (stamped != Stamped::at_midnight) ok &= check(market, stamped, true);
        }
    return ok ? 0 : 1;
}

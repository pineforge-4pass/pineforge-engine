#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A chart of days that a run joins from the rows of each hour shows the stamps of the exchange's
// own daily bars, where it has them. Stamped at midnight, by the exchange's clock or by UTC, such a
// bar carries only a date (docs/pages/timeframes.md). Behind a weekend, or behind a Monday off, that
// stamp lies days behind the last close and still ahead of the opening of its own session. The bar
// is its own day's all the same: time_close is the close of its date, time("W") the opening of the
// first day of its week, timeframe.change("W") comes with that day, and ta.vwap, which begins anew
// with each day, is the bar's own price. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// Three weeks from Monday, the 2nd of January. Nothing trades on Monday, the 16th.
constexpr int first_date = 2, last_date = 20, monday_off = 16;
constexpr Stamp midnight_utc(int date) { return native_calendar::native_civil_days(2034, 1, date) * 1440 * minute; }
constexpr bool trades(int date) { return (date - first_date) % 7 < 5 && date != monday_off; }
constexpr int week(int date) { return (date - first_date) / 7; }

struct Market {
    const char* name;
    const char* zone;
    const char* hours;
    int behind_utc;     // the exchange's midnight, in minutes behind that of UTC
    int opens, closes;  // in minutes from that midnight

    constexpr Stamp at(int date, int minutes) const { return midnight_utc(date) + (behind_utc + minutes) * minute; }
};
constexpr Market markets[]{
    {"a day market", "UTC", "0600-1800:23456", 0, 360, 1080},
    {"early and late bars", "America/New_York", "0400-2000:23456", 300, 240, 1200},
};

enum Stamped { at_the_opening, at_midnight, at_midnight_utc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};

struct Shown {
    Stamp closes = 0, week_opens = 0;
    bool new_week = false;
    double average = 0;
};

struct Reader final : source::PineStrategyHost {
    std::vector<Shown> bars;

private:
    ta::VWAP average_;
    Stamp before_ = 0;  // the stamp of the bar before

    void on_source_bar(const Bar& bar) override {
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        Shown now;
        now.closes = time_close();
        now.week_opens = pine_time(bar.timestamp, "W", "", "", script_tf_, tz, session);
        now.new_week = before_ && tf_change(before_, bar.timestamp, "W", tz, session);
        now.average = average_.compute(bar.close, bar.volume, bar.timestamp, tz, session);
        bars.push_back(now);
        before_ = bar.timestamp;
    }
};

// `listed`: the run is told that the Monday is off. Otherwise only its bars are missing.
bool check(const Market& market, Stamped stamped, bool listed) {
    std::vector<Bar> rows, days;
    std::vector<int> dates;
    for (int date = first_date; date <= last_date; ++date) {
        if (!trades(date)) continue;
        const double price = 100 + date;
        for (int at = market.opens; at < market.closes; at += 60)
            rows.push_back({price, price, price, price, 1, market.at(date, at)});
        days.push_back({price, price, price, price, 1, stamped == at_midnight_utc ? midnight_utc(date)
                            : market.at(date, stamped == at_midnight ? 0 : market.opens)});
        dates.push_back(date);
    }
    Reader reader;
    reader.set_syminfo_timezone(market.zone);
    reader.set_syminfo_session(market.hours);
    bool ok = reader.set_native_security_feed("D", days.data(), static_cast<int>(days.size()))
        && (!listed || reader.add_session_holiday(20340100 + monday_off));
    if (ok) reader.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    const auto name = std::string(market.name) + ", " + stamp_names[stamped] + (listed ? ", the Monday off listed" : "");
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.bars.size() != dates.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << dates.size() << " bars without an error, got "
                  << reader.bars.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    int first = first_date;  // that trades in the week
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const int date = dates[i];
        const bool begins = i > 0 && week(dates[i - 1]) != week(date);
        if (begins) first = date;
        const auto same = [&](const char* what, auto want, auto got) {
            if (got == want) return;
            std::cerr << "FAIL " << name << ", " << what << " on 2034-1-" << date << ": expected " << want << ", got "
                      << got << '\n';
            ok = false;
        };
        const auto& bar = reader.bars[i];
        same("time_close", market.at(date, market.closes), bar.closes);
        same("time(\"W\")", market.at(first, market.opens), bar.week_opens);
        same("timeframe.change(\"W\")", begins, bar.new_week);
        same("ta.vwap", 100.0 + date, bar.average);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const auto stamped : {at_the_opening, at_midnight, at_midnight_utc}) {
            // At UTC both midnights are one.
            if (stamped == at_midnight && !market.behind_utc) continue;
            for (const bool listed : {false, true}) ok &= check(market, stamped, listed);
        }
    return ok ? 0 : 1;
}

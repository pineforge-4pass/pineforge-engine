#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// time_close("W") and time_close("M") on a daily chart whose bars are stamped at midnight. Such a
// stamp, by the exchange's clock or by UTC, lies before the opening of its day. The first bar of a
// week or a month belongs to that week or month all the same, also when the last trading day
// before it was short or off: it doesn't show the end of the period that is over. The run can be
// told that day alone or be given the list of all its trading days, and it goes over history or
// live. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }

// Friday, 28 November 2031, is the last trading day of its week and of its month.
constexpr Stamp friday = on(2031, 11, 28);
constexpr Stamp first_row = on(2031, 11, 3), last_row = on(2031, 12, 12), last_listed = on(2032, 1, 9);

// New York is five hours behind UTC from the 3rd of November on.
constexpr Stamp local(Stamp date, int hours, int minutes = 0) {
    return (date * 1440 + (hours + 5) * 60 + minutes) * minute;
}

enum Friday { Short, Off };
constexpr const char* friday_names[]{"the last Friday closes at 13:00", "the last Friday is off"};
enum Listed { ThatDay, AllDays };
constexpr const char* list_names[]{"that day listed", "all trading days listed"};
enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};
constexpr const char* periods[]{"W", "M"};

// From Monday, 0, to Sunday.
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }
constexpr bool trades(Friday kind, Stamp date) { return weekday(date) < 5 && !(kind == Off && date == friday); }
constexpr Stamp close_of(Friday kind, Stamp date) { return local(date, kind == Short && date == friday ? 13 : 16); }

// The close of the last trading day of the week or the month that holds `date`.
Stamp expected(Friday kind, Stamp date, std::size_t period) {
    const auto month = [](Stamp of) { return native_calendar::native_civil_date(of).month; };
    auto last = date;
    for (auto next = date + 1; period == 0 ? weekday(next) != 0 : month(next) == month(date); ++next)
        if (trades(kind, next)) last = next;
    return close_of(kind, last);
}

struct Reader final : source::PineStrategyHost {
    std::vector<std::array<Stamp, 2>> closes;

    void on_source_bar(const Bar& bar) override {
        std::array<Stamp, 2> now{};
        for (std::size_t i = 0; i < now.size(); ++i)
            now[i] = pine_time_close(bar.timestamp, periods[i], "", "", script_tf_, syminfo_.timezone,
                                     syminfo_.session);
        closes.push_back(now);
    }
};

bool check(Friday kind, Listed listed, Stamped stamped, bool live) {
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    for (auto date = first_row; date <= last_row; ++date) {
        if (!trades(kind, date)) continue;
        dates.push_back(date);
        const double price = 100 + static_cast<double>(rows.size());
        rows.push_back({price, price, price, price, 1, stamped == AtMidnightUtc ? date * 1440 * minute
                            : stamped == AtMidnight ? local(date, 0) : local(date, 9, 30)});
    }

    Reader reader;
    reader.set_syminfo_timezone("America/New_York");
    reader.set_syminfo_session("0930-1600:23456");
    bool ok = false;
    if (listed == AllDays) {
        SessionDates days;
        for (auto date = first_row; date <= last_listed; ++date)
            if (trades(kind, date)) days.emplace_back(local(date, 9, 30), close_of(kind, date));
        ok = reader.set_symbol_calendar(std::move(days));
    } else {
        ok = kind == Short ? reader.add_session_correction(20311128, "0930-1300")
                           : reader.add_session_holiday(20311128);
    }
    if (ok && live) {
        constexpr std::size_t known = 5;
        ok = reader.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto row = known; ok && row < rows.size(); ++row) ok = reader.stream_push_bar(rows[row]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    }
    const auto name = std::string(friday_names[kind]) + ", " + list_names[listed] + ", " + stamp_names[stamped]
        + (live ? ", live" : ", over history");
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.closes.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars without an error, got "
                  << reader.closes.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < std::size(periods); ++i)
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const auto want = expected(kind, dates[row], i), got = reader.closes[row][i];
            if (got == want) continue;
            const auto date = native_calendar::native_civil_date(dates[row]);
            std::cerr << "FAIL " << name << ", time_close(\"" << periods[i] << "\") on the bar of " << date.year << '-'
                      << date.month << '-' << date.day << ": expected " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Friday kind : {Short, Off})
        for (const Listed listed : {ThatDay, AllDays})
            for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc}) {
                ok &= check(kind, listed, stamped, false);
                // A live run has to be told each day off by itself.
                if (kind == Short || listed == ThatDay) ok &= check(kind, listed, stamped, true);
            }
    return ok ? 0 : 1;
}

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
// live. With timeframe_bars_back each bar shows the end of the first and of the second period
// before its own, also around a Monday that is off or opens late. The dates and the prices are
// made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }

// Friday, 28 November 2031, is the last trading day of its week and of its month.
constexpr Stamp friday = on(2031, 11, 28), monday = friday - 4;
constexpr Stamp first_row = on(2031, 11, 3), last_row = on(2031, 12, 12), last_listed = on(2032, 1, 9);

// New York is five hours behind UTC from the 3rd of November on.
constexpr Stamp local(Stamp date, int hours, int minutes = 0) {
    return (date * 1440 + (hours + 5) * 60 + minutes) * minute;
}

enum Week { Short, Off, Usual, LateMonday, MondayOff };
constexpr const char* week_names[]{"the last Friday closes at 13:00", "the last Friday is off", "a usual last week",
                                   "the last Monday opens at 11:00", "the last Monday is off"};
enum Listed { ThatDay, AllDays };
constexpr const char* list_names[]{"that day listed", "all trading days listed"};
enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};
constexpr const char* periods[]{"W", "M"};

// From Monday, 0, to Sunday.
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }
constexpr bool trades(Week kind, Stamp date) {
    return weekday(date) < 5 && !(kind == Off && date == friday) && !(kind == MondayOff && date == monday);
}
constexpr Stamp close_of(Week kind, Stamp date) { return local(date, kind == Short && date == friday ? 13 : 16); }

// The close of the last trading day of the week or the month that holds `date`, or of the one that
// lies `back` before it. 0 where that one began before the rows.
Stamp expected(Week kind, Stamp date, std::size_t period, int back) {
    const auto first_of = [&](Stamp of) {
        return of - (period == 0 ? weekday(of) : native_calendar::native_civil_date(of).day - 1);
    };
    auto first = first_of(date);
    for (; back > 0; --back) first = first_of(first - 1);
    if (first < on(2031, 11, 1)) return 0;
    auto last = first_of(first + (period == 0 ? 7 : 31)) - 1;
    while (!trades(kind, last)) --last;
    return close_of(kind, last);
}

struct Reader final : source::PineStrategyHost {
    using Answers = std::array<std::array<Stamp, 3>, 2>;  // by period and periods back
    explicit Reader(const std::vector<Answers>& wanted) : wanted_(wanted) {}
    std::vector<Answers> closes;  // by row

    void on_source_bar(const Bar& bar) override {
        Answers now{};
        for (std::size_t i = 0; i < now.size(); ++i) {
            now[i][0] = pine_time_close(bar.timestamp, periods[i], "", "", script_tf_, syminfo_.timezone,
                                        syminfo_.session);
            for (int back = 1; back < 3; ++back)
                if (closes.size() < wanted_.size() && wanted_[closes.size()][i][static_cast<std::size_t>(back)])
                    now[i][static_cast<std::size_t>(back)] =
                        pine_time_offset(bar.timestamp, 0, periods[i], "", "", back, true);
        }
        closes.push_back(now);
    }

private:
    const std::vector<Answers>& wanted_;
};

bool check(Week kind, Listed listed, Stamped stamped, bool live) {
    // The periods before are asked beside the usual last Friday, and for a third month.
    const bool asks_before = kind >= Usual;
    std::vector<Stamp> dates;
    std::vector<Reader::Answers> wanted;
    std::vector<Bar> rows;
    for (auto date = first_row; date <= (asks_before ? last_listed : last_row); ++date) {
        if (!trades(kind, date)) continue;
        dates.push_back(date);
        wanted.emplace_back();
        for (std::size_t i = 0; i < std::size(periods); ++i)
            for (int back = 0; back < (asks_before ? 3 : 1); ++back)
                wanted.back()[i][static_cast<std::size_t>(back)] = expected(kind, date, i, back);
        const double price = 100 + static_cast<double>(rows.size());
        const auto opens = kind == LateMonday && date == monday ? local(date, 11) : local(date, 9, 30);
        rows.push_back({price, price, price, price, 1, stamped == AtMidnightUtc ? date * 1440 * minute
                            : stamped == AtMidnight ? local(date, 0) : opens});
    }

    Reader reader(wanted);
    reader.set_syminfo_timezone("America/New_York");
    reader.set_syminfo_session("0930-1600:23456");
    bool ok = kind == Usual;
    if (listed == AllDays) {
        SessionDates days;
        for (auto date = first_row; date <= last_listed; ++date)
            if (trades(kind, date)) days.emplace_back(local(date, 9, 30), close_of(kind, date));
        ok = reader.set_symbol_calendar(std::move(days));
    } else if (!ok) {
        ok = kind == Short   ? reader.add_session_correction(20311128, "0930-1300")
            : kind == Off    ? reader.add_session_holiday(20311128)
            : kind == MondayOff ? reader.add_session_holiday(20311124)
                                : reader.add_session_correction(20311124, "1100-1600");
    }
    if (ok && live) {
        constexpr std::size_t known = 5;
        ok = reader.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto row = known; ok && row < rows.size(); ++row) ok = reader.stream_push_bar(rows[row]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    }
    const auto name = std::string(week_names[kind]) + ", " + (kind == Usual ? "nothing listed" : list_names[listed])
        + ", " + stamp_names[stamped] + (live ? ", live" : ", over history");
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.closes.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars without an error, got "
                  << reader.closes.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < std::size(periods); ++i)
        for (std::size_t back = 0; back < wanted.front()[i].size(); ++back)
            for (std::size_t row = 0; row < rows.size(); ++row) {
                const auto want = wanted[row][i][back], got = reader.closes[row][i][back];
                if (got == want || !want) continue;
                const auto date = native_calendar::native_civil_date(dates[row]);
                std::cerr << "FAIL " << name << ", time_close(\"" << periods[i] << "\", timeframe_bars_back = "
                          << back << ") on the bar of " << date.year << '-' << date.month << '-' << date.day
                          << ": expected " << want << ", got " << got << '\n';
                ok = false;
                break;
            }
    return ok;
}

// Several weeks or months, on a chart of days that the run joins from hours, with the exchange's own
// days beside it. These can end inside the quarter, two of whose months begin on a Saturday here. And
// they can be stamped at the regular opening, behind the first early hours. Each bar shows the end of
// the first and of the second period before its own, as the calendar has it.
struct Beside {
    const char *name, *period, *hours;
    int opens, closes, stamped;  // in UTC
    Stamp last_day, last_official;
    std::array<Stamp, 2> before;  // the last trading dates of these two periods
};
constexpr Beside beside[]{
    {"a file that ends inside the quarter", "3M", "0900-1500:23456", 9, 15, 9, on(2031, 3, 4), on(2031, 3, 10),
     {on(2030, 12, 31), on(2030, 9, 30)}},
    {"a file stamped at the regular opening", "2W", "0600-1800:23456", 6, 18, 9, on(2031, 1, 17), on(2031, 3, 10),
     {on(2031, 1, 3), on(2030, 12, 20)}},
};

struct Joined final : source::PineStrategyHost {
    const Beside& market;
    std::vector<std::array<Stamp, 2>> closes;  // by chart bar
    explicit Joined(const Beside& one) : market(one) {}
    void on_source_bar(const Bar& bar) override {
        closes.push_back({pine_time_offset(bar.timestamp, 0, market.period, "", "", 1, true),
                          pine_time_offset(bar.timestamp, 0, market.period, "", "", 2, true)});
    }
};

bool check(const Beside& market) {
    std::vector<Bar> rows, official;
    std::vector<Stamp> dates;
    for (auto date = on(2031, 1, 6); date <= market.last_official; ++date) {
        if (weekday(date) > 4) continue;
        const double price = 100 + static_cast<double>(official.size());
        official.push_back({price, price, price, price, 1, (date * 24 + market.stamped) * 60 * minute});
        if (date > market.last_day) continue;
        dates.push_back(date);
        for (int hour = market.opens; hour < market.closes; ++hour)
            rows.push_back({price, price, price, price, 1, (date * 24 + hour) * 60 * minute});
    }
    Joined script(market);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    bool ok = script.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (ok) script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    if (!ok || !script.last_error().empty() || script.closes.size() != dates.size()) {
        std::cerr << "NOT COMPARED " << market.name << ": expected " << dates.size() << " bars without an error, got "
                  << script.closes.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t back = 0; back < 2; ++back)
        for (std::size_t bar = 0; bar < dates.size(); ++bar) {
            const auto want = (market.before[back] * 24 + market.closes) * 60 * minute, got = script.closes[bar][back];
            if (got == want) continue;
            const auto date = native_calendar::native_civil_date(dates[bar]);
            std::cerr << "FAIL " << market.name << ", time_close(\"" << market.period << "\", timeframe_bars_back = "
                      << back + 1 << ") on the bar of " << date.year << '-' << date.month << '-' << date.day
                      << ": expected " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : beside) ok &= check(market);
    for (const Week kind : {Short, Off})
        for (const Listed listed : {ThatDay, AllDays})
            for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc}) {
                ok &= check(kind, listed, stamped, false);
                // A live run has to be told each day off by itself.
                if (kind == Short || listed == ThatDay) ok &= check(kind, listed, stamped, true);
            }
    for (const Week kind : {Usual, MondayOff})
        for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc})
            for (const bool live : {false, true}) ok &= check(kind, ThatDay, stamped, live);
    ok &= check(LateMonday, ThatDay, AtTheOpening, false);
    return ok ? 0 : 1;
}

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
}  // namespace

int main() {
    bool ok = true;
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

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include "../src/native_calendar_memo.hpp"
#include "../src/timezone.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// What the calendar says about an ordinary day is looked up once, not again for
// each of its bars: for timeframe.change("D") and that of a week or a month, for
// time("D"), time("W") and time("M"), for the day of ta.vwap, for a daily request
// that is built from finer bars, and for the finer bars that a chart of days or
// weeks shares out among its own. Where a day has only two bars, nothing is worked
// out for a third one, and ta.vwap reads the date that the first one found. A symbol
// that lists a holiday and a short day in each month needs no more lookups than one
// that lists none. On a date that the hours leave out, such as a Saturday that trades,
// the bars of one window are alike from the second one on. The hours, dates and prices
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day_ms = 1440 * minute;
constexpr Stamp monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr std::size_t bars_a_day = 24;       // of 15 minutes, from 09:00 to 15:00

// The chart has bars of 15 minutes. The finer ones have 5: the chart is built
// from them, or they lie beside it.
enum Shape { Change, FinerInput, FinerFeed, LongerChange, Openings, Average };

const char* name_of(Shape shape) {
    switch (shape) {
        case Change: return "timeframe.change";
        case FinerInput: return "finer input";
        case FinerFeed: return "finer feed";
        case LongerChange: return "timeframe.change of a day, a week and a month";
        case Openings: return "time of a day, a week and a month";
        case Average: return "ta.vwap";
    }
    return "";
}

class Host final : public source::PineStrategyHost {
public:
    explicit Host(Shape asked, const char* chart = "15") : shape_(asked), chart_(chart) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

    // The 25th of each month is off and the 26th ends at noon, December first.
    bool list_dates() {
        bool ok = true;
        for (int month = 12; month > 0; --month) {
            const int date = 20300000 + month * 100;
            ok = add_session_holiday(date + 25) && add_session_correction(date + 26, "0900-1200") && ok;
        }
        return ok;
    }

    int days = 0;                        // the days that began, or the completed daily bars
    int longer = 0;                      // the weeks and months that began
    std::vector<std::uint64_t> lookups;  // as each bar of the chart begins its calculation
    std::vector<std::uint64_t> asked;    // in each calculation

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (shape_ == FinerInput || shape_ == FinerFeed) register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override { days += complete; }
    void on_source_bar(const Bar& bar) override {
        lookups.push_back(tz_util::ZoneRestoreScope::calendar_lookups_for_test);
        const auto change = [&](const char* tf) {
            return last_ && tf_change(last_, bar.timestamp, tf, syminfo_.timezone, syminfo_.session);
        };
        if (shape_ == Change) days += change("D");
        if (shape_ == LongerChange) {
            days += change("D");
            longer += change("W");
            longer += change("M");
        }
        if (shape_ == Openings) {
            const auto opening = [&](const char* tf, Stamp& before) {
                const Stamp now = pine_time(bar.timestamp, tf, "", "", chart_, syminfo_.timezone, syminfo_.session);
                return now != std::exchange(before, now);
            };
            days += opening("D", opened_[0]);
            longer += opening("W", opened_[1]);
            longer += opening("M", opened_[2]);
        }
        if (shape_ == Average) {
            // The price is the number of the bar: only the first of a day is its own average.
            const auto price = static_cast<double>(lookups.size());
            days += average_.compute(price, 1, bar.timestamp, syminfo_.timezone, syminfo_.session) == price;
        }
        last_ = bar.timestamp;
        asked.push_back(tz_util::ZoneRestoreScope::calendar_lookups_for_test - lookups.back());
    }

    const Shape shape_;
    const char* const chart_;
    Stamp last_ = 0, opened_[3] = {};
    ta::VWAP average_;
};

// Three weeks from Monday to Friday, far from the listed dates.
std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    for (int date = 0; date < 19; ++date) {
        if (date % 7 > 4) continue;
        for (int time = 9 * 60; time < 15 * 60; time += minutes)
            bars.push_back({100, 100, 100, 100, 1, monday + date * day_ms + time * minute});
    }
    return bars;
}

// The lookups from the second bar of the second Wednesday to the last but one. What
// a script asks for by itself is worked out for the day at its second bar: from the
// third one there.
std::optional<std::uint64_t> count(Shape shape, bool lists) {
    const auto chart = bars_of(15), finer = bars_of(5);
    const int finer_count = static_cast<int>(finer.size());
    Host host(shape);
    bool ok = !lists || host.list_dates();
    if (shape == FinerFeed) ok = host.set_aux_security_feed(finer.data(), finer_count, "5") && ok;
    if (ok && shape == FinerInput) host.run(finer.data(), finer_count, "5", "15");
    else if (ok) host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    const bool asks_longer = shape == LongerChange || shape == Openings;
    if (!ok || host.last_run_status() != 0 || !host.last_error().empty()
        || host.lookups.size() != chart.size() || host.days < 14 || (asks_longer && host.longer < 2)) {
        std::cerr << "NOT COMPARED " << name_of(shape) << (lists ? ", dates listed" : ", no dates") << ": expected "
                  << chart.size() << " bars, 14 days or more" << (asks_longer ? ", two weeks or more" : "")
                  << " and no error, got " << host.lookups.size() << " bars, " << host.days << " days, " << host.longer
                  << " weeks and months, '" << host.last_error() << "'\n";
        return std::nullopt;
    }
    constexpr std::size_t wednesday = 7 * bars_a_day;
    return host.lookups[wednesday + bars_a_day - 2] - host.lookups[wednesday + (shape >= LongerChange ? 2 : 1)];
}

// A chart of four hours has two bars a day. No third one reads what the second could
// work out for the day. It needs one lookup more than the first, to see just that,
// and none for the date alone.
bool two_bars_a_day(Shape shape) {
    const auto chart = bars_of(240);
    Host host(shape, "240");
    host.run(chart.data(), static_cast<int>(chart.size()), "240", "240");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.asked.size() != chart.size() || host.days < 14) {
        std::cerr << "NOT COMPARED " << name_of(shape) << ", two bars a day: expected " << chart.size()
                  << " bars, 14 days or more and no error, got " << host.asked.size() << " bars, " << host.days
                  << " days, '" << host.last_error() << "'\n";
        return false;
    }
    constexpr std::size_t wednesday = 7 * 2;
    const auto first = host.asked[wednesday], second = host.asked[wednesday + 1];
    const auto most = shape == Average ? 0 : first + 1;
    if (first && second <= most) return true;
    std::cerr << "FAIL " << name_of(shape) << ", two bars a day: expected lookups for the first bar and at most " << most
              << " for the second, got " << first << " and " << second << '\n';
    return false;
}

// The bars of one window on a date that the hours leave out, behind one of the Friday before. None behind the
// first begins a session, and none is an early or a late one.
bool left_out_window(const char* session, Stamp opens, Stamp closes) {
    std::vector<Bar> bars{{100, 100, 100, 100, 1, monday + 4 * day_ms + 10 * 60 * minute}};
    for (Stamp at = opens; at < closes; at += 15 * minute) bars.push_back({100, 100, 100, 100, 1, at});
    Host host(Change);
    host.set_syminfo_session(session);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.lookups.size() != bars.size()) {
        std::cerr << "NOT COMPARED a date that " << session << " leaves out: expected " << bars.size()
                  << " bars and no error, got " << host.lookups.size() << " bars, '" << host.last_error() << "'\n";
        return false;
    }
    auto lookups = host.lookups.back() - host.lookups[2];
    for (std::size_t i = 2; i + 1 < bars.size(); ++i) lookups -= host.asked[i];  // by the script
    if (!lookups) return true;
    std::cerr << "FAIL a date that " << session << " leaves out: expected no lookup of the run's own behind the second bar"
              << " of the window, got " << lookups << '\n';
    return false;
}

enum Dates { None, Listed, OnFile };

const char* name_of(Dates dates) { return dates == None ? "no dates" : dates == Listed ? "dates listed" : "days on file"; }

// The lookups before the first bar of a chart of days or weeks. No request reads
// the finer bars beside it, but the run finds the chart bar of each.
std::optional<std::uint64_t> count_before(const char* chart_tf, int minutes, Dates dates) {
    const auto finer = bars_of(minutes);
    std::vector<Bar> chart;
    internal::TradingSessions::Values days;
    for (const auto& bar : bars_of(6 * 60)) {  // one a day
        days.emplace_back(bar.timestamp, bar.timestamp + 6 * 60 * minute);
        if (chart_tf[1] == 'D' || (bar.timestamp - monday) % (7 * day_ms) < day_ms) chart.push_back(bar);
    }
    Host host(Change);
    bool ok = dates != Listed || host.list_dates();
    if (dates == OnFile) ok = host.set_symbol_calendar(internal::TradingSessions(std::move(days)));
    ok = host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), std::to_string(minutes)) && ok;
    const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
    if (ok) host.run(chart.data(), static_cast<int>(chart.size()), chart_tf, chart_tf);
    if (ok && host.last_run_status() == 0 && host.last_error().empty() && host.lookups.size() == chart.size())
        return host.lookups.front() - before;
    std::cerr << "NOT COMPARED finer bars of " << chart_tf << ", " << name_of(dates) << ": expected " << chart.size()
              << " bars and no error, got " << host.lookups.size() << " bars, '" << host.last_error() << "'\n";
    return std::nullopt;
}

// The last regular session is Friday, January 12. Looking back from the 22nd
// crosses the closed days one minute at a time, outside the chart's history.
class WeeklyReader final : public source::PineStrategyHost {
public:
    Stamp open = 0, close = 0;
    std::uint64_t lookups = 0;
    int seen = 0;

private:
    void on_source_bar(const Bar& bar) override {
        // Bind the ordinary hours so reading them every minute does not count
        // as a fresh calendar lookup. Searches of the date lists still count.
        internal::CalendarBinding binding;
        const native_calendar::CalendarUse use(binding, syminfo_.session, syminfo_.timezone);
        const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
        open = pine_time_offset(bar.timestamp, 0, "W", "24x7", "UTC", 2, false);
        close = pine_time_offset(bar.timestamp, 0, "W", "24x7", "UTC", 2, true);
        lookups = tz_util::ZoneRestoreScope::calendar_lookups_for_test - before;
        ++seen;
    }
};

bool weeks_back(bool listed) {
    constexpr Stamp first = native_calendar::native_civil_days(2024, 1, 1) * day_ms;
    const Bar bar{100, 100, 100, 100, 1, first + 21 * day_ms + 12 * 60 * minute};
    WeeklyReader host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0930-1600:23456#20240113/x");
    if (listed && (!host.add_session_holiday(20240115) || !host.add_session_holiday(20240117))) {
        std::cerr << "NOT COMPARED weeks back: expected two accepted holidays, got a refusal\n";
        return false;
    }
    host.run(&bar, 1, "1", "1");
    const auto* which = listed ? "with holidays" : "without holidays";
    if (host.seen != 1 || host.last_run_status() || !host.last_error().empty() || !host.lookups) {
        std::cerr << "NOT COMPARED weeks back " << which << ": bars " << host.seen << "/1, status "
                  << host.last_run_status() << "/0, error '" << host.last_error() << "'/empty, lookups "
                  << host.lookups << "/at least one\n";
        return false;
    }
    // The two preceding traded weeks end with January 12 and 5. On a minute
    // chart the 24x7 week of the 5th runs from Monday midnight to the next.
    if (host.open != first || host.close != first + 7 * day_ms) {
        std::cerr << "FAIL weeks back " << which << ": expected " << first << " to " << first + 7 * day_ms
                  << ", got " << host.open << " to " << host.close << '\n';
        return false;
    }
    // Allow several lookups per date for each question, far fewer than one
    // per minute of even a single holiday.
    constexpr std::uint64_t most = 2 * 21 * 10;
    if (host.lookups <= most) return true;
    std::cerr << "FAIL weeks back " << which << ": expected at most " << most
              << " calendar lookups, got " << host.lookups << '\n';
    return false;
}

bool changed_dates() {
    // The only date with hours is Tuesday the 16th, but its hours name only
    // Mondays. The correction for Monday the 15th names only Tuesdays.
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "x#20240116/0930-1600:2#20240117/x";
    symbol.session_holidays = {20240115};
    symbol.session_corrections.emplace_back(20240115, "0900-1200:3");
    const auto hours = native_calendar::parse_session(symbol.session, symbol.timezone);
    if (!hours) {
        std::cerr << "NOT COMPARED closed calendar: expected readable hours, got '" << symbol.session << "'\n";
        return false;
    }
    internal::EarlyOpenings owner;
    owner.hours = &*hours;
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol, &owner);
    constexpr Stamp jan15 = native_calendar::native_civil_days(2024, 1, 15) * day_ms;
    const auto check = [&](Stamp want_open, Stamp want_close) {
        const tz_util::ZoneRestoreScope call;
        const auto at = jan15 + 10 * 60 * minute;
        const auto open = timeframe_time(at, "D", "", "", "1", symbol.timezone, symbol.session);
        const auto close = timeframe_time_close(at, "D", "", "", "1", symbol.timezone, symbol.session);
        if (open == want_open && close == want_close) return true;
        std::cerr << "FAIL changed dates: expected " << want_open << " to " << want_close
                  << ", got " << open << " to " << close << '\n';
        return false;
    };
    // No trading day at all. In the next call the same list, in the same
    // place, gives Monday its own hours, which take priority over a holiday.
    if (!check(na<Stamp>(), na<Stamp>())) return false;
    symbol.session_corrections.front().second = "0900-1200:2";
    return check(jan15 + 9 * 60 * minute, jan15 + 12 * 60 * minute);
}
}  // namespace

int main() {
    // A bar can ask nine questions of its day: one lookup for each of them at most.
    constexpr std::uint64_t most = 9;
    bool ok = true;
    ok &= weeks_back(false);
    ok &= weeks_back(true);
    ok &= changed_dates();
    for (const auto shape : {Change, FinerInput, FinerFeed, LongerChange, Openings, Average}) {
        const auto plain = count(shape, false), listed = count(shape, true);
        if (plain && listed && *plain <= most && *listed <= *plain) continue;
        ok = false;
        if (!plain || !listed) continue;
        std::cerr << "FAIL " << name_of(shape) << ": expected at most " << most
                  << " lookups for the bars of a day and no more with listed dates, got " << *plain << " and "
                  << *listed << '\n';
    }
    for (const auto shape : {LongerChange, Openings, Average}) ok = two_bars_a_day(shape) && ok;
    // A Saturday, and the night from Sunday to Monday.
    constexpr Stamp saturday = monday + 5 * day_ms, sunday = saturday + day_ms;
    ok &= left_out_window("0900-1500:23456", saturday + 540 * minute, saturday + 900 * minute);
    ok &= left_out_window("1900-0745,0830-1320:23456", sunday + 1140 * minute, sunday + 1905 * minute);
    for (const char* chart : {"1D", "1W"}) {
        for (const auto dates : {None, Listed, OnFile}) {
            const auto few = count_before(chart, 30, dates), many = count_before(chart, 1, dates);
            if (few && many && *many <= *few) continue;
            ok = false;
            if (!few || !many) continue;
            std::cerr << "FAIL finer bars of " << chart << ", " << name_of(dates) << ": expected no more than the "
                      << *few << " lookups of bars of half an hour for bars of a minute, got " << *many << '\n';
        }
    }
    return ok ? 0 : 1;
}

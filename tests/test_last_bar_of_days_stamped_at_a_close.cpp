#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// "A share's bar stamped at 16:00 is that of the day which ends there" (docs/pages/mtf.md), and the bar ends at this
// stamp. So the last bar of a file shows the same weeks and months as the one of a file with the same days stamped at
// 09:30. Where the file stops inside a week, a month or two weeks, a request without lookahead shows the one before,
// and not the exchange's own bar, whose prices are those of days to come. The last bar ends a week where the next day
// that trades lies behind it: on a Friday, on the Thursday before a day off and on a Saturday that trades. A file
// that stamps each day at the close in front of it keeps its weeks: Friday's bar, stamped on Thursday, ends one. The
// dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }

// The files begin with a Monday, the first day of a week, of a month and of two weeks, which count from the year's
// first Monday. They stop on each day from a Monday to the second Friday behind it, with the end of April in between.
constexpr Stamp first_monday = on(1, 7), first = on(4, 1), stops_from = on(4, 22), stops_until = on(5, 3);
constexpr Stamp friday = on(4, 26), saturday = on(4, 27);

enum Told { nothing, friday_off, all_days, all_days_with_a_saturday };
constexpr const char* told_names[]{"nothing told", "a Friday told as a day off", "all days listed, a Friday off",
                                   "all days listed, with a Saturday"};
constexpr bool trades(Stamp date, Told told) {
    if (date == friday && (told == friday_off || told == all_days)) return false;
    return (date + 3) % 7 < 5 || (date == saturday && told == all_days_with_a_saturday);
}

enum Stamps { at_the_opening, at_the_close, at_the_close_before };
constexpr const char* stamp_names[]{"at 09:30", "at 16:00", "at 16:00 of the day before"};

constexpr const char* timeframes[]{"W", "M", "2W"};
// Names the week, the month or the two weeks of a date.
Stamp period(std::size_t request, Stamp date) {
    if (request == 1) return static_cast<Stamp>(native_calendar::native_civil_date(date).month);
    return (date - first_monday) / (request ? 14 : 7);
}

// The numbers of a requested bar's first and last day, from 1 on. Zeros stand for no bar.
struct Shown {
    int first = 0, last = 0;
    bool operator!=(const Shown& other) const { return first != other.first || last != other.last; }
};
using Look = std::array<Shown, std::size(timeframes)>;
std::string words(const Shown& bar) {
    return bar.last ? "the days " + std::to_string(bar.first) + " to " + std::to_string(bar.last) : "nothing";
}

struct Reader final : source::PineStrategyHost {
    std::vector<Look> reads;  // on each day

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(timeframes); ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = {static_cast<int>(bar.open), static_cast<int>(bar.close)};
    }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    Look now_{};
};

bool check(Told told, Stamp stops, Stamps stamps, bool official) {
    std::vector<Stamp> dates;  // that trade from the file's first day on, also those behind its last one
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Bar> rows;
    for (Stamp date = on(1, 1); date < on(8, 1); ++date) {
        if (!trades(date, told)) continue;
        const Stamp midnight = date * 24 * hour, opens = midnight + 19 * hour / 2, closes = midnight + 16 * hour;
        list.emplace_back(opens, closes);
        if (date < first) continue;
        dates.push_back(date);
        const auto number = static_cast<double>(dates.size());
        const Stamp stamp = stamps == at_the_opening ? opens : stamps == at_the_close ? closes : closes - 24 * hour;
        if (date <= stops) rows.push_back({number, number, number, number, 1, stamp});
    }

    // Each week and each month that has begun by then is on the exchange's file, with all its days.
    std::array<std::vector<Bar>, 2> files;
    std::vector<Look> wanted(rows.size());
    for (std::size_t i = 0; i < std::size(timeframes); ++i) {
        Shown over;
        for (std::size_t begins = 0; begins < rows.size();) {
            auto next = begins + 1;
            while (period(i, dates[next]) == period(i, dates[begins])) ++next;
            const auto open = static_cast<double>(begins + 1), close = static_cast<double>(next);
            const Stamp opens = dates[begins] * 24 * hour + 19 * hour / 2;
            if (i < files.size()) files[i].push_back({open, close, open, close, close - open + 1, opens});
            for (auto day = begins; day < next && day < rows.size(); ++day) {
                if (day + 1 == next) over = {static_cast<int>(open), static_cast<int>(close)};
                wanted[day][i] = over;
            }
            begins = next;
        }
    }

    Reader reader;
    bool taken = told == nothing || (told == friday_off ? reader.add_session_holiday(20300426)
                                                        : reader.set_symbol_calendar(list));
    for (std::size_t i = 0; official && i < files.size(); ++i)
        taken = reader.set_native_security_feed(timeframes[i], files[i].data(), static_cast<int>(files[i].size()))
            && taken;
    if (taken) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto stop = native_calendar::native_civil_date(stops);
    const auto name = std::string("days stamped ") + stamp_names[stamps] + ", " + told_names[told]
        + (official ? ", the exchange's weeks and months" : "") + ", the last day " + std::to_string(stop.month) + '/'
        + std::to_string(stop.day);
    if (!taken || reader.last_run_status() || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars and no error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < std::size(timeframes); ++i) {
        // Several weeks count a bar at a close for the day that trades next, and a month a bar in front of its day for
        // the day of the stamp. So these two are read apart from the others.
        if (i == 2 && told == friday_off && stamps != at_the_opening) continue;
        if (i == 1 && stamps == at_the_close_before) continue;
        for (std::size_t day = 0; day < rows.size(); ++day) {
            const auto want = wanted[day][i], got = reader.reads[day][i];
            if (!(want != got)) continue;
            ok = false;
            std::cerr << "FAIL " << name << ", \"" << timeframes[i] << "\" on day " << day + 1 << " of " << rows.size()
                      << ": expected " << words(want) << ", got " << words(got) << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Told told : {nothing, friday_off, all_days, all_days_with_a_saturday})
        for (Stamp stops = stops_from; stops <= stops_until; ++stops) {
            if (!trades(stops, told)) continue;
            for (const Stamps stamps : {at_the_opening, at_the_close})
                for (const bool official : {false, true}) ok &= check(told, stops, stamps, official);
            if (told == nothing) ok &= check(told, stops, at_the_close_before, false);
        }
    return ok ? 0 : 1;
}

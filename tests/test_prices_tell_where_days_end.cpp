#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Where a day closes at the very moment at which the next one opens, the stamps of a file can't tell whether they
// are the ends of its days or their openings. Nor can they where a file stamps each day at the close before it, a
// Monday's at Friday's. Finer bars tell it: a day that ends at its stamp closes with the finer bar that ends there. A
// day counts only where the finer bars close at different prices at both places, five days are enough, and one that
// says otherwise, or has neither price, leaves it open. The newest one can still be running and have the price of
// another finer bar, and then it doesn't count. In a file of five days or fewer a single one is enough. Nobody has to
// tell the run of a day off or of an early close: where no finer bar ends at the usual next close, or one that is in
// truth another day's, the one at the file's next stamp is asked. Weeks are asked in the same way, also beside bars of
// days, however these are stamped. The dates and the prices are made up: each hour trades one higher than the one
// before.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
constexpr Stamp first = native_calendar::native_civil_days(2030, 4, 1);  // a Monday
constexpr int dates = 70;

struct Market {
    const char *hours, *zone;
    int behind_utc;     // the exchange's clock, in hours
    int opens, closes;  // in minutes of the date, and a night on the trading date before opens the day
    bool night, every_day;
    bool short_friday = false;  // the first one closes at 13:00, and only the file knows it
    bool days_off = false;      // two in each of the first two weeks, and only the file knows them
    bool friday_off = false;    // that of the second week, and only the file knows it

    bool trades(int date) const {
        const bool off = (days_off && (date == 1 || date == 3 || date == 7 || date == 9)) || (friday_off && date == 11);
        return !off && (every_day || (date + 7) % 7 < 5);
    }
    Stamp at(int date, int minutes) const { return ((first + date) * 1440 + minutes) * minute - behind_utc * hour; }
    int before(int date) const {
        do --date;
        while (!trades(date));
        return date;
    }
    Stamp opening(int date) const { return at(night ? before(date) : date, opens); }
    Stamp closing(int date) const { return at(date, short_friday && date == 4 ? 780 : closes); }
};
constexpr Market round_the_clock{"24x7", "UTC", 0, 0, 1440, false, true};
constexpr Market with_a_night{"1500-0500,0845-1345", "Etc/GMT-8", 8, 900, 825, true, false};
constexpr Market with_an_hour_off{"1800-1700", "UTC", 0, -360, 1020, false, false};
constexpr Market without_a_break{"1700-1700", "UTC", 0, -420, 1020, false, false};
constexpr Market a_share{"0930-1600", "UTC", 0, 570, 960, false, false};
constexpr Market with_a_short_friday{"0930-1600", "UTC", 0, 570, 960, false, false, true};
constexpr Market with_days_off{"0930-1600", "UTC", 0, 570, 960, false, false, false, true};
constexpr Market with_a_friday_off{"1500-0500,0845-1345", "Etc/GMT-8", 8, 900, 825, true, false, false, false, true};

enum Stamps { at_the_end, at_the_opening, at_the_close_before };

// The bars of an hour, each with a price of its own, and the days and weeks of a file with the prices of these.
struct Data {
    std::vector<Bar> hours, days, weeks;
};
Data data(const Market& market, Stamps stamps) {
    Data all;
    const auto stamp_of = [&](int opens, int closes) {  // of a bar from one date to another
        return stamps == at_the_end ? market.closing(closes)
            : stamps == at_the_opening ? market.opening(opens) : market.closing(market.before(opens));
    };
    double week_opens = 0;
    for (int date = 0; date < dates; ++date) {
        if (!market.trades(date)) continue;
        const double opens = 100 + static_cast<double>(all.hours.size());
        if (date % 7 == 0) week_opens = opens;
        // The last hour of the day ends with it.
        for (Stamp at = market.closing(date) - 5 * hour; at < market.closing(date); at += hour) {
            const double price = 100 + static_cast<double>(all.hours.size());
            all.hours.push_back({price, price, price, price, 1, at});
        }
        const double closes = all.hours.back().close;
        all.days.push_back({opens, closes, opens, closes, 1, stamp_of(date, date)});
        if (!market.trades(date + 1) || date % 7 == 6)
            all.weeks.push_back({week_opens, closes, week_opens, closes, 1, stamp_of(date / 7 * 7, date)});
    }
    return all;
}

internal::FinerBars by_hours(const Data& all) { return {all.hours.data(), all.hours.size(), hour}; }

const char* word(const std::optional<bool>& answer) {
    return !answer ? "nothing" : *answer ? "that they are ends" : "that they are none";
}

bool check(const std::string& name, const Market& market, const std::vector<Bar>& bars, CalendarPeriod unit,
           const internal::FinerBars& finer, std::optional<bool> want, int enough = 5) {
    const auto got = internal::prices_end_at_stamps(bars.data(), bars.size(), unit, finer, market.zone, market.hours,
                                                    enough);
    if (got == want) return true;
    std::cerr << "FAIL " << market.hours << ", " << name << ": expected of the stamps " << word(want) << ", got "
              << word(got) << '\n';
    return false;
}
bool check(const std::string& name, const Data& all, std::optional<bool> want, int enough = 5) {
    return check(name, round_the_clock, all.days, CalendarPeriod::DAY, by_hours(all), want, enough);
}

// A run reads each day at the opening of its own session then, for its requests, wherever the file has stamped it,
// also with a list of all trading days and behind a day that closes early. A Monday can open with the night of
// Friday's evening. The first day of the file is that of the date `from`.
bool opens_with_its_session(const std::string& name, const Market& market, const Data& all, bool listed,
                            int from = 0) {
    const auto& days = all.days;
    const auto how = internal::row_stamps(days.data(), days.size(), CalendarPeriod::DAY, market.zone, market.hours,
                                          by_hours(all));
    SessionDates list;
    for (int date = 0; date < dates; ++date)
        if (market.trades(date)) list.emplace_back(market.opening(date), market.closing(date));
    auto opened = internal::rows_for_requests(days.data(), days.size(), CalendarPeriod::DAY, market.zone,
                                              market.hours, listed ? &list : nullptr, how);
    if (opened.empty()) opened = days;
    std::size_t day = 0;
    for (int date = from; day < opened.size(); ++date) {
        if (!market.trades(date)) continue;
        const auto want = market.opening(date), got = opened[day++].timestamp;
        if (got == want) continue;
        std::cerr << "FAIL " << market.hours << ", " << name << ": expected day " << day << " to open at " << want
                  << ", got " << got << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    const char* const places[]{"at their end", "at their opening", "at the close before"};
    for (const Market& market : {round_the_clock, with_a_night, a_share, with_a_short_friday})
        for (const Stamps stamps : {at_the_end, at_the_opening, at_the_close_before}) {
            const auto all = data(market, stamps);
            // Nothing trades up to the opening of a night or of a share's day. So the prices have nothing to say.
            const bool silent = stamps == at_the_opening && !market.every_day;
            const auto want = silent ? std::nullopt : std::optional<bool>(stamps == at_the_end);
            const auto name = std::string(market.short_friday ? ", one of them a short Friday," : "") + " stamped "
                + places[stamps];
            ok &= check("days" + name, market, all.days, CalendarPeriod::DAY, by_hours(all), want);
            ok &= check("weeks" + name, market, all.weeks, CalendarPeriod::WEEK, by_hours(all), want);
            for (const bool list : {false, true})
                ok &= opens_with_its_session("days" + name + (list ? ", all days listed" : ""), market, all, list);
            if (market.short_friday) continue;  // the weeks beside days say nothing new of it
            for (const Stamps rows : {at_the_end, at_the_opening, at_the_close_before}) {
                // Days at the close before have the stamps of ones at their end, and the run takes them for these. A
                // week with such a stamp opens with the day that has the same one.
                const bool taken = rows == at_the_close_before;
                const auto days = data(market, rows).days;
                const internal::FinerBars finer{days.data(), days.size(), 0,
                                                rows == at_the_opening ? internal::RowStamps::plain
                                                                       : internal::RowStamps::own_close};
                const auto beside = std::string(" beside days stamped ") + places[rows]
                    + (taken ? ", taken for ends" : "");
                ok &= check("weeks" + name + beside, market, all.weeks, CalendarPeriod::WEEK, finer,
                            taken && stamps == at_the_end ? std::nullopt : want);
            }
        }
    // A few days at their ends can look like ones at their openings. A week that closes with the day at its own stamp
    // ends there all the same.
    for (const Market& market : {round_the_clock, with_a_night, with_an_hour_off, a_share}) {
        const auto all = data(market, at_the_end);
        const internal::FinerBars taken{all.days.data(), all.days.size(), 0, internal::RowStamps::plain};
        ok &= check("weeks stamped at their end beside days stamped there, taken for openings", market, all.weeks,
                    CalendarPeriod::WEEK, taken, true);
    }
    // In a file of one week or two no day has to end where the hours would have the next close. The days next to the
    // stamps tell it then.
    for (const Market& market : {with_a_night, with_an_hour_off, without_a_break, a_share})
        for (const Stamps stamps : {at_the_end, at_the_close_before})
            for (const Stamps rows : {at_the_end, at_the_opening, at_the_close_before})
                for (const std::size_t weeks : {std::size_t{1}, std::size_t{2}}) {
                    auto few = data(market, stamps).weeks;
                    auto days = data(market, rows).days;
                    few.resize(weeks);
                    days.resize(weeks * 5);
                    const internal::FinerBars finer{days.data(), days.size(), 0,
                                                    rows == at_the_opening ? internal::RowStamps::plain
                                                                           : internal::RowStamps::own_close};
                    ok &= check(std::to_string(weeks) + (weeks == 1 ? " week stamped " : " weeks stamped ")
                                    + places[stamps] + " beside days stamped " + places[rows],
                                market, few, CalendarPeriod::WEEK, finer, stamps == at_the_end, 1);
                }
    // By chance the third Monday of a long file opens where the week in front of it has opened, and some later day
    // closes where that week has closed. It isn't the last day of that Monday's week, and so all the weeks still end at
    // their stamps.
    for (const Market& market : {with_a_night, with_an_hour_off, without_a_break, a_share}) {
        auto all = data(market, at_the_end);
        all.days[10].open = all.weeks[2].open = all.weeks[1].open;
        all.days[30].close = all.weeks[1].close;
        const internal::FinerBars finer{all.days.data(), all.days.size(), 0, internal::RowStamps::own_close};
        ok &= check("weeks stamped at their end, and a Monday opens as the week in front of it", market, all.weeks,
                    CalendarPeriod::WEEK, finer, true);
    }

    // The hours of the first days only: the last of these has no finer bar a day later.
    for (const int days : {5, 6}) {
        auto few = data(round_the_clock, at_the_end);
        const auto until = few.days[static_cast<std::size_t>(days - 1)].timestamp;
        few.hours.erase(std::find_if(few.hours.begin(), few.hours.end(),
                                     [&](const Bar& bar) { return bar.timestamp >= until; }), few.hours.end());
        ok &= check(days == 5 ? "four days that count" : "five days that count", few,
                    days == 5 ? std::nullopt : std::optional<bool>(true));
    }
    // Days off and an early close count, too. The last day still tells nothing, nor does the short one itself.
    for (const Market& market : {with_days_off, with_a_short_friday})
        for (const Stamps stamps : {at_the_end, at_the_close_before})
            for (const std::size_t days : {std::size_t{4}, std::size_t{5}}) {
                auto few = data(market, stamps);
                few.hours.resize((days + (market.short_friday ? 2u : 1u)) * 5);
                const auto name = std::to_string(days) + " days that count"
                    + (market.days_off ? " between days off" : ", one of them in front of a short one") + ", stamped "
                    + places[stamps];
                ok &= check(name, market, few.days, CalendarPeriod::DAY, by_hours(few),
                            days == 4 ? std::nullopt : std::optional<bool>(stamps == at_the_end));
            }
    // A file can leave out a day that traded. The bar in front of it has neither price at the next stamp, and the
    // others tell it.
    auto without_one = data(with_days_off, at_the_close_before);
    without_one.hours.resize(8 * 5);
    without_one.days.erase(without_one.days.begin() + 2);
    ok &= check("a file without one of its days, stamped at the close before", with_days_off, without_one.days,
                CalendarPeriod::DAY, by_hours(without_one), false);
    // The newest of seven bars has the price of an hour inside of it. The others tell it.
    for (const Market& market : {with_a_night, a_share})
        for (const Stamps stamps : {at_the_end, at_the_close_before})
            for (const bool weeks : {false, true}) {
                auto running = data(market, stamps);
                auto& bars = weeks ? running.weeks : running.days;
                bars.resize(7);
                bars.back().close = running.hours[weeks ? 6u * 25 + 7 : 6u * 5 + 1].close;
                ok &= check(std::string("seven ") + (weeks ? "weeks" : "days") + " stamped " + places[stamps]
                                + ", the newest one still running", market, bars,
                            weeks ? CalendarPeriod::WEEK : CalendarPeriod::DAY, by_hours(running),
                            stamps == at_the_end);
            }
    // The night in front of a day off counts for the next day that trades. So by the hours the bar of that day looks
    // like the one of the day off, the last of its week. The file's next stamp shows where that week ended.
    for (const Stamps stamps : {at_the_end, at_the_close_before})
        for (const Stamps rows : {at_the_end, at_the_opening}) {
            const auto days = data(with_a_friday_off, rows).days;
            const internal::FinerBars finer{days.data(), days.size(), 0,
                                            rows == at_the_opening ? internal::RowStamps::plain
                                                                   : internal::RowStamps::own_close};
            ok &= check(std::string("weeks around a Friday off stamped ") + places[stamps] + " beside days stamped "
                            + places[rows], with_a_friday_off, data(with_a_friday_off, stamps).weeks,
                        CalendarPeriod::WEEK, finer, stamps == at_the_end);
        }
    // Files of one day to five, from the first Tuesday on. One day that fits is enough, also where the stamps alone
    // would say something else. The finer bars go on for a day behind the file. Those of five days end with it.
    const std::pair<Market, Stamps> short_files[]{
        {round_the_clock, at_the_end},  {round_the_clock, at_the_opening},
        {without_a_break, at_the_end},  {without_a_break, at_the_opening},
        {with_an_hour_off, at_the_end}, {with_a_night, at_the_end},
        {a_share, at_the_end},          {with_a_night, at_the_close_before},
        {a_share, at_the_close_before}};
    for (const auto& [market, stamps] : short_files)
        for (const int days : {1, 2, 3, 4, 5}) {
            auto few = data(market, stamps);
            few.days.erase(few.days.begin() + 1 + days, few.days.end());
            few.days.erase(few.days.begin());
            few.hours.resize(static_cast<std::size_t>(days < 5 ? days + 2 : 6) * 5);
            ok &= opens_with_its_session("a file of " + std::to_string(days) + ", stamped " + places[stamps], market,
                                         few, false, 1);
        }
    // Such a day has to fit. At a price that rests, or without a finer bar behind it, it tells nothing, and another
    // day can speak against it.
    auto one = data(round_the_clock, at_the_end);
    one.days = {one.days[1]};
    auto resting = one, last = one, two = one;
    for (Bar& bar : resting.hours) bar.close = one.days[0].close;
    last.hours.resize(2 * 5);
    two.days.push_back(data(round_the_clock, at_the_opening).days[3]);
    ok &= check("a single day", one, true, 1);
    ok &= check("a single day at a price that rests", resting, std::nullopt, 1);
    ok &= check("a single day without a finer bar behind it", last, std::nullopt, 1);
    ok &= check("two days that don't agree", two, std::nullopt, 1);
    // A day behind the first twenty isn't asked.
    for (const std::size_t place : {std::size_t{7}, std::size_t{25}}) {
        const std::optional<bool> want = place == 7 ? std::nullopt : std::optional<bool>(true);
        auto other = data(round_the_clock, at_the_end), third = other;
        other.days[place].close = other.days[place + 1].close;
        third.days[place].close = 7;
        ok &= check(place == 7 ? "one day that says otherwise" : "a late day that says otherwise", other, want);
        ok &= check(place == 7 ? "one day with a third price" : "a late day with a third price", third, want);
    }
    // A market that rests at one price tells nothing, and the days behind it do.
    for (const std::size_t rest : {std::size_t{10}, std::size_t{dates}}) {
        auto quiet = data(round_the_clock, at_the_opening);
        for (std::size_t i = 0; i < std::min(quiet.hours.size(), rest * 5); ++i) quiet.hours[i].close = 50;
        for (std::size_t i = 0; i < std::min(quiet.days.size(), rest); ++i) quiet.days[i].close = 50;
        ok &= check(rest == 10 ? "ten days at one price" : "all days at one price", quiet,
                    rest == 10 ? std::optional<bool>(false) : std::nullopt);
    }
    return ok ? 0 : 1;
}

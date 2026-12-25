#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file of daily bars can be stamped by the midnight of another place. For a place in the east that moment lies on the
// date before at the exchange, and often ahead of the close of that one: London's is 19:00 in New York, inside the late
// hours of a share, and Taiwan's 11:00. "A file of days that is stamped so has its Mondays on Sundays, and by that the
// run knows it. Each day counts for the date behind its stamp then, as if it were stamped at its opening"
// (docs/pages/mtf.md). So on a daily chart of such a file two days, a week, two weeks, a month and a quarter are made
// of the days of these dates. With lookahead each of them shows its last price from its first day on, and the one in
// front of it is over by then. Without lookahead it shows with its last day. timeframe.change is true on its first day.
// So it is whether the script's text asks or the script does while it runs, whether or not the run is told all trading
// days or the regular hours beside longer ones, and whether or not the file has weeks and months of its own, with the
// stamp of their first day. A live run goes on with such days as it does with ones at their openings, over a weekend
// and a change of the clocks, too, and so does a chart of weeks that it makes of them.
//
// London's midnight is that of UTC in winter, and the clocks of two places change on different Sundays. In New York
// that of UTC is 19:00 and then 20:00, inside the late hours and at their very close. Where a market opens on the
// evening before, as a future does, London's and Berlin's midnight lie in that evening and so in the day itself, and
// only the ones further east come ahead of the close in front of it. Other files have bars ahead of the close of a
// date, too: at the openings, or where the file is cut at such a time, and then it has Friday's last hours as well as
// Sunday's, or a short day in a file of closes. A market can also trade on Sundays, as the hours or the list say. The
// dates and the prices are made up: the days count from 1 on, and each opens at its number and closes half a point
// higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp first_date = on(1, 1), last_date = on(6, 29);  // from a Monday to a Friday
constexpr bool weekday(Stamp date) { return (date - first_date) % 7 < 5; }

// By how many hours the clock of a place is ahead of UTC, up to a Sunday and behind it.
struct Place {
    const char* name;
    int before, behind;
    Stamp sunday;
    constexpr Stamp midnight(Stamp date) const { return (date * 24 - (date > sunday ? behind : before)) * hour; }
};
constexpr Place new_york{"New York", -5, -4, on(3, 11)}, london{"London", 0, 1, on(3, 25)};
constexpr Place places[]{{"UTC", 0, 0, 0}, london, {"Berlin", 1, 2, on(3, 25)}, {"Taiwan", 8, 8, 0},
                         {"Sydney", 11, 10, on(4, 1)}};

struct Market {
    const char* hours;
    int opens, closes;           // in minutes from midnight of the date
    std::size_t from_place = 0;  // the first of the places that it is run with
    const char* regular = "";    // its regular hours, if the run knows them beside these
    std::string name() const {
        return '[' + std::string(hours) + (*regular ? ", with the regular hours " + std::string(regular) : "");
    }
};
constexpr std::size_t taipei = 3;
constexpr Market late_hours{"0400-2000", 240, 1200};
constexpr Market markets[]{late_hours,
                           {"0400-2000", 240, 1200, 0, "0930-1600:23456"},
                           {"0400-2000:23456", 240, 1200},
                           {"0930-1600", 570, 960},
                           {"1700-1600", -420, 960, taipei},
                           {"1800-1700:23456", -360, 1020, taipei},
                           {"1700-1700", -420, 1020, taipei}};

// Which pair of days, week, pair of weeks, month or quarter of the year has this date. The year begins on a Monday, and
// its first trading days are the first pair.
constexpr const char* timeframes[]{"2D", "W", "2W", "M", "3M"};
constexpr std::size_t kinds = std::size(timeframes);
Stamp place_of(std::size_t kind, Stamp date) {
    const Stamp days = date - first_date, week = days / 7;
    const Stamp month = native_calendar::native_civil_date(date).month - 1;
    const std::array<Stamp, kinds> all{(week * 5 + days % 7) / 2, week, week / 2, month, month / 3};
    return all[kind];
}

struct Files {
    std::vector<Stamp> dates;
    std::vector<Bar> days, weeks, months;
    SessionDates list;
};
Files files(const Market& market, const Place& place) {
    Files made;
    Stamp week = -1, month = -1;
    const auto add = [](std::vector<Bar>& bars, Stamp& held, Stamp now, const Bar& day) {
        if (std::exchange(held, now) != now) bars.push_back(day);
        bars.back().high = bars.back().close = day.close;
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!weekday(date)) continue;
        const auto number = static_cast<double>(made.days.size() + 1);
        const Bar day{number, number + 0.5, number, number + 0.5, 1, place.midnight(date)};
        const Stamp midnight = new_york.midnight(date);
        made.dates.push_back(date);
        made.days.push_back(day);
        made.list.emplace_back(midnight + market.opens * minute, midnight + market.closes * minute);
        add(made.weeks, week, place_of(1, date), day);
        add(made.months, month, place_of(3, date), day);
    }
    return made;
}

// A requested bar and the one in front of it.
struct Look {
    Bar now{}, before{};
    void take(const Bar& bar) {
        if (now.timestamp != bar.timestamp) before = now;
        now = bar;
    }
};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Look look;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) look.take(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for each timeframe with lookahead, on the even places, and without it: first in its text, then while it runs.
// A chart of weeks asks for no pair of days.
struct Script final : source::PineStrategyHost {
    static constexpr std::size_t in_text = 2 * kinds;
    std::vector<Bar> bars;                         // the chart's own
    std::vector<std::vector<Look>> looks;          // by chart bar
    std::vector<std::array<bool, kinds>> changes;  // the same

    explicit Script(const Market& market, bool weeks = false, bool asks_as_it_runs = true)
        : now_(2 * in_text), first_(weeks ? 1 : 0), asks_as_it_runs_(asks_as_it_runs) {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(market.hours);
        set_syminfo_type("stock");
        if (*market.regular) {
            set_syminfo_string("session_kind", "extended");
            set_syminfo_string("regular_hours", market.regular);
        }
        runtime_contexts().enable_history();
    }

private:
    Look made(std::size_t id) {
        const std::string timeframe = timeframes[id / 2];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({in_text + id, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).look;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 2 * first_; id < in_text; ++id)
            register_security_eval(static_cast<int>(id - 2 * first_), timeframes[id / 2], input_tf_, id % 2 == 0,
                                   false);
    }
    void evaluate_security(int number, const Bar& bar, bool complete) override {
        const auto id = static_cast<std::size_t>(number) + 2 * first_;
        if (complete || id % 2 == 0) now_[id].take(bar);
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t id = 0; asks_as_it_runs_ && id < in_text; ++id) now_[in_text + id] = made(id);
        std::array<bool, kinds> changed{};
        for (std::size_t kind = first_; kind < kinds; ++kind)
            changed[kind] = !looks.empty()
                && tf_change(previous_, bar.timestamp, timeframes[kind], syminfo_.timezone, syminfo_.session);
        previous_ = bar.timestamp;
        changes.push_back(changed);
        looks.push_back(now_);
        bars.push_back(bar);
    }

    std::vector<Look> now_;
    std::size_t first_;  // the first timeframe that it asks for
    bool asks_as_it_runs_;
    Stamp previous_ = 0;
};

// Counts the chart bars on which something is wrong, and says what it is on the first one.
struct Wrongs {
    const std::string& scene;
    std::string what;
    std::size_t bars = 0;

    void add(bool right, std::size_t bar, const std::string& want, const std::string& got) {
        if (right || bars++) return;
        std::cerr << "FAIL " << scene << what << ", first on chart bar " << bar + 1 << ": expected " << want
                  << ", got " << got;
    }
    bool end(std::size_t all) const {
        if (bars) std::cerr << "; on " << bars << " of " << all << " chart bars\n";
        return !bars;
    }
};

std::string text(const Bar& bar) { return std::to_string(bar.open) + " to " + std::to_string(bar.close); }

bool check(const Market& market, const Place& place, bool filed, bool listed) {
    const auto scene = market.name() + ", days stamped at the midnight of " + place.name
        + (filed ? ", weeks and months on file" : "") + (listed ? ", all trading days told] " : "] ");
    const auto given = files(market, place);
    Script script(market);
    if ((!listed || script.set_symbol_calendar(given.list))
        && (!filed || (script.set_native_security_feed("1W", given.weeks.data(), static_cast<int>(given.weeks.size()))
                       && script.set_native_security_feed("1M", given.months.data(),
                                                          static_cast<int>(given.months.size())))))
        script.run(given.days.data(), static_cast<int>(given.days.size()), "1D", "1D");
    const auto count = given.days.size();
    if (!script.last_error().empty() || script.looks.size() != count) {
        std::cerr << "NOT COMPARED " << scene << "expected " << count << " days and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto same = [](const Bar& got, const Bar& want) { return got.open == want.open && got.close == want.close; };
    bool ok = true;
    for (std::size_t kind = 0; kind < kinds; ++kind) {
        const auto name = '"' + std::string(timeframes[kind]) + '"';
        // Of each day the bar that holds it, the one before that and the last one that is over with this day.
        std::vector<Bar> whole(count), before(count), over(count);
        for (std::size_t first = 0, behind = 0; first < count; first = behind) {
            const Stamp its = place_of(kind, given.dates[first]);
            while (behind < count && place_of(kind, given.dates[behind]) == its) ++behind;
            Bar bar = given.days[first];
            bar.close = given.days[behind - 1].close;
            for (std::size_t day = first; day < behind; ++day) {
                // Another weekday can follow behind the data.
                Stamp next = given.dates[day] + 1;
                while (!weekday(next)) ++next;
                whole[day] = bar;
                before[day] = first ? whole[first - 1] : Bar{};
                over[day] = place_of(kind, next) != its ? bar : before[day];
            }
        }
        for (const std::size_t way : {std::size_t{0}, Script::in_text}) {
            const std::string made = way ? ", made while it runs" : "";
            Wrongs ahead{scene, name + " with lookahead" + made}, last{scene, name + ", the one before" + made};
            Wrongs plain{scene, name + made};
            const auto id = way + 2 * kind;
            for (std::size_t day = 0; day < count; ++day) {
                const Bar& got = script.looks[day][id].now;
                ahead.add(same(got, whole[day]), day, text(whole[day]), text(got));
            }
            ok &= ahead.end(count);
            for (std::size_t day = 0; day < count; ++day) {
                const Bar& got = script.looks[day][id].before;
                last.add(same(got, before[day]), day, text(before[day]), text(got));
            }
            ok &= last.end(count);
            for (std::size_t day = 0; day < count; ++day) {
                const Bar& got = script.looks[day][id + 1].now;
                plain.add(same(got, over[day]), day, text(over[day]), text(got));
            }
            ok &= plain.end(count);
        }
        Wrongs change{scene, "timeframe.change(" + name + ')'};
        for (std::size_t day = 1; day < count; ++day) {
            const bool want = place_of(kind, given.dates[day]) != place_of(kind, given.dates[day - 1]);
            const bool got = script.changes[day][kind];
            change.add(got == want, day, want ? "true" : "false", got ? "true" : "false");
        }
        ok &= change.end(count);
    }
    return ok;
}

// A live run whose history ends with a Friday takes the later days one by one, first the one that lies on the Sunday.
// Its chart and its requests show what they show from the same days at their openings, on a chart of days and on one
// of weeks that it makes of them.
bool live(const Market& market, const Place& place, bool listed, bool weeks) {
    // Up to the 9th of March, ahead of every change of the clocks, where the stamps lie ahead of a close by then. They
    // are at 00:00 UTC in London's winter, and Berlin's lie behind 16:00. There it goes on up to the 6th of April.
    const int stamped_at = 24 + new_york.before - place.before;  // o'clock on the date before
    const std::size_t history = place.before && stamped_at * 60 < market.closes ? 50 : 70;
    const auto scene = market.name() + ", live, a chart of " + (weeks ? "weeks" : "days")
        + " from days stamped at the midnight of " + place.name + (listed ? ", all trading days told] " : "] ");
    const auto given = files(market, place);
    auto opened = given.days;
    for (std::size_t day = 0; day < opened.size(); ++day) opened[day].timestamp = given.list[day].first;
    const auto run = [&](Script& script, const std::vector<Bar>& days) {
        if ((listed && !script.set_symbol_calendar(given.list))
            || !script.stream_begin(days.data(), static_cast<int>(history), "1D", weeks ? "1W" : "1D")) return false;
        for (std::size_t day = history; day < days.size(); ++day)
            if (!script.stream_push_bar(days[day])) return false;
        return true;
    };
    Script want(market, weeks, false), got(market, weeks, false);
    const bool wanted = run(want, opened), shown = run(got, given.days);
    // The newest week can still wait for its end.
    const auto least = weeks ? static_cast<std::size_t>(place_of(1, last_date)) : opened.size();
    const auto count = want.bars.size();
    if (!wanted || !shown || count < least || got.bars.size() != count) {
        std::cerr << "NOT COMPARED " << scene << "expected " << least << " chart bars or more, got " << got.bars.size()
                  << " and '" << got.last_error() << "', and from days at their openings " << count << " and '"
                  << want.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    Wrongs own{scene, "the chart's own bar"};
    for (std::size_t bar = 0; bar < count; ++bar) {
        const Bar &right = want.bars[bar], &its = got.bars[bar];
        own.add(its.open == right.open && its.close == right.close, bar, text(right), text(its));
    }
    ok &= own.end(count);
    for (std::size_t id = 0; id < Script::in_text; ++id) {
        const auto both = [](const Look& look) { return text(look.now) + " behind " + text(look.before); };
        Wrongs wrong{scene, '"' + std::string(timeframes[id / 2]) + '"' + (id % 2 ? "" : " with lookahead")};
        for (std::size_t bar = 0; bar < count; ++bar) {
            const Look &right = want.looks[bar][id], &look = got.looks[bar][id];
            wrong.add(look.now.open == right.now.open && look.now.close == right.now.close
                          && look.before.close == right.before.close, bar, both(right), both(look));
        }
        ok &= wrong.end(count);
    }
    return ok;
}

// Whether the run takes these stamps for ones that lie a day ahead.
bool tells(const std::string& name, const char* hours, const SessionDates* list, const std::vector<Stamp>& stamps,
           bool want) {
    std::vector<Bar> rows;
    for (const Stamp stamp : stamps) rows.push_back({1, 1, 1, 1, 1, stamp});
    SymInfo symbol;
    symbol.timezone = "America/New_York";
    symbol.session = hours;
    const internal::TradingCalendarScope lists(nullptr, list, &symbol);
    const bool got = internal::stamped_a_day_ahead(rows.data(), rows.size(), symbol.timezone, symbol.session);
    if (got == want) return true;
    std::cerr << "FAIL [" << hours << ", " << name << "] expected stamps " << (want ? "" : "not ")
              << "a day ahead of their dates, got the opposite\n";
    return false;
}

bool tells_all() {
    std::vector<Stamp> at_openings, at_half_past_nine, at_closes, in_london, cut_there, in_berlin, sundays, day_before;
    std::vector<Stamp> in_taipei, cut_in_taipei;
    SessionDates with_sundays;
    const auto at = [](Stamp date, int minutes) { return new_york.midnight(date) + minutes * minute; };
    for (Stamp date = first_date; date <= last_date; ++date) {
        const auto day = (date - first_date) % 7;
        // Saturday in London and in Taiwan begins with Friday's last hours in New York.
        if (day < 6) cut_there.push_back(london.midnight(date));
        if (day < 6) cut_in_taipei.push_back(places[taipei].midnight(date));
        if (day == 6 || day < 4) {
            sundays.push_back(at(date, 570));
            with_sundays.emplace_back(at(date, 240), at(date, 1200));
        }
        if (!weekday(date)) continue;
        at_openings.push_back(at(date, 240));
        at_half_past_nine.push_back(at(date, 570));
        at_closes.push_back(at(date, 1200));
        in_london.push_back(london.midnight(date));
        in_berlin.push_back(places[2].midnight(date));
        in_taipei.push_back(places[taipei].midnight(date));
        // Two of the Mondays close at 13:00.
        day_before.push_back(at(date - 1, date == on(2, 12) || date == on(3, 19) ? 780 : 1200));
    }
    const char* const hours = late_hours.hours;
    bool ok = tells("at London's midnight", hours, nullptr, in_london, true);
    ok &= tells("at Berlin's midnight", hours, nullptr, in_berlin, true);
    ok &= tells("at Berlin's midnight, days named", "0400-2000:23456", nullptr, in_berlin, true);
    ok &= tells("at the openings", hours, nullptr, at_openings, false);
    ok &= tells("at 9:30", hours, nullptr, at_half_past_nine, false);
    ok &= tells("at the closes", hours, nullptr, at_closes, false);
    ok &= tells("at the time of the close, but on the date before", hours, nullptr, day_before, false);
    ok &= tells("cut at London's midnight", hours, nullptr, cut_there, false);
    ok &= tells("from Sunday to Thursday, days named", "0400-2000:12345", nullptr, sundays, false);
    ok &= tells("from Sunday to Thursday, all trading days told", hours, &with_sundays, sundays, false);
    for (const char* const overnight : {"1700-1600", "1700-1700"}) {
        ok &= tells("at Berlin's midnight, inside the day's own evening", overnight, nullptr, in_berlin, false);
        ok &= tells("at Taiwan's midnight", overnight, nullptr, in_taipei, true);
        ok &= tells("cut at Taiwan's midnight", overnight, nullptr, cut_in_taipei, false);
    }
    ok &= tells("at Taiwan's midnight, never closed", "1700-1700:1234567", nullptr, in_taipei, false);
    return ok;
}
}  // namespace

int main() {
    bool ok = tells_all();
    for (const Market& market : markets)
        for (std::size_t from = market.from_place; from < std::size(places); ++from)
            for (const bool listed : {false, true}) {
                const Place& place = places[from];
                for (const bool filed : {false, true}) ok &= check(market, place, filed, listed);
                for (const bool weeks : {false, true}) ok &= live(market, place, listed, weeks);
            }
    return ok ? 0 : 1;
}

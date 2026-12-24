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

// A file of daily bars can be stamped by the midnight of another place. For a place in the west that moment lies later
// on the same date at the exchange, and often behind the close: that of Los Angeles is 17:00 nine hours ahead of UTC,
// and 16:00 in summer. "A file of days that is stamped so has bars on Fridays and none on Sundays, and by that the run
// knows it. Each day counts for the date of its stamp then, as if it were stamped at its close" (docs/pages/mtf.md). So
// on a daily chart of such a file two days, a week, two weeks, a month and a quarter are made of the days of these
// dates. With lookahead each of them shows its last price from its first day on, and the one in front of it is over by
// then. Without lookahead it shows with its last day. timeframe.change is true on its first day. So it is whether the
// script's text asks or the script does while it runs, whether or not the run is told all trading days, or by its date
// that one of them closes early, and whether or not the file has weeks and months of its own, with the stamp of their
// first day. The values of another symbol go up to the close of the day and no further. A live run goes on with such
// days as it does with ones at their openings, over a weekend and a change of the clocks, too, and so does a chart of
// weeks that it makes of them.
//
// In the other half of the year such a midnight can be the very close, as 15:00 is, or lie inside the day, as 13:00
// does beside a night and a day. It is one file all the same. So is one with each day at 23:59 of its own date. Other
// files have stamps behind a close, too: on the evening before each day, and then with Sundays and without Fridays, or
// in the evening that opens the next day, where a file can be cut. The dates and the prices are made up: the days count
// from 1 on, and each opens at its number and closes half a point higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp first_date = on(1, 1), last_date = on(6, 29);  // from a Monday to a Friday
constexpr Stamp winter_ends = on(3, 11);                       // the Sunday on which the clocks in the west change
constexpr bool weekday(Stamp date) { return (date - first_date) % 7 < 5; }

struct Market {
    const char *hours, *zone;
    int ahead;          // of UTC, in hours
    int opens, closes;  // in minutes from midnight, or from that of the last weekday before where a night comes first
    int west;           // by how many hours the other place is behind UTC in winter, or 0 for stamps at 23:59 here
    bool night = false;

    constexpr Stamp at(Stamp date, int minutes) const { return (date * 24 - ahead) * hour + minutes * minute; }
    constexpr Stamp stamp(Stamp date) const {
        return west ? (date * 24 + west - (date > winter_ends ? 1 : 0)) * hour : at(date, 1439);
    }
    std::string days() const {
        return west ? "days stamped " + std::to_string(west) + " hours west of UTC" : "days stamped at 23:59";
    }
    constexpr Stamp opening(Stamp date) const {
        const bool monday = (date - first_date) % 7 == 0;
        return at(night ? date - (monday ? 3 : 1) : date, opens);
    }
    constexpr Stamp close(Stamp date) const { return at(date, closes); }
};
constexpr Market share{"0900-1500", "Etc/GMT-9", 9, 540, 900, 8};
constexpr Market markets[]{share,
                           {"0900-1500:23456", "Etc/GMT-9", 9, 540, 900, 8},
                           {"0930-1130,1300-1500", "Etc/GMT-8", 8, 570, 900, 8},
                           {"0930-1600", "Etc/GMT+5", -5, 570, 960, 0},
                           {"1500-0500,0845-1345", "Etc/GMT-8", 8, 900, 825, 6, true}};
constexpr const Market& night_and_day = markets[std::size(markets) - 1];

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
Files files(const Market& market) {
    Files made;
    Stamp week = -1, month = -1;
    const auto add = [](std::vector<Bar>& bars, Stamp& held, Stamp now, const Bar& day) {
        if (std::exchange(held, now) != now) bars.push_back(day);
        bars.back().high = bars.back().close = day.close;
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!weekday(date)) continue;
        const auto number = static_cast<double>(made.days.size() + 1);
        const Bar day{number, number + 0.5, number, number + 0.5, 1, market.stamp(date)};
        made.dates.push_back(date);
        made.days.push_back(day);
        made.list.emplace_back(market.opening(date), market.close(date));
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
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.night ? "futures" : "stock");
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

// The hours of a day that closes an hour early.
std::string short_hours(const Market& market) {
    const std::string hours(market.hours), usual = hours.substr(0, hours.find(':'));
    const int close = (market.closes - 60) / 60 * 100 + market.closes % 60;
    return usual.substr(0, usual.size() - 4) + std::to_string(close);
}

bool check(const Market& market, bool filed, bool listed, bool closes_early = false) {
    const auto scene = '[' + std::string(market.hours) + ", " + market.days()
        + (filed ? ", weeks and months on file" : "")
        + (listed ? ", all trading days told] " : closes_early ? ", a short day told by its date] " : "] ");
    const auto given = files(market);
    Script script(market);
    if ((!listed || script.set_symbol_calendar(given.list))
        && (!closes_early || script.add_session_correction(20290110, short_hours(market).c_str()))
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

// Another symbol trades round the clock, in bars of an hour. On each day the chart shows the one that ends with it.
struct Beside final : source::PineStrategyHost {
    std::vector<Stamp> ends;  // of these bars, by day
    explicit Beside(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:OTHER"), std::string("60"), input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) end_ = bar.timestamp + hour;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override { ends.push_back(end_); }

    Stamp end_ = 0;
};

bool beside(const Market& market) {
    const auto given = files(market);
    std::vector<Bar> hours;
    std::vector<Stamp> closes;
    for (Stamp at = market.at(first_date, 0); at < market.at(last_date + 2, 0); at += hour) {
        hours.push_back({1, 1, 1, 1, 1, at});
        closes.push_back(at + hour);
    }
    Beside script(market);
    if (script.set_symbol_facts("TEST:OTHER", "timezone", "UTC")
        && script.set_symbol_facts("TEST:OTHER", "session", "24x7")
        && script.set_symbol_facts("TEST:OTHER", "type", "crypto")
        && script.set_symbol_feed("TEST:OTHER", "60", hours.data(), closes.data(), static_cast<int>(hours.size())))
        script.run(given.days.data(), static_cast<int>(given.days.size()), "1D", "1D");
    const std::string scene = '[' + std::string(market.hours) + ", another symbol] ";
    if (!script.last_error().empty() || script.ends.size() != given.days.size()) {
        std::cerr << "NOT COMPARED " << scene << "expected " << given.days.size() << " days and no error, got "
                  << script.ends.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    Wrongs late{scene, "minutes from the close of the day to the last price"};
    for (std::size_t day = 0; day < script.ends.size(); ++day) {
        const Stamp behind = (script.ends[day] - market.close(given.dates[day])) / minute;
        late.add(!behind, day, "0", std::to_string(behind));
    }
    return late.end(script.ends.size());
}

// A live run whose history ends with the Friday ahead of the change of the clocks takes the later days one by one. Its
// chart and its requests show what they show from the same days at their openings, on a chart of days and on one of
// weeks that it makes of them.
bool live(const Market& market, bool listed, bool weeks) {
    constexpr std::size_t history = 50;
    const auto scene = '[' + std::string(market.hours) + ", live, a chart of " + (weeks ? "weeks" : "days") + " from "
        + market.days() + (listed ? ", all trading days told] " : "] ");
    const auto given = files(market);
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

// Whether the run takes these stamps for ones behind the closes of their own dates.
bool tells(const std::string& name, const Market& market, const SessionDates* list, const std::vector<Stamp>& stamps,
           bool want) {
    std::vector<Bar> rows;
    for (const Stamp stamp : stamps) rows.push_back({1, 1, 1, 1, 1, stamp});
    SymInfo symbol;
    symbol.timezone = market.zone;
    symbol.session = market.hours;
    const internal::TradingCalendarScope lists(nullptr, list, &symbol);
    const bool got = internal::stamped_behind_their_closes(rows.data(), rows.size(), symbol.timezone, symbol.session);
    if (got == want) return true;
    std::cerr << "FAIL [" << market.hours << ", " << name << "] expected stamps " << (want ? "" : "not ")
              << "behind the closes of their dates, got the opposite\n";
    return false;
}

bool tells_all() {
    constexpr Market other_days{"0900-1500:12345", "Etc/GMT-9", 9, 540, 900, 8};
    constexpr Market never_closed{"1700-1700:1234567", "Etc/GMT-9", 9, 540, 900, 8};
    std::vector<Stamp> at_openings, at_closes, evening_before, sundays;
    SessionDates with_sundays;
    for (Stamp date = first_date; date <= last_date; ++date) {
        const auto day = (date - first_date) % 7;
        if (day == 6 || day < 4) {
            sundays.push_back(share.stamp(date));
            with_sundays.emplace_back(share.opening(date), share.close(date));
        }
        if (!weekday(date)) continue;
        at_openings.push_back(share.opening(date));
        at_closes.push_back(share.close(date));
        evening_before.push_back(share.at(date - 1, 1020));
    }
    const auto stamps = [](const Market& market) {
        std::vector<Stamp> all;
        for (const Bar& day : files(market).days) all.push_back(day.timestamp);
        return all;
    };
    bool ok = true;
    for (const Market& market : markets) ok &= tells(market.days(), market, nullptr, stamps(market), true);
    ok &= tells("at the openings", share, nullptr, at_openings, false);
    ok &= tells("at the closes", share, nullptr, at_closes, false);
    ok &= tells("at 17:00 on the date before", share, nullptr, evening_before, false);
    ok &= tells("from Sunday to Thursday, days named", other_days, nullptr, sundays, true);
    ok &= tells("from Sunday to Thursday, all trading days told", share, &with_sundays, sundays, true);
    ok &= tells("never closed", never_closed, nullptr, stamps(share), false);
    // The evening opens the next day at 15:00. There such a stamp lies in winter and in summer, or in winter alone.
    for (const int west : {8, 7}) {
        Market night = night_and_day;
        night.west = west;
        ok &= tells("in the evening of the next day", night, nullptr, stamps(night), false);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = tells_all();
    for (const Market& market : markets) {
        // A day with a night closes at a quarter to, inside a bar of an hour.
        if (!market.night) ok &= beside(market);
        for (const bool listed : {false, true}) {
            for (const bool filed : {false, true}) ok &= check(market, filed, listed);
            for (const bool weeks : {false, true}) ok &= live(market, listed, weeks);
        }
        for (const bool filed : {false, true}) ok &= check(market, filed, false, true);
    }
    return ok ? 0 : 1;
}

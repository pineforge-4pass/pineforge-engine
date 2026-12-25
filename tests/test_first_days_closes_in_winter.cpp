#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "If the run's days are stamped at their close, a week or a month can carry the stamp of its first day, too, and opens
// with that day. The file shows it where the next day lies in the same week or month at most of its stamps. With a
// break between two days only the stamps at a close count for that: the midnight of a place in the west can lie at the
// close in winter and an hour ahead of it in summer" (docs/pages/mtf.md). So it is with the midnight of Chicago, which
// is 15:00 and 14:00 nine hours ahead of UTC, and with that of Los Angeles, which is 16:00 and 15:00 eight hours ahead
// of it. A file that begins in January has as many weeks and months of the one kind as of the other. Each of them opens
// with its first day all the same: with lookahead it shows its last price from there on, and the one in front of it is
// over by then. Without lookahead it shows with its last day. So do two weeks and a quarter that are made of them, for
// a request in the script's text and for one that the script makes while it runs, whether or not the run is told all
// trading days. The dates and the prices are made up: the days count from 1 on, and each opens at its number and closes
// half a point higher.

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
    int opens, closes;  // in minutes from midnight
    int west;           // by how many hours the other place is behind UTC in winter

    constexpr Stamp at(Stamp date, int minutes) const { return (date * 24 - ahead) * hour + minutes * minute; }
    constexpr Stamp stamp(Stamp date) const { return (date * 24 + west - (date > winter_ends ? 1 : 0)) * hour; }
};
constexpr Market markets[]{{"0900-1500", "Etc/GMT-9", 9, 540, 900, 6},
                           {"0900-1500:23456", "Etc/GMT-9", 9, 540, 900, 6},
                           {"0930-1200,1300-1600", "Etc/GMT-8", 8, 570, 960, 8}};

// Which week, pair of weeks, month or quarter of the year has this date. The year begins on a Monday.
constexpr const char* timeframes[]{"W", "2W", "M", "3M"};
constexpr std::size_t kinds = std::size(timeframes);
Stamp place_of(std::size_t kind, Stamp date) {
    if (kind < 2) return (date - first_date) / (kind ? 14 : 7);
    return (native_calendar::native_civil_date(date).month - 1) / (kind == 3 ? 3 : 1);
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
        made.list.emplace_back(market.at(date, market.opens), market.at(date, market.closes));
        add(made.weeks, week, place_of(0, date), day);
        add(made.months, month, place_of(2, date), day);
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
struct Script final : source::PineStrategyHost {
    static constexpr std::size_t in_text = 2 * kinds;
    std::vector<std::vector<Look>> looks;  // by day

    explicit Script(const Market& market) : now_(2 * in_text) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("stock");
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
        for (std::size_t id = 0; id < in_text; ++id)
            register_security_eval(static_cast<int>(id), timeframes[id / 2], input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) now_[static_cast<std::size_t>(id)].take(bar);
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; id < in_text; ++id) now_[in_text + id] = made(id);
        looks.push_back(now_);
    }

    std::vector<Look> now_;
};

bool check(const Market& market, bool listed) {
    const auto scene = std::string("[") + market.hours + (listed ? ", all trading days told] " : "] ");
    const auto given = files(market);
    const auto count = given.days.size();
    Script script(market);
    if ((!listed || script.set_symbol_calendar(given.list))
        && script.set_native_security_feed("1W", given.weeks.data(), static_cast<int>(given.weeks.size()))
        && script.set_native_security_feed("1M", given.months.data(), static_cast<int>(given.months.size())))
        script.run(given.days.data(), static_cast<int>(count), "1D", "1D");
    if (!script.last_error().empty() || script.looks.size() != count) {
        std::cerr << "NOT COMPARED " << scene << "expected " << count << " days and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // Counts the days on which a request is wrong, and says what it is on the first one.
    const auto compare = [&](const std::string& what, const auto& want, const auto& shown) {
        std::size_t wrong = 0;
        for (std::size_t day = 0; day < count; ++day) {
            const Bar &right = want[day], &got = shown(day);
            if (right.open == got.open && right.close == got.close) continue;
            if (wrong++) continue;
            std::cerr << "FAIL " << scene << what << ", first on day " << day + 1 << ": expected " << right.open
                      << " to " << right.close << ", got " << got.open << " to " << got.close;
        }
        if (wrong) std::cerr << "; on " << wrong << " of " << count << " days\n";
        ok &= !wrong;
    };
    for (std::size_t kind = 0; kind < kinds; ++kind) {
        // Of each day the bar that holds it, the one before that and the last one that is over with this day.
        std::vector<Bar> whole(count), before(count), over(count);
        for (std::size_t first = 0, behind = 0; first < count; first = behind) {
            const Stamp its = place_of(kind, given.dates[first]);
            while (behind < count && place_of(kind, given.dates[behind]) == its) ++behind;
            Bar bar = given.days[first];
            bar.close = given.days[behind - 1].close;
            for (std::size_t day = first; day < behind; ++day) {
                Stamp next = given.dates[day] + 1;
                while (!weekday(next)) ++next;
                whole[day] = bar;
                before[day] = first ? whole[first - 1] : Bar{};
                over[day] = place_of(kind, next) != its ? bar : before[day];
            }
        }
        for (const std::size_t way : {std::size_t{0}, Script::in_text}) {
            const auto name = '"' + std::string(timeframes[kind]) + '"', made = std::string(way ? ", made" : "");
            const auto id = way + 2 * kind;
            compare(name + " with lookahead" + made, whole,
                    [&](std::size_t day) -> const Bar& { return script.looks[day][id].now; });
            compare(name + ", the one before" + made, before,
                    [&](std::size_t day) -> const Bar& { return script.looks[day][id].before; });
            compare(name + made, over,
                    [&](std::size_t day) -> const Bar& { return script.looks[day][id + 1].now; });
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool listed : {false, true}) ok &= check(market, listed);
    return ok ? 0 : 1;
}

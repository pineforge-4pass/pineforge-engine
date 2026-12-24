#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A date can trade behind its hours alone, such as the evening of a holiday. "For several days, such as `2D`, it is no
// date, whether the run lists it as a day off or not: they count the dates around it, and on a chart within the day
// they leave the evening out. A chart of days or longer has a bar for it, and an `extended` one without `regular_hours`
// counts every bar: there several days have the evening with the next trading date" (docs/pages/mtf.md). A listed day
// off of this kind was counted beside another one, since "D" has a bar for its evening. So every pair of dates behind
// it was another one, and with lookahead a pair showed the rows of the next one.
//
// "With hours of its own in `session_corrections` such a date is a trading day like any other, also if it is listed as
// a day off", and several days count it. So it is on TradingView for an index that trades an hour or two on a holiday:
// one such evening is the second day of a pair, and another date, which is listed as off as well, opens one.
//
// The rows are of an hour, and the k-th one trades at k. Monday, 10 March 2031, begins a pair and a bar of three days.
// An evening on the Wednesday lies between two pairs and inside three days, one on the Thursday the other way round.
// The Friday's evening counted for the Saturday behind it, as if that one had traded, and the Saturday's for the
// Sunday. The dates, the hours and the prices are made up.
//
// The day behind the evening can be off, too, as with some holidays in India. That is why a run lists all of them:
// "Once one holiday is given ..., list all of the run's: requests of two or more days then count every other
// scheduled day, with or without a bar" (docs/pages/public-contract.md). A listed day off that has traded says so as
// well. If the run lists none, its bars tell the dates, also beside hours of a single date.
//
// "If the data begin with such an evening, its date counts unless the run lists it as a day off, since nothing else
// tells what traded before it" (the same page). So begins the file of a share in New York that is cut at midnight UTC
// in winter: with the late trading at 19:00. The date was left out as if it had only that evening, and every bar of
// several days up to the end of the year was another one. In summer the late trading is over by then, and the file
// begins with an early morning.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp first_date = on(3, 10), friday = on(3, 14), saturday = on(3, 15), last_date = on(3, 28);
constexpr int evening_from = 18, evening_until = 20;

struct Kind {
    const char* name;
    const char* hours;
    int opens, closes;
    bool extended;
    bool regular;  // whether the run is told the regular hours of such a chart, 09:00 to 15:00
};
constexpr Kind kinds[]{{"the regular hours alone", "0900-1500:23456", 9, 15, false, false},
                       {"early and late bars, and every one counts", "0600-1800:23456", 6, 18, true, false},
                       {"early and late bars beside the regular hours", "0600-1800:23456", 6, 18, true, true}};

// What the run is told of the evening's date: that it is a day off, and that it trades from 18:00 to 20:00.
struct Told {
    const char* name;
    bool off, hours;
};
constexpr Told words[]{{", listed as off", true, false},
                       {"", false, false},
                       {", with hours of its own", false, true},
                       {", listed as off, with hours of its own", true, true}};

// The date behind the evening: whether it is off, and whether the run is told so.
struct Behind {
    const char* name;
    bool off, told;
};
constexpr Behind days_behind[]{{", in front of a day off", true, true},
                               {", in front of a day off that nobody lists", true, false},
                               {"", false, false}};

struct Ask {
    int days;
    bool ahead, made;     // with lookahead; made by the script while it runs, else known before
    bool inside = false;  // in the expression of a request for 240 minutes, which has lookahead as well
};
// Those that are known before the run come first.
const std::vector<Ask> asks{{2, false, false}, {2, true, false}, {3, false, false}, {3, true, false},
                            {5, false, false}, {5, true, false}, {2, true, false, true}, {3, true, false, true},
                            {2, false, true}, {2, true, true}, {3, false, true}, {3, true, true},
                            {5, false, true}, {5, true, true}, {2, true, true, true}, {3, true, true, true}};
constexpr const char* around = "240";
std::string timeframe(const Ask& ask) { return std::to_string(ask.days) + "D"; }

// The numbers of a bar's first and last row, and how many it has.
struct Rows {
    int first = 0, last = 0, count = 0;
    bool operator!=(const Rows& other) const {
        return first != other.first || last != other.last || count != other.count;
    }
};
Rows rows_of(const Bar& bar) {
    return {static_cast<int>(bar.open), static_cast<int>(bar.close), static_cast<int>(bar.volume)};
}
std::string text(const Rows& bar) {
    return std::to_string(bar.first) + '-' + std::to_string(bar.last) + " (" + std::to_string(bar.count) + " rows)";
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Rows value;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) value = rows_of(bar); },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps the bars that each request shows, one after the other, with the last row of the chart bar that is the first
// to show it.
struct Script final : source::PineStrategyHost {
    std::vector<Rows> now = std::vector<Rows>(asks.size());
    std::vector<std::vector<std::pair<int, Rows>>> shown = std::vector<std::vector<std::pair<int, Rows>>>(asks.size());

    explicit Script(const Kind& kind) {
        runtime_contexts().enable_history();
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(kind.hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), asks[i].inside ? around : timeframe(asks[i]), input_tf_,
                                   asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (asks[at].inside) make(at);
        else if (complete || asks[at].ahead) now[at] = rows_of(bar);
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (asks[i].made && asks[i].inside) make_around(i);
            else if (asks[i].made) make(i);
            if (now[i].count && (shown[i].empty() || shown[i].back().second != now[i]))
                shown[i].emplace_back(static_cast<int>(bar.close), now[i]);
        }
    }
    void make(std::size_t at) {
        auto& service = runtime_contexts();
        const auto key = timeframe(asks[at]);
        const auto handle = service.get_or_create({100 + at, key, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(key, asks[at].ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        now[at] = dynamic_cast<Made&>(service.published(handle)).value;
    }
    void make_around(std::size_t at);
};

// A request that is made while the script runs and has another one in its expression.
struct Around final : RuntimeContextEvaluator {
    Script& script;
    source::PineRuntimeSecurityCursor cursor;
    std::size_t at;

    Around(Script& host, source::PineRuntimeSecurityCursor made, std::size_t ask)
        : script(host), cursor(std::move(made)), at(ask) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar&, bool) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            script.make(at);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Script::make_around(std::size_t at) {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({200 + at, around, service.active_context()}, [&] {
        return std::make_unique<Around>(*this, make_runtime_security_cursor(around, true, false, false), at);
    });
    service.advance(handle, runtime_security_frontier());
}

int written(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
}

bool check(const Kind& kind, Stamp evening, const Told& told, const Behind& behind, const std::string& chart) {
    std::vector<Bar> input;
    // The rows that count for each date: on this chart, and inside a request in minutes.
    std::vector<Rows> dates_of[2];
    Rows waiting[2];  // those of an evening that is no date, for the next one
    for (Stamp date = std::min(evening, first_date); date <= last_date; ++date) {
        const bool late = date == evening, alone = late && !told.hours;
        // expectation corrected: a day off that nobody lists is no date behind a listed one -> it counts without a bar,
        // because the page says "every other scheduled day, with or without a bar".
        const bool off = behind.off && date == evening + 1, counted = off && told.off && !behind.told;
        if (!late && ((date + 3) % 7 > 4 || (off && !counted))) continue;
        const auto first = input.size();
        for (int at = late ? evening_from : kind.opens; !off && at < (late ? evening_until : kind.closes); ++at) {
            const auto number = static_cast<double>(input.size() + 1);
            input.push_back({number, number, number, number, 1, (date * 24 + at) * hour});
        }
        for (const std::size_t inside : {0, 1}) {
            // A chart of days takes every bar that it has. With the regular hours alone it has none of an evening with
            // which the data begin.
            const bool of_days = chart == "D" && !inside && !(alone && evening <= first_date && !kind.extended);
            Rows held = alone ? Rows{} : std::exchange(waiting[inside], {});
            for (auto row = first; row < input.size(); ++row) {
                const auto at = input[row].timestamp / hour % 24;
                const bool counts = of_days || (alone ? kind.extended && !kind.regular
                                                      : late || !kind.regular || (at >= 9 && at < 15));
                if (!counts) continue;
                if (!held.count++) held.first = static_cast<int>(row + 1);
                held.last = static_cast<int>(row + 1);
            }
            if (alone) waiting[inside] = held;
            else dates_of[inside].push_back(held);
        }
    }

    Script script(kind);
    bool ready = !told.off || script.add_session_holiday(written(evening));
    if (told.hours) ready = script.add_session_correction(written(evening), "1800-2000") && ready;
    if (behind.told) ready = script.add_session_holiday(written(evening + 1)) && ready;
    if (kind.extended) ready = script.set_syminfo_string("session_kind", "extended") && ready;
    if (kind.regular) ready = script.set_syminfo_string("regular_hours", "0900-1500:23456") && ready;
    if (ready) script.run(input.data(), static_cast<int>(input.size()), "60", chart);
    const auto name = std::string(kind.name) + ", an evening alone on " + std::to_string(written(evening))
        + told.name + behind.name + ", chart " + chart;
    if (!ready || script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < asks.size(); ++i) {
        const auto days = static_cast<std::size_t>(asks[i].days);
        const auto& dates = dates_of[asks[i].inside];
        const auto& shown = script.shown[i];
        if (days == 5) continue;  // none begins with the Monday
        // The last bar can go on behind the rows. With lookahead it shows from its second date on at the latest.
        for (std::size_t at = 0; asks[i].ahead ? at * days + 1 < dates.size() : (at + 1) * days < dates.size(); ++at) {
            Rows want = dates[at * days];
            for (auto date = at * days + 1; date < std::min((at + 1) * days, dates.size()); ++date) {
                if (!dates[date].count) continue;
                if (!want.count) want.first = dates[date].first;
                want.last = dates[date].last;
                want.count += dates[date].count;
            }
            const bool there = at < shown.size();
            const bool early = there && !asks[i].ahead && shown[at].first < want.last;
            if (there && !(shown[at].second != want) && !early) continue;
            std::cerr << "FAIL [" << name << "] " << timeframe(asks[i]) << (asks[i].ahead ? " with lookahead" : "")
                      << (asks[i].inside ? std::string(" inside ") + around : "")
                      << (asks[i].made ? ", made while it runs" : "") << ", bar " << at + 1 << ": expected the rows "
                      << text(want) << ", got " << (there ? text(shown[at].second) : "none")
                      << (early ? " with the chart bar that ends with row " + std::to_string(shown[at].first) : "")
                      << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// A share's file from midnight UTC on, by its first and last date in New York's winter or summer.
struct Cut {
    const char* name;
    Stamp midnight, last;
    int behind_utc;  // New York's clock, in hours
};
constexpr Stamp in_2030(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Cut cuts[]{{"from 19:00 on", in_2030(12, 18), on(1, 31), 5},
                     {"from 04:00 on", in_2030(7, 9), in_2030(8, 9), 4}};
constexpr Kind shares[]{{"a share's regular hours alone", "0930-1600", 0, 0, false, false},
                        {"a share's early and late bars, and every one counts", "0400-2000", 0, 0, true, false},
                        {"a share's early and late bars beside the regular hours", "0400-2000", 0, 0, true, true}};

bool check_cut(const Kind& kind, const Cut& cut, const std::string& chart) {
    std::vector<Bar> input;
    std::vector<Stamp> dates, date_of;  // the dates in the file, and the one of each row
    for (Stamp date = cut.midnight - 1; date <= cut.last; ++date) {
        if ((date + 3) % 7 > 4 || date == in_2030(12, 25) || date == on(1, 1)) continue;
        for (int half = 8; half < 40; ++half) {
            const Stamp opens = (date * 24 + cut.behind_utc) * hour + half * hour / 2;
            if (opens < cut.midnight * 24 * hour) continue;
            const auto number = static_cast<double>(input.size() + 1);
            input.push_back({number, number, number, number, 1, opens});
            if (dates.empty() || dates.back() != date) dates.push_back(date);
            date_of.push_back(date);
        }
    }

    Script script(kind);
    script.set_syminfo_timezone("America/New_York");
    bool ready = !kind.extended || script.set_syminfo_string("session_kind", "extended");
    if (kind.regular) ready = script.set_syminfo_string("regular_hours", "0930-1600") && ready;
    if (ready) script.run(input.data(), static_cast<int>(input.size()), "30", chart);
    const auto name = std::string(kind.name) + ", " + cut.name + ", chart " + chart;
    if (!ready || script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < asks.size(); ++i) {
        if (asks[i].inside) continue;
        // The first and the last date of each bar. The count begins anew with a year, and before the file every weekday
        // counts.
        std::vector<std::pair<Stamp, Stamp>> bars;
        bool begun = dates.front() < cut.midnight;  // whether the first bar opens before the file
        int count = 0, year = 0;
        for (const Stamp date : dates) {
            const auto of = static_cast<int>(native_calendar::native_civil_date(date).year);
            if (of != year) count = 0;
            if (!year)
                for (auto day = native_calendar::native_civil_days(of, 1, 1); day < date; ++day)
                    count += (day + 3) % 7 < 5;
            year = of;
            const bool opens = count++ % asks[i].days == 0;
            if (bars.empty()) begun = begun || !opens;
            if (bars.empty() || opens) bars.emplace_back(date, date);
            bars.back().second = date;
        }
        const auto& shown = script.shown[i];
        const auto at_row = [&](int number) { return date_of[static_cast<std::size_t>(number - 1)]; };
        // Such a first bar need not show at all. The last one can go on behind the rows.
        const std::size_t without = begun && (shown.empty() || at_row(shown[0].second.last) != bars[0].second) ? 1 : 0;
        for (std::size_t at = without; at + 1 < bars.size(); ++at) {
            const auto* const got = at - without < shown.size() ? &shown[at - without] : nullptr;
            const auto first = got ? at_row(got->second.first) : 0, last = got ? at_row(got->second.last) : 0;
            const bool early = got && !asks[i].ahead && at_row(got->first) < bars[at].second;
            if (got && !early && last == bars[at].second && ((begun && !at) || first == bars[at].first)) continue;
            std::cerr << "FAIL [" << name << "] " << timeframe(asks[i]) << (asks[i].ahead ? " with lookahead" : "")
                      << (asks[i].made ? ", made while it runs" : "") << ", bar " << at + 1 << ": expected the dates "
                      << written(bars[at].first) << '-' << written(bars[at].second) << ", got "
                      << (got ? std::to_string(written(first)) + '-' + std::to_string(written(last)) : "none")
                      << (early ? " with the chart bar of " + std::to_string(written(at_row(got->first))) : "")
                      << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Kind& kind : shares)
        for (const Cut& cut : cuts)
            for (const char* chart : {"60", "D"}) ok &= check_cut(kind, cut, chart);
    // The data can begin with such an evening, on a Saturday or on a day off that the run lists.
    for (const Kind& kind : kinds)
        for (const Stamp evening : {first_date - 2, first_date, on(3, 12), on(3, 13), friday, saturday})
            for (const Told& told : words) {
                // The regular hours have no row of an evening with hours of its own, and nobody lists a Saturday.
                const bool weekend = (evening + 3) % 7 > 4, listed_alone = told.off && !told.hours;
                if ((told.hours && kind.regular) || (weekend && *told.name) || (evening == first_date && !listed_alone))
                    continue;
                for (const Behind& behind : days_behind) {
                    // A weekend lies behind the last two. In front of the first bar inside the hours a weekday counts
                    // without a bar.
                    if (behind.off && (weekend || evening == friday || (evening == first_date && !behind.told)))
                        continue;
                    for (const char* chart : {"60", "D"}) ok &= check(kind, evening, told, behind, chart);
                }
            }
    return ok ? 0 : 1;
}

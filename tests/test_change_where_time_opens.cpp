#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// timeframe.change(tf) is true exactly where time(tf) shows a new opening. Recorded on
// TradingView with early and late bars: on the chart and in a request that carries them,
// the day, the week, the month and the hours begin with the first early bar and are counted
// from there; in a request with the regular hours they begin at the regular opening. By the
// same rule a day begins at the regular opening where a host names the regular hours alone
// and early and late bars come anyway: such a bar has no time("D"). Where the list of all
// trading days opens a day late, the hours of that day are counted from its own opening. A live
// run answers as the run over all bars does. The hours, dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr std::array<const char*, 7> timeframes{"D", "W", "2W", "M", "240", "60", "30"};

// January 2030: the 1st is a Tuesday, the 32nd is Friday, 1 February.
constexpr Stamp midnight(int date) { return 1'893'456'000'000 + (date - 1) * day; }
constexpr int first_date = 30, thin_date = 31, short_date = 32, holiday = 35, late_date = 38, last_date = 42;

// In minutes from midnight.
struct Market {
    const char* name;
    const char *hours, *kind;  // as the host names them
    int opens, closes;         // these hours
    int first, last;           // where the bars of a day begin and end
};
constexpr Market extended{"extended hours", "0400-2000", "extended", 240, 1200, 240, 1200};
constexpr Market regular{"regular hours", "0930-1600", "regular", 570, 960, 570, 960};
constexpr Market unnamed{"regular hours, early and late bars unnamed", "0930-1600", "regular", 570, 960, 240, 1200};

enum Lists { None, Holiday, ShortDay, AllDays, LateDay };
constexpr const char* list_names[]{"no list", "a holiday", "a short day", "all trading days",
                                   "all trading days, one opens late"};

// What the run is told, and how it gets its bars. A live run takes no gap inside the hours
// but on a holiday that it knows.
struct Way {
    Lists lists;
    bool live;

    // The days that trade. The 35th, a Monday, is a holiday without a bar.
    std::vector<int> dates() const {
        std::vector<int> days{first_date, thin_date, short_date, 36, 37, 38, 39, last_date};
        if (second_week() == holiday) days.insert(days.begin() + 3, holiday);
        return days;
    }
    int second_week() const { return live && lists != Holiday ? holiday : 36; }
    // Trading on the short day stops three hours early, on the late day it begins an hour and a
    // half after the usual opening.
    int cut(int date) const { return lists == ShortDay && date == short_date ? 180 : 0; }
    int late(int date) const { return lists == LateDay && date == late_date ? 90 : 0; }
    // On one day nobody trades in the first half hour, nor from 09:15 to 10:00.
    bool trades(const Market& market, int date, int at) const {
        if (late(date)) return at >= market.opens + late(date);
        return live || date != thin_date || (at >= market.first + 30 && (at < 555 || at >= 600));
    }
    // Whether the hours of its date hold a bar's opening.
    bool holds(const Market& market, Stamp open) const {
        const int date = static_cast<int>((open - midnight(1)) / day) + 1;
        const auto at = open % day / minute;
        return at >= market.opens + late(date) && at < market.closes - cut(date);
    }
};

std::string hhmm(int at) { return std::to_string(10000 + at / 60 * 100 + at % 60).substr(1); }

std::string spell(Stamp open) {
    const auto since = open - midnight(1);
    return "the " + std::to_string(since / day + 1) + ". " + hhmm(static_cast<int>(since % day / minute));
}

// The bars of `width` minutes that have a trade.
std::vector<Stamp> bars_of(const Market& market, const Way& way, int width) {
    std::vector<Stamp> opens;
    for (const int date : way.dates())
        for (int at = market.first; at < market.last - way.cut(date); at += 15) {
            if (!way.trades(market, date, at)) continue;
            const auto open = midnight(date) + (at - at % width) * minute;
            if (opens.empty() || opens.back() != open) opens.push_back(open);
        }
    return opens;
}

// Where the period begins that holds a bar: a day, one or two weeks and a month with the
// opening of their first trading day, the hours counted from the opening of their own day.
// Two weeks count from the year's first Monday, so one such period begins in the second week.
Stamp begin_of(const std::string& timeframe, Stamp open, const Market& market, const Way& way) {
    const int date = static_cast<int>((open - midnight(1)) / day) + 1;
    const auto opening = [&](int first) { return midnight(first) + (market.opens + way.late(first)) * minute; };
    if (timeframe == "D") return opening(date);
    if (timeframe == "W") return opening(date < holiday ? first_date : date < last_date ? way.second_week() : last_date);
    if (timeframe == "2W") return opening(date < holiday ? first_date : way.second_week());
    if (timeframe == "M") return opening(date < 32 ? first_date : 32);
    return open - (open - opening(date)) % (std::stoi(timeframe) * minute);
}

// The first bar of each period that begins after the first bar of all.
std::vector<Stamp> marks_of(const std::string& timeframe, const std::vector<Stamp>& bars, const Market& market,
                            const Way& way) {
    std::vector<Stamp> marks;
    std::optional<Stamp> begun;
    for (const auto open : bars) {
        if (!way.holds(market, open)) continue;
        const auto begin = begin_of(timeframe, open, market, way);
        if (open != bars.front() && begun != begin) marks.push_back(open);
        begun = begin;
    }
    return marks;
}

enum Asks { Itself, OtherSymbol };

class Reader final : public source::PineStrategyHost {
public:
    struct Look {
        Stamp open;
        std::array<bool, timeframes.size()> changed;   // timeframe.change(tf)
        std::array<Stamp, timeframes.size()> opening;  // time(tf)
    };
    std::vector<Look> chart, request;

    Reader(const Market& market, Asks asks) : asks_(asks) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_ == Itself) register_security_eval(0, "30", input_tf_, false, false);
        else register_security_eval(0, "TEST:B", "30", input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) read(request, bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override { read(chart, bar.timestamp); }

    void read(std::vector<Look>& looks, Stamp open) const {
        const auto before = looks.empty() ? na<Stamp>() : looks.back().open;
        if (before == open) return;  // the same bar once more
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Look look{open, {}, {}};
        for (std::size_t k = 0; k < timeframes.size(); ++k) {
            look.changed[k] = tf_change(before, open, timeframes[k], zone, hours);
            look.opening[k] = pine_time(open, timeframes[k], "", "", session_timeframe(), zone, hours);
        }
        looks.push_back(look);
    }

    const Asks asks_;
};

// Hands the market's facts and its list to the chart, or to the other symbol.
bool give(Reader& host, const Market& market, const Way& way, bool requested) {
    const auto fact = [&](const char* field, const char* chart_field, const std::string& value) {
        return requested ? host.set_symbol_facts("TEST:B", field, value)
                         : host.set_syminfo_string(chart_field, value);
    };
    bool ok = fact("session_kind", "session_kind", market.kind);
    if (requested)
        ok = ok && host.set_symbol_facts("TEST:B", "timezone", "UTC")
            && host.set_symbol_facts("TEST:B", "session", market.hours);
    if (&market == &extended)
        ok = ok && fact("regular_hours", "regular_hours", regular.hours)
            && fact("extended_hours", "extended_hours", extended.hours);
    if (way.lists == Holiday)
        ok = ok && (requested ? host.set_symbol_facts("TEST:B", "session_holidays", "20300204")
                              : host.add_session_holiday(20300204));
    if (way.lists == ShortDay) {
        const auto hours = hhmm(market.opens) + '-' + hhmm(market.closes - way.cut(short_date));
        ok = ok && (requested ? host.set_symbol_facts("TEST:B", "session_corrections", "20300201=" + hours)
                              : host.add_session_correction(20300201, hours.c_str()));
    }
    if (way.lists == AllDays || way.lists == LateDay) {
        std::vector<std::pair<Stamp, Stamp>> days;
        std::string rows;
        for (const int date : way.dates()) {
            days.emplace_back(midnight(date) + (market.opens + way.late(date)) * minute,
                              midnight(date) + market.closes * minute);
            rows += (rows.empty() ? "" : "\n") + std::to_string(days.back().first) + ','
                + std::to_string(days.back().second);
        }
        ok = ok && (requested ? host.set_symbol_facts("TEST:B", "session_calendar", rows)
                              : host.set_symbol_calendar(days));
    }
    return ok;
}

// The first place where two lists of bars part.
std::string parting(const std::vector<Stamp>& want, const std::vector<Stamp>& got) {
    const auto n = std::min(want.size(), got.size());
    const auto at = static_cast<std::size_t>(
        std::mismatch(want.begin(), want.begin() + static_cast<std::ptrdiff_t>(n), got.begin()).first - want.begin());
    const auto place = [&](const std::vector<Stamp>& list) { return at < list.size() ? spell(list[at]) : "none"; };
    return "expected " + place(want) + ", got " + place(got);
}

struct Row {
    const Market& chart;
    const Market& other;  // the requested symbol where it is not the chart's
};

bool check(const Row& row, Asks asks, const Way& way) {
    const auto opens = bars_of(row.chart, way, 15);
    std::vector<Bar> bars;
    for (const auto open : opens) bars.push_back({10, 10, 10, 10, 1, open});
    Reader host(row.chart, asks);
    bool ready = host.set_syminfo_string("tickerid", "TEST:A") && give(host, row.chart, way, false);
    if (asks == OtherSymbol) {
        std::vector<Bar> feed;
        std::vector<Stamp> ends;
        for (const auto open : bars_of(row.other, way, 30)) {
            feed.push_back({10, 10, 10, 10, 1, open});
            ends.push_back(open + 30 * minute);
        }
        ready = ready && give(host, row.other, way, true)
            && host.set_symbol_feed("TEST:B", "30", feed.data(), ends.data(), static_cast<int>(feed.size()));
    }
    const auto second_day = midnight(first_date + 1);
    if (way.live) {
        const auto known = std::lower_bound(opens.begin(), opens.end(), second_day) - opens.begin();
        ready = ready && host.stream_begin(bars.data(), static_cast<int>(known), "15", "15");
        // The list alone doesn't tell that no bar is missing ahead of a late opening.
        for (auto i = static_cast<std::size_t>(known); ready && i < bars.size(); ++i)
            ready = (way.lists != LateDay || host.stream_advance_time(bars[i].timestamp))
                && host.stream_push_bar(bars[i]);
        ready = ready && host.stream_end(false);
    } else if (ready) {
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        ready = !host.last_run_status();
    }

    const auto& requested = asks == Itself ? row.chart : row.other;
    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " [chart with " << row.chart.name << "; request of "
                         << (asks == Itself ? "the same symbol" : "another symbol with ")
                         << (asks == Itself ? "" : row.other.name) << "; " << list_names[way.lists] << "; "
                         << (way.live ? "live" : "all bars at once") << "] ";
    };
    // The request begins on the first day. Its last bar ends with the regular hours or later.
    const auto last = midnight(last_date) + (regular.closes - 30) * minute;
    if (!ready || !host.last_error().empty() || host.chart.size() != bars.size() || host.request.empty()
        || host.request.front().open >= second_day || host.request.back().open < last) {
        const auto place = [&](bool front) {
            return host.request.empty() ? "none" : spell((front ? host.request.front() : host.request.back()).open);
        };
        say("NOT COMPARED") << "expected " << bars.size() << " bars, a request from the first day to " << spell(last)
                            << " and no error, got " << host.chart.size() << " bars, " << place(true) << " to "
                            << place(false) << " and '" << host.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto compare = [&](const char* who, const std::vector<Reader::Look>& looks, const Market& market,
                             std::vector<Stamp> known) {
        // A chart shows no requested bar that opened before its first or closes after its last.
        known.erase(std::upper_bound(known.begin(), known.end(), looks.back().open), known.end());
        known.erase(known.begin(), std::lower_bound(known.begin(), known.end(), looks.front().open));
        for (std::size_t k = 0; k < timeframes.size(); ++k) {
            std::vector<Stamp> changed, opened;
            auto shown = na<Stamp>();
            for (const auto& look : looks) {
                if (look.changed[k]) changed.push_back(look.open);
                if (is_na(look.opening[k])) continue;
                if (&look != &looks.front() && look.opening[k] != shown) opened.push_back(look.open);
                shown = look.opening[k];
            }
            if (changed != opened) {
                say("FAIL") << who << ": timeframe.change(\"" << timeframes[k]
                            << "\") against the openings of time(): " << parting(opened, changed) << '\n';
                ok = false;
            }
            // With unnamed bars the rule places the days alone.
            if (&market == &unnamed && k > 0) continue;
            const auto want = marks_of(timeframes[k], known, market, way);
            if (changed == want) continue;
            say("FAIL") << who << ": timeframe.change(\"" << timeframes[k] << "\"): " << parting(want, changed) << '\n';
            ok = false;
        }
        // An early or late bar outside the hours has no time("D").
        const auto wrong = std::find_if(looks.begin(), looks.end(), [&](const Reader::Look& look) {
            return is_na(look.opening[0]) == way.holds(market, look.open);
        });
        if (wrong == looks.end()) return;
        say("FAIL") << who << ": time(\"D\") at " << spell(wrong->open) << ": expected "
                    << (is_na(wrong->opening[0]) ? "an opening, got none" : "none, got an opening") << '\n';
        ok = false;
    };
    compare("on the chart", host.chart, row.chart, opens);
    compare("in the request", host.request, requested, bars_of(requested, way, 30));
    return ok;
}
}  // namespace

int main() {
    // A chart with the early and late bars and one without them, each with a request that has
    // the other's, and a chart whose host doesn't name them.
    const Row rows[]{{extended, regular}, {regular, extended}, {unnamed, unnamed}};
    bool ok = true;
    for (const auto& row : rows)
        for (const auto lists : {None, Holiday, ShortDay, AllDays, LateDay}) {
            ok &= check(row, Itself, {lists, false});
            ok &= check(row, Itself, {lists, true});
            // A live run takes no bars of another symbol.
            ok &= check(row, OtherSymbol, {lists, false});
        }
    return ok ? 0 : 1;
}

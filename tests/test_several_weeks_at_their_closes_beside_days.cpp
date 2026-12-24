#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A chart bar of several days, weeks or months that your file stamps at its close begins behind the close of the bar
// before it: the requests that read a feed beside the chart find all of its days in it, and none in the bar before"
// (docs/pages/mtf.md). So a chart of 2W, 3M or 3D shows the same beside such bars as beside the same ones stamped at
// their openings: with lookahead its own first day, without it its own last one, and never a day of the next bar. That
// goes for daily bars in the auxiliary feed, whatever stamps these have, for shorter ones there and for the exchange's
// own days, also where nobody has told the run of a day off, and whether the script's text names the request or the
// script makes it while it runs.
//
// A file can count its pairs of weeks from another Monday than the calendar, and the stamp of a 3D bar tells only its
// last day. Nothing says there where the first bar of the file began (the same page), so neither that one is asked nor
// a week or a month that goes on behind it. Beside shorter bars and the exchange's own the first bar isn't, either: the
// data of such a run begin with the stamp of its first bar, and that is its end. A request that the script makes on it
// can have nothing to show yet. The last bar of such a file ends at its stamp, and beside the exchange's days each one
// does. But a run with the openings ends these with the calendar's. So only the chart bar's own days are asked there.
//
// Several days are counted by the sessions of their stamps, and beside a night one at a day's own close counts for the
// session behind it. If that one is off, the run with the openings counts the day behind it, too. So two days aren't
// compared there.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2028, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// The calendar counts two weeks from the first Monday of the year. The days begin ahead of it and end behind the chart.
constexpr Stamp monday = on(1, 3), first_date = monday - 14;
// The first days of a quarter and of a pair of weeks, and the last one of both.
constexpr Stamp days_off[]{on(4, 3), on(5, 8), on(6, 30)};
// The date that has this price where every weekday trades.
constexpr Stamp date_of(double price) {
    const Stamp place = static_cast<Stamp>(price) - 1;
    return first_date + place / 5 * 7 + place % 5;
}

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens;          // in minutes from midnight of the evening before the date
    int closes;         // in minutes from midnight of the date
    bool friday;        // whether a Monday opens on Friday's evening instead of Sunday's
    int night, resumes; // how long a night apart from the day lasts, and when the day follows, both in minutes

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 3 : 1), opens); }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", 300, 1080, 1020, false, 0, 0},
                           {"1700-1700", "Etc/GMT+5", 300, 1020, 1020, false, 0, 0},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 825, true, 840, 525},
                           {"0930-1600", "Etc/GMT+5", 300, 1440 + 570, 960, false, 0, 0}};

// A chart of the file's own bars from one date to the other. `counted` says whether the calendar counts them alike.
struct Chart {
    const char* timeframe;
    Stamp from, to;
    bool counted;

    // Tells the bars apart. `place` is that of the date among those that trade from the first one on.
    Stamp bar_of(Stamp date, Stamp place) const {
        const std::string text = timeframe;
        if (text == "3M") return (native_calendar::native_civil_date(date).month - 1) / 3;
        return text == "3D" ? place / 3 : (date - from) / 14;
    }
};
constexpr Chart charts[]{{"2W", monday, on(7, 14), true},
                         {"2W", monday + 7, on(4, 14), false},
                         {"3M", monday, on(9, 29), true},
                         {"3D", monday, on(3, 24), false}};

enum class Beside { opening, own_close, last_close, hours, official };
constexpr const char* names[]{"days at their openings", "days at their own closes",
                              "days at the last closes before them", "bars of four hours", "the exchange's own days"};
constexpr bool of_days(Beside kind) { return kind != Beside::hours && kind != Beside::official; }

struct Files {
    std::vector<Bar> chart, beside;
};
Files files(const Market& market, const Chart& chart, bool at_closes, Beside kind, bool with_days_off) {
    Files made;
    Stamp held = -1, place = 0;     // the newest chart bar, and the next date's place
    Stamp before = first_date - 3;  // the last date that traded, at first a Friday
    double number = 0;
    for (Stamp date = first_date; date <= chart.to + 14; ++date) {
        const bool off = std::find(std::begin(days_off), std::end(days_off), date) != std::end(days_off);
        if (weekday(date) > 4 || (with_days_off && off)) continue;
        ++number;
        const Stamp opens = market.opening(date), closes = market.at(date, market.closes);
        const auto add = [&](std::vector<Bar>& bars, Stamp stamp) {
            bars.push_back({number, number, number, number, 1, stamp});
        };
        const auto add_hours = [&](Stamp from, Stamp until) {
            for (; from < until; from += 240 * 60'000) add(made.beside, from);
        };
        if (kind == Beside::hours) {
            add_hours(opens, market.night ? opens + market.night * 60'000 : closes);
            if (market.night) add_hours(market.at(date, market.resumes), closes);
        } else {
            add(made.beside, kind == Beside::own_close ? closes
                : kind == Beside::last_close ? market.at(before, market.closes) : opens);
        }
        before = date;
        if (date < chart.from || date > chart.to) continue;
        const Stamp bar = chart.bar_of(date, place++);
        if (std::exchange(held, bar) != bar) add(made.chart, opens);
        made.chart.back().high = made.chart.back().close = number;
        if (at_closes) made.chart.back().timestamp = closes;
    }
    return made;
}

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) price = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for each timeframe with lookahead, on the even places, and without it: first in its text, then while it runs.
struct Script final : source::PineStrategyHost {
    using Looks = std::vector<double>;
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, std::vector<std::string> requested)
        : asked_(std::move(requested)), in_text_(2 * asked_.size()), known_(2 * in_text_) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(std::size_t id) {
        const auto& timeframe = asked_[id / 2];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({in_text_ + id, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < in_text_; ++id)
            register_security_eval(static_cast<int>(id), asked_[id / 2], input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; id < in_text_; ++id) known_[in_text_ + id] = made(id);
        looks.push_back(known_);
    }

    const std::vector<std::string> asked_;
    const std::size_t in_text_;
    Looks known_;
};

struct Result {
    std::vector<Script::Looks> looks;
    std::string error;
};
Result run(const Market& market, const Chart& chart, const std::vector<std::string>& asked, const Files& given,
           Beside kind) {
    Script script(market, asked);
    const Bar* const rows = given.beside.data();
    const int count = static_cast<int>(given.beside.size());
    const bool taken = kind == Beside::official ? script.set_native_security_feed("1D", rows, count)
        : script.set_aux_security_feed(rows, count, kind == Beside::hours ? "240" : "1D");
    if (taken)
        script.run(given.chart.data(), static_cast<int>(given.chart.size()), chart.timeframe, chart.timeframe);
    std::string error = script.last_error();
    if (error.empty() && script.looks.size() != given.chart.size()) error = "not every chart bar has run";
    return {script.looks, error};
}

// Whether a request can be compared with the one of the run with the openings. Of a chart that the calendar counts
// otherwise that goes for the bars between the first one and the last, and for a week or a month that began behind
// the first.
bool comparable(const Chart& chart, Beside kind, bool miscounted, const std::string& timeframe, bool ahead,
                double price, double second, bool newest) {
    if (miscounted && timeframe == "2D") return false;
    if (chart.counted) return true;
    if (newest || (kind == Beside::official && !ahead)) return false;
    const Stamp date = date_of(price);
    const auto civil = native_calendar::native_civil_date(date);
    const Stamp began = timeframe == "W" ? date - weekday(date)
        : timeframe == "M" ? native_calendar::native_civil_days(civil.year, civil.month, 1) : date;
    return began >= date_of(second);
}

bool as_at_openings(const Market& market, const Chart& chart, Beside kind, bool with_days_off) {
    const auto name = std::string("[") + market.hours + ", a chart of " + chart.timeframe
        + (chart.from != monday ? " from the second Monday" : "") + " at its closes, " + names[static_cast<int>(kind)]
        + " beside it" + (with_days_off ? ", three days off that nobody told] " : "] ");
    // The exchange's days make the bars that are longer than the chart's. Those between the two need a file.
    const std::string longer = std::string(chart.timeframe) == "3M" ? "6M" : "M";
    const auto asked = kind == Beside::official ? std::vector<std::string>{"D", longer}
                                                : std::vector<std::string>{"D", "2D", "W", "M"};
    const auto given = files(market, chart, true, kind, with_days_off);
    const auto want = run(market, chart, asked, files(market, chart, false, kind, with_days_off), kind);
    const auto got = run(market, chart, asked, given, kind);
    if (!want.error.empty() || !got.error.empty()) {
        std::cerr << "NOT COMPARED " << name << "at the openings '" << want.error << "', at the closes '" << got.error
                  << "'\n";
        return false;
    }
    const bool share = market.opens > 1440;  // it opens on the date itself
    const bool miscounted = kind == Beside::own_close && with_days_off && !share;
    bool ok = true;
    const std::size_t bars = got.looks.size(), in_text = 2 * asked.size();
    for (std::size_t id = 0; id < 2 * in_text; ++id)
        for (std::size_t bar = chart.counted && of_days(kind) && id < in_text ? 0 : 1; bar < bars; ++bar) {
            const auto& timeframe = asked[id % in_text / 2];
            const bool ahead = id % 2 == 0;
            double right = want.looks[bar][id];
            if (timeframe == "D") right = ahead ? given.chart[bar].open : given.chart[bar].close;
            else if (!comparable(chart, kind, miscounted, timeframe, ahead, right, given.chart[1].open,
                                 bar + 1 == bars)) continue;
            if (got.looks[bar][id] == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << timeframe << '"' << (ahead ? " with lookahead" : "")
                      << (id < in_text ? "" : ", made while it runs") << ", first on chart bar " << bar + 1 << " of "
                      << bars << ": expected " << right << ", got " << got.looks[bar][id] << ", beside bars at their"
                      << " openings " << want.looks[bar][id] << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const Beside kind :
                 {Beside::opening, Beside::own_close, Beside::last_close, Beside::hours, Beside::official}) {
                ok &= as_at_openings(market, chart, kind, false);
                // The days off lie at the edges of the bars that the calendar counts alike.
                if (of_days(kind) && chart.counted) ok &= as_at_openings(market, chart, kind, true);
            }
    return ok ? 0 : 1;
}

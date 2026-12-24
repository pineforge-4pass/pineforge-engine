#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "The days of an auxiliary feed beside a chart of weeks or months can be stamped at the close of the one before, too.
// A week opens with its first day, so there the chart's opening prices tell the two apart" (docs/pages/mtf.md): days
// that end at their stamps have the same ones. "A day counts as the date on which it trades, whether your file stamps
// it at its opening or at its close" (the same page). So a chart bar shows its own last day without lookahead, and
// never the first one of the next bar. And a request for a day, for several ones, a week or a month reads what it reads
// beside the same days stamped at their openings, whether the script's text names it or the script makes it while it
// runs. That is so whatever stamps the chart's own bars have, and also around days off of which nobody has told the
// run. It is the same with days that do end at their stamps. A few of them without a Friday can look like days at their
// openings, for most hours open the next day on the same evening. A week that closes with the day at its own stamp
// tells of both files that they end there.
//
// "If no chart bar opens at the price of a day, each day counts as the one that ends at its stamp, and a week can show
// the first price of the next one. The run warns of it then". The dates and the prices are made up: the days count from
// 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(2, 3), last_date = on(6, 27);  // from a Monday, the first weekday of its month
constexpr Stamp friday_off = on(4, 11), monday_off = on(5, 5);

struct Market {
    const char *hours, *zone;
    int behind_utc;  // in minutes
    int opens;       // in minutes from midnight of the evening before the date
    int closes;      // in minutes from midnight of the date
    bool friday;     // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 3 : 1), opens); }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", 300, 1080, 1020, false},
                           {"1700-1700", "Etc/GMT+5", 300, 1020, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 825, true},
                           {"0930-1600", "Etc/GMT+5", 300, 1440 + 570, 960, false}};
// A night apart from the day that opens at midnight in UTC, as at 19:00 in Chicago's summer. By the hours Monday's one
// opens on Friday's evening, and as a mere date that stamp would be a Saturday of the week before.
constexpr Market opens_at_midnight{"1900-0745,0830-1320:23456", "Etc/GMT+5", 300, 1140, 800, false};

enum class Stamped { opening, midnight, own_close, last_close, evening };
constexpr const char* stamp_names[]{"their openings", "midnight", "their own closes", "the last closes before them",
                                    "the evening behind the day before them"};

constexpr const char* requested[]{"D", "2D", "W", "M"};
// Each of them with lookahead, on the even places, and without: first those of the script's text, then those that are
// made while it runs.
constexpr int in_text = 2 * static_cast<int>(std::size(requested));
constexpr std::size_t last_days[]{1, in_text + 1};  // the days without lookahead
constexpr std::size_t first_days[]{0, in_text};     // and with it
using Looks = std::array<double, 2 * in_text>;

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

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(int id) {
        const std::string timeframe = requested[id / 2];
        const auto place = static_cast<std::uint64_t>(in_text + id);
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < in_text; ++id)
            register_security_eval(id, requested[id / 2], input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (int id = 0; id < in_text; ++id) known_[static_cast<std::size_t>(in_text + id)] = made(id);
        looks.push_back(known_);
    }

    Looks known_{};
};

struct Files {
    std::vector<Bar> chart, days;
};

// The days go on behind the chart. Its prices lie `apart` from theirs. If there are dates in `alone`, counted from the
// first one, only these trade. The newest bar of a `running` chart isn't over yet.
Files files(const Market& market, Stamped chart, Stamped days, bool months, bool with_days_off, double apart = 0,
            const std::vector<int>& alone = {}, bool running = false) {
    const Stamp chart_ends = months ? on(5, running ? 14 : 30) : on(6, running ? 18 : 20);
    Files made;
    Stamp held = -1;                // the week or the month of the newest chart bar
    Stamp before = first_date - 3;  // the last date that traded, at first a Friday
    double number = 0;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4 || (with_days_off && (date == friday_off || date == monday_off))) continue;
        if (!alone.empty() && std::find(alone.begin(), alone.end(), date - first_date) == alone.end()) continue;
        const auto stamp = [&](Stamped kind) {
            if (kind == Stamped::opening) return market.opening(date);
            if (kind == Stamped::midnight) return market.at(date, 0);
            if (kind == Stamped::evening) return market.at(before, market.opens);
            return market.at(kind == Stamped::own_close ? date : before, market.closes);
        };
        ++number;
        made.days.push_back({number, number, number, number, 1, stamp(days)});
        if (date <= chart_ends) {
            const Stamp period = months ? native_calendar::native_civil_date(date).month : (date - first_date) / 7;
            const double price = number + apart;
            if (std::exchange(held, period) != period)
                made.chart.push_back({price, price, price, price, 1, stamp(chart)});
            made.chart.back().high = made.chart.back().close = price;
            if (chart == Stamped::own_close) made.chart.back().timestamp = stamp(chart);
        }
        before = date;
    }
    return made;
}

struct Result {
    std::vector<Looks> looks;
    std::string said, error;
    bool warns() const { return said.find("\"days_stamped_at_a_close\"") != std::string::npos; }
};
Result run(const Market& market, const Files& given, bool months) {
    Script script(market);
    const std::string chart = months ? "1M" : "1W";
    if (script.set_aux_security_feed(given.days.data(), static_cast<int>(given.days.size()), "1D"))
        script.run(given.chart.data(), static_cast<int>(given.chart.size()), chart, chart);
    std::string error = script.last_error();
    if (error.empty() && script.looks.size() != given.chart.size()) error = "not every chart bar has run";
    return {script.looks, strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)), error};
}

std::string name_of(const Market& market, Stamped chart, Stamped days, bool months, bool with_days_off) {
    return std::string("[") + market.hours + ", a chart of " + (months ? "months" : "weeks") + " at "
        + stamp_names[static_cast<int>(chart)] + ", days at " + stamp_names[static_cast<int>(days)]
        + (with_days_off ? ", two days off that nobody told] " : "] ");
}

// Each chart bar shows its own last day.
bool shows_last_days(const std::string& name, const Files& given, const Result& got) {
    bool ok = true;
    for (std::size_t bar = 0; bar < got.looks.size(); ++bar)
        for (const std::size_t day : last_days) {
            if (got.looks[bar][day] == given.chart[bar].close) continue;
            ok = false;
            std::cerr << "FAIL " << name << (day < in_text ? "in the text" : "made while it runs") << ", chart bar "
                      << bar + 1 << ": expected its last day, " << given.chart[bar].close << ", got "
                      << got.looks[bar][day] << '\n';
        }
    return ok;
}

bool as_at_openings(const Market& market, Stamped chart, Stamped days, bool months, bool with_days_off) {
    const auto name = name_of(market, chart, days, months, with_days_off);
    const auto given = files(market, chart, days, months, with_days_off);
    const auto want = run(market, files(market, chart, Stamped::opening, months, with_days_off), months);
    const auto got = run(market, given, months);
    if (!want.error.empty() || !got.error.empty()) {
        std::cerr << "NOT COMPARED " << name << "'" << want.error << "' and '" << got.error << "'\n";
        return false;
    }
    bool ok = shows_last_days(name, given, got);
    for (std::size_t bar = 0; bar < got.looks.size(); ++bar)
        for (std::size_t id = 0; id < got.looks[bar].size(); ++id) {
            if (got.looks[bar][id] == want.looks[bar][id]) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << requested[id % in_text / 2] << '"'
                      << (id % 2 == 0 ? " with lookahead" : "") << (id < in_text ? "" : ", made while it runs")
                      << ", chart bar " << bar + 1 << ": expected " << want.looks[bar][id]
                      << " as beside days at their openings, got " << got.looks[bar][id] << '\n';
        }
    // The chart's own bars at a close can raise the warning themselves.
    if ((chart == Stamped::opening || chart == Stamped::midnight) && got.warns()) {
        ok = false;
        std::cerr << "FAIL " << name << "expected no warning, got " << got.said << '\n';
    }
    return ok;
}

// Without lookahead each chart bar shows its own last day, and with it its own first one. A newest bar that is still
// `running` isn't asked: the days go on inside of it.
bool shows_own_days(const Market& market, const std::string& name, const Files& given, bool months = false,
                    bool running = false) {
    auto got = run(market, given, months);
    if (!got.error.empty()) {
        std::cerr << "NOT COMPARED " << name << "'" << got.error << "'\n";
        return false;
    }
    if (running) got.looks.pop_back();
    bool ok = shows_last_days(name, given, got);
    for (std::size_t bar = 0; bar < got.looks.size(); ++bar)
        for (const std::size_t day : first_days) {
            if (got.looks[bar][day] == given.chart[bar].open) continue;
            ok = false;
            std::cerr << "FAIL " << name << (day < in_text ? "in the text" : "made while it runs") << ", chart bar "
                      << bar + 1 << ": expected its first day, " << given.chart[bar].open << ", got "
                      << got.looks[bar][day] << '\n';
        }
    return ok;
}

// "A market can trade the night in front of a day off. Then it counts for the next day that trades, and this day opens
// there. The run's own bars show it, [...] longer ones by their stamps" (docs/pages/timeframes.md). So a chart bar that
// is stamped on such an evening opens with its own first day.
bool opens_with_first_days(const Market& market, Stamped days) {
    return shows_own_days(market, name_of(market, Stamped::evening, days, false, true),
                          files(market, Stamped::evening, days, false, true));
}

// Each of three weeks is stamped at the last close in front of it, and between the first two lie a Friday and a whole
// week off of which nobody has told the run. By the hours the second one would begin on that Friday, a date of the
// first week. It opens behind its stamp all the same.
bool opens_behind_its_stamp(const Market& market, Stamped days) {
    return shows_own_days(market, name_of(market, Stamped::last_close, days, false, false) + "three weeks alone, ",
                          files(market, Stamped::last_close, days, false, false, 0, {0, 1, 2, 3, 14, 16, 17, 18, 21}));
}

// One or two weeks at their own closes or at the last ones before them, with a Friday that trades or without one.
bool shows_few_weeks(const Market& market, Stamped chart, Stamped days, bool one_week, bool friday) {
    std::vector<int> alone{0, 1, 2, 3};
    if (friday) alone.push_back(4);
    if (!one_week) alone.insert(alone.end(), {7, 8});
    return shows_own_days(market, name_of(market, chart, days, false, false) + (one_week ? "one week" : "two weeks")
                              + (friday ? ", " : " without a Friday, "),
                          files(market, chart, days, false, false, 0, alone));
}

// One week at its own close beside days at the last closes before them. The Monday behind the week has the same stamp,
// and here it closes at the week's price by chance. The opening price of the week still tells these days.
bool opens_with_its_first_day(const Market& market) {
    auto given = files(market, Stamped::own_close, Stamped::last_close, false, false, 0, {0, 1, 2, 3, 4, 7});
    given.chart.pop_back();
    given.days.back().close = given.chart.back().close;
    return shows_own_days(market, name_of(market, Stamped::own_close, Stamped::last_close, false, false)
                              + "one week, and the next Monday closes at its price, ", given);
}

// One week at the last close before it, and the Friday that ends there closes at the week's price by chance. The week
// opens with the first day behind its stamp and closes with its own last one all the same.
bool goes_on_behind_its_stamp(const Market& market, Stamped days) {
    auto given = files(market, Stamped::last_close, days, false, false, 0, {4, 7, 8, 9, 10, 11});
    given.chart.erase(given.chart.begin());
    given.days.front().high = given.days.front().close = given.chart.front().close;
    return shows_own_days(market, name_of(market, Stamped::last_close, days, false, false)
                              + "one week, and the Friday in front closes at its price, ", given);
}

// The data end with a Monday behind a Friday off. In its file the Monday has Thursday's close, and by the hours it
// would be that Friday, a day of the week in front. The chart's newest bar opens with it and has its date.
bool ends_behind_a_day_off(const Market& market, Stamped chart) {
    return shows_own_days(market, name_of(market, chart, Stamped::last_close, false, false)
                              + "the data end behind a Friday off, ",
                          files(market, chart, Stamped::last_close, false, false, 0, {0, 1, 2, 3, 7}));
}

// The prices of the days tell that the bars of such a chart end behind their stamps. The newest one can still be
// running, and its price says nothing against the others then. Nor does the bar of a day that opens on the evening in
// front of a day off: by the hours it would be the day off itself.
bool told_by_its_days(const Market& market, Stamped days, bool months, bool with_days_off) {
    return shows_own_days(market, name_of(market, Stamped::last_close, days, months, with_days_off)
                              + "the newest bar still running, ",
                          files(market, Stamped::last_close, days, months, with_days_off, 0, {}, true), months, true);
}

bool says_so(const Market& market, bool months) {
    const auto given = files(market, Stamped::opening, Stamped::last_close, months, false, 0.25);
    const auto got = run(market, given, months);
    if (got.error.empty() && got.warns() && got.said.find("The bars of the auxiliary feed") != std::string::npos)
        return true;
    std::cerr << "FAIL " << name_of(market, Stamped::opening, Stamped::last_close, months, false)
              << "with other prices on the chart: expected a warning of the feed, got " << got.said << " and '"
              << got.error << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool months : {false, true}) {
            for (const Stamped days : {Stamped::own_close, Stamped::last_close})
                for (const Stamped chart :
                     {Stamped::opening, Stamped::midnight, Stamped::own_close, Stamped::last_close})
                    for (const bool with_days_off : {false, true})
                        ok &= as_at_openings(market, chart, days, months, with_days_off);
            ok &= says_so(market, months);
        }
    for (const Stamped days : {Stamped::opening, Stamped::midnight, Stamped::own_close, Stamped::last_close}) {
        ok &= opens_with_first_days(markets[2], days);
        for (const Market& market : markets) {
            ok &= opens_behind_its_stamp(market, days);
            ok &= goes_on_behind_its_stamp(market, days);
            for (const bool months : {false, true}) ok &= told_by_its_days(market, days, months, false);
            for (const Stamped chart : {Stamped::own_close, Stamped::last_close})
                for (const bool one_week : {true, false})
                    for (const bool friday : {false, true})
                        ok &= shows_few_weeks(market, chart, days, one_week, friday);
        }
    }
    for (const bool months : {false, true}) ok &= told_by_its_days(markets[2], Stamped::evening, months, true);
    for (const Stamped days : {Stamped::own_close, Stamped::last_close})
        for (const Stamped chart : {Stamped::opening, Stamped::midnight, Stamped::own_close, Stamped::last_close})
            ok &= as_at_openings(opens_at_midnight, chart, days, false, false);
    for (const Market& market : markets) {
        ok &= opens_with_its_first_day(market);
        for (const Stamped chart : {Stamped::opening, Stamped::midnight, Stamped::own_close, Stamped::last_close})
            ok &= ends_behind_a_day_off(market, chart);
    }
    return ok ? 0 : 1;
}

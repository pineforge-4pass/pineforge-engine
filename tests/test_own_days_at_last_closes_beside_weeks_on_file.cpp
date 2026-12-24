#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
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

// A file can stamp each day at the close of the one before, Monday's at Friday's. Days at their own closes have the
// same stamps. "The exchange's own weeks or months tell it of days, too: each of them opens with its first day, at the
// price of that day" (docs/pages/mtf.md). So a request for several days, a week or a month reads beside either kind
// what it reads beside the same days stamped at their openings, with lookahead and without, whether the script's text
// names it or the script makes it while it runs. That is so on a chart of these days and on one that the run joins from
// them, and also around days off of which nobody has told the run. Nothing is in question then, and the run is silent.
// The same goes for a single month on file that begins with a Saturday which nobody told, also where the file stamps it
// on the evening before or at its own close: by the hours it opens on the Monday then. What "M" shows of a month that
// is stamped at its own close isn't asked there: beside days at their openings it opens on the Monday, too.
//
// Round the clock each day ends where the next one opens, and weeks and months tell a file that stamps each day at its
// end as well (the same page), also where they are stamped at their own ends. There each request reads what it reads
// from the same days at their openings with nothing beside them.
//
// Where no week or month opens at the price of a day, nothing tells the two kinds apart, and the run warns of it. The
// dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
struct Dates {
    Stamp first, last;
};
constexpr Dates five_months{on(2, 3), on(6, 27)};    // from a Monday, the first weekday of its month
constexpr Dates april_and_may{on(4, 1), on(5, 30)};  // neither of the two begins with a Monday
constexpr Dates february_and_march{on(2, 3), on(3, 28)};
constexpr Stamp friday_off = on(4, 11), monday_off = on(5, 5), saturday = on(3, 1);

// What happens without a word to the run.
enum class Untold { nothing, days_off, saturday };
constexpr const char* untold_names[]{"", ", two days off that nobody told", ", a Saturday that nobody told"};

struct Market {
    const char *hours, *zone;
    int behind_utc;          // in minutes
    int opens;               // in minutes from midnight of the evening before the date
    int closes;              // in minutes from midnight of the date
    bool friday;             // whether a Monday opens on Friday's evening instead of Sunday's
    bool every_day = false;  // else the days are the weekdays

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 3 : 1), opens); }
};
constexpr Market markets[]{{"1800-1700", "Etc/GMT+5", 300, 1080, 1020, false},
                           {"1700-1700", "Etc/GMT+5", 300, 1020, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 825, true},
                           {"0930-1600", "Etc/GMT+5", 300, 1440 + 570, 960, false}};
constexpr Market with_named_days{"0930-1600:23456", "Etc/GMT+5", 300, 1440 + 570, 960, false};
constexpr Market round_the_clock{"24x7", "UTC", 0, 1440, 1440, false, true};

// A week or a month at its own close is stamped with its last day.
enum class Stamped { opening, midnight, own_close, last_close, evening };
constexpr const char* stamp_names[]{"their openings", "midnight", "their own closes", "the last closes before them",
                                    "18:00 on the evening before"};

constexpr const char* requested[]{"2D", "W", "M"};
// Each of them with lookahead, on the even places, and without: first those of the script's text, then those that are
// made while it runs.
constexpr int in_text = 2 * static_cast<int>(std::size(requested));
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
        set_syminfo_type(market.every_day ? "crypto" : "futures");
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
    std::vector<Bar> days, longer;
};

// The weeks or the months on file, the last of them not over yet. Their prices lie `apart` from those of the days.
Files files(const Market& market, const Dates& dates, Stamped days, Stamped longer, bool months, Untold untold,
            double apart = 0) {
    Files made;
    Stamp held = -1;  // the week or the month of the newest longer bar
    Stamp before = dates.first - (weekday(dates.first) == 0 && !market.every_day ? 3 : 1);  // the last date that traded
    double number = 0;
    for (Stamp date = dates.first; date <= dates.last; ++date) {
        const bool trades = weekday(date) < 5 || market.every_day || (untold == Untold::saturday && date == saturday);
        if (!trades || (untold == Untold::days_off && (date == friday_off || date == monday_off))) continue;
        const auto stamp = [&](Stamped kind) {
            if (kind == Stamped::opening) return market.opening(date);
            if (kind == Stamped::midnight) return market.at(date, 0);
            if (kind == Stamped::evening) return market.at(date - 1, 1080);
            return market.at(kind == Stamped::own_close ? date : before, market.closes);
        };
        ++number;
        made.days.push_back({number, number, number, number, 1, stamp(days)});
        const Stamp period = months ? native_calendar::native_civil_date(date).month : (date - dates.first) / 7;
        const double price = number + apart;
        if (std::exchange(held, period) != period)
            made.longer.push_back({price, price, price, price, 1, stamp(longer)});
        made.longer.back().high = made.longer.back().close = price;
        if (longer == Stamped::own_close) made.longer.back().timestamp = stamp(longer);
        before = date;
    }
    return made;
}

struct Result {
    std::vector<Looks> looks;
    std::string said, error;
    bool warns() const { return said.find("\"days_stamped_at_a_close\"") != std::string::npos; }
};
Result run(const Market& market, const Files& given, bool months, const char* chart) {
    Script script(market);
    if (given.longer.empty() || script.set_native_security_feed(months ? "1M" : "1W", given.longer.data(),
                                                                static_cast<int>(given.longer.size())))
        script.run(given.days.data(), static_cast<int>(given.days.size()), "1D", chart);
    std::string error = script.last_error();
    if (error.empty() && script.looks.empty()) error = "no chart bar has run";
    return {script.looks, strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)), error};
}

bool as_at_openings(const Market& market, const Dates& dates, Stamped days, Stamped longer, bool months,
                    const char* chart, Untold untold) {
    const auto name = std::string("[") + market.hours + ", a chart of " + chart + ", days at "
        + stamp_names[static_cast<int>(days)] + ", " + (months ? "months" : "weeks") + " on file at "
        + stamp_names[static_cast<int>(longer)] + (&dates == &april_and_may ? ", April and May alone" : "")
        + untold_names[static_cast<int>(untold)] + "] ";
    auto opened = files(market, dates, Stamped::opening, longer, months, untold);
    if (market.every_day) opened.longer.clear();
    const auto want = run(market, opened, months, chart);
    const auto got = run(market, files(market, dates, days, longer, months, untold), months, chart);
    if (!want.error.empty() || !got.error.empty() || want.looks.size() != got.looks.size()) {
        std::cerr << "NOT COMPARED " << name << want.looks.size() << " and " << got.looks.size() << " chart bars, '"
                  << want.error << "' and '" << got.error << "'\n";
        return false;
    }
    const bool opens_by_hours = longer == Stamped::own_close && untold == Untold::saturday;
    bool ok = true;
    for (std::size_t bar = 0; bar < got.looks.size() && ok; ++bar)
        for (std::size_t id = 0; id < got.looks[bar].size(); ++id) {
            if (opens_by_hours && *requested[id % in_text / 2] == 'M') continue;
            if (got.looks[bar][id] == want.looks[bar][id]) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << requested[id % in_text / 2] << '"'
                      << (id % 2 == 0 ? " with lookahead" : "") << (id < in_text ? "" : ", made while it runs")
                      << ", chart bar " << bar + 1 << ": expected " << want.looks[bar][id]
                      << " as beside days at their openings, got " << got.looks[bar][id] << '\n';
        }
    if (!got.warns()) return ok;
    std::cerr << "FAIL " << name << "expected no warning, got " << got.said << '\n';
    return false;
}

bool says_so(const Market& market, bool months) {
    const auto given = files(market, five_months, Stamped::last_close, Stamped::opening, months, Untold::nothing,
                             0.25);
    const auto got = run(market, given, months, "1D");
    if (got.error.empty() && got.warns()) return true;
    std::cerr << "FAIL [" << market.hours << ", " << (months ? "months" : "weeks")
              << " on file with other prices] expected a warning, got " << got.said << " and '" << got.error << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool months : {false, true}) {
            for (const Stamped longer : {Stamped::opening, Stamped::midnight})
                for (const char* const chart : {"1D", "2D", "1W"})
                    for (const Stamped days : {Stamped::last_close, Stamped::own_close})
                        for (const Untold untold : {Untold::nothing, Untold::days_off})
                            ok = as_at_openings(market, five_months, days, longer, months, chart, untold) && ok;
            ok = says_so(market, months) && ok;
        }
    for (const Stamped days : {Stamped::last_close, Stamped::own_close}) {
        // Without a break between two days these months open at the time at which the day before them closes.
        ok = as_at_openings(markets[1], april_and_may, days, Stamped::opening, true, "1D", Untold::nothing) && ok;
        // Nothing but March tells these days, and it begins with the Saturday.
        for (const Market& market : {markets[3], with_named_days})
            for (const Stamped longer : {Stamped::opening, Stamped::midnight, Stamped::evening, Stamped::own_close})
                for (const char* const chart : {"1D", "2D", "1W"})
                    ok = as_at_openings(market, february_and_march, days, longer, true, chart, Untold::saturday) && ok;
    }
    // Round the clock a file of openings stays one.
    constexpr std::pair<Stamped, Stamped> days_and_longer[]{{Stamped::own_close, Stamped::opening},
                                                            {Stamped::own_close, Stamped::own_close},
                                                            {Stamped::opening, Stamped::opening}};
    for (const auto& [days, longer] : days_and_longer)
        for (const bool months : {false, true})
            for (const char* const chart : {"1D", "2D", "1W"})
                ok = as_at_openings(round_the_clock, five_months, days, longer, months, chart, Untold::nothing) && ok;
    return ok ? 0 : 1;
}

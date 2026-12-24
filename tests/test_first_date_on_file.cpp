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

// A chart of weeks or months can have the exchange's own days, weeks or months beside it, each stamped at midnight by
// the exchange's clock. Such a stamp "carries only a date and counts as that one" (docs/pages/mtf.md). A request's
// data begin at midnight in UTC of the date on which the first chart bar opens (docs/pages/public-contract.md, "Data
// for Pine requests"), and east of Greenwich the exchange's midnight of that date lies ahead of it. The first bar on
// file is in the data all the same. So with lookahead the first chart bar shows the day, the two weeks or the month
// that opens with the first date, and without it every bar has been there since. That goes for a request in the
// script's text and for one that the script makes while it runs.
//
// So it is where the run states an earlier beginning than the chart's (security_range_start_ms). In Sydney's summer a
// session opens an hour ahead of midnight in UTC. There the first chart bar takes the data to the UTC date before, and
// a stated beginning leaves out the day that has opened by then.
//
// The dates and the prices are made up: each day trades at its number, and official bars close half a point higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Four whole weeks from a Monday to a Friday, the trading days of one month. Two weeks count from the first Monday of
// the year, the 4th of January, so one such bar opens with the first day here, too.
constexpr Stamp first = native_calendar::native_civil_days(2027, 2, 1), last = first + 25, utc_day = 86'400'000;
constexpr bool trades(Stamp date) { return (date - first) % 7 < 5; }
constexpr double price_of(Stamp date) { return static_cast<double>((date - first) / 7 * 5 + (date - first) % 7 + 1); }

struct Market {
    const char *hours, *zone, *type;
    int ahead;  // of UTC, in hours, on every date here
    int opens;  // in minutes from midnight of the date

    Stamp midnight(Stamp date) const { return (date * 1440 - ahead * 60) * 60'000; }
    Stamp opening(Stamp date) const { return midnight(date) + opens * 60'000; }
};
constexpr Market markets[]{{"0845-1345", "Asia/Taipei", "futures", 8, 525},
                           {"0900-1500", "Asia/Tokyo", "stock", 9, 540},
                           {"0900-1730", "Europe/Berlin", "stock", 1, 540},
                           {"1000-1600", "Australia/Sydney", "stock", 11, 600}};

struct Timeframe {
    const char* name;
    int days;  // from the opening date of a bar to that of the next one

    Stamp ends(Stamp opens) const { return days == 1 ? opens : opens + days - 3; }  // on a Friday
};
constexpr Timeframe one_day{"D", 1}, one_week{"W", 7}, two_weeks{"2W", 14}, one_month{"M", 28};

struct Ask {
    Timeframe chart, file, asked;
};
constexpr Ask days_on_weeks{one_week, one_day, one_day};
constexpr Ask asks[]{days_on_weeks,
                     {one_week, one_day, two_weeks},
                     {one_week, one_day, one_month},
                     {one_week, one_week, one_week},
                     {one_week, one_month, one_month},
                     {one_month, one_day, one_day},
                     {one_month, one_week, one_week},
                     {one_month, one_month, one_month}};

// What a request shows: the prices at which its bar opens and closes, and without lookahead how many have ended.
struct Look {
    double open = 0, close = 0;
    int bars = 0;

    void take(const Bar& bar, bool ahead) { *this = {bar.open, bar.close, ahead ? 0 : bars + 1}; }
};

// This on the chart bar that goes from one date to the other. The data begin with `begins`.
Look expected(const Timeframe& asked, bool ahead, Stamp begins, Stamp from, Stamp to) {
    Look look;
    for (Stamp opens = begins; opens <= (ahead ? from : to); ++opens) {
        if (!trades(opens) || (opens - first) % asked.days != 0 || (!ahead && asked.ends(opens) > to)) continue;
        look = {price_of(opens), price_of(asked.ends(opens)) + 0.5, ahead ? 0 : look.bars + 1};
    }
    return look;
}

constexpr const char* requests[]{"in the script's text, lookahead", "in the script's text",
                                 "made while it runs, lookahead", "made while it runs"};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Look shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown.take(bar, cursor.lookahead_on);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<Look, 4>> looks;  // by chart bar: what each request shows

    Script(const Market& market, const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    Look made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 3;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, asked_, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)].take(bar, id == 0);
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    const std::string asked_;
    std::array<Look, 2> known_{};
};

enum class Stamped { opening, utc_midnight, own_midnight };
Stamp stamp_of(const Market& market, Stamped stamped, Stamp date) {
    return stamped == Stamped::opening ? market.opening(date)
        : stamped == Stamped::utc_midnight ? date * utc_day : market.midnight(date);
}

// The bars of a timeframe from a date on, with their first and last dates. Each closes `above` the price of its last.
struct Bars {
    const std::string timeframe;
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> dates;

    Bars(const Market& market, const Timeframe& unit, Stamp from, Stamped stamped, double above)
        : timeframe(std::string("1") + unit.name) {
        for (Stamp date = from; date <= last; ++date) {
            if (!trades(date)) continue;
            const double price = price_of(date);
            if ((date - first) % unit.days == 0) {
                rows.push_back({price, price, price, price, 1, stamp_of(market, stamped, date)});
                dates.emplace_back(date, date);
            }
            rows.back().high = rows.back().close = price + above;
            dates.back().second = date;
        }
    }
};

bool check(const Market& market, const Ask& ask, Stamped stamped, bool stated) {
    const Bars chart(market, ask.chart, stated ? first + 14 : first, stamped, 0),
        file(market, ask.file, first, Stamped::own_midnight, 0.5);
    const Stamp start = (stated ? first : market.opening(first) / utc_day) * utc_day;
    Stamp begins = first;
    while (market.opening(begins) < start) ++begins;
    Script script(market, ask.asked.name);
    if (stated) script.set_syminfo_metadata("security_range_start_ms", static_cast<double>(start));
    const auto name = std::string(market.zone) + ", a chart of " + chart.timeframe + " stamped at "
        + (stamped == Stamped::opening ? "its openings" : "midnight in UTC") + ", bars of " + file.timeframe
        + " on file" + (stated ? ", an earlier beginning stated" : "");
    if (script.set_native_security_feed(file.timeframe, file.rows.data(), static_cast<int>(file.rows.size())))
        script.run(chart.rows.data(), static_cast<int>(chart.rows.size()), chart.timeframe, chart.timeframe);
    if (!script.last_error().empty() || script.looks.size() != chart.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.rows.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request)
        for (std::size_t bar = 0; bar < script.looks.size(); ++bar) {
            const auto [from, to] = chart.dates[bar];
            const Look want = expected(ask.asked, request % 2 == 0, begins, from, to), got = script.looks[bar][request];
            if (got.open == want.open && got.close == want.close && got.bars == want.bars) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << ask.asked.name << "\" " << requests[request] << ", first on bar "
                      << bar + 1 << " of " << script.looks.size() << ": expected " << want.open << " to " << want.close
                      << " and " << want.bars << " ended, got " << got.open << " to " << got.close << " and "
                      << got.bars << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped stamped : {Stamped::opening, Stamped::utc_midnight}) {
            for (const Ask& ask : asks) ok &= check(market, ask, stamped, false);
            ok &= check(market, days_on_weeks, stamped, true);
        }
    return ok ? 0 : 1;
}

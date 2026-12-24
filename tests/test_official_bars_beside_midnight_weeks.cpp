#include <pineforge/native_calendar.hpp>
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

// A chart of weeks or months can be run from bars that are stamped at midnight of their first date, by the exchange's
// clock or by UTC, with the exchange's official days, weeks or months beside them (strategy_set_native_security_feed).
// Where a day opens on the evening before, that midnight lies behind its opening, and the official bars can have the
// one stamp or the other. "A row stamped at midnight ... carries only a date and counts as that one"
// (docs/pages/mtf.md), in both files. So each request shows what it shows beside two files that are stamped at the
// openings: with lookahead the day, the week or the month in which the chart bar opens, and without it the last one
// that has ended by the chart bar's end. The day with lookahead is then never the last one of the week before, and a
// month isn't over after its first week. That goes for a request in the script's text and for one that the script makes
// while it runs, and also with an auxiliary feed of hours beside the two files.
//
// So it does with a feed of days beside them, whatever stamps that one has. A share's day opens behind its midnight,
// and there the feed's next day can be stamped inside the exchange's bar of the day before. It doesn't take that bar
// into its own month: the last day of March is a Monday here, and it belongs to March.
//
// It is the same where the chart's own weeks open at their stamps, and the official bars alone have dates. "2W" on a
// chart of weeks is then never over after its first week. So it is where these weeks are stamped at the close in front
// of them, an hour ahead of their opening, but for lookahead: with that a request "shows the last bar that isn't
// stamped behind the chart bar's own opening" (the same page), and such a chart opens at its stamp. And the run can
// join a chart of two weeks from such weeks.
//
// A month that is stamped ahead of its opening, at the close in front of it or at midnight before a share opens, has
// its stamp in the last official day of the month before. That day stays in its own month all the same, so two months
// aren't over without it. Two openings can hide such a fault: a month put together without its last day under 19:00,
// where midnight in UTC lies in Chicago's summer, and looked for under 17:00, where the day opens, isn't found, and the
// chart's own price is shown in its place. That is right by luck alone. So two months are asked, and not the one.
//
// The last market trades the night of a Monday on Sunday's evening, and its hours "put the night of a Monday on
// Friday's evening" (docs/pages/timeframes.md). There midnight in UTC lies on the Sunday between the two: in winter
// ahead of the evening, and in summer at its very opening. One such row that is no opening shows that all of them are
// dates.
//
// The dates and the prices are made up: each day trades at its number, and official bars close half a point higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// From a Monday, the first weekday of March, to a Friday, the last one of May: thirteen weeks in three months.
constexpr Stamp first = native_calendar::native_civil_days(2031, 3, 3);
constexpr Stamp last = native_calendar::native_civil_days(2031, 5, 30);
constexpr bool trades(Stamp date) { return (date - first) % 7 < 5; }
constexpr double price_of(Stamp date) { return static_cast<double>((date - first) / 7 * 5 + (date - first) % 7 + 1); }

struct Market {
    const char *hours, *zone, *type;
    int behind_utc;    // in hours, up to the second Sunday of March
    bool summer_time;  // whether the clock goes an hour ahead on that Sunday, at two in the morning
    int opens;         // in minutes from midnight of the date
    bool friday;       // whether a Monday trades from Friday's evening on instead of Sunday's

    Stamp at(Stamp date, int minutes) const {
        const Stamp clock = date * 1440 + minutes, change = (first + 6) * 1440 + 120;
        return (clock + (behind_utc - (summer_time && clock >= change ? 1 : 0)) * 60) * 60'000;
    }
    Stamp opening(Stamp date) const { return at(date - (friday && (date - first) % 7 == 0 ? 2 : 0), opens); }
};
constexpr Market markets[]{{"1700-1600:23456", "America/Chicago", "futures", 6, true, -420, false},
                           {"1800-1700", "America/New_York", "futures", 5, true, -360, false},
                           {"1500-0500,0845-1345", "Asia/Taipei", "futures", -8, false, -540, true},
                           {"0930-1600", "America/New_York", "stock", 5, true, 570, false},
                           {"1900-0745,0830-1320:23456", "America/Chicago", "futures", 6, true, -300, false}};

enum class Stamped { opening, own_midnight, utc_midnight, close_before };
constexpr const char* stamp_names[]{"their opening", "midnight of the exchange", "midnight in UTC",
                                    "the close in front of them"};
Stamp stamp_of(const Market& market, Stamped stamped, Stamp date) {
    if (stamped == Stamped::close_before) return market.opening(date) - 3'600'000;
    return stamped == Stamped::opening ? market.opening(date)
        : stamped == Stamped::own_midnight ? market.at(date, 0) : date * 86'400'000;
}

// What a script asks for on which chart, beside which official bars. These give a request of their own timeframe its
// prices, and days those of one that is longer than the chart's, too. A week of the chart itself stays the chart's.
struct Ask {
    const char *chart, *file, *asked;
    bool official;               // whether it shows official prices
    const char* rows = nullptr;  // the timeframe of the rows from which the run joins that chart, if it does
};
constexpr Ask asks[]{{"1W", "1D", "D", true}, {"1W", "1D", "W", false}, {"1W", "1D", "2W", true},
                     {"1W", "1D", "M", true}, {"1W", "1W", "W", true},  {"1W", "1M", "M", true},
                     {"1M", "1D", "D", true}, {"1M", "1W", "W", true},  {"1M", "1M", "M", true},
                     {"1M", "1D", "2M", true}, {"2W", "1D", "D", true, "1W"}, {"2W", "1W", "W", true, "1W"}};

// The number of the bar that holds a date. Two weeks count from the first Monday of the year, the 6th of January, and
// two months from January, so one such bar begins with the chart.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "2M") return (native_calendar::native_civil_date(date).month - 1) / 2;
    if (timeframe.back() == 'M') return native_calendar::native_civil_date(date).month;
    return timeframe.back() == 'D' ? date : (date - first) / (timeframe == "2W" ? 14 : 7);
}

// The last date on which the bar that holds `date` trades.
Stamp last_of(const std::string& timeframe, Stamp date) {
    const Stamp bar = bar_of(timeframe, date);
    Stamp end = date;
    for (Stamp next = date; bar_of(timeframe, next) == bar; ++next)
        if (trades(next)) end = next;
    return end;
}

// The close that a request shows on the chart bar that goes from one date to the other. 0 is none.
double expected(const Ask& ask, bool ahead, Stamp from, Stamp to) {
    Stamp date = ahead ? std::min(last_of(ask.asked, from), last) : to;
    while (!ahead && date >= first && (!trades(date) || last_of(ask.asked, date) != date)) --date;
    return date < first ? 0 : price_of(date) + (ask.official ? 0.5 : 0);
}

constexpr const char* requests[]{"in the script's text, lookahead", "in the script's text",
                                 "made while it runs, lookahead", "made while it runs"};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by chart bar: the close that each request shows

    Script(const Market& market, const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
        runtime_contexts().enable_history();
    }

private:
    double made(bool ahead) {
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
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    const std::string asked_;
    std::array<double, 2> known_{};
};

// The bars of a timeframe with their first and last dates, each closing `above` the price of its last one.
struct Bars {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> dates;

    Bars(const Market& market, const char* timeframe, Stamped stamped, double above, Stamp until = last) {
        for (Stamp date = first; date <= until; ++date) {
            if (!trades(date)) continue;
            const double price = price_of(date);
            if (dates.empty() || bar_of(timeframe, dates.back().first) != bar_of(timeframe, date)) {
                rows.push_back({price, price, price, price, 1, stamp_of(market, stamped, date)});
                dates.emplace_back(date, date);
            }
            rows.back().high = rows.back().close = price + above;
            dates.back().second = date;
        }
    }
};

// The auxiliary feed beside the two files, if there is one, and where it stamps its days.
struct Beside {
    const char* timeframe = nullptr;
    Stamped days = Stamped::opening;
};

bool check(const Market& market, const Ask& ask, Stamped stamped, Stamped official, const Beside& beside) {
    const std::string rows_tf = ask.rows ? ask.rows : ask.chart, feed_tf = beside.timeframe ? beside.timeframe : "";
    const Stamp until = ask.rows ? last - 7 : last;  // whole pairs of weeks
    const Bars chart(market, ask.chart, stamped, 0, until), given(market, rows_tf.c_str(), stamped, 0, until),
        file(market, ask.file, official, 0.5);
    std::vector<Bar> feed;
    for (Stamp date = first; feed_tf == "60" && date <= last; ++date)
        for (int hour = 0; trades(date) && hour < 23; ++hour) {
            const double price = price_of(date);
            feed.push_back({price, price, price, price, 1, market.at(date, market.opens + hour * 60)});
        }
    if (feed_tf == "1D") feed = Bars(market, "1D", beside.days, 0).rows;
    Script script(market, ask.asked);
    const auto name = std::string(market.hours) + ", a chart of " + ask.chart
        + (ask.rows ? std::string(" joined from ") + ask.rows : "") + ", stamped at "
        + stamp_names[static_cast<int>(stamped)] + ", official bars of " + ask.file + " at "
        + stamp_names[static_cast<int>(official)] + (feed_tf == "60" ? ", hours beside them" : "")
        + (feed_tf == "1D" ? std::string(", days beside them at ") + stamp_names[static_cast<int>(beside.days)] : "");
    if (script.set_native_security_feed(ask.file, file.rows.data(), static_cast<int>(file.rows.size()))
        && (feed.empty() || script.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), feed_tf)))
        script.run(given.rows.data(), static_cast<int>(given.rows.size()), rows_tf, ask.chart);
    if (!script.last_error().empty() || script.looks.size() != chart.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.rows.size() << " bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // Lookahead goes by the stamp of a chart bar that lies ahead of its opening. With a feed of days it goes by the
    // first of these in the chart bar.
    const bool by_stamps = feed_tf != "1D"
        && (stamped == Stamped::close_before || (market.opens > 0 && stamped != official));
    for (std::size_t request = 0; request < std::size(requests); ++request)
        for (std::size_t bar = 0; bar < script.looks.size(); ++bar) {
            const bool ahead = request % 2 == 0;
            if (ahead && by_stamps) continue;
            const auto [from, to] = chart.dates[bar];
            const double want = expected(ask, ahead, from, to), got = script.looks[bar][request];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << ask.asked << "\" " << requests[request] << ", first on bar "
                      << bar + 1 << " of " << script.looks.size() << ": expected " << want << ", got " << got << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Ask& ask : asks)
        for (const Market& market : markets)
            for (const Stamped stamped :
                 {Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight, Stamped::close_before})
                for (const Stamped official : {Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight}) {
                    const bool two_months = std::string(ask.asked) == "2M";
                    if (std::string(ask.chart) == "1W" && std::string(ask.file) == "1D" && ask.official
                        && std::string(ask.asked) != "D" && stamped != Stamped::close_before)
                        for (const Stamped days : {Stamped::opening, Stamped::own_midnight, Stamped::utc_midnight})
                            ok &= check(market, ask, stamped, official, {"1D", days});
                    // A share opens behind midnight. There two stamps that differ go by their times (the same page).
                    if (market.opens > 0 && stamped != official && !two_months) continue;
                    // The rows of the last market that the run joins open on Friday's evening in summer and on Sunday's
                    // in winter, and there a week on file isn't always found by its row. So they aren't asked.
                    if (ask.rows && &market - markets == 4) continue;
                    // The first two markets close an hour before a week or a month opens.
                    const bool before = stamped == Stamped::close_before;
                    const bool asked = two_months || std::string(ask.chart) == "1W";
                    if (before && (&market - markets > 1 || ask.rows || !asked)) continue;
                    ok &= check(market, ask, stamped, official, {});
                    // Beside hours only the bars that are on file themselves have official prices for sure.
                    const bool on_file = std::string(ask.file) == std::string("1") + ask.asked;
                    if (&market == markets && on_file && !before && !ask.rows)
                        ok &= check(market, ask, stamped, official, {"60"});
                }
    return ok ? 0 : 1;
}

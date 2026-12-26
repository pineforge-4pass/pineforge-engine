#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A day off that the run lists can trade inside its hours. "A day off that trades is a trading date like the others if
// it has a bar of its own" among the exchange's days "and the next trading date has one, too"
// (docs/pages/timeframes.md). A requested day is that bar on it, and its week and its month hold it. So it was in
// 1.16.0, which had no list of days off: there the last chart bar of such a date showed the exchange's bar of it. With
// the list it was a part of the next trading date, and without lookahead its chart bar of a day showed the price of
// that later date.
//
// Everywhere else what trades on it "belongs to the next trading date" (the same page), as recorded on TradingView for
// the holidays of futures: where the exchange has one bar for both, stamped on the day off, where it has none of the
// day off, where its bars end before it, and where there are none at all. Where they end with the day off, nothing
// tells yet whose bar the last one is. One more bar does. The chart's own rows can end with the day off, too, while the
// exchange's bars go on. Then the week and the month before it end without that later date all the same.
//
// The days off are a Wednesday, a Friday that ends its week and its month, the Monday that begins the next ones, and a
// Thursday with its Friday. Rows can be missing at the seam: the last one of a day off and the first one behind it.
//
// A ready chart of days has a bar of its own for such a date, too, or one with the next trading date where the exchange
// has that. Beside its own one the exchange's bar was one of the next trading date, and the day in front ended its week
// early. Where a night stands apart from the day, only that of the first day off trades here. A chart of hours isn't
// asked for that, since nothing tells it that the day part stays away.
//
// A Saturday that nobody has named can trade in front of such a Monday off, and have its bar in both files. That one
// isn't Monday's, too: "2D" counts the Saturday and not the Monday. A pair that ends with such a Saturday comes a bar
// late, with nothing on file as well, and isn't asked for on that bar. But where the night of a Monday lies on Friday's
// evening, a bar that opens there is the Monday's own, and "2D" counts it.
//
// A seller can also cut his days at midnight. With 1700-1600 each evening lies in the bar of its own date then, though
// it is the next trading date's. So a day off has a bar as well, and that shows no trading on it: it stays off, and its
// month ends with the day before. Such a file tells itself by the bars of its Sundays. Where all trading lies within
// its date, a Saturday with a bar has only traded, and a day off with one ends its month.
//
// The k-th row trades at k, and the exchange's own days close a quarter above theirs. The hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 60;                        // of a row, in minutes
constexpr int last_date = 39, march = 26;         // date 0 is Monday, 3 February 2031, and 1 March is a Saturday
constexpr double quarter = 0.25;

struct Market {
    const char* hours;
    int opens, closes;  // in minutes of the date
    // By an entry of its own the second trading date behind the days off opens a row later than usual.
    const char* late_hours = nullptr;
    int night_ends = 0, day_opens = 0;  // where a night stands apart
};
constexpr Market markets[]{{"0900-1500:23456", 540, 900}, {"1700-1600:23456", -420, 960},
                           {"1700-1700", -420, 1020, "1800-1700"},
                           {"1700-0100,0900-1500:23456", -420, 900, nullptr, 60, 540}};

// The exchange's own bars of days. In the first three kinds a day off has its own.
enum class Filed { opening, midnight, one_more, with_it, joined, lacks, before, none };
constexpr const char* filed_names[]{"its own bar, stamped at its opening", "its own bar, stamped at midnight",
                                    "its own bar and one more", "its own bar as the last one",
                                    "one bar with the next trading date", "no bar", "bars that end before it",
                                    "no bars of days"};

constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 2, 3) + date; }
constexpr Stamp instant(int date, int at) { return (day_of(date) * 1440 + at) * minute; }

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
// Those that are known before the run come first.
const std::vector<Ask> asks{{"D", false, false}, {"D", true, false}, {"W", false, false}, {"W", true, false},
                            {"M", false, false}, {"M", true, false}, {"D", false, true}, {"D", true, true},
                            {"W", false, true}, {"W", true, true}, {"M", false, true}, {"M", true, true}};
int period(const Ask& ask, int date) {
    return *ask.timeframe == 'D' ? date : *ask.timeframe == 'W' ? date / 7 : date >= march ? 1 : 0;
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) value = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps the close that each request shows on each chart bar, 0 where it shows nothing.
struct Script final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(asks.size(), 0);
    std::vector<std::pair<double, std::vector<double>>> reads;  // with the chart bar's close

    explicit Script(const char* hours) {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(bar.close, shown);
    }
};

// With `cut` the run has no row behind the last day off. A `chart` of "1D" is a ready one, each bar at its opening.
bool check(const Market& market, const std::vector<int>& off, Filed filed, bool holes, const std::string& chart,
           bool cut = false) {
    const auto is_off = [&](int date) { return std::find(off.begin(), off.end(), date) != off.end(); };
    const bool own = filed <= Filed::one_more;
    std::vector<Bar> input, days;
    std::vector<int> dates;  // for which date each row counts
    struct Day {
        int opens;  // the date with its first row
        std::size_t last = 0;
    };
    std::map<int, Day> held;                  // the dates for which rows count
    std::size_t first_ends = 0, all_end = 0;  // so many rows up to the end of the first day off, and of the last one
    const int next = off.back() % 7 == 4 ? off.back() + 3 : off.back() + 1;  // the trading date behind the days off
    const int late = market.late_hours ? next % 7 == 4 ? next + 3 : next + 1 : -1;
    for (int date = 0; date <= last_date; ++date) {
        if (date % 7 > 4) continue;
        int counts = date;
        while (!own && (counts % 7 > 4 || is_off(counts))) ++counts;
        const bool behind = !is_off(date) && is_off(date % 7 ? date - 1 : date - 3);
        const int until = !market.night_ends || !is_off(date) ? market.closes
            : date == off.front() ? market.night_ends : market.opens;
        for (int at = market.opens; at < until; at += length) {
            if (market.night_ends && market.night_ends <= at && at < market.day_opens) continue;
            if (holes && ((is_off(date) && at + length == until) || (behind && at == market.opens))) continue;
            if (date == late && at == market.opens) continue;
            const auto price = static_cast<double>(input.size() + 1);
            input.push_back({price, price, price, price, 1, instant(date, at)});
            dates.push_back(counts);
            held.emplace(counts, Day{date}).first->second.last = input.size();
        }
        if (date == off.front()) first_ends = input.size();
        if (date == off.back()) all_end = input.size();
    }
    std::map<int, double> closes;  // of these dates, as a request shows them
    std::vector<Bar> ready_days;
    const auto file = [&](Stamp stamp, std::size_t last_row) {
        const auto last = static_cast<double>(last_row);
        days.push_back({last, last + quarter, last, last + quarter, 1, stamp});
    };
    for (const auto& [date, day] : held) {
        const bool on_file = filed != Filed::none && (filed != Filed::one_more || date <= next)
            && ((filed != Filed::with_it && filed != Filed::before) || date < off.front());
        const auto last = static_cast<double>(day.last);
        closes[date] = last + (on_file ? quarter : 0);
        ready_days.push_back({last, last, last, last, 1,
                              instant(day.opens, market.opens + (date == late ? length : 0))});
        if (on_file)
            file(filed == Filed::midnight ? instant(date, 0)
                     : instant(filed == Filed::joined ? day.opens : date,
                               market.opens + (date == late ? length : 0)), day.last);
    }
    if (filed == Filed::with_it) file(instant(off.front(), market.opens), first_ends);
    Script script(market.hours);
    bool ready = days.empty() || script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    std::string name = std::string("days off");
    const auto written = [](int date) {
        const auto civil = native_calendar::native_civil_date(day_of(date));
        return civil.year * 10000 + civil.month * 100 + civil.day;
    };
    for (const int date : off) {
        ready = script.add_session_holiday(written(date)) && ready;
        name += ' ' + std::to_string(date);
    }
    if (market.late_hours) ready = script.add_session_correction(written(late), market.late_hours) && ready;
    if (chart == "1D") script.run(ready_days.data(), static_cast<int>(ready_days.size()), chart, chart);
    else script.run(input.data(), static_cast<int>(cut ? all_end : input.size()), std::to_string(length), chart);
    name += std::string(", the exchange has ") + filed_names[static_cast<int>(filed)] + ", hours " + market.hours
        + (holes ? ", rows missing at the seam" : cut ? ", no row behind them" : "") + ", chart " + chart;
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.reads.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        // Which prices the date behind a last bar that is stamped on the day off has isn't asked here.
        if (filed == Filed::with_it && ask.ahead) continue;
        const auto of = [&](std::size_t row) { return period(ask, dates[row]); };
        std::size_t begin = 0;
        double expected = 0;
        for (const auto& [close, shown] : script.reads) {
            const auto end = static_cast<std::size_t>(close);
            // What the last week and its month bring depends on rows that aren't there.
            if (dates[end - 1] > last_date - 5 || (filed == Filed::with_it && end > all_end)) break;
            // With lookahead the period that holds the chart bar's first row, else the last one that is over.
            const int its = of(ask.ahead ? begin : end - 1);
            if (ask.ahead || of(end) != its) {
                const auto later = std::find_if(closes.begin(), closes.end(),
                                                [&](const auto& day) { return period(ask, day.first) > its; });
                expected = std::prev(later)->second;
            }
            begin = end;
            const double got = shown[request];
            if (got == expected) continue;
            std::cerr << "FAIL [" << name << "] " << ask.timeframe << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", on the chart bar that ends with row " << close
                      << ", which counts for date " << dates[end - 1] << ": expected the close " << expected << ", got "
                      << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// Asks for one timeframe on a ready chart of days.
struct Ready final : source::PineStrategyHost {
    std::string request;
    double known = 0;
    std::vector<double> shown;  // on each chart bar

    Ready(const char* hours, std::string timeframe) : request(std::move(timeframe)) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known); }
};
struct InFront {
    const char *name, *hours;
    bool night;  // of the Monday off itself, else a Saturday
};
constexpr InFront in_front[]{
    {"a Saturday in front of a Monday off", "0900-1500:23456", false},
    {"the night of a Monday off on Friday's evening", "1800-1600:3456|1800F3-0700F2,0900-1600:2", true}};
bool check_in_front_of_a_monday_off(const InFront& scene) {
    constexpr int saturday = march, monday = march + 2;
    const auto opens = [&](int date) {
        return scene.night ? instant(date % 7 ? date - 1 : date - 3, 1080) : instant(date, 540);
    };
    std::vector<Bar> rows;
    std::vector<double> expected;
    int number = 24;  // of a day in its year. So many weekdays lie ahead of the first Tuesday, which opens a pair
    double over = 0;
    for (int date = 1; date <= last_date; ++date) {
        if (date != (scene.night ? monday : saturday) && (date % 7 > 4 || date == monday)) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, opens(date)});
        if (++number % 2 == 0) over = price;
        expected.push_back(over);
    }
    Ready script(scene.hours, "2D");
    const bool taken = script.set_native_security_feed("D", rows.data(), static_cast<int>(rows.size()))
        && script.add_session_holiday(20310303);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL [" << scene.name << "]: " << script.shown.size() << " chart bars of " << rows.size()
                  << ", '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t bar = 0; bar < rows.size(); ++bar) {
        if (script.shown[bar] == expected[bar] || (!scene.night && rows[bar].timestamp == opens(saturday))) continue;
        std::cerr << "FAIL [" << scene.name << "] 2D on chart bar " << bar + 1 << ": expected the close "
                  << expected[bar] << ", got " << script.shown[bar] << '\n';
        return false;
    }
    return true;
}

// The last weekday of a month is off. A file that is cut at midnight has the evening of the next day on it, and in
// front of a Monday off no Sunday. Hours without weekdays go over a Saturday by the clock, too. Where all trading lies
// within its date, the day off has traded itself, and so has the Saturday behind it, which nobody has told.
struct LastDay {
    const char* hours;
    int month, day;
    bool over_midnight;
};
constexpr LastDay last_days[]{{"1700-1600:23456", 4, 30, true},  // a Wednesday
                              {"1700-1600", 3, 31, true},        // a Monday
                              {"0900-2300", 4, 30, false}};

bool check_last_day(const LastDay& scene) {
    const Stamp off = native_calendar::native_civil_days(2031, scene.month, scene.day), saturday = off + 3;
    const auto trades = [&](Stamp date) {
        return ((date + 3) % 7 < 5 && date != off) || (!scene.over_midnight && (date == off || date == saturday));
    };
    std::vector<Bar> rows;
    double last = 0;  // the close of the month's last day
    std::size_t first = 0;  // the chart bar of the day off
    for (Stamp date = native_calendar::native_civil_days(2031, scene.month, 1); date <= off + 14; ++date) {
        // By day the date itself trades, and in the evening the next one.
        if (!trades(date) && !(scene.over_midnight && trades(date + 1))) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        if (date < off + !scene.over_midnight) last = price;
        if (date == off) first = rows.size();
        rows.push_back({price, price, price, price, 1, date * 1440 * minute});
    }
    Ready script(scene.hours, "M");
    const bool taken = script.set_native_security_feed("D", rows.data(), static_cast<int>(rows.size()))
        && script.add_session_holiday(20310000 + scene.month * 100 + scene.day);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const std::string name = std::string("[") + scene.hours + ", off on the last day of month "
        + std::to_string(scene.month) + (scene.over_midnight ? ", days that are cut at midnight]" : "]");
    if (!taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL " << name << ": " << script.shown.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    for (auto bar = first; bar < rows.size(); ++bar) {
        if (script.shown[bar] == last) continue;
        std::cerr << "FAIL " << name << " M on chart bar " << bar + 1 << ": expected the close " << last << ", got "
                  << script.shown[bar] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const LastDay& scene : last_days) ok &= check_last_day(scene);
    for (const InFront& scene : in_front) ok &= check_in_front_of_a_monday_off(scene);
    const std::vector<std::vector<int>> days_off{{23}, {25}, {28}, {24, 25}};
    for (const Market& market : markets)
        for (const auto& off : days_off)
            for (const Filed filed : {Filed::opening, Filed::midnight, Filed::one_more, Filed::with_it, Filed::joined,
                                      Filed::lacks, Filed::before, Filed::none}) {
                // The late opening matters where the day off has a bar that is stamped at an opening.
                if (market.late_hours && filed != Filed::opening && filed != Filed::joined) continue;
                const bool goes_on = filed == Filed::opening || filed == Filed::midnight || filed == Filed::joined
                    || filed == Filed::lacks;
                if (goes_on) ok &= check(market, off, filed, false, "1D");
                if (market.night_ends) continue;
                for (const char* chart : {"240", "D"}) {
                    for (const bool holes : {false, true}) ok &= check(market, off, filed, holes, chart);
                    if (goes_on) ok &= check(market, off, filed, false, chart, true);
                }
            }
    return ok ? 0 : 1;
}

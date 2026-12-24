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

// "A day counts as the date on which it trades, whether your file stamps it at its opening or at its close", and one
// "stamped at midnight, by the exchange's clock or at 00:00 UTC, carries only a date and counts as that one"
// (docs/pages/mtf.md). Neither 16:00 nor midnight lies in a share's hours, and a day of an auxiliary feed that is
// stamped there counts among several days all the same. So "2D" and "3D" on a chart of weeks or months hold two and
// three days, counted from the first trading date of the year: with lookahead a chart bar shows those that hold its
// opening, up to their end, and without it the last ones that are over by its own end. A request in the script's text
// shows the same as one that the script makes while it runs. Before, the count took each week or month of the chart for
// a day, and with lookahead a chart bar showed a price from the next one.
//
// The feed leaves the three days off out. Nobody tells the run of them, or the list of all trading days does. That list
// has no day at 16:00 either. The chart's own weeks or months are stamped at their openings, as the days are, or where
// the hours open their Monday or their 1st. So a week can be stamped on a Monday that was off, May on its first, and
// January ahead of the data, which begin with the second week. None of these adds a trading date or takes one away: the
// feed tells the dates in its range, and the hours those in front of it. time() goes by the same count. The prices are
// made up: the k-th trading day of the year trades at k.
//
// Two things aren't asked here. The data begin on the last day of a pair and of three. With lookahead the first chart
// bar can lack such a period. And "a finer request with lookahead shows the last bar that isn't stamped behind the
// chart bar's own opening" (docs/pages/mtf.md). A chart bar that is stamped on a day off goes by that date there.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first = 21550;  // Monday, 1 January 2029, in days since 1970
constexpr int days_off[]{14, 88, 120};  // a Monday, a Friday and the first of May, a Tuesday, in days behind it
constexpr int month_starts[]{0, 31, 59, 90, 120, 151, 181};  // in days behind it, up to July's
constexpr int data_begin = 7;  // with the second week. The count begins with the year.
constexpr Stamp at(int day, int minutes) { return ((first + day) * 1440 + 300 + minutes) * 60'000; }
bool trades(int day) {
    return day % 7 < 5 && std::find(std::begin(days_off), std::end(days_off), day) == std::end(days_off);
}

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from midnight, five hours behind UTC
};
constexpr Market markets[]{{"0930-1600", 570, 960}, {"0900-1130,1230-1500", 540, 900}};

enum class Stamped { opening, close, midnight, midnight_by_utc, calendar };
constexpr const char* stamp_names[]{"their openings", "their closes", "midnight", "midnight in UTC",
                                    "the opening of their Monday or of their 1st"};
constexpr Stamp stamp_of(const Market& market, Stamped stamped, int day) {
    if (stamped == Stamped::midnight_by_utc) return (first + day) * 1440 * 60'000;
    return at(day, stamped == Stamped::midnight ? 0 : stamped == Stamped::close ? market.closes : market.opens);
}

int month_of(int day) {
    int month = 0;
    while (day >= month_starts[month + 1]) ++month;
    return month;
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

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by chart bar: in the text with lookahead and without, then made so
    std::vector<Stamp> times;                  // time() of the same days

    Script(const Market& market, const char* asked) : asked_(asked) {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        set_syminfo_type("stock");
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
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, asked_, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        looks.push_back({known_[0], known_[1], made(true), made(false)});
        times.push_back(pine_time_offset(bar.timestamp, 0, asked_, "", "", 0, false));
    }

    const std::string asked_;
    std::array<double, 2> known_{};
};

bool holds_its_days(const Market& market, bool weeks, int length, Stamped of_days, Stamped of_chart, bool told) {
    std::vector<Bar> chart, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<int> dates;  // the trading days of the year. Each one's place is its price.
    // The chart bars whose first weekday was off, and those that are stamped on a date without trading.
    std::vector<std::size_t> begins_off, stamped_off;
    const auto among = [](const std::vector<std::size_t>& bars, std::size_t bar) {
        return std::find(bars.begin(), bars.end(), bar) != bars.end();
    };
    int held = -1;
    for (int day = 0; day < month_starts[6]; ++day) {
        if (!trades(day)) continue;
        dates.push_back(day);
        list.emplace_back(at(day, market.opens), at(day, market.closes));
        if (day < data_begin) continue;
        const double price = static_cast<double>(dates.size());
        days.push_back({price, price, price, price, 1, stamp_of(market, of_days, day)});
        if (day >= month_starts[5]) continue;  // the feed goes on behind the chart
        const int bar = weeks ? day / 7 : month_of(day);
        if (std::exchange(held, bar) != bar) {
            const int by_calendar = weeks ? bar * 7 : month_starts[bar];
            const int stamped = of_chart == Stamped::calendar ? by_calendar : day;
            int weekday = by_calendar;
            while (weekday % 7 > 4) ++weekday;
            if (!trades(weekday)) begins_off.push_back(chart.size());
            if (!trades(stamped)) stamped_off.push_back(chart.size());
            chart.push_back({price, price, price, price, 1, stamp_of(market, of_chart, stamped)});
        }
        chart.back().high = chart.back().close = price;
        if (of_chart == Stamped::close) chart.back().timestamp = stamp_of(market, of_chart, day);
    }
    const auto asked = std::to_string(length) + "D";
    const std::string timeframe = weeks ? "1W" : "1M";
    const auto name = std::string(market.hours) + ", a chart of " + timeframe + " stamped at "
        + stamp_names[static_cast<int>(of_chart)] + " beside days at " + stamp_names[static_cast<int>(of_days)]
        + (told ? ", all trading days told" : "");
    Script script(market, asked.c_str());
    if ((!told || script.set_symbol_calendar(list))
        && script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    if (!script.last_error().empty() || script.looks.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < 4; ++way)
        for (std::size_t bar = 0; bar + 1 < chart.size(); ++bar) {
            const bool ahead = way % 2 == 0;
            if (ahead && (!bar || among(stamped_off, bar))) continue;
            const int from = static_cast<int>(chart[bar].open), to = static_cast<int>(chart[bar].close);
            const int right = ahead ? ((from - 1) / length + 1) * length : to / length * length;
            const double got = script.looks[bar][way];
            if (got == right) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked << '"' << (ahead ? " with lookahead" : "")
                      << (way < 2 ? "" : ", made while it runs") << ", first on chart bar " << bar + 1 << " of "
                      << chart.size() << ": expected " << right << ", got " << got << '\n';
            break;
        }
    // The first bar can open ahead of the data, and one whose first weekday was off opens on it for the run.
    for (std::size_t bar = 1; bar < chart.size(); ++bar) {
        if (among(begins_off, bar)) continue;
        const int from = static_cast<int>(chart[bar].open);
        const Stamp opens = at(dates[static_cast<std::size_t>((from - 1) / length * length)], market.opens);
        if (script.times[bar] == opens) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] time(\"" << asked << "\"), first on chart bar " << bar + 1 << " of "
                  << chart.size() << ": expected the opening, got one that lies "
                  << (script.times[bar] - opens) / 60'000 << " minutes behind it\n";
        break;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool weeks : {true, false})
            for (const int length : {2, 3})
                for (const Stamped of_days : {Stamped::close, Stamped::midnight, Stamped::midnight_by_utc})
                    for (const Stamped of_chart : {Stamped::opening, of_days, Stamped::calendar})
                        for (const bool told : {false, true})
                            ok &= holds_its_days(market, weeks, length, of_days, of_chart, told);
    return ok ? 0 : 1;
}

#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The bars of a chart of days, weeks or months can come stamped where each of them ends. "An auxiliary feed beside a
// chart of days, weeks or months tells these apart by its prices: a bar that ends at its stamp closes with the
// shorter bar that ends there" (docs/pages/mtf.md). So beside such a feed the requests give the same bars as with
// each bar stamped at its opening: without lookahead the last one that is over by the chart bar's end, with
// lookahead the one that holds its opening. This is so round the clock, too, where one day's end is the next one's
// opening, and for a file that stamps each bar at the last close with trades in front of it, Monday's at Friday's and
// so Tuesday's behind a Monday off, which the auxiliary feed alone shows. A night in front of a day off belongs to
// the day behind it, also for a Tuesday between two days off. `time` is the stamp, and `time_close` the end of the
// bar. "Where the closing prices of days don't tell it, as with closes from an auction, their opening prices do" (the
// same page). So they do in a file of two days whose last one closes early, and in one of a single day. Round the clock
// the exchange's own daily bars, "stamped at their openings, tell the two apart by their prices" (the same page). The
// rows of a file's first bar can lie ahead of its stamp, and that bar is asked here only where it is the one of the
// file. The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

enum class Stamped { own_close, close_before, opening };
struct Market {
    const char *hours, *type;
    int opens, closes;  // in minutes from the midnight of a day's own date
    int days;           // up to the end of a month that is the end of its last week, too
    bool night;         // from 15:00 to 05:00, on the evening of the trading day before
    bool every_day;     // else the days are the weekdays
    int off = -1;       // but this one, a Monday. Nobody has told the run
    bool two_off = false;  // nor of the Wednesday behind it
    bool early = false;    // nor that the last day closes an hour early
};
constexpr Market markets[]{{"24x7", "crypto", 0, 1440, 273, false, true},
                           {"1700-1700:23456", "futures", -420, 1020, 130, false, false},
                           {"1500-0500,0845-1345", "futures", 525, 825, 130, true, false},
                           {"0930-1600", "stock", 570, 960, 130, false, false},
                           {"0930-1600", "stock", 570, 960, 129, false, false, 45},
                           {"1500-0500,0845-1345", "futures", 525, 825, 128, true, false, 45, true}};

// A minute of a date. Date 0 is Monday, 1 January 2029, and the days count from it on.
constexpr std::int64_t first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp at(int date, int minutes) { return ((first_date + date) * 1440 + minutes) * 60'000; }
constexpr int date_of(const Market& market, int day) {
    if (market.off >= 0 && day >= market.off) ++day;
    if (market.two_off && day >= market.off + 2) ++day;
    return market.every_day ? day : day < 0 ? -3 : day / 5 * 7 + day % 5;
}

// Which week or month holds a day.
int period(const Market& market, char unit, int day) {
    if (unit == 'D') return day;
    if (unit == 'W') return date_of(market, day) / 7;
    return native_calendar::native_civil_date(first_date + date_of(market, day)).month;
}

// The first and the last day of a bar. Below zero there is none.
struct Days {
    int first, last;
};
Days holding(const Market& market, char unit, int day) {
    const auto same = [&](int other) { return period(market, unit, other) == period(market, unit, day); };
    Days out{day, day};
    while (out.first > 0 && same(out.first - 1)) --out.first;
    while (same(out.last + 1)) ++out.last;
    return out;
}
Days last_over(const Market& market, char unit, int day) {
    while (day >= 0 && period(market, unit, day + 1) == period(market, unit, day)) --day;
    return day < 0 ? Days{-1, -1} : holding(market, unit, day);
}

struct Data {
    std::vector<Bar> rows;
    std::vector<double> first, last;  // the rows of each day
};
Data data_of(const Market& market) {
    Data out;
    for (int day = 0; day < market.days; ++day) {
        out.first.push_back(static_cast<double>(out.rows.size() + 1));
        const auto trade = [&](int date, int from, int until) {
            for (int minutes = from; minutes < until; minutes += 60) {
                const auto k = static_cast<double>(out.rows.size() + 1);
                out.rows.push_back({k, k, k, k, 1, at(date, minutes)});
            }
        };
        if (market.night) trade(date_of(market, day - 1), 900, 1740);
        const bool early = market.early && day + 1 == market.days;
        trade(date_of(market, day), market.opens, market.closes - (early ? 60 : 0));
        out.last.push_back(static_cast<double>(out.rows.size()));
    }
    return out;
}

// The chart's own bars and the days that each of them holds.
struct Chart {
    char unit;
    std::vector<Bar> bars;
    std::vector<Days> days;
};
// `above`: how far a bar closes above the price of its last row.
Chart chart_of(const Market& market, const Data& data, char unit, Stamped stamped, double above) {
    Chart out{unit, {}, {}};
    for (int day = 0; day < market.days; day = out.days.back().last + 1) {
        const Days bar = holding(market, unit, day);
        const auto first = static_cast<std::size_t>(data.first[static_cast<std::size_t>(bar.first)]) - 1;
        const double open = data.rows[first].open, close = data.last[static_cast<std::size_t>(bar.last)] + above;
        const Stamp stamp = stamped == Stamped::opening ? data.rows[first].timestamp
            : at(date_of(market, stamped == Stamped::own_close ? bar.last : bar.first - 1), market.closes);
        out.bars.push_back({open, close, open, close, 1, stamp});
        out.days.push_back(bar);
    }
    return out;
}

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};
const std::vector<Request> asked{{"60", false}, {"D", false}, {"W", false}, {"M", false}, {"W", true}, {"M", true}};

// The numbers of the first and the last row. A close of its own lies less than one above that of its last row.
std::string shown(const Bar& bar) {
    if (bar.volume <= 0) return "nothing";
    return std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close));
}
std::string expected(const Market& market, const Data& data, const Request& request, const Days& bar) {
    if (request.timeframe[0] == '6') {
        const auto last = std::to_string(static_cast<int>(data.last[static_cast<std::size_t>(bar.last)]));
        return last + '-' + last;
    }
    const char unit = request.timeframe[0];
    const Days days = request.ahead ? holding(market, unit, bar.first) : last_over(market, unit, bar.last);
    if (days.last < 0) return "nothing";
    return std::to_string(static_cast<int>(data.first[static_cast<std::size_t>(days.first)])) + '-'
        + std::to_string(static_cast<int>(data.last[static_cast<std::size_t>(days.last)]));
}

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the requests are made while the script runs
    struct Read {
        Stamp time, closes;
        std::vector<Bar> values;
    };
    std::vector<Read> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    // `shorter`: whether shorter bars lie beside the chart, for a request of an hour.
    Script(const Market& market, bool made, bool shorter) : during(made), first_(shorter ? 0 : 1), now_(asked.size()) {
        set_syminfo_type(market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        if (during) runtime_contexts().enable_history();
    }

private:
    Bar make(std::uint64_t place, const Request& request) {
        auto& service = runtime_contexts();
        const std::string timeframe = request.timeframe;
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, request.ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).value;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = first_; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = first_; during && i < asked.size(); ++i) now_[i] = make(i, asked[i]);
        reads.push_back({bar.timestamp, chart_time_close(), now_});
    }

    std::size_t first_;
    std::vector<Bar> now_;
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

// `filed`: beside the exchange's own days, each stamped at its opening, instead of the shorter bars. These days have
// closes half a point above the last row.
bool check(const Market& market, const Data& data, char unit, Stamped stamped, bool during, double above = 0,
           bool filed = false) {
    const char* const stamps[]{"its own close", "the last close with trades in front of it", "its opening"};
    const std::string timeframe{'1', unit};
    const char* const off = market.two_off ? " with a Monday and a Wednesday off"
        : market.off < 0 ? "" : " with a Monday off";
    const bool alone = market.days == 1, few = market.days < 3;
    const auto name = std::string(market.hours) + off + ", chart " + timeframe + ", each bar stamped at "
        + stamps[static_cast<int>(stamped)] + (above > 0 ? ", closes of their own" : "")
        + (alone ? ", a single day" : few ? ", two days" : "") + (market.early ? ", the last one closes early" : "")
        + (filed ? ", beside the exchange's days" : "")
        + (during ? ", made while the script runs" : ", written in the script");
    const auto chart = chart_of(market, data, unit, stamped, above);
    const auto own = chart_of(market, data, 'D', Stamped::opening, 0.5);
    Script script(market, during, !filed);
    if (filed ? script.set_native_security_feed("D", own.bars.data(), count(own.bars))
              : script.set_aux_security_feed(data.rows.data(), count(data.rows), "60"))
        script.run(chart.bars.data(), count(chart.bars), timeframe, timeframe);
    if (!script.last_error().empty() || script.reads.size() != chart.bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.bars.size()
                  << " chart bars and no error, got " << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // A day or two end no week and no month.
    for (std::size_t i = filed ? 1 : 0; i < (few ? 2 : asked.size()); ++i)
        for (std::size_t bar = alone ? 0 : 1; bar < chart.bars.size(); ++bar) {
            const auto want = expected(market, data, asked[i], chart.days[bar]);
            const auto got = shown(script.reads[bar].values[i]);
            if (want == got) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << '"'
                      << (asked[i].ahead ? " with lookahead" : "") << " on bar " << bar + 1
                      << ": expected the rows " << want << ", got " << got << '\n';
            break;
        }
    for (std::size_t bar = 0; bar < chart.bars.size(); ++bar) {
        const auto& read = script.reads[bar];
        const Stamp stamp = chart.bars[bar].timestamp;
        const Stamp closes = at(date_of(market, chart.days[bar].last), market.closes);
        if (read.time == stamp && read.closes == closes) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] on bar " << bar + 1 << ": expected time " << stamp << " and time_close "
                  << closes << ", got " << read.time << " and " << read.closes << '\n';
        break;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        const auto data = data_of(market);
        for (const Stamped stamped : {Stamped::own_close, Stamped::close_before, Stamped::opening})
            for (const bool during : {false, true}) {
                // By the hours the evening on which such a day opens is that of the day off.
                if (market.night && market.off >= 0 && stamped == Stamped::opening) continue;
                for (const char unit : {'D', 'W', 'M'}) ok &= check(market, data, unit, stamped, during);
                ok &= check(market, data, 'D', stamped, during, 0.5);
                if (market.off >= 0) continue;  // the first days have no day off
                Market few = market;
                few.days = 2;
                ok &= check(few, data_of(few), 'D', stamped, during, 0.5);
                // A file of own closes stamps a short day where it closes, and no shorter bar follows its last day.
                if (stamped == Stamped::own_close) continue;
                few.early = true;
                ok &= check(few, data_of(few), 'D', stamped, during);
                few.early = false;
                few.days = 1;
                // Hours without a close between two days have Friday's close where a Saturday that trades opens. Of
                // these two a single stamp can't tell which it is.
                const bool meet = !market.every_day && market.closes - market.opens == 1440;
                if (meet && stamped == Stamped::close_before) continue;
                ok &= check(few, data_of(few), 'D', stamped, during);
            }
    }
    // Round the clock, with the same closing prices as the exchange's days and with other ones.
    const auto data = data_of(markets[0]);
    for (const Stamped stamped : {Stamped::own_close, Stamped::opening})
        for (const bool during : {false, true})
            for (const double above : {0.5, 0.0}) ok &= check(markets[0], data, 'D', stamped, during, above, true);
    return ok ? 0 : 1;
}

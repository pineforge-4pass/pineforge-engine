#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A file can also stamp each bar where it ends, Friday's day or its week on Friday at 17:00. Where the prices of
// the run's own bars show it, the bar is that of the day, the week or the month that ends there" (docs/pages/mtf.md).
// So beside rows within the day such a file of the exchange's gives a request the same bars as one that stamps them
// at their opening or at the close in front of them, also Monday's at Friday's, which has the very same stamps, and
// also round the clock: without lookahead the last one that is over by the chart bar's end, with lookahead the one
// that holds the chart bar. A week and a month without bars of their own are put together from the days. A day that
// closes early, by the list of all trading days, ends at its own stamp, too. "An exchange can have closes of its own,
// as from an auction. Then the opening prices show it", also "where a week or a month is stamped at the close of its
// first day, and the bar opens with that day" (the same page). The dates and the prices are made up: the rows count
// from 1 on, and each trades at its number. The exchange's bars have the numbers of their first and last row and a
// volume of their own, and closes of its own lie half a point above that number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

enum class Stamped { own_close, close_before, traded_close_before, opening, first_close };
struct Market {
    const char *hours, *type;
    int opens, closes, width;  // in minutes: from the midnight of a day's own date, and of a row
    int days;                  // up to the end of a month that is the end of its last week, too
    bool every_day = false;    // else the days are the weekdays
};
constexpr Market markets[]{{"1800-1700", "futures", -360, 1020, 60, 130},
                           {"1700-1600:23456", "futures", -420, 960, 60, 130},
                           {"0930-1600", "stock", 570, 960, 30, 130},
                           {"1700-1700:23456", "futures", -420, 1020, 60, 130},
                           {"24x7", "crypto", 0, 1440, 240, 273, true}};
constexpr int short_day = 12, early_close = 780;  // that day can close at 13:00
constexpr double exchange_volume = 1'000'000;     // no bar of the rows has as much

// A minute of a date. Date 0 is Monday, 1 January 2029, and the days count from it on.
constexpr std::int64_t first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp at(int date, int minutes) { return ((first_date + date) * 1440 + minutes) * 60'000; }
constexpr int date_of(const Market& market, int day) { return market.every_day ? day : day / 5 * 7 + day % 5; }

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
    std::vector<int> day_of;       // of each row
    std::vector<double> first, last;  // the rows of each day
    SessionDates list;
};
Data data_of(const Market& market, bool with_short_day) {
    Data out;
    const auto minute = [&](int day, int minutes) { return at(date_of(market, day), minutes); };
    for (int day = 0; day < market.days; ++day) {
        const int closes = with_short_day && day == short_day ? early_close : market.closes;
        out.first.push_back(static_cast<double>(out.rows.size() + 1));
        for (int minutes = market.opens; minutes < closes; minutes += market.width) {
            const auto k = static_cast<double>(out.rows.size() + 1);
            out.rows.push_back({k, k, k, k, 1, minute(day, minutes)});
            out.day_of.push_back(day);
        }
        out.last.push_back(static_cast<double>(out.rows.size()));
        out.list.emplace_back(minute(day, market.opens), minute(day, closes));
    }
    // The list goes on behind the data.
    for (int day = market.days; day < market.days + 25; ++day)
        out.list.emplace_back(minute(day, market.opens), minute(day, market.closes));
    return out;
}

// The exchange's bars of a day, a week or a month, whose closes lie `above` those of the rows.
std::vector<Bar> file_of(const Market& market, const Data& data, char unit, Stamped stamped, double above) {
    std::vector<Bar> out;
    for (int day = 0; day < market.days;) {
        const Days bar = holding(market, unit, day);
        const auto first = static_cast<std::size_t>(bar.first), last = static_cast<std::size_t>(bar.last);
        const double open = data.first[first], close = data.last[last] + above;
        // The date before, and the last one before that traded.
        const int before = date_of(market, bar.first) - 1, traded = bar.first ? date_of(market, bar.first - 1) : -3;
        const Stamp stamp = stamped == Stamped::own_close ? data.list.begin()[bar.last].second
            : stamped == Stamped::first_close ? data.list.begin()[bar.first].second
            : stamped == Stamped::opening ? at(date_of(market, bar.first), market.opens)
                : at(stamped == Stamped::close_before || market.every_day ? before : traded, market.closes);
        out.push_back({open, close, open, close, exchange_volume, stamp});
        day = bar.last + 1;
    }
    return out;
}

struct Request {
    char unit;
    bool ahead;       // with lookahead
    char inside = 0;  // the request around it, or none
};
const std::vector<Request> asked{{'D', false}, {'W', false}, {'M', false}, {'D', true}, {'W', true}, {'M', true},
                                 {'D', false, 'W'}};

std::string text(double first, double last) {
    return std::to_string(static_cast<int>(first)) + '-' + std::to_string(static_cast<int>(last)) + '*';
}
std::string shown(const Bar& bar) {
    if (bar.volume <= 0) return "nothing";
    auto out = text(bar.open, bar.close);
    if (bar.volume < exchange_volume) out.back() = ' ';
    return out;
}
// What a request shows on a chart bar of `day`, which ends it or doesn't.
std::string expected(const Market& market, const Data& data, const Request& request, int day, bool ends) {
    int over = ends ? day : day - 1;
    if (request.inside) over = last_over(market, request.inside, over).last;
    const Days bar = request.ahead ? holding(market, request.unit, day) : last_over(market, request.unit, over);
    if (bar.last < 0) return "nothing";
    return text(data.first[static_cast<std::size_t>(bar.first)], data.last[static_cast<std::size_t>(bar.last)]);
}

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Bar>> reads;
    std::vector<double> newest;  // the last row of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        const char inner;  // the unit that its expression asks for, or none
        Bar value{};

        Made(Script& host, source::PineRuntimeSecurityCursor made, char asks)
            : script(host), cursor(std::move(made)), inner(asks) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                const Bar now = inner ? script.make(100, inner, false, 0) : bar;
                if (complete || cursor.lookahead_on) value = now;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, bool made) : during(made), now_(asked.size()) {
        set_syminfo_type(market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    Bar make(std::uint64_t place, char unit, bool ahead, char inner) {
        auto& service = runtime_contexts();
        const std::string timeframe(1, unit);
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(*this, make_runtime_security_cursor(timeframe, ahead, false, false), inner);
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).value;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i) {
            const std::string timeframe(1, asked[i].inside ? asked[i].inside : asked[i].unit);
            register_security_eval(static_cast<int>(i), timeframe, input_tf_, asked[i].ahead, false);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        const Bar now = asked[place].inside ? make(100, asked[place].unit, false, 0) : bar;
        if (complete || asked[place].ahead) now_[place] = now;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; during && i < asked.size(); ++i)
            now_[i] = asked[i].inside ? make(i, asked[i].inside, asked[i].ahead, asked[i].unit)
                                      : make(i, asked[i].unit, asked[i].ahead, 0);
        reads.push_back(now_);
        newest.push_back(bar.close);
    }

    std::vector<Bar> now_;
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

// `alone`: whether the exchange has days alone. `listed`: whether the run has the list, with the short day in it.
bool check(const Market& market, Stamped stamped, bool alone, bool listed, bool of_days, bool during,
           double above = 0) {
    const char* const stamps[]{"its own close", "the close in front of it",
                               "the last close with trades in front of it", "its opening", "its first day's close"};
    const auto rows = std::to_string(market.width);
    const auto name = std::string(market.hours) + ", " + (alone ? "each day" : "each day, week and month")
        + " stamped at " + stamps[static_cast<int>(stamped)] + (above > 0 ? ", closes of its own" : "")
        + (listed ? ", all days listed, one closes early" : "") + ", chart " + (of_days ? "1D" : rows)
        + (during ? ", made while it runs" : ", written in the script");
    const auto data = data_of(market, listed);
    Script script(market, during);
    bool taken = !listed || script.set_symbol_calendar(data.list);
    for (const char unit : {'D', 'W', 'M'}) {
        if (alone && unit != 'D') continue;
        const auto file = file_of(market, data, unit, stamped, above);
        taken = taken && script.set_native_security_feed(std::string(1, unit), file.data(), count(file));
    }
    if (taken) script.run(data.rows.data(), count(data.rows), rows, of_days ? "1D" : rows);
    const std::size_t bars = of_days ? static_cast<std::size_t>(market.days) : data.rows.size();
    if (!taken || !script.last_error().empty() || script.reads.size() != bars) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars << " chart bars and no error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i)
        for (std::size_t bar = 0; bar < bars; ++bar) {
            const int day = data.day_of[static_cast<std::size_t>(script.newest[bar]) - 1];
            const bool ends = script.newest[bar] >= data.last[static_cast<std::size_t>(day)];
            const auto want = expected(market, data, asked[i], day, ends), got = shown(script.reads[bar][i]);
            if (want == got) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].unit << '"'
                      << (asked[i].inside ? " inside a week" : "")
                      << (asked[i].ahead ? " with lookahead" : "") << " on day " << day + 1 << ", row "
                      << static_cast<int>(script.newest[bar]) << ": expected the rows " << want << ", got " << got
                      << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool of_days : {false, true})
            for (const bool during : {false, true}) {
                for (const Stamped stamped : {Stamped::own_close, Stamped::close_before, Stamped::traded_close_before,
                                              Stamped::opening})
                    for (const bool alone : {true, false})
                        ok &= check(market, stamped, alone, false, of_days, during);
                // A row of four hours would hold the early close.
                for (const Stamped stamped : {Stamped::own_close, Stamped::opening})
                    ok &= market.every_day || check(market, stamped, true, true, of_days, during);
                // Where the closes agree with no row, only the opening prices are left.
                for (const Stamped stamped : {Stamped::own_close, Stamped::traded_close_before})
                    for (const bool alone : {true, false})
                        ok &= check(market, stamped, alone, false, of_days, during, 0.5);
                ok &= market.every_day || check(market, Stamped::own_close, true, true, of_days, during, 0.5);
                for (const double above : {0.0, 0.5})
                    ok &= check(market, Stamped::first_close, false, false, of_days, during, above);
            }
    return ok ? 0 : 1;
}

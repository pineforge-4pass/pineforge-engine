#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each daily bar at the close in front of its day: a Monday's on the Sunday. Between two sessions a
// stamp stands for the one that opens next (docs/pages/mtf.md), and the days of such a chart are counted by it. Where
// a night opens the day apart from it, a Monday's stamp would be Friday's close. A file that stamps each day at its own
// close has the same stamps, and there "a stamp at a close [...] it takes for the end of that day" (the same page). So
// timeframe.change is true on every bar, for "D" and for the chart's own timeframe. The pairs of "2D" take two bars
// each, counted from the year's first date that trades: a pair begins with its first bar, time("2D") is the opening of
// its first day and time_close("2D") the close of its second one, also where that comes behind the file. A request of
// "2D" holds the same two bars. It is the same whether the run is told all trading days or nothing. The list can also
// open the night of a Monday on the Sunday's evening where the hours have it on the Friday. Then a Monday's stamp on
// the Sunday lies between two listed days and stands for the Monday, and that bar begins or ends a pair as any other
// one. A run can also be told of a day off by itself (session_holidays) and have the list without it. The bar behind
// that day has the stamp of its usual close, and stands for the next day on the list all the same. So does each bar of
// a file whose stamps lie behind that close and ahead of the evening, as the midnight of Berlin does beside a market in
// Chicago that closes at 13:20 and opens at 19:00. A day that closes early is stamped a date ahead of that very close,
// inside the day in front of it, and is one of its own all the same. In another file the days have ended ahead of their
// stamps. A Saturday that trades is a day like the others there, also where the run is told by its date that the Monday
// behind it is off, and its bar shows nothing of the days behind it. The dates and the prices are made up: a bar trades
// at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
// The clock of the market is five hours behind UTC.
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * minute; }

// The 1st of January is a Tuesday, so the pairs begin with it, with the 3rd and with Monday, the 7th. The
// last bar is a Friday's, the first one of a pair, or its second one if a day before was off.
constexpr Stamp new_year = on(1, 1), first_date = on(1, 7), last_date = on(2, 8);

// What the run knows of its days. With a day off it is a Wednesday, and the Thursday behind it begins a pair. With a
// short day this Wednesday closes 90 minutes early, and it begins a pair itself. A Saturday that trades ends one, and
// the Monday behind it is off, which the run is told by its date as well.
enum class Told { nothing, all_days, and_a_day_off, with_a_short_one, with_a_saturday };
constexpr Stamp wednesday = on(1, 23), saturday = on(1, 12);

struct Dates {
    Told told;

    bool trades(Stamp date) const {  // from Monday to Friday
        if (told == Told::with_a_saturday && (date == saturday || date == saturday + 2)) return date == saturday;
        return (date + 3) % 7 < 5 && !(told == Told::and_a_day_off && date == wednesday);
    }
    Stamp next(Stamp date) const {
        do ++date;
        while (!trades(date));
        return date;
    }
    Stamp before(Stamp date) const {
        do --date;
        while (!trades(date));
        return date;
    }
    bool begins_pair(Stamp date) const {
        int earlier = 0;
        for (Stamp day = new_year; day < date; ++day) earlier += trades(day);
        return earlier % 2 == 0;
    }
};

struct Market {
    const char* hours;
    int opens, closes;   // in minutes from midnight of the trading date
    bool friday = false;  // the night of a Monday is Friday's
    // Only the list has it on the Sunday, and the hours on the Friday. Or the list has it there, too, and a Monday's
    // bar is stamped on the Sunday all the same.
    bool sunday = false;
    int behind = 0;       // so many minutes behind that close the file stamps its days

    Stamp opening(Stamp date) const { return local(friday && (date + 3) % 7 == 0 ? date - 2 : date, opens); }
    Stamp closing(Stamp date) const { return local(date, closes); }
    // expectation corrected: with a night apart from the day a bar counted for the session behind its stamp -> for the
    // day that ends there, because a file of own closes has the same stamps, and a day counts as the date on which it
    // trades in every request (docs/pages/mtf.md).
    Stamp stamp(Stamp date) const { return local(friday && !sunday ? date : date - 1, closes + behind); }
};
constexpr Market markets[]{{"0930-1600", 570, 960},
                           {"0930-1600:23456", 570, 960},
                           {"1700-1600:23456", -420, 960},
                           {"1800-1700", -360, 1020},
                           {"1500-0500,0845-1345:23456", -540, 825, true},
                           {"1500-0500,0845-1345:23456", -540, 825, true, true},
                           {"1900-0745,0830-1320:23456", -300, 800, false, true},
                           {"1900-0745,0830-1320:23456", -300, 800, false, true, 220}};

constexpr const char* names[]{"timeframe.change(\"D\")", "timeframe.change(\"1D\")", "timeframe.change(\"2D\")",
                              "time(\"2D\")", "time_close(\"2D\")"};
using Reads = std::array<Stamp, std::size(names)>;

// The numbers of the first and the last bar that a requested one holds, from 1 on. Zeros stand for none.
struct Held {
    std::size_t first = 0, last = 0;
    bool operator!=(const Held& other) const { return first != other.first || last != other.last; }
};

struct Reader final : source::PineStrategyHost {
    std::vector<Reads> reads;                // by chart bar
    std::vector<std::array<Held, 2>> pairs;  // of the request of "2D", without lookahead and with it

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {false, true}) register_security_eval(ahead ? 1 : 0, "2D", input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1)
            requested_[static_cast<std::size_t>(id)] = {static_cast<std::size_t>(bar.open),
                                                        static_cast<std::size_t>(bar.close)};
    }
    void on_source_bar(const Bar& bar) override {
        const Stamp at = bar.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto changes = [&](const char* timeframe) -> Stamp {
            return !reads.empty() && tf_change(previous_, at, timeframe, zone, hours) ? 1 : 0;
        };
        reads.push_back({changes("D"), changes("1D"), changes("2D"),
                         pine_time(at, "2D", "", "", session_timeframe(), zone, hours),
                         pine_time_close(at, "2D", "", "", session_timeframe(), zone, hours)});
        pairs.push_back(requested_);
        previous_ = at;
    }

private:
    std::array<Held, 2> requested_{};
    Stamp previous_ = 0;
};

bool check(const Market& market, Told knows) {
    const Dates calendar{knows};
    const auto early = [&](Stamp date) {
        return knows == Told::with_a_short_one && date == wednesday ? 90 * minute : Stamp{0};
    };
    // The night that Friday's evening opens belongs to the next day that trades.
    const auto opening = [&](Stamp date) {
        return market.friday ? local(calendar.before(date) + 1, market.opens) : market.opening(date);
    };
    std::vector<Bar> rows;
    std::vector<Stamp> dates;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!calendar.trades(date)) continue;
        const double price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, market.stamp(date) - early(date)});
        dates.push_back(date);
    }
    Reader reader;
    reader.set_syminfo_timezone("Etc/GMT+5");
    reader.set_syminfo_session(market.hours);
    bool told = (knows != Told::and_a_day_off || reader.add_session_holiday(20300123))
        && (knows != Told::with_a_saturday || reader.add_session_holiday(20300114));
    if (knows != Told::nothing) {
        std::vector<std::pair<Stamp, Stamp>> days;
        for (Stamp date = new_year; date < on(4, 1); ++date)
            if (calendar.trades(date)) days.emplace_back(opening(date), market.closing(date) - early(date));
        told = told && reader.set_symbol_calendar(days);
    }
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = std::string(market.hours) + (market.behind ? ", stamped behind the close" : "")
        + (market.friday && market.sunday ? ", a Monday stamped on the Sunday" : "")
        + (knows == Told::nothing ? ", nothing told"
        : knows == Told::all_days ? ", all trading days listed"
        : knows == Told::and_a_day_off ? ", all trading days listed and a day off told"
        : knows == Told::with_a_saturday ? ", a Saturday listed and the Monday off behind it told"
                                       : ", all trading days listed with a short one");
    if (!told || reader.last_run_status() || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto on_bar = [&](std::size_t i) {
        const auto of = native_calendar::native_civil_date(dates[i]);
        return " on the bar of " + std::to_string(of.month) + '-' + std::to_string(of.day);
    };
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Stamp date = dates[i], later = i ? 1 : 0;  // nothing changes on the first bar
        const bool begins = calendar.begins_pair(date);
        const Stamp first = begins ? date : calendar.before(date), second = begins ? calendar.next(date) : date;
        const Reads wanted{later, later, begins ? later : 0, opening(first),
                           market.closing(second) - early(second)};
        for (std::size_t n = 0; n < std::size(names); ++n) {
            if (reader.reads[i][n] == wanted[n]) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << names[n] << on_bar(i) << ": expected " << wanted[n] << ", got "
                      << reader.reads[i][n] << '\n';
        }
        // The file begins with a pair, so an even place holds the first bar of one.
        const std::size_t number = i + 1, start = begins ? number : number - 1;
        const Held whole = begins ? Held{i ? number - 2 : 0, i} : Held{start, number};
        const Held ahead{start, std::min(start + 1, rows.size())};
        for (const bool looks : {false, true}) {
            const auto got = reader.pairs[i][looks ? 1 : 0], want = looks ? ahead : whole;
            if (!(got != want)) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] the request of \"2D\"" << (looks ? " with lookahead" : "") << on_bar(i)
                      << ": expected the bars " << want.first << " to " << want.last << ", got " << got.first << " to "
                      << got.last << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        if (!market.sunday) ok &= check(market, Told::nothing);
        ok &= check(market, Told::all_days);
        if (!market.friday) ok &= check(market, Told::and_a_day_off);  // that one's bars end at their stamps
        if (!market.friday || market.sunday) ok &= check(market, Told::with_a_short_one);
    }
    // Each day has ended a quarter of an hour ahead of its stamp, and the next night opens behind that.
    for (const char* hours : {"1500-0500,0845-1345:23456", "1500-0500,0845-1345"})
        ok &= check({hours, -540, 825, true, false, 15}, Told::with_a_saturday);
    return ok ? 0 : 1;
}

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

// A file can stamp each daily bar at the close in front of its day: a Monday's on the Sunday or, where a
// night opens the day, on the Friday. Between two sessions a stamp stands for the one that opens next
// (docs/pages/mtf.md), and the days of such a chart are counted by it. So timeframe.change is true on every
// bar, for "D" and for the chart's own timeframe. The pairs of "2D" take two bars each, counted from the
// year's first date that trades: a pair begins with its first bar, time("2D") is the opening of its first
// day and time_close("2D") the close of its second one, also where that comes behind the file. A request of
// "2D" holds the same two bars. It is the same whether the run is told all trading days or nothing. The
// dates and the prices are made up: a bar trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
// The clock of the market is five hours behind UTC.
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * minute; }

// The 1st of January is a Tuesday, so the pairs begin with it, with the 3rd and with Monday, the 7th. The
// last bar is a Friday's, the first one of a pair.
constexpr Stamp new_year = on(1, 1), first_date = on(1, 7), last_date = on(2, 8);

constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // from Monday to Friday
Stamp next(Stamp date) {
    do ++date;
    while (!trades(date));
    return date;
}
Stamp before(Stamp date) {
    do --date;
    while (!trades(date));
    return date;
}
bool begins_pair(Stamp date) {
    int earlier = 0;
    for (Stamp day = new_year; day < date; ++day) earlier += trades(day);
    return earlier % 2 == 0;
}

struct Market {
    const char* hours;
    int opens, closes;   // in minutes from midnight of the trading date
    bool friday = false;  // the night of a Monday is Friday's, and so is the stamp in front of it

    // The date from which a trading day's opening and the stamp in front of it are counted.
    Stamp from(Stamp date) const { return friday && (date + 3) % 7 == 0 ? date - 2 : date; }
    Stamp opening(Stamp date) const { return local(from(date), opens); }
    Stamp closing(Stamp date) const { return local(date, closes); }
    Stamp stamp(Stamp date) const { return local(from(date) - 1, closes); }
};
constexpr Market markets[]{{"0930-1600", 570, 960},
                           {"0930-1600:23456", 570, 960},
                           {"1700-1600:23456", -420, 960},
                           {"1800-1700", -360, 1020},
                           {"1500-0500,0845-1345:23456", -540, 825, true}};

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

bool check(const Market& market, bool listed) {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!trades(date)) continue;
        const double price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, market.stamp(date)});
        dates.push_back(date);
    }
    Reader reader;
    reader.set_syminfo_timezone("Etc/GMT+5");
    reader.set_syminfo_session(market.hours);
    bool told = true;
    if (listed) {
        std::vector<std::pair<Stamp, Stamp>> days;
        for (Stamp date = new_year; date < on(4, 1); ++date)
            if (trades(date)) days.emplace_back(market.opening(date), market.closing(date));
        told = reader.set_symbol_calendar(days);
    }
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = std::string(market.hours) + (listed ? ", all trading days listed" : ", nothing told");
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
        const bool begins = begins_pair(date);
        const Stamp first = begins ? date : before(date), second = begins ? next(date) : date;
        const Reads wanted{later, later, begins ? later : 0, market.opening(first), market.closing(second)};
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
    for (const Market& market : markets)
        for (const bool listed : {false, true}) ok &= check(market, listed);
    return ok ? 0 : 1;
}

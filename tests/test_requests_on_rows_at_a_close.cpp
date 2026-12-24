#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each daily bar at the close in front of its day: a Monday's on the Sunday. Such a
// stamp lies in no trading day. A request of several weeks or months counts the row for the session that
// opens next, also where the run is told all trading days. Where a night opens the day apart from it, a
// Monday's stamp would be Friday's close, as in a file that stamps each day at its own close. There a row
// counts for the day that ends at its stamp (docs/pages/mtf.md). So a requested bar holds every row of its
// weeks or months: the first ones make no bar of their own, and none stays in the bar before. Its time is
// the opening of its first day, as time() says on its bars. Without lookahead a bar shows from its last row
// on, with lookahead from its first one. A bar that began before the file is left out. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2027, month, day); }

// Two weeks count from the year's first Monday, the 4th of January, so two of them begin with the
// file on the 1st of March. The second quarter begins on a Thursday.
constexpr Stamp january4 = on(1, 4), first_date = on(3, 1), last_date = on(7, 28);

constexpr bool weekday(Stamp date) { return (date - january4 + 7) % 7 < 5; }

struct Market {
    const char* name;
    const char* hours;
    int opens, closes;  // in minutes from midnight of the trading date
    int monday;         // by how many days a Monday opens earlier than another date
    bool own_close;     // whether a row is stamped at the close of its own day
};
// expectation corrected: with a night apart from the day a row counted for the session behind its stamp with lookahead,
// and by itself without -> for the day that ends at its stamp both ways, because "a day counts as the date on which it
// trades, whether your file stamps it at its opening or at its close [...] in every request" (docs/pages/mtf.md).
constexpr Market markets[]{
    {"a day market", "0930-1600:23456", 570, 960, 0, false},
    {"a market that trades over midnight", "1700-1600:23456", -420, 960, 0, false},
    {"a market with a night apart from the day", "1500-0500,0845-1345:23456", -540, 825, 2, true},
};

Stamp instant(const Market& market, Stamp date, int minutes) {
    const bool monday = (date - january4) % 7 == 0;
    return ((date - (monday ? market.monday : 0)) * 1440 + minutes) * minute;
}

// Each timeframe without lookahead and with it.
constexpr const char* timeframes[]{"2W", "3M"};
constexpr std::size_t requests = 4;
constexpr bool ahead(std::size_t request) { return request % 2 != 0; }

// The first date of the period that holds `date`, and that of the next one.
std::array<Stamp, 2> period(std::size_t request, Stamp date) {
    if (request < 2) {
        const Stamp first = date - (date - january4) % 14;
        return {first, first + 14};
    }
    const int month = static_cast<int>(native_calendar::native_civil_date(date).month);
    const int first = month - (month - 1) % 3;
    return {on(first, 1), on(first + 3, 1)};
}

// The numbers of a bar's first and last row, from 1 on, which are their prices, and its time. Zeros stand
// for no bar.
struct Shown {
    double open = 0, close = 0;
    Stamp opens = 0;
    bool operator!=(const Shown& other) const {
        return open != other.open || close != other.close || opens != other.opens;
    }
};
std::string words(const Shown& bar) {
    return "the rows " + std::to_string(static_cast<int>(bar.open)) + " to "
        + std::to_string(static_cast<int>(bar.close)) + " with the time " + std::to_string(bar.opens);
}

// What a request shows on the row `at`.
Shown expected(const Market& market, const std::vector<Stamp>& dates, std::size_t request, std::size_t at) {
    // Whether the row behind this one lies in a later period.
    const auto ends = [&](std::size_t row) {
        return row + 1 < dates.size() && dates[row + 1] >= period(request, dates[row])[1];
    };
    auto last = at;
    if (ahead(request)) {
        while (last + 1 < dates.size() && !ends(last)) ++last;
    } else {
        while (last > 0 && !ends(last)) --last;
        if (!ends(last)) return {};
    }
    const Stamp begins = period(request, dates[last])[0];
    if (begins < first_date) return {};
    auto first = last;
    while (first > 0 && dates[first - 1] >= begins) --first;
    return {static_cast<double>(first + 1), static_cast<double>(last + 1), instant(market, dates[first], market.opens)};
}

class Reader final : public source::PineStrategyHost {
public:
    std::vector<std::array<Shown, requests>> reads;  // on each bar
    std::vector<std::array<Stamp, requests / 2>> times;  // time() of each bar, by timeframe

    explicit Reader(const Market& market) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i / 2], input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || ahead(i)) now_[i] = {bar.open, bar.close, bar.timestamp};
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back(now_);
        const auto time = [&](const char* timeframe) -> Stamp {
            return pine_time(bar.timestamp, timeframe, "", "", "1D", syminfo_.timezone, syminfo_.session);
        };
        times.push_back({time(timeframes[0]), time(timeframes[1])});
    }

    std::array<Shown, requests> now_{};
};

bool check(const Market& market) {
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    for (Stamp date = on(1, 1); date < on(10, 1); ++date) {
        if (!weekday(date)) continue;
        list.emplace_back(instant(market, date, market.opens), (date * 1440 + market.closes) * minute);
        if (date < first_date || date > last_date) continue;
        dates.push_back(date);
        const auto price = static_cast<double>(dates.size());
        const Stamp stamp = market.own_close ? list.back().second : instant(market, date, market.closes - 1440);
        rows.push_back({price, price, price, price, 1, stamp});
    }
    Reader reader(market);
    const bool told = reader.set_symbol_calendar(list);
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!told || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << market.name << ": expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i) {
        const auto name = std::string(market.name) + ", \"" + timeframes[i / 2] + '"' + (ahead(i) ? ", lookahead" : "");
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < rows.size(); ++bar) {
            const auto want = expected(market, dates, i, bar);
            if (reader.reads[bar][i] != want && !wrong++) first = bar;
            // The last bar of those that it holds has the same time().
            const Stamp said = want.close ? reader.times[static_cast<std::size_t>(want.close) - 1][i / 2] : want.opens;
            if (said == want.opens) continue;
            ok = false;
            std::cerr << "FAIL " << name << ": expected time() " << want.opens << " on row " << want.close << ", got "
                      << said << '\n';
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ": " << wrong << " of " << rows.size() << " bars, first row " << first + 1
                  << ": expected " << words(expected(market, dates, i, first)) << ", got "
                  << words(reader.reads[first][i]) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) ok &= check(market);
    return ok ? 0 : 1;
}

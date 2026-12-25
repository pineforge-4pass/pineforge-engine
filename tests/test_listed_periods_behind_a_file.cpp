#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A requested week or month, or two of them, in which the exchange's own daily bars
// (strategy_set_native_security_feed) end. The chart's bars "alone make the week and the month in which the
// exchange's daily bars end" (docs/pages/mtf.md), and the list of all trading days dates them. So the bar begins
// with its first listed date, also where the file begins later, and it holds the first date behind the file, also
// where the list opens that one later than the hours do. "A listed day can begin with trading on the Friday before,
// which the list counts for Monday" (CHANGELOG.md). Then this trading opens the next bar, also where the list ends
// inside that one. Each request is read with lookahead and without it, known before the run and made during it.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }

// Every weekday from Monday the 3rd of December 2029 on trades from 9:00 to 15:00.
constexpr Stamp first = on(2029, 12, 3);
constexpr Stamp never = 0;

struct Scene {
    const char* name;
    Stamp file_from, file_to;  // the first and the last date that the exchange's file has
    Stamp last, listed_until;  // the last date of the chart and that of the list
    Stamp off;                 // trading on this date counts for the next one
    Stamp late;                // this date opens at 11:00
};
constexpr Scene scenes[]{
    {"trading on a Friday off opens two weeks", first, on(2030, 1, 29), on(2030, 2, 6), on(2030, 2, 6),
     on(2030, 2, 1), never},
    {"trading on a Thursday off opens a month", first, on(2030, 2, 19), on(2030, 3, 6), on(2030, 3, 6),
     on(2030, 2, 28), never},
    {"the first date behind the file opens late", on(2030, 1, 22), on(2030, 1, 23), on(2030, 2, 6),
     on(2030, 3, 29), never, on(2030, 1, 24)},
};

constexpr const char* timeframes[]{"W", "2W", "M", "2M"};
constexpr std::size_t kinds = 2 * std::size(timeframes);  // of each timeframe one without lookahead and one with it

// The number of the bar that holds a date. Several weeks are counted from the first Monday of each year.
Stamp bar_of(std::size_t timeframe, Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    const Stamp month = civil.year * 12 + civil.month - 1;
    if (timeframe >= 2) return timeframe == 2 ? month : month / 2;
    const Stamp monday = date - (date + 3) % 7, of_2030 = on(2030, 1, 7);
    if (timeframe == 0) return monday;
    return monday >= of_2030 ? (monday - of_2030) / 14 : (monday - on(2029, 1, 1)) / 14 - 100;
}

struct Read {
    Stamp time = 0;
    double open = 0, close = 0;
};
bool operator==(const Read& one, const Read& other) {
    return one.time == other.time && one.open == other.open && one.close == other.close;
}
using Reads = std::array<Read, 2 * kinds>;  // those known before the run, then those made during it

struct Chart final : source::PineStrategyHost {
    std::vector<Reads> shown;  // by chart bar

    Chart() { runtime_contexts().enable_history(); }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t kind = 0; kind < kinds; ++kind)
            register_security_eval(static_cast<int>(kind), timeframes[kind / 2], input_tf_, kind % 2 != 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto kind = static_cast<std::size_t>(id);
        if (complete || kind % 2 != 0) now_[kind] = {bar.timestamp, bar.open, bar.close};
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = {}; }
    void on_source_bar(const Bar&) override {
        while (made_.size() < kinds)
            made_.push_back(make_runtime_security_cursor(timeframes[made_.size() / 2], made_.size() % 2 != 0, false,
                                                         false));
        // Each one takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (std::size_t kind = 0; kind < kinds; ++kind) {
            const auto take = [&](const Bar& bar, bool complete) {
                if (complete || kind % 2 != 0) now_[kinds + kind] = {bar.timestamp, bar.open, bar.close};
            };
            for (auto row = fed_; row < given; ++row)
                made_[kind].feed({runtime_contexts().row(row).value(), row, row + 1}, take, [] {});
            made_[kind].feed({{}, given, given, false}, take, [] {});
        }
        fed_ = given;
        shown.push_back(now_);
    }

    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Reads now_{};
};

bool check(const Scene& scene) {
    std::vector<SessionDates::value_type> list;
    std::vector<Bar> rows, official;
    std::vector<Stamp> dates;  // the one on the list for each row
    Stamp opened = 0;          // where the trading on a date off began, for the next one
    for (Stamp date = first; date <= scene.listed_until; ++date) {
        if ((date + 3) % 7 > 4) continue;
        const Stamp opens = (date * 24 + (date == scene.late ? 11 : 9)) * hour, closes = (date * 24 + 15) * hour;
        const Stamp counts_for = date != scene.off ? date : (date + 3) % 7 == 4 ? date + 3 : date + 1;
        if (date == scene.off) {
            opened = opens;
        } else {
            list.emplace_back(opened ? opened : opens, closes);
            opened = 0;
        }
        if (date > scene.last) continue;
        const auto begin = rows.size();
        for (Stamp at = opens; at < closes; at += hour) {
            const double price = 1000 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, at});
            dates.push_back(counts_for);
        }
        if (date < scene.file_from || date > scene.file_to) continue;
        const Bar &from = rows[begin], &to = rows.back();
        official.push_back({from.open, to.high, from.low, to.close, 6, opens});
    }
    Chart script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0900-1500");
    script.set_syminfo_type("stock");
    const bool taken = script.set_symbol_calendar(list)
        && script.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << scene.name << ": expected " << rows.size() << " chart bars, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < 2 * kinds; ++request) {
        const auto timeframe = request % kinds / 2;
        const bool ahead = request % 2 != 0;
        const auto holds = [&](std::size_t row, std::size_t other) {
            return bar_of(timeframe, dates[row]) == bar_of(timeframe, dates[other]);
        };
        Read over;                              // the last bar that is over
        std::size_t begin = 0, end = 0, bars = 0;  // the rows of the bar at hand, and how many there have been
        for (std::size_t row = 0; row < rows.size(); ++row) {
            if (row == end) {
                begin = row;
                while (end < rows.size() && holds(end, begin)) ++end;
                ++bars;
            }
            const Read whole{rows[begin].timestamp, rows[begin].open, rows[end - 1].close};
            // The data can end inside the last one.
            if (row + 1 == end && end < rows.size()) over = whole;
            // The first one can have begun before the data.
            const bool compared = ahead ? bars > 1 : bars > 2 || (bars == 2 && row + 1 == end && end < rows.size());
            const Read &want = ahead ? whole : over, &got = script.shown[row][request];
            if (!compared || got == want) continue;
            std::cerr << "FAIL " << scene.name << ", \"" << timeframes[timeframe] << '"'
                      << (ahead ? " with lookahead" : "") << (request < kinds ? "" : ", made during the run")
                      << ", on chart bar " << row + 1 << " of " << rows.size() << ": expected " << want.open << '/'
                      << want.close << " of " << want.time << ", got " << got.open << '/' << got.close << " of "
                      << got.time << '\n';
            ok = false;
            break;  // the first one says it
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& scene : scenes) ok &= check(scene);
    return ok ? 0 : 1;
}

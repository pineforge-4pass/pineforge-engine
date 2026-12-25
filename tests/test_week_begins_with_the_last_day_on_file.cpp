#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// The exchange's own daily bars (strategy_set_native_security_feed) can be stamped at midnight. A chart of
// days that the run joins from hours shows these stamps as its own times, and a requested week or month
// shows the stamp of the chart bar that opens with it. The file can end before the chart does. "From there
// on the chart's own bars tell the days, weeks and months, and they alone make the week and the month in
// which the exchange's daily bars end" (docs/pages/mtf.md). So
//
//   request.security(syminfo.tickerid, "W", time)
//
// is the opening of the week in which the file ends, on each of its chart bars, whether that week begins with
// the last day on file or before it. "As recorded on TradingView, a finished week shows on its last daily
// bar, its time is the opening of its first day" (test_requests_on_rows_at_midnight.cpp). It is the same for
// two weeks, a month and three months, with lookahead and without it, known before the run or made during it.
// Where the run has a list of all trading days, only three months that begin with that day are compared. The
// dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // from Monday to Friday

// A week, two weeks, a month and three months begin on Monday the 1st of April. Two weeks count from the
// year's first Monday, the 7th of January. The last day is a Friday, and a month and three months end with it.
constexpr Stamp first_day = on(4, 1), last_day = on(6, 28), listed_until = on(7, 12);
constexpr const char* timeframes[]{"W", "2W", "M", "3M"};

// The number of the period that holds a date.
Stamp number(std::size_t timeframe, Stamp date) {
    if (timeframe < 2) return (date - first_day) / (timeframe == 0 ? 7 : 14);
    const int month = static_cast<int>(native_calendar::native_civil_date(date).month);
    return timeframe == 2 ? month : (month - 1) / 3;
}

struct Case {
    const char* zone;
    int behind_utc;       // the clock of the market, in hours
    Stamp on_file;        // the last date of the exchange's file
    bool listed = false;  // whether the run has a list of all trading days

    Stamp opening(Stamp date) const { return (date * 24 + behind_utc + 9) * hour; }
    static Stamp midnight(Stamp date) { return date * 24 * hour; }  // by UTC, as the file has it
    std::string name() const {
        const auto civil = native_calendar::native_civil_date(on_file);
        return std::string(zone) + (listed ? ", all trading days listed" : "") + ", a file up to "
            + std::to_string(civil.month) + '/' + std::to_string(civil.day);
    }
};

// Each timeframe without lookahead and with it, known before the run. Then the same, made during it.
constexpr std::size_t known = 2 * std::size(timeframes), requests = 2 * known;
constexpr bool looks_ahead(std::size_t request) { return request % 2 != 0; }
constexpr std::size_t asked(std::size_t request) { return request % known / 2; }

struct Chart final : source::PineStrategyHost {
    std::vector<Stamp> times;                        // of the chart bars themselves
    std::vector<std::array<Stamp, requests>> shown;  // by chart bar, 0 before the first requested one

    Chart() { runtime_contexts().enable_history(); }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < known; ++i)
            register_security_eval(static_cast<int>(i), timeframes[asked(i)], input_tf_, looks_ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto request = static_cast<std::size_t>(id);
        if (complete || looks_ahead(request)) now_[request] = bar.timestamp;
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = 0; }
    void on_source_bar(const Bar& bar) override {
        for (auto i = made_.size(); i < known; ++i)
            made_.push_back(make_runtime_security_cursor(timeframes[asked(i)], looks_ahead(i), false, false));
        // Each one takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (std::size_t i = 0; i < known; ++i) {
            Stamp& time = now_[known + i];
            const auto take = [&](const Bar& requested, bool complete) {
                if (complete || looks_ahead(i)) time = requested.timestamp;
            };
            for (auto row = fed_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, take, [] {});
            made_[i].feed({{}, given, given, false}, take, [] {});
        }
        fed_ = given;
        times.push_back(bar.timestamp);
        shown.push_back(now_);
    }

    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    std::array<Stamp, requests> now_{};
};

bool check(const Case& c) {
    std::vector<Stamp> dates;
    std::vector<Bar> rows, official;
    std::vector<SessionDates::value_type> list;
    for (Stamp date = first_day; date <= listed_until; ++date) {
        if (!trades(date)) continue;
        list.emplace_back(c.opening(date), c.opening(date) + 6 * hour);
        if (date > last_day) continue;
        const double price = 100 + static_cast<double>(dates.size());
        dates.push_back(date);
        for (int n = 0; n < 6; ++n) rows.push_back({price, price, price, price, 1, c.opening(date) + n * hour});
        if (date <= c.on_file) official.push_back({price, price, price, price, 6, Case::midnight(date)});
    }
    Chart chart;
    chart.set_syminfo_timezone(c.zone);
    chart.set_syminfo_session("0900-1500");
    chart.set_syminfo_type("stock");
    bool taken = chart.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (c.listed) taken = taken && chart.set_symbol_calendar(list);
    if (taken) chart.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    if (!taken || chart.last_run_status() || !chart.last_error().empty() || chart.shown.size() != dates.size()) {
        std::cerr << "NOT COMPARED " << c.name() << ": expected " << dates.size() << " chart bars and no error, got "
                  << chart.shown.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // A chart bar whose day is on file has the stamp of the file.
    for (std::size_t i = 0; i < official.size(); ++i) {
        if (chart.times[i] == official[i].timestamp) continue;
        std::cerr << "FAIL " << c.name() << ", chart bar " << i + 1 << " of " << dates.size() << ": expected its time "
                  << official[i].timestamp << ", got " << chart.times[i] << '\n';
        ok = false;
        break;
    }
    for (std::size_t request = 0; request < requests; ++request) {
        const auto timeframe = asked(request);
        if (c.listed && timeframe != 3) continue;
        const Stamp cut = number(timeframe, c.on_file);  // the period in which the file ends
        Stamp first = c.on_file, last = c.on_file;
        while (first > first_day && number(timeframe, first - 1) == cut) --first;
        while (last < last_day && number(timeframe, last + 1) == cut) ++last;
        while (!trades(first)) ++first;
        while (!trades(last)) --last;
        if (last == c.on_file) continue;  // the file holds all of it
        const Stamp want = c.opening(first);
        std::size_t compared = 0, wrong = 0, at = 0;
        Stamp over = -1;  // the last period that is over
        for (std::size_t i = 0; i < dates.size(); ++i) {
            const Stamp now = number(timeframe, dates[i]);
            // Behind the chart's last bar comes Monday the 1st of July.
            if (number(timeframe, i + 1 < dates.size() ? dates[i + 1] : last_day + 3) != now) over = now;
            if ((looks_ahead(request) ? now : over) != cut) continue;
            ++compared;
            if (chart.shown[i][request] != want && !wrong++) at = i;
        }
        if (compared && !wrong) continue;
        std::cerr << "FAIL " << c.name() << ", \"" << timeframes[timeframe] << '"'
                  << (looks_ahead(request) ? " with lookahead" : "") << (request < known ? "" : ", made during the run")
                  << ": " << wrong << " of " << compared << " chart bars show another time, number " << at + 1
                  << " of the chart first: expected " << want << ", got " << chart.shown[at][request] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // Midnight by UTC is that of the market, or 19:00 there on the evening before.
    for (const auto& [zone, behind_utc] : {std::pair{"UTC", 0}, std::pair{"Etc/GMT+5", 5}}) {
        // The first and the second day of all four, then the last day of a week, of two weeks, of a month inside
        // a week and of a week and a month, and the first day of a week, of two weeks and of two months.
        for (const Stamp on_file : {on(4, 1), on(4, 2), on(4, 5), on(4, 12), on(4, 30), on(5, 31), on(4, 8),
                                    on(4, 15), on(5, 1), on(6, 3)})
            ok &= check({zone, behind_utc, on_file});
        ok &= check({zone, behind_utc, on(4, 1), true});
    }
    return ok ? 0 : 1;
}

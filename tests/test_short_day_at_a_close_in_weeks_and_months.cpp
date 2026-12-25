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

// A file can stamp each daily bar at the end of its day, as a share's at 16:00, and at 13:00 where the day closes
// early. "A share's bar stamped at 16:00 is that of the day which ends there" (docs/pages/mtf.md), so one week and
// one month go by the date of each bar: on a short day, on a Saturday that trades, and on a month's last day that is
// its only one as well, behind a rest of the share. Each of them is one bar. Without lookahead it shows from its last
// day on and no earlier: beside the exchange's own weeks and months it has the prices of all its days, also of those
// to come. With lookahead it shows from its first day on. On a chart of two days nothing shows a later day than the
// chart bar's last one. The run is told all trading days. The dates and the prices are made up: a day trades at its
// number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }

// The bars begin with a Monday, the first of April, and end in the middle of a week and of a month.
constexpr Stamp first = on(4, 1), last = on(8, 14), saturday = on(4, 13);
// The first day of a month, that of a week, one inside both, the last day of a week, and that of a month.
constexpr Stamp short_days[]{on(5, 1), on(5, 6), on(5, 22), on(6, 14), on(6, 28)};
// The market is open in July, but this share has no bar before the last day of the month.
constexpr Stamp rests = on(7, 1), back = on(7, 31);

constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5 || date == saturday; }
bool is_short(Stamp date) {
    return std::find(std::begin(short_days), std::end(short_days), date) != std::end(short_days);
}

constexpr const char* timeframes[]{"W", "M"};
constexpr std::size_t requests = 4;  // each timeframe without lookahead and with it
constexpr bool ahead(std::size_t request) { return request % 2 != 0; }
// Names the week or the month of a date.
Stamp period(std::size_t request, Stamp date) {
    return request < 2 ? date - (date + 3) % 7 : static_cast<Stamp>(native_calendar::native_civil_date(date).month);
}

// What a request shows: the numbers of its bar's first and last day, from 1 on, whether the bar is the exchange's own
// one, and without lookahead how many have ended so far. Zeros stand for no bar.
struct Shown {
    int first = 0, last = 0, ended = 0;
    bool own = false;
    bool operator==(const Shown& other) const {
        return first == other.first && last == other.last && ended == other.ended && own == other.own;
    }
};
std::string words(const Shown& bar) {
    if (!bar.last) return "nothing";
    return "the days " + std::to_string(bar.first) + " to " + std::to_string(bar.last)
        + (bar.own ? " of the exchange" : "") + (bar.ended ? " as bar " + std::to_string(bar.ended) : "");
}

// What a request shows on the day `at`.
Shown expected(const std::vector<Stamp>& dates, std::size_t request, std::size_t at, bool official) {
    const auto of = [&](std::size_t day) { return period(request, dates[day]); };
    const auto ends = [&](std::size_t day) { return day + 1 < dates.size() && of(day + 1) != of(day); };
    Shown shown;
    std::size_t begins = 0;
    for (std::size_t day = 0; day < dates.size(); ++day) {
        if (day > 0 && ends(day - 1)) begins = day;
        if (ahead(request) ? of(day) != of(at) : day > at || !ends(day)) continue;
        shown.first = static_cast<int>(begins) + 1;
        shown.last = static_cast<int>(day) + 1;
        shown.own = official;
        if (!ahead(request)) ++shown.ended;
    }
    return shown;
}

struct Reader final : source::PineStrategyHost {
    std::vector<std::pair<std::size_t, std::array<Shown, requests>>> reads;  // on each chart bar, by its last day

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i / 2], input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (!complete && !ahead(i)) return;
        const int ended = ahead(i) ? 0 : now_[i].ended + 1;
        now_[i] = {static_cast<int>(bar.open), static_cast<int>(bar.close), ended, bar.volume > 1000};
    }
    void on_source_bar(const Bar& bar) override { reads.emplace_back(static_cast<std::size_t>(bar.close), now_); }

    std::array<Shown, requests> now_{};
};

bool check(const std::string& chart, bool official) {
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    std::array<std::vector<Bar>, 2> files;  // the exchange's weeks and months, each stamped where it opens
    for (Stamp date = on(1, 1); date < on(10, 1); ++date) {
        if (!trades(date)) continue;
        const Stamp midnight = date * 24 * hour;
        list.emplace_back(midnight + 19 * hour / 2, midnight + (is_short(date) ? 13 : 16) * hour);
        if (date < first || date > last || (date >= rests && date < back)) continue;
        const auto number = static_cast<double>(dates.size() + 1);
        for (std::size_t i = 0; i < files.size(); ++i) {
            if (dates.empty() || period(2 * i, dates.back()) != period(2 * i, date))
                files[i].push_back({number, number, number, number, 1000, list.back().first});
            auto& bar = files[i].back();
            bar.high = bar.close = number;
            ++bar.volume;
        }
        dates.push_back(date);
        rows.push_back({number, number, number, number, 1, list.back().second});
    }

    Reader reader;
    bool taken = reader.set_symbol_calendar(list);
    for (std::size_t i = 0; official && i < files.size(); ++i)
        taken = reader.set_native_security_feed(timeframes[i], files[i].data(), static_cast<int>(files[i].size()))
            && taken;
    if (taken) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    const bool of_days = chart == "1D";
    const auto name = "a chart of " + chart + (official ? " beside the exchange's weeks and months" : "");
    if (!taken || reader.last_run_status() || !reader.last_error().empty() || reader.reads.empty()
        || (of_days && reader.reads.size() != rows.size())) {
        std::cerr << "NOT COMPARED " << name << ": expected chart bars of " << rows.size() << " days and no error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i) {
        if (!of_days && ahead(i)) continue;
        int wrong = 0;
        std::string said;
        for (const auto& [day, shown] : reader.reads) {
            const auto want = expected(dates, i, day - 1, official), got = shown[i];
            if (of_days ? got == want : got.last <= static_cast<int>(day)) continue;
            if (!wrong++) said = "on day " + std::to_string(day) + ": expected "
                + (of_days ? words(want) : "no later day") + ", got " + words(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", \"" << timeframes[i / 2] << '"' << (ahead(i) ? " with lookahead" : "")
                  << ": " << wrong << " of " << reader.reads.size() << " bars, the first " << said << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"1D", "2D"})
        for (const bool official : {false, true}) ok &= check(chart, official);
    return ok ? 0 : 1;
}

#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// "If a day opens at another time and only the list of all trading days (symbol_calendar_days) says so, the bars of a
// chart that the run joins from shorter ones count from the usual opening on it" (docs/pages/timeframes.md). The
// exchange's own daily bars can open a date late as well, by their stamps. Each chart bar goes on up to its own end
// there, too, and time_close says that end: where the next one opens, or ahead of it the break or the close of the
// day. No row is missing here, so that is where the bar's last row ends. And time("", bars_back = 1) and
// time_close("", bars_back = 1) name the chart bar before, with the times that it has shown itself. With -1 they name
// the next one, with the times that it will show, and with 2 and -2 the bars beside these.
//
// time() and time_close() of such a date count from its late opening. By that count a chart bar of 10:30 ended at
// 11:15, with rows up to 11:30 in it.
//
// "Hours such as `1500-0500,0845-1345` put a night in front of each date, on the evening before it, and a Monday's on
// Friday's evening" (the same page). The listed Monday goes on behind the weekend then. But nothing trades behind the
// close of that night, so its last chart bar ends there, as every other night's does.
//
// The k-th row trades at k. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 15;                         // of a row, in minutes
constexpr int data_dates = 12, listed_dates = 26;  // date 0 is Monday, 10 March 2031
constexpr bool late(int date) { return date == 3 || date == 7; }  // a Thursday and a Monday
constexpr Stamp at(int date, int minutes) {
    return ((native_calendar::native_civil_days(2031, 3, 10) + date) * 1440 + minutes) * minute;
}

struct Market {
    const char* hours;
    int opens, opens_late, pauses, goes_on, closes;  // in minutes. Without a break it goes on where it pauses
    bool evening;  // whether it opens and pauses by the clock of the evening before, a Monday's by that of Friday
};
constexpr Market markets[]{{"0930-1600", 570, 615, 720, 720, 960, false},
                           {"0900-1130,1230-1500", 540, 615, 690, 750, 900, false},
                           {"1500-0500,0845-1345", 900, 945, 1740, 525, 825, true}};

constexpr std::array<int, 4> backs{1, 2, -1, -2};

struct Look {
    Stamp time, close;
    std::size_t last_row;
    std::array<std::array<Stamp, 2>, backs.size()> steps;  // time() and time_close() with each of `backs`
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;  // by the chart bar

    explicit Script(const char* hours) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        Look look{bar.timestamp, time_close(), static_cast<std::size_t>(bar.close), {}};
        for (std::size_t i = 0; i < backs.size(); ++i)
            for (const bool close : {false, true})
                look.steps[i][close] = pine_time_offset(bar.timestamp, backs[i], "", "", "", 0, close);
        looks.push_back(look);
    }
};

std::string text(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = (ms - at(0, 0)) / minute;
    const auto clock = minutes % 1440;
    return "date " + std::to_string(minutes / 1440) + ' ' + std::to_string(clock / 60) + ':'
        + (clock % 60 < 10 ? "0" : "") + std::to_string(clock % 60);
}

// `listed`: the list names the two late dates, or else the exchange's daily bars do.
bool check(const Market& market, int width, bool listed) {
    std::vector<Bar> rows, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (int date = 0; date < listed_dates; ++date) {
        if (date % 7 > 4) continue;
        const int begins = !market.evening ? date : date % 7 == 0 ? date - 3 : date - 1;
        const Stamp opens = at(begins, late(date) ? market.opens_late : market.opens), closes = at(date, market.closes);
        list.emplace_back(opens, closes);
        if (date >= data_dates) continue;
        const auto first = static_cast<double>(rows.size() + 1);
        const auto trade = [&](Stamp from, Stamp until) {
            for (; from < until; from += length * minute) {
                const auto k = static_cast<double>(rows.size() + 1);
                rows.push_back({k, k, k, k, 1, from});
            }
        };
        trade(opens, at(begins, market.pauses));
        trade(at(date, market.goes_on), closes);
        const auto last = static_cast<double>(rows.size());
        days.push_back({first, last, first, last, last - first + 1, opens});
    }
    Script script(market.hours);
    const bool taken = listed ? script.set_symbol_calendar(list)
        : script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), std::to_string(length), std::to_string(width));
    const auto name = std::string("[") + market.hours + ", a chart of " + std::to_string(width) + ", late by "
        + (listed ? "the list" : "the exchange's days") + "] ";
    const auto& looks = script.looks;
    if (!taken || !script.last_error().empty() || looks.empty() || looks.back().last_row != rows.size()) {
        std::cerr << "NOT COMPARED " << name << looks.size() << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    std::array<bool, 1 + 2 * backs.size()> said{};  // only the first wrong bar of each kind
    for (std::size_t bar = 0; bar < looks.size(); ++bar) {
        const auto compare = [&](std::size_t what, const std::string& word, Stamp got, Stamp right) {
            if (got == right) return;
            ok = false;
            if (std::exchange(said[what], true)) return;
            std::cerr << "FAIL " << name << word << " on the chart bar of " << text(looks[bar].time) << ": expected "
                      << text(right) << ", got " << text(got) << '\n';
        };
        compare(0, "time_close", looks[bar].close, rows[looks[bar].last_row - 1].timestamp + length * minute);
        for (std::size_t i = 0; i < backs.size(); ++i) {
            const auto other = static_cast<std::ptrdiff_t>(bar) - backs[i];
            if (other < 0 || other >= static_cast<std::ptrdiff_t>(looks.size())) continue;
            const Look& named = looks[static_cast<std::size_t>(other)];
            const auto word = " with bars_back = " + std::to_string(backs[i]);
            compare(1 + 2 * i, "time" + word, looks[bar].steps[i][0], named.time);
            compare(2 + 2 * i, "time_close" + word, looks[bar].steps[i][1], named.close);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int width : {60, 120, 240})
            for (const bool listed : {true, false}) ok &= check(market, width, listed);
    return ok ? 0 : 1;
}

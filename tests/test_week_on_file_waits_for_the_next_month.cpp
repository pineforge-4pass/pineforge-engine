#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The 1st of March is a Saturday here, and it trades. Nobody tells the run: such a Saturday "counts by its own bar, in
// its own month" (docs/pages/mtf.md). So February's bar on a chart of months ends with the Friday, and its last week
// goes on into March. That week isn't over with February's bar, also where the exchange's own weeks are on file:
// without lookahead that bar still shows the week before. It makes no difference whether each daily bar is stamped
// when its day opens or when it ends, as a share's at 16:00. The dates and the prices are made up: a day trades at its
// number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

constexpr Stamp first = on(1, 6), last = on(5, 16), saturday = on(3, 1);  // from a Monday to a Friday
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }            // from Monday, 0
constexpr bool trades(Stamp date) { return weekday(date) < 5 || date == saturday; }
constexpr int months = 4;  // that are over: January to April

struct Week {
    int first = 0, last = 0;  // the numbers of its first and its last day, from 1 on
    bool operator!=(const Week& other) const { return first != other.first || last != other.last; }
};
std::string words(const Week& week) {
    return week.last ? "the days " + std::to_string(week.first) + " to " + std::to_string(week.last) : "nothing";
}

struct Script final : source::PineStrategyHost {
    std::vector<Week> shown;  // on each bar of the chart

    explicit Script(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = {static_cast<int>(bar.open), static_cast<int>(bar.close)};
    }
    void on_source_bar(const Bar&) override { shown.push_back(now_); }

    Week now_;
};

bool check(const char* hours, int stamp) {
    std::vector<Bar> rows, file;
    std::vector<Week> weeks, expected(months);
    std::vector<Stamp> ends;  // the last date of each week
    for (Stamp date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        const int number = static_cast<int>(rows.size()) + 1;
        const double price = number;
        rows.push_back({price, price, price, price, 1, (date * 1440 + stamp) * minute});
        if (weekday(date) == 0) {
            weeks.push_back({number, number});
            ends.push_back(date);
            // The exchange stamps its weeks at midnight.
            file.push_back({price, price, price, price, 1, date * 1440 * minute});
            continue;
        }
        weeks.back().last = number;
        ends.back() = date;
        file.back().high = file.back().close = price;
        file.back().volume += 1;
    }
    for (int month = 1; month <= months; ++month)
        for (std::size_t week = 0; week < weeks.size(); ++week)
            if (ends[week] < on(month + 1, 1)) expected[static_cast<std::size_t>(month) - 1] = weeks[week];

    Script script(hours);
    const bool taken = script.set_native_security_feed("W", file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1M");
    const auto name = std::string("hours ") + hours + ", days stamped at " + std::to_string(stamp / 60) + ':'
        + std::to_string(stamp % 60 / 10) + std::to_string(stamp % 10);
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.shown.size() < expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << expected.size() << " months, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t month = 0; month < expected.size(); ++month) {
        if (!(script.shown[month] != expected[month])) continue;
        std::cerr << "FAIL " << name << ", month " << month + 1 << ": expected " << words(expected[month]) << ", got "
                  << words(script.shown[month]) << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* hours : {"0930-1600:23456", "0930-1600"})
        for (const int stamp : {570, 960}) ok &= check(hours, stamp);
    return ok ? 0 : 1;
}

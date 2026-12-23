// When does a requested week, month or quarter end beside the exchange's daily bars that are
// stamped ahead of their day: at midnight, at the exchange or in UTC, or at the close of the day
// before? With its own last chart bar, as beside bars stamped at the opening and without any.
//
// - Several months are not over after their first one, where the run joins the chart's bars from
//   shorter rows.
// - Nor is a month over on its first day, where the run joins a chart of days, nor a week on a
//   Thursday that trades in the evening alone.
// - A quarter whose last day lacks its last row still ends with the chart's last bar of that day.
// The market is invented: every row closes one higher than the row before, so a close tells its day.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time minute = 60'000;

constexpr Time date(int year, int month, int number) {
    return native_calendar::native_civil_days(year, month, number);
}

// The market trades in New York from Monday to Friday, 09:30 to 16:00. In 2030 the clocks go
// forward on 10 March and back on 3 November.
constexpr int opens = 570, closes = 960;
constexpr Time utc(Time on, int clock) {
    return (on * 1440 + clock + (on >= date(2030, 3, 10) && on < date(2030, 11, 3) ? 240 : 300)) * minute;
}
constexpr bool trades(Time on) { return (on + 3) % 7 < 5; }
Time next_date(Time on) {
    do ++on;
    while (!trades(on));
    return on;
}

// How the daily bars of the exchange are stamped. "Absent": there are none. They go on for one
// date behind the chart.
enum class Stamp { Absent, Opening, Midnight, MidnightUtc, CloseBefore };

struct Row {
    const char* name;
    Stamp stamp;
    const char* chart;                // its bars are joined from rows of 15 minutes
    std::vector<std::string> asked;
    Time first, last;                 // of the chart
    const char* type = "stock";
    Time lacks_a_row = 0;             // the date without its last row
    Time evening = 0;                 // the date that trades from 18:00 to 20:00 alone
};

const std::vector<Row> rows{
    // The whole year 2030, from its first trading day on, and the first days of the next one.
    {"days at midnight", Stamp::Midnight, "60", {"2M", "3M", "6M", "12M"}, date(2030, 1, 1), date(2031, 1, 10)},
    {"days at midnight UTC", Stamp::MidnightUtc, "60", {"2M", "3M", "6M", "12M"}, date(2030, 1, 1),
     date(2031, 1, 10)},
    // Two whole quarters and the first days of the next one.
    {"days at the close before, a chart of days", Stamp::CloseBefore, "1D", {"M", "3M"}, date(2030, 1, 1),
     date(2030, 7, 19)},
    // Friday, 28 June, is the last trading day of its quarter. Bars of this type wait for the close.
    {"days at the opening, no last row on the quarter's last day", Stamp::Opening, "60", {"M", "3M"},
     date(2030, 4, 1), date(2030, 7, 12), "forex", date(2030, 6, 28)},
    {"no days, no last row on the quarter's last day", Stamp::Absent, "60", {"M", "3M"}, date(2030, 4, 1),
     date(2030, 7, 12), "forex", date(2030, 6, 28)},
    // Thursday, 18 April, has its rows behind the close. Its week goes on until Friday.
    {"days at the opening, a chart of days, an evening alone", Stamp::Opening, "1D", {"W", "M"}, date(2030, 4, 1),
     date(2030, 5, 17), "stock", 0, date(2030, 4, 18)},
    {"days at midnight, a chart of days, an evening alone", Stamp::Midnight, "1D", {"W", "M"}, date(2030, 4, 1),
     date(2030, 5, 17), "stock", 0, date(2030, 4, 18)},
};

Time stamp_of(Stamp stamp, Time on) {
    if (stamp == Stamp::MidnightUtc) return on * 1440 * minute;
    if (stamp == Stamp::CloseBefore) return utc(on - 1, closes);
    return utc(on, stamp == Stamp::Midnight ? 0 : opens);
}

// The number of the week, of the month or of the several months that hold a date.
Time period(const std::string& timeframe, Time on) {
    if (timeframe == "W") return (on + 3) / 7;
    const auto civil = native_calendar::native_civil_date(on);
    return (civil.year * 12 + civil.month - 1) / (timeframe == "M" ? 1 : std::stoi(timeframe));
}

struct ChartBar {
    Time date;
    bool ends_day;
    double close;  // the last one of the day
};

struct Market {
    std::vector<Bar> input, official;
    std::vector<ChartBar> chart;
};

Market invent(const Row& row) {
    Market market;
    double price = 100;
    for (Time on = row.first; on <= next_date(row.last); on = next_date(on)) {
        const auto first = market.chart.size();
        int held = -1;
        const int from = on == row.evening ? 1080 : opens, until = on == row.evening ? 1200 : closes;
        for (int clock = from; clock < until; clock += 15) {
            if (on == row.lacks_a_row && clock + 15 == until) continue;
            ++price;
            if (on > row.last) continue;
            market.input.push_back({price, price, price, price, 1, utc(on, clock)});
            const int bar = std::string(row.chart) == "1D" ? 0 : (clock - opens) / 60;
            if (bar != held) market.chart.push_back({on, false, 0});
            held = bar;
        }
        for (auto bar = first; bar < market.chart.size(); ++bar) market.chart[bar].close = price;
        if (on <= row.last) market.chart.back().ends_day = true;
        if (row.stamp != Stamp::Absent)
            market.official.push_back({price, price, price, price, 1, stamp_of(row.stamp, on)});
    }
    return market;
}

// How many requested bars have ended by a chart bar, and the close that shows then.
struct Shown {
    int ended = 0;
    double close = 0;
};

struct Requests final : source::PineStrategyHost {
    explicit Requests(const Row& row) : row_(row), now_(row.asked.size()) {}
    std::vector<std::vector<Shown>> shown;  // by chart bar and request

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t site = 0; site < row_.asked.size(); ++site)
            register_security_eval(static_cast<int>(site), row_.asked[site], input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& at = now_[static_cast<std::size_t>(site)];
        at = {at.ended + 1, bar.close};
    }
    void on_source_bar(const Bar&) override { shown.push_back(now_); }

private:
    const Row& row_;
    std::vector<Shown> now_;
};

bool matches(const Row& row) {
    const auto market = invent(row);
    Requests host(row);
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("0930-1600");
    host.set_syminfo_type(row.type);
    const bool taken = market.official.empty()
        || host.set_native_security_feed("1D", market.official.data(), static_cast<int>(market.official.size()));
    host.run(market.input.data(), static_cast<int>(market.input.size()), "15", row.chart);
    if (!taken || !host.last_error().empty() || host.shown.size() != market.chart.size()) {
        std::cerr << "NOT COMPARED " << row.name << ": expected the days taken, " << market.chart.size()
                  << " chart bars and no error, got " << taken << ", " << host.shown.size() << " and '"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t site = 0; site < row.asked.size(); ++site) {
        const auto& timeframe = row.asked[site];
        std::size_t wrong = 0, first = 0;
        Shown want, first_want;
        for (std::size_t bar = 0; bar < market.chart.size(); ++bar) {
            const auto& [on, ends_day, close] = market.chart[bar];
            if (ends_day && period(timeframe, next_date(on)) != period(timeframe, on)) want = {want.ended + 1, close};
            const auto& got = host.shown[bar][site];
            // Several months beside daily bars only tell here when they end, not what they hold.
            const bool several = timeframe != "W" && timeframe != "M";
            if (got.ended == want.ended && (several || got.close == want.close)) continue;
            if (!wrong++) first = bar, first_want = want;
        }
        if (!wrong) continue;
        ok = false;
        const auto on = native_calendar::native_civil_date(market.chart[first].date);
        const auto& got = host.shown[first][site];
        std::cerr << "FAIL " << row.name << ", \"" << timeframe << "\": " << wrong << " of " << market.chart.size()
                  << " chart bars, first on " << on.year << '-' << on.month << '-' << on.day << ": expected "
                  << first_want.ended << " ended and " << first_want.close << ", got " << got.ended << " and "
                  << got.close << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok = matches(row) && ok;
    return ok ? 0 : 1;
}

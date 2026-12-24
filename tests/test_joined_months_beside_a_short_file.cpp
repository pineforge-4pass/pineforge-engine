#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Several months at once on a chart of days that the run joins from hours, beside the exchange's own
// days (strategy_set_native_security_feed). Their file can end a few days behind the chart, inside
// the running quarter:
//
//   time_close("3M")                                       the end of the last month's last trading day
//   time("3M", timeframe_bars_back = -1)                   the opening of the next quarter
//   request.security(syminfo.tickerid, "3M", time_close, lookahead = barmerge.lookahead_on)
//
// By the hours a quarter closes with its last weekday and opens with its first one, whatever the file
// holds. February and March of 2031 begin on a Saturday, June on a Sunday. No bar of the file is of
// such a date, and the one of the Friday before lasts until Monday's opening. It doesn't say that the
// month has no trading. Nor do the days behind the end of the file open another quarter. That holds for
// hours that begin in the morning and for some that begin behind noon, and where the first weekday of June
// is a day off that only the file shows. Prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp first_day = on(1, 6);  // a Monday
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }

struct Months {
    const char* timeframe;
    int count;
};
constexpr Months periods[]{{"2M", 2}, {"3M", 3}, {"6M", 6}};

struct File {
    const char* name;
    Stamp last;      // its last date, 0 without one
    Stamp last_day;  // the chart's
};
constexpr File files[]{{"no file of days", 0, on(6, 10)},
                       {"a file that ends inside the quarter", on(6, 16), on(6, 10)},
                       {"a file that ends in March", on(3, 14), on(3, 10)},
                       {"a file that goes on", on(10, 31), on(6, 10)}};

struct Market {
    const char *name, *session;
    Stamp opens, closes;  // the hours of the day
    Stamp off;            // a date without trading that nobody tells, or 0
};
constexpr Market markets[]{{"", "0900-1500:23456", 9, 15, 0},
                           {", hours from the afternoon on", "1400-2000:23456", 14, 20, 0},
                           {", a day off that nobody tells", "0900-1500:23456", 9, 15, on(6, 2)}};

// The first date of the period that lies so many of them behind the one which holds `date`.
Stamp first_of(Stamp date, int count, int behind) {
    const auto civil = native_calendar::native_civil_date(date);
    const auto month = civil.year * 12 + (civil.month - 1) / count * count + behind * count;
    return native_calendar::native_civil_days(month / 12, static_cast<int>(month % 12) + 1, 1);
}
Stamp opening(const Market& market, Stamp first) {
    while (!trades(first)) ++first;
    return (first * 24 + market.opens) * hour;
}
Stamp close_before(const Market& market, Stamp next) {
    do --next;
    while (!trades(next));
    return (next * 24 + market.closes) * hour;
}

constexpr std::size_t questions = 6;
constexpr const char* names[questions]{
    "time_close", "time one period ahead", "time one bar back and one period ahead", "time_close one period ahead",
    "time_close one period back", "time_close in a request with lookahead"};
using Answers = std::array<Stamp, questions>;

struct Script final : source::PineStrategyHost {
    const std::string asked;
    Stamp requested = 0;
    std::vector<Answers> shown;  // by chart bar

    explicit Script(const char* timeframe) : asked(timeframe) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar&, bool) override { requested = time_close(); }
    void on_source_bar(const Bar& bar) override {
        const auto step = [&](int bars, int periods_back, bool close) {
            return pine_time_offset(bar.timestamp, bars, asked, "", "", periods_back, close);
        };
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        shown.push_back({pine_time_close(bar.timestamp, asked, "", "", script_tf_, tz, session), step(0, -1, false),
                         step(1, -1, false), step(0, -1, true), step(0, 1, true), requested});
    }
};

bool check(const Months& months, const File& file, const Market& market) {
    std::vector<Bar> rows, official;
    std::vector<Stamp> dates;
    for (auto date = first_day; date <= std::max(file.last_day, file.last); ++date) {
        if (!trades(date) || date == market.off) continue;
        const double price = 100 + static_cast<double>(date - first_day);
        if (date <= file.last)
            official.push_back({price, price, price, price, 1, (date * 24 + market.opens) * hour});
        if (date > file.last_day) continue;
        dates.push_back(date);
        for (auto at = market.opens; at < market.closes; ++at)
            rows.push_back({price, price, price, price, 1, (date * 24 + at) * hour});
    }
    Script script(months.timeframe);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.session);
    bool ok = official.empty()
        || script.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (ok) script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    const auto name = "\"" + script.asked + "\" beside " + file.name + market.name;
    if (!ok || !script.last_error().empty() || script.shown.size() != dates.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << dates.size() << " chart bars and no error, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto count = months.count;
    for (std::size_t question = 0; question < questions; ++question)
        for (std::size_t i = 0; i < dates.size(); ++i) {
            const auto date = dates[i];
            // The chart has no bar before its first one, and a request leaves out the period in which it begins.
            if ((question == 2 && i == 0)
                || (question == 5 && first_of(date, count, 0) == first_of(first_day, count, 0))) continue;
            const auto next = first_of(date, count, 1), end = close_before(market, next);
            const Answers want{end, opening(market, next),
                               opening(market, first_of(dates[i ? i - 1 : 0], count, 1)),
                               close_before(market, first_of(date, count, 2)),
                               close_before(market, first_of(date, count, 0)), end};
            const auto got = script.shown[i][question];
            if (got == want[question]) continue;
            const auto day = native_calendar::native_civil_date(date);
            std::cerr << "FAIL " << name << ", " << names[question] << " on the bar of " << day.year << '-'
                      << day.month << '-' << day.day << ": expected " << want[question] << ", got " << got << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& months : periods)
        for (const auto& file : files)
            for (const auto& market : markets) ok &= check(months, file, market);
    return ok ? 0 : 1;
}

#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The exchange can cut its days at one time by UTC. In New York's winter that is the opening at 17:00, and in summer it
// is an hour behind it. So from the change of the clocks on a Sunday's evening has an hour of its own, in a day that is
// stamped on the Saturday, and "a week or a month takes the stamp of its first date" (docs/pages/mtf.md). The first
// Saturday of that kind still has the winter's clock: the stamp is 17:00 there, when each day of these hours ends. But
// nobody trades on a Saturday, so no trading closes at that time, and the week begins behind its stamp like all others.
//
// The first hour of a week can also pass without a trade, in several weeks one behind the other. Such a week is stamped
// on the Sunday, an hour inside Monday's session. It is still the week that begins there.
//
// The chart has these weeks, with the days of the same file beside them, and a request is made of the days. "No request
// shows a price from behind the chart bar's end" (the same page): a month shows with the week in which it ends, with
// its last day on file. With lookahead two weeks show their last price from the first one on, and they are counted
// "from the year's first Monday" (docs/pages/upgrading-2.0.md). The data can begin with the second week of the two, and
// a bar "that began on a date before your data reads `na` until the first whole one has closed" (the same page).
//
// The prices are made up: the hours count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour, cut = 22 * hour;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp first_monday = on(2025, 1, 6);  // of 2025, 52 weeks ahead of that of 2026

// 17:00 by the exchange's clock on this date.
constexpr Stamp at_five(Stamp date) {
    const bool summer = (date >= on(2025, 3, 9) && date < on(2025, 11, 2)) || date >= on(2026, 3, 8);
    return (date * 24 + 17 + (summer ? 4 : 5)) * hour;
}
constexpr Stamp month_of(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month;
}

struct Scene {
    std::string asks;
    bool ahead;
    Stamp first, last;          // a Monday and a Friday
    std::vector<Stamp> silent;  // the Mondays whose first hour has no trade
};

struct Bars {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;  // of the first hour of each
    void add(bool begins, Stamp stamp, Stamp date, double price) {
        if (begins) {
            rows.push_back({price, price, price, price, 0, stamp});
            dates.push_back(date);
        }
        rows.back().high = rows.back().close = price;
        rows.back().volume += 1;
    }
};
struct Data {
    Bars days, weeks;
};
Data data(const Scene& scene) {
    Data out;
    int number = 0;
    Stamp day_before = -1, week_before = -1;
    for (Stamp date = scene.first; date <= scene.last; ++date) {
        const Stamp week = (date - scene.first) / 7;
        if ((date - scene.first) % 7 > 4) continue;
        const bool silent = std::find(scene.silent.begin(), scene.silent.end(), date) != scene.silent.end();
        for (Stamp at = at_five(date - 1) + (silent ? hour : 0); at < at_five(date); at += hour) {
            const Stamp day = (at - cut) / whole_day, stamp = day * whole_day + cut;
            const auto price = static_cast<double>(++number);
            out.days.add(day != day_before, stamp, date, price);
            out.weeks.add(week != week_before, stamp, date, price);
            day_before = day;
            week_before = week;
        }
    }
    return out;
}

// What the request shows with the chart bar of this week, or 0 for nothing.
double expected(const Scene& scene, const Data& made, std::size_t week) {
    double price = 0;
    if (scene.ahead) {
        const auto pair_of = [&](std::size_t at) { return (made.weeks.dates[at] - first_monday) / 14; };
        if (first_monday + 14 * pair_of(week) < scene.first) return 0;
        for (std::size_t at = week; at < made.weeks.rows.size() && pair_of(at) == pair_of(week); ++at)
            price = made.weeks.rows[at].close;
        return price;
    }
    const Stamp next = month_of(made.weeks.dates[week] + 7);
    for (std::size_t at = 0; at < made.days.rows.size() && month_of(made.days.dates[at]) < next; ++at)
        price = month_of(made.days.dates[at]) == month_of(scene.first) ? 0 : made.days.rows[at].close;
    return price;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;  // by the chart bar

    explicit Script(const Scene& scene) : scene_(scene) {
        set_syminfo_type("forex");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("1700-1700");
    }

private:
    const Scene& scene_;
    double now_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, scene_.asks, input_tf_, scene_.ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (scene_.ahead || complete) now_ = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(now_); }
};

bool check(const Scene& scene) {
    const Data made = data(scene);
    const auto &days = made.days.rows, &weeks = made.weeks.rows;
    Script script(scene);
    if (script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        script.run(weeks.data(), static_cast<int>(weeks.size()), "1W", "1W");
    if (!script.last_error().empty() || script.shown.size() != weeks.size()) {
        std::cerr << "NOT COMPARED: \"" << scene.asks << "\" expected " << weeks.size()
                  << " chart bars and no error, got " << script.shown.size() << " and '" << script.last_error()
                  << "'\n";
        return false;
    }
    const auto text = [](double price) {
        return price == 0 ? std::string("nothing") : "the hour " + std::to_string(static_cast<int>(price));
    };
    bool ok = true;
    for (std::size_t week = 0; week < weeks.size(); ++week) {
        const double want = expected(scene, made, week), got = script.shown[week];
        if (got == want) continue;
        ok = false;
        std::cerr << "FAIL \"" << scene.asks << (scene.ahead ? "\" with" : "\" without") << " lookahead on chart bar "
                  << week + 1 << ", whose hours end with " << weeks[week].close << ": expected " << text(want)
                  << ", got " << text(got) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const bool months = check({"1M", false, on(2025, 1, 6), on(2025, 6, 27), {on(2025, 4, 28), on(2025, 5, 5)}});
    const bool weeks = check({"2W", true, on(2025, 10, 20), on(2026, 7, 3),
                              {on(2026, 5, 25), on(2026, 6, 1), on(2026, 6, 8)}});
    return months && weeks ? 0 : 1;
}

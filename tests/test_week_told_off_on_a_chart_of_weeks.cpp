#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file that cuts its days at midnight UTC has a short day for each Sunday, with the first hours of Monday's session.
// Behind a week in which the market rested that day is alone in its week, and a chart of weeks that the run joins from
// the file has a bar for it. "With lookahead off, a chart bar sees the last period that has ended by the chart bar's
// end" (docs/pages/mtf.md). The week with which this Sunday counts isn't over there. The exchange has no week for the
// chart bar, and "a chart bar between two of them, such as a stray Sunday's, still reads itself" (the same page). The
// next chart bar shows the next week, as each of the others shows its own one. It makes no difference whether the run
// was told nothing, the five days off by their dates, or the list of all trading days.
// The dates and the prices are made up: an hour opens at its number and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp in_2031(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
// From a Monday to a Friday. The clocks go forward on a Sunday. The week off begins with a Monday.
constexpr Stamp first_date = in_2031(2, 24), last_date = in_2031(6, 27), forward = in_2031(3, 9);
constexpr int week_off = 14;  // of April
constexpr Stamp off_from = in_2031(4, week_off), off_until = off_from + 5;

struct Market {
    const char *zone, *hours;
    int opens, closes;  // in hours of the date: the opening on the evening before it, and the close
    int behind_utc;     // in winter
};
constexpr Market markets[]{{"America/New_York", "1700-1700", -7, 17, 5},
                           {"America/New_York", "1700-1700:23456", -7, 17, 5},
                           {"America/Chicago", "1700-1600", -7, 16, 6}};

struct Data {
    std::vector<Bar> days, weeks;
    std::vector<std::pair<Stamp, Stamp>> list;
};
Data data_of(const Market& market) {
    Data out;
    Stamp day = -1, week = -1;
    int number = 0;
    const auto add = [&](std::vector<Bar>& bars, Stamp& before, Stamp its, Stamp stamp) {
        const double opens = number, closes = number + 0.5;
        if (its != before) bars.push_back({opens, closes, opens, closes, 0, stamp});
        before = its;
        bars.back().high = bars.back().close = closes;
        bars.back().volume += 1;
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((date - first_date) % 7 > 4 || (off_from <= date && date < off_until)) continue;
        for (int at = market.opens; at < market.closes; ++at) {
            const Stamp utc = date * 24 + at + market.behind_utc - ((at < 0 ? date - 1 : date) < forward ? 0 : 1);
            ++number;
            add(out.days, day, utc / 24, utc / 24 * 24 * hour);
            // The exchange stamps each of its weeks where it opens.
            add(out.weeks, week, (date - first_date) / 7, utc * hour);
            if (at == market.opens) out.list.emplace_back(utc * hour, 0);
            out.list.back().second = (utc + 1) * hour;
        }
    }
    return out;
}

struct Script final : source::PineStrategyHost {
    // The close of each chart bar, and what the request shows on it.
    std::vector<std::pair<double, double>> reads;

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    double week_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) week_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.emplace_back(bar.close, week_); }
};

enum Told { Nothing, DaysOff, AllDays };
constexpr const char* words[]{"told nothing", "told the days off", "told all trading days"};

bool check(const Market& market, Told told) {
    const auto data = data_of(market);
    const auto name = std::string(market.hours) + ", " + words[told];
    Script script(market);
    bool taken = script.set_native_security_feed("W", data.weeks.data(), static_cast<int>(data.weeks.size()));
    for (int day = week_off; told == DaysOff && day < week_off + 5; ++day)
        taken = taken && script.add_session_holiday(20310400 + day);
    if (told == AllDays) taken = taken && script.set_symbol_calendar(data.list);
    if (taken) script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", "1W");
    if (!taken || !script.last_error().empty() || script.reads.size() < data.weeks.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a chart bar for each week and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    double before = 0;  // the close of the chart bar before
    // Nothing tells whether the bar with which the data end goes on.
    for (std::size_t bar = 0; bar + 1 < script.reads.size(); ++bar) {
        const auto [close, got] = script.reads[bar];
        double want = close;  // it reads itself, unless a week has ended in it
        for (const Bar& week : data.weeks)
            if (before < week.close && week.close <= close) want = week.close;
        before = close;
        if (got == want) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] on the chart bar that closes at " << close << ": expected " << want
                  << ", got " << got << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Told told : {Nothing, DaysOff, AllDays}) ok &= check(market, told);
    return ok ? 0 : 1;
}

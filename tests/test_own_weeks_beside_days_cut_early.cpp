#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days at one time by UTC that lies an hour ahead of the market's close in winter. Its weeks begin
// there, too, and each has the stamp of its first day. That stamp lies hours behind the opening of a chart's week which
// the run joins from these days. In the chart's own timeframe each chart bar reads itself, with lookahead on or off,
// and bars of the exchange that are installed for this timeframe go first (docs/pages/mtf.md). So a request for "W" in
// the text of a script shows the week on file that has the chart bar's own dates, and close[1] is the one before it.
// On hours that never pause within a week the next week's stamp can lie inside the chart bar as well, and no chart bar
// shows that week.
// The dates and the prices are made up: an hour opens at its number and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// From a Monday to a Friday. The clocks go forward on a Sunday.
constexpr Stamp first_date = in_2029(1, 1), last_date = in_2029(7, 13), forward = in_2029(3, 11);

struct Market {
    const char *zone, *hours;
    int opens, closes;  // in hours of the date: the opening on the evening before it, and the close
    int behind_utc;     // in winter
};
constexpr Market markets[]{{"America/Chicago", "1700-1600", -7, 16, 6},
                           {"America/New_York", "1800-1700", -6, 17, 5},
                           {"America/New_York", "1700-1700", -7, 17, 5}};

struct Data {
    std::vector<Bar> days, weeks;
};
// A day goes from 21:00 UTC to 21:00 UTC and is named by the date that it holds most of.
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
        if ((date - first_date) % 7 > 4) continue;
        for (int at = market.opens; at < market.closes; ++at) {
            const Stamp utc = date * 24 + at + market.behind_utc - ((at < 0 ? date - 1 : date) < forward ? 0 : 1);
            const Stamp its = (utc - 21) / 24 + 1, stamp = ((its - 1) * 24 + 21) * hour;
            ++number;
            add(out.days, day, its, stamp);
            add(out.weeks, week, (its - first_date) / 7, stamp);
        }
    }
    return out;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<double, double>> chart;       // the opening and the close of each bar
    std::vector<std::pair<double, double>> reads[2];  // close and close[1] there: without lookahead and with it

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    std::pair<double, double> now_[2];
    std::vector<double> over_[2];  // the closes of the finished weeks

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int ahead : {0, 1}) register_security_eval(ahead, "W", input_tf_, ahead != 0, false);
    }
    void evaluate_security(int ahead, const Bar& bar, bool complete) override {
        auto& over = over_[ahead];
        if (complete || ahead) now_[ahead] = {bar.close, over.empty() ? 0 : over.back()};
        if (complete) over.push_back(bar.close);
    }
    void on_source_bar(const Bar& bar) override {
        chart.emplace_back(bar.open, bar.close);
        for (const int ahead : {0, 1}) reads[ahead].push_back(now_[ahead]);
    }
};

bool check(const Market& market) {
    const auto data = data_of(market);
    Script script(market);
    if (script.set_native_security_feed("W", data.weeks.data(), static_cast<int>(data.weeks.size())))
        script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", "1W");
    if (!script.last_error().empty() || script.chart.size() < 25) {
        std::cerr << "NOT COMPARED [" << market.hours << "]: expected chart bars and no error, got "
                  << script.chart.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    // The stamp of the day with which the data begin lies ahead of the opening, on a Sunday. By this date it ends a
    // week of the chart that the file doesn't have. So the second chart bar has the first week on file.
    const auto own = [&](std::size_t bar) { return bar ? data.weeks[bar - 1].close : script.chart.front().second; };
    bool ok = true;
    for (const int ahead : {0, 1}) {
        int wrong = 0;
        // Nothing tells whether the bars with which the data end go on.
        for (std::size_t bar = 1; bar + 1 < script.chart.size(); ++bar) {
            const std::pair<double, double> want{own(bar), own(bar - 1)};
            const auto& got = script.reads[ahead][bar];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << market.hours << (ahead ? ", with lookahead" : ", without lookahead")
                      << "] on the chart bar from " << script.chart[bar].first << " to " << script.chart[bar].second
                      << ": expected " << want.first << " behind " << want.second << ", got " << got.first
                      << " behind " << got.second;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.chart.size() - 2 << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) ok &= check(market);
    return ok ? 0 : 1;
}

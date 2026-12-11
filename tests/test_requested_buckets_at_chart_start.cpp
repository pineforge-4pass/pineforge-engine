#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/ta.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
using Millis = std::int64_t;
constexpr Millis hour = 3'600'000, day = 24 * hour;
// Sunday, January 31. Monday opens both the next week and the next month.
// January 31 is also an opening day when counting two days from January 1.
constexpr Millis start = 18'658 * day;
constexpr int days = 31;
const double absent = na<double>();
enum Site { Own, Week, Month, TwoDays, ChosenWeek, ChosenMonth, Sites };

struct Reading {
    Millis time;
    double close[Sites] = {absent, absent, absent, absent, absent, absent};
    double ema = absent;
};

class Requests final : public source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(Own, input_tf_, input_tf_, false, false);
        register_security_eval(Week, "W", input_tf_, false, false);
        register_security_eval(Month, "M", input_tf_, false, false);
        register_security_eval(TwoDays, "2D", input_tf_, false, false);
        register_security_eval(ChosenWeek, "W", input_tf_, false, false);
        register_security_eval(ChosenMonth, "M", input_tf_, false, false);
        mark_security_series_selected(ChosenWeek);
        mark_security_series_selected(ChosenMonth);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        current.close[id] = bar.close;
        if (id == TwoDays) current.ema = ema.compute(bar.close);
    }
    void on_source_bar(const Bar& bar) override {
        current.time = bar.timestamp;
        reads.push_back(current);
    }
    std::vector<Reading> reads;
private:
    Reading current{};
    ta::EMA ema{3};
};

Bar candle(int d, Millis offset) {
    const double close = 20 + 2 * d;
    return {close, close, close, close, 1, start + d * day + offset};
}

int failures = 0;

bool run(Requests& host, const char* tf, Millis width, int first_feed_day,
         bool omit_first_day) {
    std::vector<Bar> chart, feed;
    for (int d = first_feed_day; d < days; ++d) {
        if (d >= 0)
            for (Millis t = 0; t < day; t += width) chart.push_back(candle(d, t));
        if (d != 0 || !omit_first_day)
            for (Millis t = 0; t < day; t += hour / 4) feed.push_back(candle(d, t));
    }
    host.set_syminfo_string("tickerid", "FABLE:PEBBLE");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    if (!host.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), "15")) {
        std::fprintf(stderr, "NOT COMPARED %s: expected an accepted feed, got '%s'\n",
                     tf, host.last_error().c_str());
        ++failures;
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: reads %zu, expected %zu; error '%s', expected none\n",
                     tf, host.reads.size(), chart.size(), host.last_error().c_str());
        ++failures;
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.reads[i].time == chart[i].timestamp) continue;
        std::fprintf(stderr, "NOT COMPARED %s: bar %zu at %lld, expected %lld\n", tf, i,
                     static_cast<long long>(host.reads[i].time),
                     static_cast<long long>(chart[i].timestamp));
        ++failures;
        return false;
    }
    return true;
}

bool expect(const char* row, std::size_t i, double got, double want) {
    if (got == want || (is_na(got) && is_na(want))) return true;
    std::fprintf(stderr, "FAIL %s at chart bar %zu: got %.17g, expected %.17g\n",
                 row, i, got, want);
    ++failures;
    return false;
}

void first_close(const Requests& h, const char* row, Site site, std::size_t last, double want) {
    for (std::size_t i = 0; i < last; ++i)
        if (!expect(row, i, h.reads[i].close[site], absent)) return;
    expect(row, last, h.reads[last].close[site], want);
}

void calendar_rows(const Requests& h, int bars_per_day, Site week, Site month) {
    // February 1 through 7 close at 22 through 34. February ends at 76.
    first_close(h, "first whole week", week, 8 * bars_per_day - 1, 34);
    first_close(h, "first whole month", month, 29 * bars_per_day - 1, 76);
}

void two_day_rows(const Requests& h, int bars_per_day) {
    // The first four pairs close at 22, 26, 30, 34. Their EMA is absent
    // twice, then (22 + 26 + 30) / 3 = 26, then (26 + 34) / 2 = 30.
    first_close(h, "first two days", TwoDays, 2 * bars_per_day - 1, 22);
    for (int i = 0; i < 8 * bars_per_day; ++i) {
        const double want = i < 6 * bars_per_day - 1 ? absent
            : i < 8 * bars_per_day - 1 ? 26 : 30;
        if (!expect("two-day EMA", i, h.reads[i].ema, want)) return;
    }
}

}  // namespace

int main() {
    Requests daily;
    if (run(daily, "D", day, -6, false)) {
        expect("daily request on bar zero", 0, daily.reads[0].close[Own], 20);
        expect("two days on bar zero", 0, daily.reads[0].close[TwoDays], absent);
        calendar_rows(daily, 1, Week, Month);
    }
    // No finer print belongs to the last chart day of January. Earlier
    // prints must not supply a week or month to a choice made on the chart.
    Requests with_gap;
    if (run(with_gap, "D", day, -6, true))
        calendar_rows(with_gap, 1, ChosenWeek, ChosenMonth);

    Requests aligned;
    if (run(aligned, "D", day, 0, false)) two_day_rows(aligned, 1);

    Requests hourly;
    if (run(hourly, "60", hour, -6, false)) {
        expect("hourly request on bar zero", 0, hourly.reads[0].close[Own], 20);
        calendar_rows(hourly, 24, Week, Month);
        two_day_rows(hourly, 24);
    }
    return failures == 0 ? 0 : 1;
}

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <vector>

using namespace pineforge;

namespace {

using Millis = decltype(Bar{}.timestamp);
constexpr Millis hour = 3'600'000;
constexpr Millis day = 24 * hour;
constexpr Millis origin = 1'743'465'600'000;  // Tuesday, 2025-04-01 00:00 UTC
constexpr double prior_close = 16;
constexpr double chart_close = 32;
int failures = 0;

Bar flat_bar(Millis time, double price) {
    return Bar{price, price, price, price, 1.0, time};
}

struct Requested {
    ta::EMA average{255};
    Millis first_open = -1;
    double first_value = na<double>();
    double value = na<double>();
    double at_origin = na<double>();
};

class DailyRequests : public source::PineStrategyHost {
public:
    explicit DailyRequests(std::initializer_list<const char*> frames, bool enter = false)
        : frames_(frames), enter_(enter) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_metadata("security_range_start_na_warmup", origin);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < frames_.size(); ++i)
            register_security_eval(static_cast<int>(i), frames_[i], input_tf_, false, false);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& r = requests.at(id);
        r.value = r.average.compute(bar.close);
        if (r.first_open < 0) {
            r.first_open = bar.timestamp;
            r.first_value = r.value;
        }
    }

    void on_source_bar(const Bar& bar) override {
        if (first_chart_open < 0) first_chart_open = bar.timestamp;
        if (first_long < 0 && live_position_size() > 0) first_long = bar.timestamp;
        if (bar.timestamp != origin) return;
        ++origin_reads;
        bool signal = true;
        for (std::size_t i = 0; i < frames_.size(); ++i) {
            auto& r = requests[i];
            r.at_origin = r.value;
            signal = signal && r.value > prior_close && r.value < chart_close;
        }
        if (enter_ && signal)
            strategy_entry("Long", true, na<double>(), na<double>(), 1.0);
    }

    std::array<Requested, 3> requests;
    Millis first_chart_open = -1;
    Millis first_long = -1;
    int origin_reads = 0;

private:
    std::vector<const char*> frames_;
    bool enter_;
};

// The only closes of 16 are in the hour before the chart origin. At a
// constant 32 thereafter, EMA(255) retains 127/128 of its gap on each bar.
double expected_daily_read(int requested_bars) {
    return chart_close - (chart_close - prior_close) * std::pow(127.0 / 128, requested_bars);
}

void expect(const char* row, const char* reading, double actual, double expected,
            double tolerance = 0) {
    if (is_na(expected) ? is_na(actual) : std::abs(actual - expected) <= tolerance) return;
    std::printf("FAIL %s: %s = %.17g, expected %.17g\n", row, reading, actual, expected);
    ++failures;
}

enum class Feed { auxiliary, assembled };

bool run_daily(DailyRequests& strategy, const char* row, int days, Feed feed) {
    std::vector<Bar> finer;
    for (Millis t = origin - hour; t < origin + days * day; t += hour / 4)
        finer.push_back(flat_bar(t, t < origin ? prior_close : chart_close));
    if (feed == Feed::auxiliary) {
        std::vector<Bar> chart;
        for (int i = 0; i < days; ++i) chart.push_back(flat_bar(origin + i * day, chart_close));
        if (!strategy.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "15")) {
            std::printf("NOT COMPARED %s: expected an accepted 15-minute feed, got: %s\n",
                        row, strategy.last_error().c_str());
            ++failures;
            return false;
        }
        strategy.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    } else {
        strategy.run(finer.data(), static_cast<int>(finer.size()), "15", "1D");
    }
    if (!strategy.last_error().empty()) {
        std::printf("NOT COMPARED %s: expected a completed daily run, got: %s\n",
                    row, strategy.last_error().c_str());
    } else if (feed == Feed::auxiliary && strategy.first_chart_open != origin) {
        std::printf("NOT COMPARED %s: first chart open %.0f, expected %.0f\n", row,
                    double(strategy.first_chart_open), double(origin));
    } else if (strategy.origin_reads != 1) {
        std::printf("NOT COMPARED %s: daily reads at the origin %d, expected 1\n",
                    row, strategy.origin_reads);
    } else {
        return true;
    }
    ++failures;
    return false;
}

static void test_finer_request(const char* tf, int bars_per_day) {
    DailyRequests strategy{tf};
    if (!run_daily(strategy, tf, 3, Feed::auxiliary)) return;
    const auto& r = strategy.requests[0];
    expect(tf, "first requested open", r.first_open, origin - hour);
    expect(tf, "first requested EMA", r.first_value, prior_close);
    expect(tf, "EMA on first daily close", r.at_origin, expected_daily_read(bars_per_day), 1e-12);
}

static void test_second_bar_entry(Feed feed, const char* row) {
    DailyRequests strategy({"15", "30", "60"}, true);
    if (!run_daily(strategy, row, 3, feed)) return;
    expect(row, "15-minute EMA on first daily close", strategy.requests[0].at_origin,
           expected_daily_read(96), 1e-12);
    expect(row, "30-minute EMA on first daily close", strategy.requests[1].at_origin,
           expected_daily_read(48), 1e-12);
    expect(row, "60-minute EMA on first daily close", strategy.requests[2].at_origin,
           expected_daily_read(24), 1e-12);
    expect(row, "first daily bar holding the entry", strategy.first_long, origin + day);
}

static void test_daily_and_weekly_cut() {
    DailyRequests strategy{"D", "W"};
    if (!run_daily(strategy, "calendar", 16, Feed::auxiliary)) return;
    expect("D", "first requested open", strategy.requests[0].first_open, origin);
    expect("D", "first requested EMA", strategy.requests[0].first_value, na<double>());
    expect("W", "first requested open after the Tuesday start",
           strategy.requests[1].first_open, origin + 6 * day);
}

}  // namespace

int main() {
    test_finer_request("60", 24);
    test_finer_request("15", 96);
    test_second_bar_entry(Feed::auxiliary, "daily with auxiliary bars");
    test_second_bar_entry(Feed::assembled, "daily from 15-minute bars");
    test_daily_and_weekly_cut();
    return failures == 0 ? 0 : 1;
}

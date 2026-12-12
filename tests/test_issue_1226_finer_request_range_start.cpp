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
constexpr Millis evening = origin + 18 * hour;
constexpr double prior_close = 16;
constexpr double chart_close = 32;
int failures = 0;

Bar flat_bar(Millis time, double price) {
    return Bar{price, price, price, price, 1.0, time};
}

struct Requested {
    explicit Requested(int length) : average(length) {}
    ta::EMA average;
    Millis first_open = -1;
    Millis first_numeric_open = -1;
    double first_value = na<double>();
    double value = na<double>();
    double at_origin = na<double>();
};

class DailyRequests : public source::PineStrategyHost {
public:
    explicit DailyRequests(std::initializer_list<const char*> frames, bool enter = false,
                           Millis open = origin, int length = 255)
        : requests{Requested(length), Requested(length), Requested(length)},
          chart_open(open), frames_(frames), enter_(enter) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(open == evening ? "1800-1800" : "24x7");
        set_syminfo_metadata("security_range_start_na_warmup", open);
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
        if (r.first_numeric_open < 0 && !is_na(r.value))
            r.first_numeric_open = bar.timestamp;
        if (r.first_open < 0) {
            r.first_open = bar.timestamp;
            r.first_value = r.value;
        }
    }

    void on_source_bar(const Bar& bar) override {
        if (first_chart_open < 0) first_chart_open = bar.timestamp;
        if (first_long < 0 && live_position_size() > 0) first_long = bar.timestamp;
        if (bar.timestamp != chart_open) return;
        ++origin_reads;
        bool signal = true;
        for (std::size_t i = 0; i < frames_.size(); ++i) {
            auto& r = requests[i];
            if (r.first_open >= 0) ++requests_seen_at_origin;
            r.at_origin = r.value;
            signal = signal && r.value > prior_close && r.value < chart_close;
        }
        if (enter_ && signal)
            strategy_entry("Long", true, na<double>(), na<double>(), 1.0);
    }

    std::array<Requested, 3> requests;
    const Millis chart_open;
    Millis first_chart_open = -1;
    Millis first_long = -1;
    int origin_reads = 0;
    int requests_seen_at_origin = 0;

private:
    std::vector<const char*> frames_;
    bool enter_;
};

void expect(const char* row, const char* reading, double actual, double expected,
            double tolerance = 0) {
    if (is_na(expected) ? is_na(actual) : std::abs(actual - expected) <= tolerance) return;
    std::printf("FAIL %s: %s = %.17g, expected %.17g\n", row, reading, actual, expected);
    ++failures;
}

enum class Feed { auxiliary, primary };

bool run_daily(DailyRequests& strategy, const char* row, int days, Feed feed,
               Millis finer_start = origin - hour) {
    std::vector<Bar> finer;
    const Millis open = strategy.chart_open;
    for (Millis t = finer_start; t < open + days * day; t += hour / 4)
        finer.push_back(flat_bar(t, t < open ? prior_close : chart_close));
    if (feed == Feed::auxiliary) {
        std::vector<Bar> chart;
        for (int i = 0; i < days; ++i) chart.push_back(flat_bar(open + i * day, chart_close));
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
    } else if (feed == Feed::auxiliary && strategy.first_chart_open != open) {
        std::printf("NOT COMPARED %s: first chart open %.0f, expected %.0f\n", row,
                    double(strategy.first_chart_open), double(open));
    } else if (strategy.origin_reads != 1) {
        std::printf("NOT COMPARED %s: daily reads at the origin %d, expected 1\n",
                    row, strategy.origin_reads);
    } else {
        return true;
    }
    ++failures;
    return false;
}

static void test_finer_request(const char* tf) {
    DailyRequests strategy{tf};
    if (!run_daily(strategy, tf, 3, Feed::auxiliary)) return;
    const auto& r = strategy.requests[0];
    // expectation corrected: preceding hour -> midnight, finite EMA -> na,
    // because the UTC date starts at the chart open and fewer than 255 bars fit.
    expect(tf, "first requested open", r.first_open, origin);
    expect(tf, "first requested EMA", r.first_value, na<double>());
    expect(tf, "EMA on first daily close", r.at_origin, na<double>());
}

static void test_second_bar_entry(Feed feed, const char* row) {
    DailyRequests strategy({"15", "30", "60"}, true);
    if (!run_daily(strategy, row, 3, feed)) return;
    if (strategy.requests_seen_at_origin != 3) {
        std::printf("NOT COMPARED %s: requests with completed bars at the first close %d, expected 3\n",
                    row, strategy.requests_seen_at_origin);
        ++failures;
        return;
    }
    // expectation corrected: finite EMAs -> na, second-bar entry -> none,
    // because the warm-up counts requested bars and neither feed has 255 yet.
    expect(row, "15-minute EMA on first daily close", strategy.requests[0].at_origin, na<double>());
    expect(row, "30-minute EMA on first daily close", strategy.requests[1].at_origin, na<double>());
    expect(row, "60-minute EMA on first daily close", strategy.requests[2].at_origin, na<double>());
    expect(row, "first daily bar holding the entry", strategy.first_long, -1);
}

static void test_hourly_date_start(const char* row, Millis open, Millis finer_start,
                                   Millis first_hour, double at_close, Millis first_long) {
    DailyRequests strategy({"60"}, true, open, 26);
    if (!run_daily(strategy, row, 3, Feed::auxiliary, finer_start)) return;
    const auto& r = strategy.requests[0];
    expect(row, "first requested hour", r.first_open, first_hour);
    expect(row, "EMA on first requested hour", r.first_value, na<double>());
    expect(row, "first hour with an EMA", r.first_numeric_open, first_hour + 25 * hour);
    expect(row, "EMA on first daily close", r.at_origin, at_close, 1e-12);
    expect(row, "first daily bar holding the entry", strategy.first_long, first_long);
}

static void test_daily_and_weekly_cut() {
    DailyRequests strategy{"D", "W"};
    if (!run_daily(strategy, "calendar", 16, Feed::auxiliary)) return;
    expect("D", "first requested open", strategy.requests[0].first_open, origin);
    expect("D", "first requested EMA", strategy.requests[0].first_value, na<double>());
    expect("W", "first requested open after the Tuesday start",
           strategy.requests[1].first_open, origin + 6 * day);
}

class EveningIntrabars : public DailyRequests {
public:
    EveningIntrabars() : DailyRequests({}, false, evening) {}

    void configure_security_evaluators() override {
        DailyRequests::configure_security_evaluators();
        register_security_lower_tf_eval(0, "15", input_tf_);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (security_lower_tf_sub_bar_index(id) == 0) opens_.clear();
        opens_.push_back(bar.timestamp);
    }

    void on_source_bar(const Bar& bar) override {
        DailyRequests::on_source_bar(bar);
        if (bar.timestamp == chart_open) first_array = opens_;
    }

    std::vector<Millis> first_array;

private:
    std::vector<Millis> opens_;
};

static void test_evening_intrabar_array() {
    const char* row = "evening intrabar array";
    EveningIntrabars strategy;
    if (!run_daily(strategy, row, 2, Feed::auxiliary, origin)) return;

    constexpr Millis step = hour / 4;
    constexpr std::size_t count = day / step;
    const auto& opens = strategy.first_array;
    if (opens.size() != count) {
        std::printf("FAIL %s: first daily array has %zu opens, expected %zu; timestamps NOT COMPARED\n",
                    row, opens.size(), count);
        ++failures;
        return;
    }
    for (std::size_t i = 0; i < count; ++i)
        expect(row, "intrabar open", opens[i], evening + static_cast<Millis>(i) * step);
}

}  // namespace

int main() {
    // Eighteen hourly closes of 16 precede the evening open. Eight closes of
    // 32 finish the seed; the remaining sixteen move it toward 32.
    const double seed = (18 * prior_close + 8 * chart_close) / 26;
    const double at_close = chart_close - (chart_close - seed) * std::pow(25.0 / 27, 16);
    // The EMA rows count requested closes as the requested ta.ema warm-up does: na
    // until the length-th requested close, then their mean (see
    // test_finer_request_ema_series_origin).
    // No TradingView side: values no one measured. The chart is daily, and the request
    // chart-start rules, that warm-up among them, were measured on 15-minute and
    // 5-minute charts only (chart_takes_pre_chart_rules). No dated capture covers these
    // EMA and entry rows, or the first requested hour of a 60-minute request on a
    // daily chart.
    test_hourly_date_start("evening session", evening, origin - hour, origin,
                           at_close, evening + day);
    test_hourly_date_start("midnight session", origin, origin - hour, origin,
                           na<double>(), -1);
    test_hourly_date_start("no earlier hours", evening, evening, evening,
                           na<double>(), -1);
    // No TradingView side: values no one measured. These rows run on a daily chart too
    // (the finer requests, the second-bar entry, the daily and weekly cut and the
    // evening intrabar array), and no dated capture covers them.
    test_finer_request("60");
    test_finer_request("15");
    test_second_bar_entry(Feed::auxiliary, "daily with auxiliary bars");
    test_second_bar_entry(Feed::primary, "daily from 15-minute bars");
    test_daily_and_weekly_cut();
    test_evening_intrabar_array();
    return failures == 0 ? 0 : 1;
}

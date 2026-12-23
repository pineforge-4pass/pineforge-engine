// Synthetic request.security series-timeframe cases. The host follows the
// registration and selection shape emitted for a closed set of string
// timeframes, while the fixed host provides the same requests written with
// literal timeframes.
// On TradingView a timeframe chosen per bar from "1D" and "240" reads the same request bar_index and ta.cum values as the fixed "1D" and "240" requests: measured on TradingView with owned scripts (2026-12-05).
// series_timeframe_reached_finer_value_reads_na: "1" is finer than the 15-minute bars, the only ones of the run, so the bar that chooses it reads na. Recorded on TradingView where it has no finer bars: request.security reads na, and the script runs on.
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace pineforge;

constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kQuarterHour = 15 * 60 * 1000;
constexpr int kBars = 3 * 24 * 4;

int failures = 0;

void check(bool condition, const char* row, const char* what) {
    if (condition) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s: %s\n", row, what);
}

bool same_value(double left, double right) {
    if (std::isnan(left) || std::isnan(right))
        return std::isnan(left) && std::isnan(right);
    return left == right;
}

std::vector<Bar> bars() {
    std::vector<Bar> result;
    result.reserve(kBars);
    for (int i = 0; i < kBars; ++i) {
        const double close = 100.0 + static_cast<double>(i);
        result.push_back({close, close + 1.0, close - 1.0, close, 1.0,
                          kStart + static_cast<std::int64_t>(i) * kQuarterHour});
    }
    return result;
}

struct Reading {
    double a = na<double>();
    double b = na<double>();
};

enum class Plan {
    one_ternary,
    fixed_pair,
    finer_reached,
};

class SeriesTimeframeHost final : public source::PineStrategyHost {
public:
    explicit SeriesTimeframeHost(Plan plan) : plan_(plan) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        states_.clear();
        current_.clear();
        timeframes_.clear();
        selected_.clear();
        fixed_one_day_.clear();
        fixed_four_hour_.clear();
        chart_bar_ = 0;

        if (plan_ == Plan::one_ternary) {
            timeframes_ = {"1D", "240"};
            register_series_sites(true);
            return;
        }
        if (plan_ == Plan::finer_reached) {
            timeframes_ = {"1D", "1"};
            states_.resize(timeframes_.size());
            current_.assign(timeframes_.size(), na<double>());
            for (std::size_t i = 0; i < timeframes_.size(); ++i) {
                register_security_eval(static_cast<int>(i), timeframes_[i],
                                       input_tf_, false, false);
                mark_security_series_selected(static_cast<int>(i));
            }
            return;
        }

        timeframes_ = {"1D", "240"};
        states_.resize(4);
        current_.assign(4, na<double>());
        register_fixed_site(0, "1D");
        register_fixed_site(1, "240");
        register_fixed_site(2, "1D");
        register_fixed_site(3, "240");
    }

    void evaluate_security(int sec_id, const Bar&, bool) override {
        const auto index = static_cast<std::size_t>(sec_id);
        if (index >= states_.size()) return;
        auto& state = states_[index];
        if (security_series_slot_is_new(sec_id)) ++state.bar_index;
        if (state.is_cumulative) {
            current_[index] = state.cumulative.compute(1.0);
        } else {
            current_[index] = static_cast<double>(state.bar_index);
        }
    }

    void on_source_bar(const Bar&) override {
        if (plan_ == Plan::fixed_pair) {
            fixed_one_day_.push_back({current_[0], current_[2]});
            fixed_four_hour_.push_back({current_[1], current_[3]});
        } else if (plan_ == Plan::finer_reached) {
            selected_.push_back({current_[selected_timeframe() == "1" ? 1 : 0],
                                 na<double>()});
        } else {
            const std::string timeframe = selected_timeframe();
            const auto index = timeframe_index(timeframe);
            const auto count = timeframes_.size();
            selected_.push_back({current_[index],
                                 current_[count + index]});
        }
        ++chart_bar_;
    }

    const std::vector<Reading>& selected() const { return selected_; }
    const std::vector<Reading>& fixed_one_day() const { return fixed_one_day_; }
    const std::vector<Reading>& fixed_four_hour() const { return fixed_four_hour_; }
    int callbacks() const { return chart_bar_; }

private:
    struct SiteState {
        int bar_index = -1;
        bool is_cumulative = false;
        ta::Cum cumulative;
    };

    void register_series_sites(bool selected_timeframe) {
        const auto count = timeframes_.size();
        states_.resize(count * 2);
        current_.assign(count * 2, na<double>());
        for (std::size_t i = 0; i < count; ++i) {
            register_security_eval(static_cast<int>(i), timeframes_[i],
                                   input_tf_, false, false);
            if (selected_timeframe) {
                mark_security_series_selected(static_cast<int>(i));
            }
        }
        for (std::size_t i = 0; i < count; ++i) {
            register_security_eval(static_cast<int>(count + i), timeframes_[i],
                                   input_tf_, false, false);
            states_[count + i].is_cumulative = true;
            if (selected_timeframe)
                mark_security_series_selected(static_cast<int>(count + i));
        }
    }

    void register_fixed_site(int sec_id, const char* timeframe) {
        register_security_eval(sec_id, timeframe, input_tf_, false, false);
        if (sec_id >= 2) states_[static_cast<std::size_t>(sec_id)].is_cumulative = true;
    }

    std::string selected_timeframe() const {
        if (plan_ == Plan::finer_reached)
            return chart_bar_ == 1 ? "1" : "1D";
        return chart_bar_ % 2 == 0 ? "1D" : "240";
    }

    std::size_t timeframe_index(const std::string& timeframe) const {
        for (std::size_t i = 0; i < timeframes_.size(); ++i) {
            if (timeframes_[i] == timeframe) return i;
        }
        return timeframes_.size();
    }

    Plan plan_;
    std::vector<std::string> timeframes_;
    std::vector<SiteState> states_;
    std::vector<double> current_;
    std::vector<Reading> selected_;
    std::vector<Reading> fixed_one_day_;
    std::vector<Reading> fixed_four_hour_;
    int chart_bar_ = 0;
};

void run(SeriesTimeframeHost& host, const std::vector<Bar>& input) {
    host.run(input.data(), static_cast<int>(input.size()), "15", "15",
             false, 4, MagnifierDistribution::ENDPOINTS);
}

void compare_selected(const char* row, const SeriesTimeframeHost& selected,
                      const SeriesTimeframeHost& fixed) {
    const auto& actual = selected.selected();
    if (actual.size() != fixed.fixed_one_day().size()) {
        std::fprintf(stderr, "NOT COMPARED %s: selected bars %zu, fixed bars %zu\n",
                     row, actual.size(), fixed.fixed_one_day().size());
        ++failures;
        return;
    }
    for (std::size_t i = 0; i < actual.size(); ++i) {
        const auto& expected = i % 2 == 0
            ? fixed.fixed_one_day()[i] : fixed.fixed_four_hour()[i];
        check(same_value(actual[i].a, expected.a), row,
              "a differs from the fixed timeframe request");
        check(same_value(actual[i].b, expected.b), row,
              "b differs from the fixed timeframe request");
    }
}

void test_one_ternary_series_timeframe_matches_fixed_requests() {
    constexpr const char* row = "one_ternary_series_timeframe_matches_fixed_requests";
    const auto input = bars();
    SeriesTimeframeHost selected(Plan::one_ternary);
    SeriesTimeframeHost fixed(Plan::fixed_pair);
    run(selected, input);
    run(fixed, input);
    check(selected.last_error().empty(), row, "the selected run succeeds");
    check(fixed.last_error().empty(), row, "the fixed run succeeds");
    if (selected.last_error().empty() && fixed.last_error().empty())
        compare_selected(row, selected, fixed);
}

// expectation corrected: request_timeframe_unsupported -> na on that bar, because
// the run has no finer bars and goes on without them (see the note above).
void test_series_timeframe_reached_finer_value_reads_na() {
    constexpr const char* row = "series_timeframe_reached_finer_value_reads_na";
    const auto input = bars();
    SeriesTimeframeHost host(Plan::finer_reached);
    run(host, input);
    check(host.last_error().empty(), row, "the run goes on");
    check(host.callbacks() == kBars, row, "every chart bar runs the script");
    if (host.callbacks() != kBars) return;
    check(std::isnan(host.selected()[1].a), row, "the bar that chooses \"1\" reads na");
    check(!std::isnan(host.selected().back().a), row, "the last bar reads the day");
}

}  // namespace

int main() {
    test_one_ternary_series_timeframe_matches_fixed_requests();
    test_series_timeframe_reached_finer_value_reads_na();
    return failures == 0 ? 0 : 1;
}

// Not measured on TradingView: invented bars; the expected values follow the rule stated in #1359.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using pineforge::Bar;
using pineforge::source::PineStrategyConfig;
using pineforge::source::PineStrategyHost;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t first = 21'040LL * 24 * 60 * minute;
constexpr std::int64_t step = 15 * minute;
constexpr std::int64_t window = first + 2 * step + 8 * minute;
constexpr std::int64_t eligible = first + 3 * step;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Values {
    double five = missing;
    double fifteen = missing;
};

class WindowScript final : public PineStrategyHost {
public:
    explicit WindowScript(bool fills, bool requests) : requests_(requests) {
        attach_pine_execution_adapter();
        PineStrategyConfig config{};
        config.calc_on_order_fills = fills;
        configure_pine_strategy(config);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!requests_) return;
        register_security_eval(0, "5", input_tf_, false, false);
        register_security_eval(1, "15", input_tf_, false, false);
    }

    void evaluate_security(int site, const Bar& bar, bool) override {
        if (site == 0) live_.five = bar.open;
        if (site == 1) live_.fifteen = bar.open;
    }

    void clear_security(int site) override {
        if (site == 0) live_.five = missing;
        if (site == 1) live_.fifteen = missing;
    }

    void snapshot_script_state() override { saved_ = live_; }
    void restore_script_state() override { live_ = saved_; }
    void commit_script_state() override { saved_ = live_; }

    void on_source_bar(const Bar& bar) override {
        const double position = signed_position_size();
        if (bar.timestamp == first) strategy_entry("seed", true);
        if (bar.timestamp == first + 2 * step && position > 0) strategy_close("seed");
        if (bar.timestamp >= window && bar.timestamp < window + step && position == 0) {
            if (decision < 0) {
                decision = bar.timestamp;
                on_fill = adapter_.fixture_coof_recalc_active();
                observed = live_;
            }
            // Only the current opens clear both thresholds; the preceding buckets do not.
            if (!requests_ || (live_.five >= 150 && live_.fifteen >= 140))
                strategy_entry("window", true);
        }
        if (bar.timestamp == first + 5 * step && position > 0) strategy_close("window");
    }

    std::int64_t decision = -1;
    bool on_fill = false;
    Values observed;

private:
    bool requests_;
    Values live_, saved_;
};

// Every minute opens one point above the previous minute and closes one point higher.
Bar candle(int start, int length) {
    const double open = 100.0 + start;
    return {open, open + length + 1, open - 1, open + length,
            static_cast<double>(length), first + start * minute};
}

bool row(bool fills, bool requests) {
    std::array<Bar, 7> chart{};
    std::vector<Bar> feed;
    for (int i = 0; i < static_cast<int>(chart.size()); ++i) {
        chart[i] = candle(15 * i, 15);
        for (int j = 0; j < 15; ++j) feed.push_back(candle(15 * i + j, 1));
    }
    WindowScript script(fills, requests);
    std::cout << "fills=" << fills << " requests=" << requests << '\n';
    const bool attached = script.set_aux_security_feed(
        feed.data(), static_cast<int>(feed.size()), "1");
    std::cout << "feed attached: actual=" << attached << " expected=1\n";
    if (!attached) {
        std::cout << "NOT COMPARED: feed attached=" << attached << " expected=1: "
                  << script.last_error() << '\n';
        return false;
    }
    script.set_trade_start_time(first);
    script.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false);
    const auto error = script.last_error();
    std::cout << "run error: actual=[" << error << "] expected=[]\n";
    if (!error.empty()) {
        std::cout << "NOT COMPARED: run error=[" << error << "] expected=[]\n";
        return false;
    }

    bool ok = true;
    auto check = [&](const char* field, auto actual, auto expected) {
        std::cout << field << ": actual=" << actual << " expected=" << expected << '\n';
        if (actual != expected) {
            std::cout << "FAIL: " << field << '\n';
            ok = false;
        }
    };
    int seed_rows = 0, window_rows = 0;
    std::int64_t seed_close = -1, window_open = -1;
    for (int i = 0; i < script.trade_count(); ++i) {
        const auto& trade = script.get_trade(i);
        if (trade.entry_id == "seed") { ++seed_rows; seed_close = trade.exit_time; }
        if (trade.entry_id == "window") { ++window_rows; window_open = trade.entry_time; }
    }
    check("carried closes", seed_rows, 1);
    if (!ok) {
        std::cout << "NOT COMPARED: carried closes=" << seed_rows << " expected=1\n";
        return false;
    }
    check("carried close time", seed_close, eligible);
    if (!ok) {
        std::cout << "NOT COMPARED: carried close time=" << seed_close
                  << " expected=" << eligible << '\n';
        return false;
    }
    check("first eligible decision", script.decision, eligible);
    if (script.decision != eligible) {
        std::cout << "NOT COMPARED: callback and request read time=" << script.decision
                  << " expected=" << eligible << '\n';
    } else {
        check("decision in fill callback", script.on_fill, fills);
        if (requests) {
            // Minutes 45..59: the last five-minute bucket opens at 55, the whole bar at 45.
            check("five-minute open", script.observed.five, 155.0);
            check("fifteen-minute open", script.observed.fifteen, 145.0);
        }
    }
    check("window entries", window_rows, 1);
    if (window_rows != 1) {
        std::cout << "NOT COMPARED: entry time needs one trade; entries=" << window_rows
                  << " expected=1\n";
        return false;
    }
    check("entry time", window_open, fills ? eligible : eligible + step);
    return ok;
}
}  // namespace

int main() {
    for (bool fills : {false, true})
        for (bool requests : {false, true})
            if (!row(fills, requests)) return 1;
    return 0;
}

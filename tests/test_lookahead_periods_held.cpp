// A request with lookahead holds the periods around the present bar: the
// present one, the next one and the entry of a forming last bar. The number it
// holds must not grow with the number of periods in the run, and every bar must
// still read its own period, also when a finer feed cuts the chart's bars. After
// the last bar that the script runs on none is held, and inputs can still come.

#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t kStartMs = 1'704'067'200'000LL;  // 2024-01-01T00:00:00Z
constexpr std::int64_t kMinuteMs = 60'000LL;
constexpr std::int64_t kHourMs = 3'600'000LL;
constexpr std::size_t kChildren = 4;  // four 60m bars make one 240m period
constexpr std::size_t kMostHeld = 3;

int failures = 0;

class LookaheadHost final : public source::PineStrategyHost {
public:
    std::size_t most_held = 0;
    std::size_t behind = 0;  // evaluations since the last bar of the script
    std::vector<double> reads;

    LookaheadHost() {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("240"), input_tf_, /*lookahead_on=*/true,
                               /*gaps_on=*/false, false);
    }

    void evaluate_security(int, const Bar& bar, bool) override {
        count();
        ++behind;
        visible_ = bar.close;
    }

    void on_source_bar(const Bar&) override {
        count();
        behind = 0;
        reads.push_back(visible_);
    }

private:
    void count() {
        most_held = std::max(most_held, pine_security_states_[0].historical_projections.size());
    }

    double visible_ = na<double>();
};

// Every bar reads the last close of its period. A confirmed bar cannot see the
// forming one, so in the last period it reads the last confirmed close.
double expected_read(const std::vector<Bar>& bars, std::size_t i, bool forming,
                     std::size_t children = kChildren) {
    const std::size_t last = i / children * children + children - 1;
    return forming && last + 1 == bars.size() && i != last ? bars[last - 1].close
                                                           : bars[last].close;
}

void run(std::size_t periods, bool forming) {
    std::vector<Bar> bars;
    bars.reserve(periods * kChildren);
    for (std::size_t i = 0; i < periods * kChildren; ++i) {
        const double close = 100.0 + static_cast<double>(i);
        bars.push_back(Bar{close - 0.5, close + 1.0, close - 1.0, close, 10.0,
                           kStartMs + static_cast<std::int64_t>(i) * kHourMs});
    }
    LookaheadHost host;
    const int count = static_cast<int>(bars.size());
    if (forming && !host.set_realtime_tail(true, count)) {
        std::printf("FAIL %zu periods: the forming last bar was refused\n", periods);
        ++failures;
        return;
    }
    host.run(bars.data(), count, "60", "60");
    if (!host.last_error().empty() || host.reads.size() != bars.size()) {
        std::printf("FAIL %zu periods: %zu of %zu bars were read; %s\n", periods,
                    host.reads.size(), bars.size(), host.last_error().c_str());
        ++failures;
        return;
    }
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < bars.size(); ++i)
        wrong += host.reads[i] != expected_read(bars, i, forming);
    if (wrong != 0) {
        std::printf("FAIL %zu periods: %zu bars read another period\n", periods, wrong);
        ++failures;
    }
    const bool bounded = host.most_held > 0 && host.most_held <= kMostHeld;
    if (!bounded) ++failures;
    std::printf("%s %zu periods, forming last bar %s: at most %zu held, limit %zu\n",
                bounded ? "ok  " : "FAIL", periods, forming ? "yes" : "no", host.most_held,
                kMostHeld);
}

// The same request beside a one-minute feed of the chart's own symbol. The run
// hands over each minute as it lies in that feed. Looking for the start of the
// next period must leave that minute where it is, or the request takes a later
// one for the present and runs ahead.
void run_beside_finer_feed(bool lent) {
    constexpr std::size_t kPeriods = 100;
    constexpr std::size_t kQuarters = 16;  // sixteen 15m bars make one 240m period
    constexpr std::size_t kMinutes = 15;
    std::vector<Bar> bars, minutes;
    for (std::size_t i = 0; i < kPeriods * kQuarters; ++i) {
        const double close = 100.0 + static_cast<double>(i);
        Bar bar{close - 0.5, close + 1.0, close - 1.0, close, 15.0,
                kStartMs + static_cast<std::int64_t>(i * kMinutes) * kMinuteMs};
        bars.push_back(bar);
        bar.volume = 1.0;
        for (std::size_t minute = 0; minute < kMinutes; ++minute) {
            minutes.push_back(bar);
            bar.timestamp += kMinuteMs;
        }
    }
    const char* where = lent ? "lent" : "copied";
    LookaheadHost host;
    const int rows = static_cast<int>(minutes.size());
    const bool installed = lent ? host.set_aux_security_feed_borrowed(minutes.data(), rows, "1")
                                : host.set_aux_security_feed(minutes.data(), rows, "1");
    if (!installed) {
        std::printf("FAIL finer feed %s: refused; %s\n", where, host.last_error().c_str());
        ++failures;
        return;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty() || host.reads.size() != bars.size()) {
        std::printf("FAIL finer feed %s: %zu of %zu bars were read; %s\n", where,
                    host.reads.size(), bars.size(), host.last_error().c_str());
        ++failures;
        return;
    }
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < bars.size(); ++i)
        wrong += host.reads[i] != expected_read(bars, i, false, kQuarters);
    const bool right = wrong == 0 && host.most_held > 0 && host.most_held <= kMostHeld;
    if (!right) ++failures;
    std::printf("%s finer feed %s: %zu of %zu bars read another period, at most %zu held, "
                "limit %zu\n", right ? "ok  " : "FAIL", where, wrong, bars.size(), host.most_held,
                kMostHeld);
}

// The chart's last bar has two of its four inputs, so the script doesn't run on
// it, and the run has let go of the periods. Nobody reads the request there, so
// neither of the two reaches it.
void run_behind_last_bar() {
    // expectation corrected: 2 evaluations -> 0, because no input behind the script's
    // last bar goes to a request any more.
    constexpr std::size_t kWhole = 99, kInputs = 4, kLeft = 2, kEvaluations = 0;
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < kWhole * kInputs + kLeft; ++i) {
        const double close = 100.0 + static_cast<double>(i);
        bars.push_back(Bar{close - 0.5, close + 1.0, close - 1.0, close, 10.0,
                           kStartMs + static_cast<std::int64_t>(i * 15) * kMinuteMs});
    }
    LookaheadHost host;
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "60");
    const bool right = host.last_error().empty() && host.reads.size() == kWhole && host.behind == kEvaluations;
    if (!right) ++failures;
    std::printf("%s unfinished last bar: %zu bars of the script, expected %zu, then %zu evaluations, "
                "expected %zu; %s\n", right ? "ok  " : "FAIL", host.reads.size(), kWhole, host.behind,
                kEvaluations, host.last_error().c_str());
}

}  // namespace

int main() {
    run_behind_last_bar();
    for (const bool forming : {false, true}) {
        run(100, forming);
        run(5000, forming);
    }
    for (const bool lent : {false, true}) run_beside_finer_feed(lent);
    return failures == 0 ? 0 : 1;
}

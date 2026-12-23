#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

struct Chart final : source::PineStrategyHost {
    std::vector<bool> days, minutes;
    std::vector<int> publications;
    int completed = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1440", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override {
        if (complete) ++completed;
    }
    void on_source_bar(const Bar& bar) override {
        days.push_back(tf_change(prev_bar_timestamp_, bar.timestamp, "D",
                                 syminfo_.timezone, syminfo_.session));
        minutes.push_back(tf_change(prev_bar_timestamp_, bar.timestamp, "1",
                                    syminfo_.timezone, syminfo_.session));
        publications.push_back(completed);
    }
};
}

int main() {
    Chart host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_type("stock");
    const Bar bars[]{{10, 10, 10, 10, 1, -120000}, {11, 11, 11, 11, 1, 0},
                     {12, 12, 12, 12, 1, 60000}};
    host.run(bars, 3, "1", "1");
    if (!host.last_error().empty() || host.days.size() != 3) {
        std::fprintf(stderr, "NOT COMPARED chart: expected 3 bars, got %zu: %s\n",
                     host.days.size(), host.last_error().c_str());
        return 1;
    }
    // expectation corrected: one finished day on the first bar -> none there and one from
    // the second bar on, because "1440" goes the way of "1D": the day before instant 0,
    // whose last minute is missing, comes with the bar that opens at instant 0.
    if (host.days != std::vector<bool>{false, true, false}
        || host.minutes != std::vector<bool>{false, true, true}
        || host.publications != std::vector<int>{0, 1, 1}) {
        std::fprintf(stderr, "FAIL chart boundaries or publication at zero\n");
        return 1;
    }
    return 0;
}

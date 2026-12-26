#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A run that joins its chart from bars of two days, each stamped where it ends, says once that a requested week can
// come a bar early there, and what to do. The same bars stamped at their openings are right, and the run says nothing.
//
// The market is a coin's, round the clock. The dates and the prices are made up: each day closes at its own number.

namespace {
using namespace pineforge;

constexpr std::int64_t whole_day = 86'400'000;
constexpr std::int64_t first = native_calendar::native_civil_days(2035, 1, 1);  // a Monday

std::vector<Bar> bars_of(int days_in_each, bool at_ends) {
    std::vector<Bar> bars;
    for (int day = 0; day < 48; day += days_in_each) {
        const double opens = day + 1, closes = day + days_in_each;
        bars.push_back({opens - 0.4, closes + 0.1, opens - 0.5, closes, 1,
                        (first + day + (at_ends ? days_in_each : 0)) * whole_day});
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar&) override {}
};
}  // namespace

int main() {
    const auto days = bars_of(1, false);
    int failures = 0;
    for (const bool at_ends : {false, true}) {
        const auto rows = bars_of(2, at_ends);
        Script script;
        script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
        script.run(rows.data(), static_cast<int>(rows.size()), "2D", "4D");
        const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
        const bool told = said.find("\"code\":\"days_stamped_at_a_close\"") != said.npos
            && said.find("Stamp these bars at their openings") != said.npos;
        if (script.last_error().empty() && told == at_ends) continue;
        ++failures;
        std::cerr << "bars of two days stamped at their " << (at_ends ? "ends" : "openings") << ": "
                  << script.last_error() << said << '\n';
    }
    return failures != 0;
}

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

// A date can have hours of its own. The array of a longer time frame than its
// inputs is then put together by these hours: by the usual ones the first input of
// an evening session ends as the session opens, and every element begins one input
// late. The date and the prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t evening = 1'899'046'800'000;  // 6 March 2030, 17:00 UTC
constexpr int hours = 2, elements = 8;

class Host final : public source::PineStrategyHost {
public:
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    std::vector<Bar> array;
    int bars = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, "15", input_tf_);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) array.push_back(bar);
    }
    void on_source_bar(const Bar&) override { ++bars; }
};

std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    for (int time = 0; time < hours * 60; time += minutes)
        bars.push_back({100, 100, 100, 100, 1, evening + time * minute});
    return bars;
}
}  // namespace

int main() {
    const auto chart = bars_of(60), finer = bars_of(5);
    Host host;
    const bool taken = host.add_session_correction(20300306, "1700-1900")
        && host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5");
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.bars != hours) {
        std::cerr << "NOT COMPARED: expected " << hours << " chart bars and no error, got " << host.bars << ", '"
                  << host.last_error() << "'\n";
        return 1;
    }
    bool right = host.array.size() == elements;
    for (int i = 0; right && i < elements; ++i)
        right = host.array[i].timestamp == evening + i * 15 * minute && host.array[i].volume == 3;
    if (right) return 0;
    std::cerr << "FAIL: expected " << elements << " elements of three inputs, one every 15 minutes from the opening; got "
              << host.array.size() << ':';
    for (const auto& bar : host.array)
        std::cerr << " +" << (bar.timestamp - evening) / minute << " of " << bar.volume;
    std::cerr << '\n';
    return 1;
}

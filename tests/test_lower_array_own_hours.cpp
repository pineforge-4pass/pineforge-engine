#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

// A date can have hours of its own. The array of a longer time frame than its
// inputs is then put together by these hours: by the usual ones the first input of
// an evening session ends as the session opens, and every element begins one input
// late. Inputs before such an opening end by the usual hours, but none behind it
// does. The date and the prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t evening = 1'899'046'800'000;  // 6 March 2030, 17:00 UTC
constexpr int hours = 2;

class Host final : public source::PineStrategyHost {
public:
    Host(const char* usual, const char* element) : element_(element) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(usual);
    }
    std::vector<Bar> array;
    int bars = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, element_, input_tf_);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) array.push_back(bar);
    }
    void on_source_bar(const Bar&) override { ++bars; }

    const char* const element_;
};

std::vector<Bar> bars_of(int minutes, std::int64_t first, int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) bars.push_back({100, 100, 100, 100, 1, first + i * minutes * minute});
    return bars;
}

// Whether the array has `count` elements of `inputs` inputs each, one every `width`
// minutes from `opening` on.
bool holds(const Host& host, std::int64_t opening, int count, int width, int inputs) {
    bool right = host.array.size() == static_cast<std::size_t>(count);
    for (int i = 0; right && i < count; ++i)
        right = host.array[i].timestamp == opening + i * width * minute && host.array[i].volume == inputs;
    if (right) return true;
    std::cerr << "FAIL: expected " << count << " elements of " << inputs << " inputs, one every " << width
              << " minutes from the opening; got " << host.array.size() << ':';
    for (const auto& bar : host.array)
        std::cerr << " +" << (bar.timestamp - opening) / minute << " of " << bar.volume;
    std::cerr << '\n';
    return false;
}
}  // namespace

int main() {
    const auto chart = bars_of(60, evening, hours), finer = bars_of(5, evening, hours * 12);
    Host night("0900-1500:23456", "15");
    const bool taken = night.add_session_correction(20300306, "1700-1900")
        && night.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5");
    if (taken) night.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (!taken || night.last_run_status() != 0 || !night.last_error().empty() || night.bars != hours) {
        std::cerr << "NOT COMPARED: expected " << hours << " chart bars and no error, got " << night.bars << ", '"
                  << night.last_error() << "'\n";
        return 1;
    }

    // Bars of an hour from 10:00 to 14:00. The date trades from 11:00 to 13:00.
    constexpr std::int64_t late = evening - 6 * 60 * minute;
    const auto hourly = bars_of(60, late - 60 * minute, 5);
    Host day("0930-1600:23456", "120");
    const bool dated = day.add_session_correction(20300306, "1100-1300");
    if (dated) day.run(hourly.data(), static_cast<int>(hourly.size()), "60", "240");
    if (!dated || day.last_run_status() != 0 || !day.last_error().empty()) {
        std::cerr << "NOT COMPARED: expected a run without an error, got '" << day.last_error() << "'\n";
        return 1;
    }
    const bool one = holds(night, evening, 8, 15, 3), other = holds(day, late, 1, 120, 2);
    return one && other ? 0 : 1;
}

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

// A date can have hours of its own. The array of a longer time frame than its
// inputs is then put together by these hours: by the usual ones the first input of
// an evening session ends as the session opens, and every element begins one input
// late. An input behind such hours or in their break ends by the usual ones: by its
// own it would end as it opens and lie in the element before. So does one before a
// late opening, but none behind that. The date and the prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 1'898'985'600'000;  // 6 March 2030, UTC
constexpr int hours = 2, elements = 8;

struct Row {
    const char* name;
    const char* own;  // the hours of this date
    int opens;        // the hour at which its two chart bars begin
};

constexpr Row rows[] = {
    {"an evening session", "1700-1900", 17},
    {"a bar behind an early close", "0900-1000", 9},
    {"a bar in a break", "0900-1000,1100-1200", 9},
};

// Inputs of an hour. The first of them lies before the opening, the elements of two hours
// begin with the second one.
struct Late {
    const char* name;
    const char* own;
    int first, inputs, elements;  // the first input in minutes of the day
};

constexpr Late late_rows[] = {
    {"a late opening", "1100-1300", 10 * 60, 3, 1},
    {"a late opening off the inputs' grid", "1100-1500", 10 * 60 + 30, 5, 2},
};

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
// minutes from `first` on.
bool whole(const char* name, const Host& host, std::int64_t first, int count, int width, int inputs) {
    bool right = host.array.size() == static_cast<std::size_t>(count);
    for (int i = 0; right && i < count; ++i)
        right = host.array[i].timestamp == first + i * width * minute && host.array[i].volume == inputs;
    if (right) return true;
    std::cerr << "FAIL " << name << ": expected " << count << " elements of " << inputs << " inputs, one every "
              << width << " minutes from the first; got " << host.array.size() << ':';
    for (const auto& bar : host.array)
        std::cerr << " +" << (bar.timestamp - first) / minute << " of " << bar.volume;
    std::cerr << '\n';
    return false;
}

bool holds(const Row& row) {
    const std::int64_t first = midnight + row.opens * 60 * minute;
    const auto chart = bars_of(60, first, hours), finer = bars_of(5, first, hours * 12);
    Host host("0900-1500:23456", "15");
    const bool taken = host.add_session_correction(20300306, row.own)
        && host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5");
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.bars != hours) {
        std::cerr << "NOT COMPARED " << row.name << ": expected " << hours << " chart bars and no error, got "
                  << host.bars << ", '" << host.last_error() << "'\n";
        return false;
    }
    return whole(row.name, host, first, elements, 15, 3);
}

bool holds(const Late& row) {
    const std::int64_t first = midnight + row.first * minute;
    auto bars = bars_of(60, first, row.inputs);
    // With one of the next day the chart bar before it is over.
    bars.push_back({100, 100, 100, 100, 1, first + 24 * 60 * minute});
    Host host("0930-1600:23456", "120");
    const bool taken = host.add_session_correction(20300306, row.own);
    if (taken) host.run(bars.data(), static_cast<int>(bars.size()), "60", "240");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << row.name << ": expected a run without an error, got '" << host.last_error()
                  << "'\n";
        return false;
    }
    return whole(row.name, host, first + 60 * minute, row.elements, 120, 2);
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok = holds(row) && ok;
    for (const auto& row : late_rows) ok = holds(row) && ok;
    return ok ? 0 : 1;
}

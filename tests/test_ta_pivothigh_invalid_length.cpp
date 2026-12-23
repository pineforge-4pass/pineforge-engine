// A pivot high built with a negative bar count on either side describes no
// window: every call answers na and no value is ever kept.
#include "ta_invalid_length_cases.hpp"

namespace {

void row(int left_bars, int right_bars, const char* label) {
    using namespace ta_invalid_length;
    const double missing = pineforge::na<double>();
    pineforge::ta::PivotHigh pivot(left_bars, right_bars);
    // The bytes the window holds.
    const auto held = [&pivot] {
        pineforge::OwnedStorage storage;
        pivot.observe_owned_storage(storage);
        return static_cast<std::size_t>(storage.usage().storage_bytes());
    };

    calling("pivothigh", label, "compute(4)");
    expect_na("pivothigh", label, "compute(4)", pivot.compute(4.0));
    expect_nothing_held("pivothigh", label, "after compute(4)", held());

    calling("pivothigh", label, "compute(6.5)");
    expect_na("pivothigh", label, "compute(6.5)", pivot.compute(6.5));
    calling("pivothigh", label, "compute(3.25)");
    expect_na("pivothigh", label, "compute(3.25)", pivot.compute(3.25));
    calling("pivothigh", label, "recompute(9)");
    expect_na("pivothigh", label, "recompute(9)", pivot.recompute(9.0));
    calling("pivothigh", label, "compute(na)");
    expect_na("pivothigh", label, "compute(na)", pivot.compute(missing));
    expect_nothing_held("pivothigh", label, "after the last call", held());
}

}  // namespace

int main() {
    // left + right + 1 is -99, 1, 0, 0 and -3.
    row(-100, 0, "left -100, right 0");
    row(-1, 1, "left -1, right 1");
    row(0, -1, "left 0, right -1");
    row(2, -3, "left 2, right -3");
    row(-2, -2, "left -2, right -2");
    return ta_invalid_length::result();
}

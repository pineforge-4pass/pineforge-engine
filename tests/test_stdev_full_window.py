"""Follow the deviation's window with a logical INT_MAX-element ring."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from test_ta_full_window_arithmetic import body, one

ROOT = Path(__file__).resolve().parents[1]


def program():
    # Both forms of the deviation keep their sources in the window of a sum.
    # Take the steps of both classes. Only the ring is made up: it has a place
    # for every source and answers 17 for each.
    header = (ROOT / "include/pineforge/window_sum.hpp").read_text()
    window = (ROOT / "src/ta_moving_averages.cpp").read_text()
    deviation = (ROOT / "src/ta_volatility_trend.cpp").read_text()

    def inline(head):
        return one(r"(?m)^    " + re.escape(head) + r" \{(.*?)^    \}", header)

    def step(name):
        return one(r"(?m)^void KahanWindowSum::" + name + r"\(\) \{(.*?)^\}", window)

    return r"""
#include "ta_observation_count.hpp"
#include "window_sum_expansion.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <optional>

constexpr auto full = static_cast<std::size_t>(INT_MAX);
bool is_na(double src) { return std::isnan(src); }

namespace window {
namespace detail = pineforge::detail;
template<class T> T na() { return std::numeric_limits<T>::quiet_NaN(); }

struct Ring {
    std::size_t size() const { return full; }
    double operator[](std::size_t) const { return 17.0; }
    void write(std::size_t, double) {}
    void grow(std::size_t, std::size_t) {}
};

struct Sum {
    Ring window_;
    std::size_t head_ = 0, size_ = full - 2;
    int length_ = INT_MAX, count_ = INT_MAX - 2, saved_count_ = 0;
    double sum_ = 0.0, comp_ = 0.0, saved_sum_ = 0.0, saved_comp_ = 0.0;
    double saved_evicted_value_ = na<double>();
    bool saved_pushed_ = false;
    double sum() const { return sum_ + comp_; }
    bool seeded() const {""" + one(r"\bbool seeded\(\) const \{([^}]*)\}", header) + r"""}
    std::size_t index(std::size_t offset) const {
""" + inline("std::size_t index(std::size_t offset) const noexcept") + r"""
    }
    void pop_front() {
""" + inline("void pop_front() noexcept") + r"""
    }
    void ensure_room() {
""" + step("ensure_room") + r"""
    }
    double push(double src) {
""" + body(window, "KahanWindowSum::push") + r"""
    }
    void note_no_push() {
""" + step("note_no_push") + r"""
    }
    void unpush() {
""" + step("unpush") + r"""
    }
};
}

enum Branch { unseeded, calculate };
template<class> Branch na() { return unseeded; }

// No square of this run is too large for its sum.
struct Unused {
    bool empty() const { return true; }
    std::size_t size() const { return 0; }
    double front() const { return 0.0; }
    void push_back(double) {}
    void push_front(double) {}
    void pop_back() {}
    void pop_front() {}
};

struct Sample {
    window::Sum sum_x_, sum_xx_;
    std::optional<Unused> buffer_;
    int length_ = INT_MAX;
    bool pushed_ = false, evicted_ = false;
    double evicted_value_ = 0.0;
    Branch value() const { return calculate; }
    Branch compute(double src) {
""" + body(deviation, "StdDev::compute") + r"""
    }
    Branch recompute(double src) {
""" + body(deviation, "StdDev::recompute") + r"""
    }
};

int main() {
    static_assert(INT_MAX == 2147483647);
    static_assert(full < std::numeric_limits<std::size_t>::max());
    const double missing = std::numeric_limits<double>::quiet_NaN();
    Sample sample;
    int failures = 0;
    bool controls_ok = true;
    auto check = [&](const char* label, Branch (Sample::*step)(double), double src,
                     std::size_t size, bool evict, Branch want, bool control = false) {
        if (!controls_ok) {
            std::printf("NOT COMPARED %s: preceding control failed\n", label);
            return;
        }
        const Branch got = (sample.*step)(src);
        bool ok = got == want;
        const char* branches[] = {"unseeded", "calculate"};
        for (const auto* sum : {&sample.sum_x_, &sample.sum_xx_}) {
            const bool pushed = sum->saved_pushed_;
            const bool evicted = pushed && !is_na(sum->saved_evicted_value_);
            const bool same = sum->size_ == size && sum->count_ == static_cast<int>(size)
                && pushed == !is_na(src) && evicted == evict
                && (!evict || sum->saved_evicted_value_ == 17.0);
            std::printf("%s %s: size=%zu count=%d pushed=%d evicted=%d branch=%s\n",
                        same && got == want ? "PASS" : "FAIL", label, sum->size_, sum->count_,
                        pushed, evicted, branches[got]);
            ok = ok && same;
        }
        failures += !ok;
        if (control) controls_ok = ok;
    };
    check("control partial push", &Sample::compute, 1, full - 1, false, unseeded, true);
    check("control partial na", &Sample::compute, missing, full - 1, false, unseeded, true);
    check("control seed without eviction", &Sample::compute, 2, full, false, calculate, true);
    check("full push evicts oldest", &Sample::compute, 3, full, true, calculate);
    check("valid replay evicts oldest", &Sample::recompute, 4, full, true, calculate);
    check("na holds after full push", &Sample::compute, missing, full, false, calculate);
    return failures != 0;
}
"""


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("NOT COMPARED deviation window: expected the C++ compiler")
    try:
        with tempfile.TemporaryDirectory() as directory:
            executable = Path(directory) / "deviation-window"
            subprocess.run([sys.argv[1], "-std=c++17", "-I", ROOT / "src",
                            "-x", "c++", "-", "-o", executable],
                           input=program(), text=True, check=True)
            sys.exit(subprocess.run([executable]).returncode)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"NOT COMPARED deviation window: {error}")

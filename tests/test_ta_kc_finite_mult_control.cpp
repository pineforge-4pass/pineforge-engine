// Finite-multiplier control for ta::KC and ta::KCW (#291 follow-up): every
// finite positive multiplier remains bit-identical to the reference formula,
// and non-positive multipliers are still refused.
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <vector>

using pineforge::is_na;
using pineforge::na;
using pineforge::RunFailureCode;
using pineforge::RunFailureInfo;
namespace ta = pineforge::ta;

namespace {

int tests_passed = 0;
int tests_failed = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);          \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

struct Bar {
    double src;
    double high;
    double low;
    double close;
};

bool same_bits(double a, double b) {
    if (is_na(a) || is_na(b)) return is_na(a) && is_na(b);
    std::uint64_t ab = 0;
    std::uint64_t bb = 0;
    std::memcpy(&ab, &a, sizeof ab);
    std::memcpy(&bb, &b, sizeof bb);
    return ab == bb;
}

double span_of(bool use_true_range, double high, double low, double prev_close) {
    if (!use_true_range) return high - low;
    if (is_na(high) || is_na(low) || is_na(prev_close)) return na<double>();
    return std::max(high - low,
                    std::max(std::abs(high - prev_close), std::abs(low - prev_close)));
}

std::vector<Bar> make_bars() {
    std::vector<Bar> out;
    out.reserve(30);
    for (int i = 0; i < 30; ++i) {
        const double c = 2310.0 + 0.75 * i + static_cast<double>(i % 5) * 1.5
                         - static_cast<double>(i % 3) * 1.25;
        Bar bar{c, c + 6.0 + static_cast<double>(i % 4), c - 5.5 - static_cast<double>(i % 3), c};
        if (i == 9) bar.src = na<double>();
        out.push_back(bar);
    }
    return out;
}

void check_finite_control(const std::vector<Bar>& bars, int length, double mult,
                          bool use_true_range, bool na_warmup) {
    ta::ema_na_warmup_flag() = na_warmup;
    ta::KC kc(length, mult, use_true_range);
    ta::KCW kcw(length, mult, use_true_range);
    ta::EMA basis_ref(length);
    ta::EMA range_ref(length);
    double prev_close = na<double>();
    int finite_bands = 0;

    for (const Bar& bar : bars) {
        const double s_mid = is_na(bar.src) ? bar.src : bar.src + 1.25;
        (void)kc.compute(s_mid, bar.high + 1.5, bar.low, bar.close);
        (void)kcw.compute(s_mid, bar.high + 1.5, bar.low, bar.close);

        const ta::KCResult got = kc.recompute(bar.src, bar.high, bar.low, bar.close);
        const double width = kcw.recompute(bar.src, bar.high, bar.low, bar.close);

        const double basis = basis_ref.compute(bar.src);
        const double span = span_of(use_true_range, bar.high, bar.low, prev_close);
        prev_close = bar.close;
        const double range_ema = range_ref.compute(span);

        const bool bands_valid = !is_na(basis) && !is_na(range_ema);
        const double want_upper = bands_valid ? basis + mult * range_ema : na<double>();
        const double want_lower = bands_valid ? basis - mult * range_ema : na<double>();
        const double want_width =
            (bands_valid && basis != 0.0) ? (want_upper - want_lower) / basis : na<double>();

        CHECK(same_bits(got.middle, basis), "finite mult middle bit-identical");
        CHECK(same_bits(got.upper, want_upper), "finite mult upper bit-identical");
        CHECK(same_bits(got.lower, want_lower), "finite mult lower bit-identical");
        CHECK(same_bits(width, want_width), "finite mult kcw bit-identical");
        if (bands_valid && range_ema > 0.0) {
            CHECK(got.lower < got.middle && got.middle < got.upper, "lower < middle < upper");
            CHECK(width > 0.0, "kcw > 0");
            ++finite_bands;
        }
    }
    CHECK(finite_bands > 0, "finite mult control produced finite bands");
}

template <class Channel>
void check_nonpositive_refused(double mult, const char* label) {
    bool refused = false;
    try {
        (void)Channel(5, mult);
    } catch (const std::exception& error) {
        const auto* info = dynamic_cast<const RunFailureInfo*>(&error);
        CHECK(info != nullptr && info->run_failure_code() == RunFailureCode::pine_invalid_argument,
              label);
        refused = true;
    }
    CHECK(refused, label);
}

}  // namespace

int main() {
    const bool prior = ta::ema_na_warmup_flag();
    const std::vector<Bar> bars = make_bars();

    for (int length : {3, 5, 20}) {
        for (double mult : {1.5, 2.0, 3.0}) {
            for (bool use_tr : {true, false}) {
                for (bool na_warmup : {false, true}) {
                    check_finite_control(bars, length, mult, use_tr, na_warmup);
                }
            }
        }
    }

    ta::ema_na_warmup_flag() = false;
    check_nonpositive_refused<ta::KC>(0.0, "kc zero mult refused");
    check_nonpositive_refused<ta::KC>(-0.0, "kc negative zero mult refused");
    check_nonpositive_refused<ta::KC>(-0.25, "kc negative mult refused");
    check_nonpositive_refused<ta::KCW>(0.0, "kcw zero mult refused");
    check_nonpositive_refused<ta::KCW>(-0.0, "kcw negative zero mult refused");
    check_nonpositive_refused<ta::KCW>(-0.25, "kcw negative mult refused");

    ta::ema_na_warmup_flag() = prior;
    std::printf("test_ta_kc_finite_mult_control: %d passed, %d failed\n", tests_passed,
                tests_failed);
    return tests_failed == 0 ? 0 : 1;
}

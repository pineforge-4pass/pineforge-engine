// ta.kc / ta.kcw with an na multiplier (#291 follow-up): no refusal, middle
// equals the finite-mult basis bit for bit, and upper, lower and kcw are na.
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/ta.hpp>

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
using pineforge::source::PineKc;
using pineforge::source::PineKcw;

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

std::vector<Bar> make_bars() {
    std::vector<Bar> out;
    out.reserve(24);
    for (int i = 0; i < 24; ++i) {
        const double c = 2310.0 + 0.75 * i + static_cast<double>(i % 5) * 1.5
                         - static_cast<double>(i % 3) * 1.25;
        Bar bar{c, c + 6.0 + static_cast<double>(i % 4), c - 5.5 - static_cast<double>(i % 3), c};
        if (i == 8) bar.src = na<double>();
        if (i == 12) {
            bar.high = c;
            bar.low = c;
        }
        out.push_back(bar);
    }
    return out;
}

template <class KcType, class KcwType, class MultType>
void check_na_mult(const std::vector<Bar>& bars, int length, MultType na_mult,
                   bool use_true_range, bool na_warmup, const char* label) {
    ta::ema_na_warmup_flag() = na_warmup;
    try {
        KcType kc_ctrl(length, 2.0, use_true_range);
        KcType kc_na(length, na_mult, use_true_range);
        KcwType kcw_ctrl(length, 2.0, use_true_range);
        KcwType kcw_na(length, na_mult, use_true_range);
        int finite_middles = 0;
        for (const Bar& bar : bars) {
            const ta::KCResult ctrl = kc_ctrl.compute(bar.src, bar.high, bar.low, bar.close);
            const ta::KCResult got = kc_na.compute(bar.src, bar.high, bar.low, bar.close);
            (void)kcw_ctrl.compute(bar.src, bar.high, bar.low, bar.close);
            const double width = kcw_na.compute(bar.src, bar.high, bar.low, bar.close);
            CHECK(same_bits(got.middle, ctrl.middle), label);
            if (std::isfinite(ctrl.middle)) {
                CHECK(std::isfinite(got.middle), label);
                ++finite_middles;
            }
            CHECK(is_na(got.upper), label);
            CHECK(is_na(got.lower), label);
            CHECK(is_na(width), label);

            const double s2 = is_na(bar.src) ? bar.src : bar.src + 1.25;
            const ta::KCResult r_ctrl1 = kc_ctrl.recompute(s2, bar.high + 1.5, bar.low, bar.close);
            const ta::KCResult r_got1 = kc_na.recompute(s2, bar.high + 1.5, bar.low, bar.close);
            (void)kcw_ctrl.recompute(s2, bar.high + 1.5, bar.low, bar.close);
            const double r_w1 = kcw_na.recompute(s2, bar.high + 1.5, bar.low, bar.close);
            CHECK(same_bits(r_got1.middle, r_ctrl1.middle), label);
            CHECK(is_na(r_got1.upper) && is_na(r_got1.lower) && is_na(r_w1), label);

            const ta::KCResult r_ctrl2 = kc_ctrl.recompute(bar.src, bar.high, bar.low, bar.close);
            const ta::KCResult r_got2 = kc_na.recompute(bar.src, bar.high, bar.low, bar.close);
            (void)kcw_ctrl.recompute(bar.src, bar.high, bar.low, bar.close);
            const double r_w2 = kcw_na.recompute(bar.src, bar.high, bar.low, bar.close);
            CHECK(same_bits(r_got2.middle, r_ctrl2.middle), label);
            CHECK(is_na(r_got2.upper) && is_na(r_got2.lower) && is_na(r_w2), label);
        }
        CHECK(finite_middles > 0, label);
    } catch (const std::exception& error) {
        std::printf("FAIL %s: unexpected exception: %s\n", label, error.what());
        ++tests_failed;
    }
}

template <class Channel, class MultType>
void check_nonpositive_refused(MultType mult, const char* label) {
    bool refused = false;
    try {
        Channel channel(5, mult);
        (void)channel.compute(100.0, 102.0, 98.0, 100.0);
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

    for (bool use_tr : {true, false}) {
        for (bool na_warmup : {false, true}) {
            check_na_mult<ta::KC, ta::KCW>(bars, 5, na<double>(), use_tr, na_warmup,
                                           "kernel double na mult");
            check_na_mult<PineKc, PineKcw>(bars, 5, na<double>(), use_tr, na_warmup,
                                           "adapter double na mult");
            check_na_mult<PineKc, PineKcw>(bars, 5, na<int>(), use_tr, na_warmup,
                                           "adapter int na mult");
            check_na_mult<PineKc, PineKcw>(bars, 5, na<std::int64_t>(), use_tr, na_warmup,
                                           "adapter int64 na mult");
        }
    }

    ta::ema_na_warmup_flag() = false;
    check_nonpositive_refused<PineKc>(0, "adapter kc zero int mult refused");
    check_nonpositive_refused<PineKc>(-1, "adapter kc negative int mult refused");
    check_nonpositive_refused<PineKc>(-0.25, "adapter kc negative double mult refused");
    check_nonpositive_refused<PineKcw>(0, "adapter kcw zero int mult refused");
    check_nonpositive_refused<PineKcw>(-1, "adapter kcw negative int mult refused");
    check_nonpositive_refused<PineKcw>(-0.25, "adapter kcw negative double mult refused");

    ta::ema_na_warmup_flag() = prior;
    std::printf("test_ta_kc_na_mult: %d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}

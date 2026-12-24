#pragma once
// TradingView's ta.cci on a window whose mean deviation is zero up to
// rounding.
//
// ta::CCI (<pineforge/ta.hpp>) divides (src - mean) by 0.015 times the mean
// deviation unless that deviation is exactly 0. Identical values whose
// decimal spelling is not a binary fraction do not reach an exact 0: three
// values of 0.1 sum to 0.30000000000000004, the mean is one step above 0.1,
// every absolute deviation is that one step (2^-56, about 1.4e-17), and the
// quotient is -1 / 0.015, about -66.67.
//
// TradingView's ta.cci answers 0 there. On a synthetic script whose source
// is 0.1 on every bar its call site sees, TradingView's own ta.dev(x, 3) and
// ta.sma(x, 3) - x are both about 1.4e-17, not zero, and ta.cci(x, 3) is 0;
// ta.cci(1.0, 3) is 0 as well. PineCci therefore treats a mean deviation
// inside the comparison band of <pineforge/ta_compare_band.hpp> (at most
// 1e-10 from zero, the band TradingView's relational operators follow) as
// zero. Outside the band every value is ta::CCI's own, bit for bit, and na
// stays na.
//
// The deviation is the one ta::CCI divided by. It is ta::Dev's value of the
// same calls: both keep the same two windows (the last `length` values that
// are not na for the mean, the last `length` bars for the distances from it)
// and use the same arithmetic in the same order.
//
// A window without deviation repeats the value of the call before, and gives
// 0 where that call had none. On TradingView the window {1, 0.1, 0.1} gives
// -50, and so does every window of three 0.1 behind it; where the source was
// 0.1 from its first value on, the same windows give 0.
//
// The members forwarded are those of ta::CCI: the length constructor,
// compute, recompute and observe_owned_storage.
#include <pineforge/ta.hpp>
#include <pineforge/ta_compare_band.hpp>

namespace pineforge {
namespace source {

class PineCci {
    ta::CCI cci_;
    double value_ = na<double>();
    double value_before_ = na<double>();  // of the call before the last

    double answer(double value) {
        if (float_band_eq(cci_.mean_deviation(), 0.0))
            value = is_na(value_before_) ? 0.0 : value_before_;
        return value_ = value;
    }

public:
    explicit PineCci(int length) : cci_(length) {}
    double compute(double src) {
        value_before_ = value_;
        return answer(cci_.compute(src));
    }
    // The bar again: the call before it stays the same one.
    double recompute(double src) { return answer(cci_.recompute(src)); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, cci_);
    }
};

}  // namespace source
}  // namespace pineforge

// Feature macro: the class above exists.
#define PINEFORGE_HAS_PINE_CCI 1

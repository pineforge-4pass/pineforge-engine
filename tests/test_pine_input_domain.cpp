#include <pineforge/source/pine_input_domain.hpp>

#include <array>
#include <cstdio>

int main() {
    using pineforge::NativePriceProvenance;
    using P = NativePriceProvenance;
    struct Input { P origin; bool modeled; };
    // Derived from the rule; the old value had no TradingView reading.
    const std::array<Input, 9> inputs{{
        {P::Confirmed, true}, {P::ObservedPrint, false},
        {P::ModeledOHLCOpen, true}, {P::ModeledOHLCClose, true},
        {P::CarriedOpen, true}, {P::AfterCalculationClose, true},
        {P::PartialFinalized, false}, {P::Calculation, false},
        {P::CurrentExecution, false}}};
    int failures = 0;
    for (const auto& input : inputs) {
        const auto origin = pineforge::native_price_origin(input.origin);
        if (origin.modeled != input.modeled
            || pineforge::source::modeled_pine_input(input.origin) != input.modeled) {
            std::fprintf(stderr, "FAIL: input origin %d\n", static_cast<int>(input.origin));
            ++failures;
        }
    }
    std::printf("input-domain: 9 checks, %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}

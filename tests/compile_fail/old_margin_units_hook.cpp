// Compiled by tests/compile_fail/removed_margin_hook.cmake and never linked. A
// host written for 1.x overrides resolve_margin_call_units; since 2.0.0 the
// order machine sizes every liquidation, and the override must not compile.
#include <pineforge/native_host.hpp>

#include <optional>

struct OldUnitsHost : pineforge::NativeStrategyHost {
    std::optional<double> resolve_margin_call_units(
            const pineforge::NativeMarginCallView&) const override {
        return std::nullopt;
    }
};

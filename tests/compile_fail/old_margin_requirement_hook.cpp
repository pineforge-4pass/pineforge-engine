// Compiled by tests/compile_fail/removed_margin_hook.cmake and never linked. A
// host written for 1.x overrides resolve_margin_requirement; since 2.0.0 the
// order machine computes the requirement, and the override must not compile.
#include <pineforge/native_host.hpp>

#include <optional>

struct OldRequirementHost : pineforge::NativeStrategyHost {
    std::optional<pineforge::NativeMarginDecision> resolve_margin_requirement(
            const pineforge::NativeMarginRequirementView&) const override {
        return std::nullopt;
    }
};

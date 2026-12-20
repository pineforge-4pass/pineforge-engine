// Compiled by tests/compile_fail/removed_margin_hook.cmake and never linked. A
// host written for 1.x overrides margin_check_allowed; since 2.0.0 the order
// machine decides where margin is checked, and the override must not compile.
#include <pineforge/native_host.hpp>

struct OldCheckHost : pineforge::NativeStrategyHost {
    bool margin_check_allowed(const pineforge::NativeMarginCheckPoint&) const override {
        return true;
    }
};

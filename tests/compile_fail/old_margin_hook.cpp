// Compiled by tests/compile_fail/old_margin_hook.cmake and never linked. A host
// written for 1.x overrides on_native_margin_call; since 2.0.0 that must be a
// compile error, not an override the kernel silently never calls.
#include <pineforge/native_host.hpp>

struct OldMarginHost : pineforge::NativeStrategyHost {
    void on_native_margin_call(const pineforge::native_order::MarginCallEvent&) {}
};

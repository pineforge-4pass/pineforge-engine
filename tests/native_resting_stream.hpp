#pragma once

#include <pineforge/native_host.hpp>
#include <cstdio>
#include <cstdlib>

// Do not mask a refused stream input with a later command phase exception.
inline void require_stream(const pineforge::NativeStrategyHost& host, bool ok,
                           const char* scenario, const char* operation) {
    if (ok) return;
    std::fprintf(stderr, "FAIL NOT COMPARED %s: expected %s to accept input, got refusal: %s\n",
                 scenario, operation, host.last_error().c_str());
    std::exit(EXIT_FAILURE);
}

#pragma once

#include <pineforge/run_failure.hpp>

#include <exception>
#include <string>

// Only a typed argument error can supply an expected diagnostic. Returning
// even the exact diagnostic as formatted text is not a refusal.
template <class Call>
std::string format_failure(Call call) {
    try {
        call();
    } catch (const std::exception& error) {
        if (pineforge::classify_run_failure(error).code !=
            pineforge::RunFailureCode::pine_invalid_argument) throw;
        return error.what();
    }
    return {};
}

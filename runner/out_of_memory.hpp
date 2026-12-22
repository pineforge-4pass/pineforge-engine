// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/run_failure.hpp>

#include <atomic>
#include <exception>
#include <stdexcept>

namespace pineforge::live {

// Set while a memory limit holds this process.
inline std::atomic<bool> memory_limited{false};

// Memory ran out at a place that has one text for all its failures. The text
// stays the same, only the type tells the cause.
struct OutOfMemory : std::runtime_error { using std::runtime_error::runtime_error; };

// Inside a handler: did the run reach its limit? Without a limit the answer is
// no, and every failure goes the way it always went.
inline bool ran_out_of_memory() noexcept {
    if (!memory_limited) return false;
    try { throw; }
    catch (const OutOfMemory&) { return true; }
    catch (const std::exception& error) {
        return classify_run_failure(error).code == RunFailureCode::out_of_memory;
    }
    catch (...) { return false; }
}

} // namespace pineforge::live

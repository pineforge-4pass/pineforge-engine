#pragma once

#include <csignal>

namespace pineforge {

// Invocation-local signal ingress, installed explicitly by the child harness.
// Separate from request_abort(): that older flag is observed inside a bar.
// It is asked behind every bar, so it is read in place. c_abi.cpp has both and
// is the only one to write them.
[[gnu::visibility("hidden")]] extern volatile std::sig_atomic_t run_sigterm_stop;
[[gnu::visibility("hidden")]] extern bool sigterm_installed;
inline bool run_sigterm_requested() noexcept {
    return run_sigterm_stop != 0 && sigterm_installed;
}

} // namespace pineforge

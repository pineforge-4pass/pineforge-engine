#pragma once

/*
 * strategy_handle.hpp: what a handle of the C interface points at.
 *
 * A handle knows how its last run ended and can ask a run to stop. It knows
 * no order, no trade and no report. The strategy behind it is a
 * NativeStrategyHost (<pineforge/native_host.hpp>), which stands on it; a file
 * that calls one of its functions also includes <pineforge/engine.hpp>.
 */

#include <atomic>
#include <string>

namespace pineforge {

struct ReportC;

inline namespace engine_script_run_v23 {

class NativeStrategyHost;
/// The name of the host in programs written for 1.16.0 and before.
using BacktestEngine = NativeStrategyHost;

/// What a pf_strategy_t points at. It is the first base of every strategy, so
/// the handle and the strategy have one address.
class StrategyHandle {
public:
    virtual ~StrategyHandle();
    StrategyHandle(const StrategyHandle&) = delete;
    StrategyHandle& operator=(const StrategyHandle&) = delete;

    // Returns the error message captured by the most recent run() if it
    // failed, or an empty string if the run completed normally. Cleared at
    // the start of every run(). The C ABI exposes this via
    // strategy_get_last_error().
    const std::string& last_error() const { return last_error_; }

    // --- Live-runtime status API (ABI v4) ---
    int last_run_status() const { return last_run_status_; }

    // Request cooperative abort of the run in progress on this handle (a
    // live runtime supersedes an in-flight probe run). Safe to call from any
    // thread; consumed by the running loop at its next bar. A request made
    // while idle is cleared at the next run() entry and is a no-op.
    void request_abort() { abort_requested_.store(true, std::memory_order_relaxed); }

    /// Frees what a filled report holds. It needs no strategy for that.
    static void free_report(ReportC* report);

protected:
    StrategyHandle() = default;

    // Live-runtime surface (ABI v4). All default off/zero; historical runs are
    // byte-identical when untouched (tests/test_live_flags_off_identity.cpp).
    int last_run_status_ = 0;               // 0 completed, 1 NOT_COMPLETED (abort)

    // Cooperative abort: set from any thread via request_abort();
    // consumed by the run in progress at the top of each bar-loop iteration
    // via check_abort(), which unwinds the run with AbortRequested. Cleared
    // at every run() entry, so a request made while idle is a no-op.
    struct AbortFlag {
        std::atomic<bool> value{false};
        bool load(std::memory_order order) const { return value.load(order); }
        void store(bool v, std::memory_order order) { value.store(v, order); }
    };
    AbortFlag abort_requested_;
    struct AbortRequested {};               // thrown inside the bar loops only
    void check_abort() {
        if (abort_requested_.load(std::memory_order_relaxed)) throw AbortRequested{};
    }

    // Captured by the public run() wrappers when the underlying engine logic
    // throws. Cleared at the start of every run(). Surfaces through
    // last_error() / strategy_get_last_error() so the C ABI never
    // unwinds a C++ exception across the extern "C" boundary.
    std::string last_error_;
};

/// The strategy behind `handle`, null for a null handle. A handle becomes a
/// strategy here and nowhere else.
inline NativeStrategyHost* as_strategy(void* handle) noexcept {
    return static_cast<NativeStrategyHost*>(handle);
}

}  // inline namespace engine_script_run_v23
}  // namespace pineforge

#pragma once

#include "../src/native_execution_consumer.hpp"
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/script_store.hpp>
#include <vector>

namespace closed_trade_io {

// Measure the ledger's own index and payload descriptors. The public batch
// wrapper installs a shared ScratchRun whose single file also contains other
// stores and whose extents move. Enter the same native batch driver with
// standalone scratch so each syscall and raw offset belongs to one store.
inline void run(pineforge::NativeStrategyHost& host, const std::vector<pineforge::Bar>& bars) {
    const pineforge::detail::ScratchRun::Scope standalone(nullptr);
    const pineforge::detail::ScriptRunScope script(host.cache_policy_config().ta_history_pages);
    pineforge::NativeExecutionConsumer::bound(host).run_tf(
        host, bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
        pineforge::MagnifierDistribution::ENDPOINTS);
}

} // namespace closed_trade_io

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../memory_plan.hpp"

#include <optional>

namespace pineforge::source {
class PineStrategyHost;

// What a Pine run adds to the kernel's count. It reads the host's settings
// and installed data, and what the compiled module states about its calls.
struct PineMemoryPlan {
    static void count(const void* host, const ::pineforge::detail::MemoryRun& run,
                      ::pineforge::detail::MemoryParts& parts);

private:
    // Bytes of one row in the lists of past callers, which lie on disk.
    static std::uint64_t past_caller_row() noexcept;
    // The settings of this run let the script calculate once for each bar.
    static bool one_calculation(const PineStrategyHost& host) noexcept;
    static void positions_and_orders(const PineStrategyHost& host,
                                     const ::pineforge::detail::MemoryRun& run,
                                     std::optional<std::uint64_t> longest_label,
                                     ::pineforge::detail::MemoryParts& parts);
    static void feeds(const PineStrategyHost& host, ::pineforge::detail::MemoryParts& parts);
    static void requests(const PineStrategyHost& host, const ::pineforge::detail::MemoryRun& run,
                         ::pineforge::detail::MemoryParts& parts);
};

} // namespace pineforge::source

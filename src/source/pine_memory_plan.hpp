// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../memory_plan.hpp"

#include <optional>

namespace pineforge::order_machine { class Machine; }

namespace pineforge::source {
class PineStrategyHost;

// What a Pine run adds to the kernel's count. It reads the host's settings
// and installed data, and what the compiled module states about its calls.
struct PineMemoryPlan {
    static void count(const void* host, const ::pineforge::detail::MemoryRun& run,
                      ::pineforge::detail::MemoryParts& parts);
    // The book, once a call of this run brought a name that lies outside its string.
    static order_machine::Machine* book(void* host) noexcept;

private:
    // Bytes of one row in the lists of past callers, which lie on disk.
    static std::uint64_t past_caller_row() noexcept;
    // The settings of this run let the script calculate once for each bar.
    static bool one_calculation(const PineStrategyHost& host) noexcept;
    // `labels_made`: the script puts a label together, so none is the longest.
    static void positions_and_orders(const PineStrategyHost& host,
                                     const ::pineforge::detail::MemoryRun& run,
                                     std::optional<std::uint64_t> longest_label, bool labels_made,
                                     ::pineforge::detail::MemoryParts& parts);
    static std::uint64_t link_files(const ::pineforge::detail::Living& living) noexcept;
    static std::uint64_t note_files(const ::pineforge::detail::Living& living) noexcept;
    static void feeds(const PineStrategyHost& host, ::pineforge::detail::MemoryParts& parts);
    static void requests(const PineStrategyHost& host, const ::pineforge::detail::MemoryRun& run,
                         ::pineforge::detail::MemoryParts& parts);
};

} // namespace pineforge::source

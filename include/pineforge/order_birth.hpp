#pragma once
#include <cstdint>

namespace pineforge {

// Who has sent a waiting order: birth_cause of pf_pending_order_v1_t.
enum class OrderBirthCause : std::int32_t {
    Unattributed,    // no call: a margin call, or the close of a risk limit
    DirectCommand,   // a call outside a calculation of the chart
    ChartEvaluation, // a calculation of the chart, also one that a fill has set off
    FillEvaluation,  // no row has it since 2.0.0
};

} // namespace pineforge

#pragma once

#include <cstdint>
#include <limits>
#include <optional>

namespace pineforge::compat::pine {

// Identity supplied by the engine's existing risk clock, not an indicator's
// possibly merged daily bar. This type deliberately does not select a clock.
struct OrderRiskDay { int64_t key; };
inline bool operator==(OrderRiskDay a, OrderRiskDay b) { return a.key == b.key; }
inline bool operator!=(OrderRiskDay a, OrderRiskDay b) { return !(a == b); }

// Retained for callers of the old quota API and its state hash. Orders
// reported by the broker no longer share a slot.
struct CloseQuotaTransfer {
    OrderRiskDay day;
    uint64_t close_fill;
    int source_bar;
    uint64_t inheritor;
};

class IntradayOrderBudget {
public:
    const std::optional<OrderRiskDay>& day() const { return day_; }
    int charged_slots() const { return charged_slots_; }
    bool latched() const { return latched_; }
    const std::optional<CloseQuotaTransfer>& transfer() const { return transfer_; }

    // Renew quota and retire its continuation atomically. A forced close due
    // from the previous day has a separate lifetime and is not stored here.
    void enter_day(OrderRiskDay day) {
        if (day_ && *day_ == day) return;
        day_ = day;
        charged_slots_ = 0;
        latched_ = false;
        transfer_.reset();
    }

private:
    std::optional<OrderRiskDay> day_;
    int charged_slots_ = 0;
    bool latched_ = false;
    std::optional<CloseQuotaTransfer> transfer_;
};

} // namespace pineforge::compat::pine

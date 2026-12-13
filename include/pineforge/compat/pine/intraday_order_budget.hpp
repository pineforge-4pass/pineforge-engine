#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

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

enum class QuotaAdmission { Blocked, BelowLimit, ReachedLimit };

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
        expire_transfer();
    }
    void latch() { if (day_) latched_ = true; }
    void expire_transfer() { transfer_.reset(); }
    void decline(uint64_t incarnation) {
        if (transfer_ && transfer_->inheritor == incarnation) expire_transfer();
    }
    bool can_inherit(OrderRiskDay day, int bar, uint64_t incarnation,
                     uint64_t latest_committed_fill) const {
        return transfer_ && day_ && *day_ == day && transfer_->day == day
            && transfer_->source_bar == bar && incarnation != 0
            && transfer_->inheritor == incarnation
            && transfer_->close_fill == latest_committed_fill;
    }

    // Count each fill, even beyond the limit. Only the end of the print
    // can latch the day. Stop at the largest representable daily limit.
    void count_fill(OrderRiskDay day) {
        enter_day(day);
        if (!latched_ && charged_slots_ < std::numeric_limits<int>::max()) ++charged_slots_;
    }

    // Legacy callers can still reserve a slot for a specific successor.
    QuotaAdmission admit_matched_attempt(OrderRiskDay day, int limit, int bar,
                                        uint64_t incarnation,
                                        uint64_t latest_committed_fill) {
        enter_day(day);
        const bool inherited = can_inherit(day, bar, incarnation,
                                           latest_committed_fill);
        if (latched_ && !inherited) return QuotaAdmission::Blocked;
        if (inherited) expire_transfer();
        else count_fill(day);
        return charged_slots_ >= limit ? QuotaAdmission::ReachedLimit
                                       : QuotaAdmission::BelowLimit;
    }

    // Called only AFTER the direct close commits and receives a broker fill
    // sequence. An uncounted close cannot create a transferable debit.
    void count_committed_close(OrderRiskDay day, int limit, uint64_t close_fill,
                               int source_bar, uint64_t inheritor) {
        enter_day(day);
        expire_transfer();
        if (latched_) return;
        count_fill(day);
        if (inheritor != 0) {
            transfer_ = CloseQuotaTransfer{day, close_fill, source_bar, inheritor};
        }
        if (charged_slots_ >= limit) latch();
    }

private:
    std::optional<OrderRiskDay> day_;
    int charged_slots_ = 0;
    bool latched_ = false;
    std::optional<CloseQuotaTransfer> transfer_;
};

} // namespace pineforge::compat::pine

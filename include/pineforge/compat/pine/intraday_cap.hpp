#pragma once

// The daily limit of filled orders that a script sets with
// strategy.risk.max_intraday_filled_orders. The fills are counted by the
// order machine; the limit and the day it holds for stand here.
#include "intraday_order_budget.hpp"
#include "../../position_close_obligation.hpp"
#include <cstdint>
#include <optional>
#include <string>

namespace pineforge::compat::pine {

enum class Placement { Allow, Deny };
enum class OrderKind { Market, Entry, Other };
enum class Side { Flat, Long, Short };

struct CapConfiguration {
    int limit = 0;
};
struct CapClock {
    int64_t timestamp = 0;
    std::string session;
    std::string timezone;
};
struct Calculation {
    bool process_on_close;
    bool calc_on_fills;
    bool coof_scheduler;
    bool magnifier;
    bool stream_warmup;
    bool stream_idle;
    bool fifo;
    int bar;
};
struct MatchedAttempt {
    OrderKind kind;
    uint64_t incarnation;
    int created_bar;
    bool is_long;
    Side live_side;
    int live_entries;
    int pyramiding;
};
struct CloseCause {
    uint64_t action_id;
    OrderRiskDay charged_day;
    int charged_slots;
    int trigger_bar;
    uint64_t trigger_order;
};
struct CloseNow { broker::PositionCloseRequest request; double price; };

class IntradayCap {
public:
    static constexpr uint64_t schema_version = 1;

    // Only the limit changes: statement-time updates do not reset the ledger.
    IntradayCap& operator=(int limit) {
        configuration_.limit = limit;
        return *this;
    }
    const CapConfiguration& configuration() const { return configuration_; }
    const IntradayOrderBudget& budget() const { return budget_; }
    const std::optional<CloseCause>& due_cause() const { return due_cause_; }
    uint64_t next_action() const { return next_action_; }
    bool active() const { return configuration_.limit > 0; }
    // Selected-window replay seam (Pine compatibility, not a kernel policy):
    // writes back the limit and nothing else. It never touches budget_,
    // due_cause_ or next_action_, so no consumed-count fact is rewound.
    void restore_replay_configuration(const CapConfiguration& configuration) noexcept {
        configuration_ = configuration;
    }
    static bool has_timed_session(const std::string& session);
    static OrderRiskDay risk_day(const CapClock& clock) {
        return {session_day_key(clock.timestamp, clock.session, clock.timezone, nullptr, true)};
    }
    static std::int64_t session_day_key(std::int64_t timestamp, const std::string& session,
                                        const std::string& timezone);
    struct DayCursor {
        std::uint64_t generation = 0;
        std::int64_t from = 0, until = 0, key = 0;
    };
    // The daily limits ask with `own_date`: a bar ahead of hours within one date
    // then has the key of that date's opening.
    static std::int64_t session_day_key(std::int64_t timestamp, const std::string& session,
                                        const std::string& timezone, DayCursor* day, bool own_date = false);
    Placement placement(const CapClock& clock) {
        if (!active()) return Placement::Allow;
        budget_.enter_day(risk_day(clock));
        return budget_.latched() ? Placement::Deny : Placement::Allow;
    }
    void reset_run() {
        budget_ = {};
        due_cause_.reset();
        next_action_ = 1;
    }
private:
    static std::int64_t exchange_day_key(std::int64_t timestamp_ms, const std::string& timezone);
    CapConfiguration configuration_;
    IntradayOrderBudget budget_;
    std::optional<CloseCause> due_cause_;
    uint64_t next_action_ = 1;
};

} // namespace pineforge::compat::pine

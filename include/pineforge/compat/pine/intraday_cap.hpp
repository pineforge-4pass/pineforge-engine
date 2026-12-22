#pragma once

// TEMPORARY ENGINE-SIDE PINE COMPATIBILITY. Native engines start detached.
// New generated sources attach this component before host metadata arrives;
// old protected limit assignments remain an explicit legacy-source opt-in.
// The source facade and physical package location remain migration boundaries.
#include "intraday_order_budget.hpp"
#include "../../position_close_obligation.hpp"
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace pineforge::compat::pine {

enum class CapAttachment { LegacySource, None };
enum class Placement { Allow, Deny };
enum class OrderKind { Market, Entry, Other };
enum class Side { Flat, Long, Short };

struct CapConfiguration {
    int limit = 0;
    bool skip_noop_market = false;  // This and the next two are only hashed: the count comes from fills.
    bool defer_pooc_close = false;
    bool count_pooc_full_close = false;
};
struct CapClock {
    int64_t timestamp = 0;
    std::string session;
    std::string timezone;
    // Kept for callers that still supply the chart date.
    int chart_day = 0;
    int chart_month = 0;
    // Retained for compatibility; risk days come from the exchange clock.
    std::optional<std::int64_t> utc_day_key = std::nullopt;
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
    explicit IntradayCap(CapAttachment attachment = CapAttachment::None)
        : attachment_(attachment) {}

    void attach() { attachment_ = CapAttachment::LegacySource; }

    // The old generated assignment is an explicit request for Pine behavior,
    // even from an opted-out native fixture. It never silently drops a rule.
    // Only the limit changes: statement-time updates do not reset the ledger.
    IntradayCap& operator=(int limit) {
        attach();
        configuration_.limit = limit;
        return *this;
    }
    CapAttachment attachment() const { return attachment_; }
    const CapConfiguration& configuration() const { return configuration_; }
    const IntradayOrderBudget& budget() const { return budget_; }
    const std::optional<CloseCause>& due_cause() const { return due_cause_; }
    uint64_t next_action() const { return next_action_; }
    bool active() const {
        return attachment_ != CapAttachment::None && configuration_.limit > 0;
    }
    void metadata(const std::string& key, double value) {
        // Retain declaration values in the ONE configuration owner even when
        // detached. Metadata alone never attaches or activates the policy.
        // A later explicit legacy assignment therefore preserves metadata sent
        // before the first risk statement, without a second buffer or replay.
        const bool enabled = std::isfinite(value) && value > 0.0;
        if (key == "intraday_cap_skip_noop_market_fills") {
            configuration_.skip_noop_market = enabled;
            declared_ |= kDeclaredSkipNoopMarket;
        } else if (key == "intraday_cap_defer_pooc_close") {
            configuration_.defer_pooc_close = enabled;
            declared_ |= kDeclaredDeferPoocClose;
        } else if (key == "intraday_cap_count_pooc_full_close_fills") {
            configuration_.count_pooc_full_close = enabled;
            declared_ |= kDeclaredCountPoocFullClose;
        }
    }
    // Preserve the host's declarations for replay and the state hash.
    // The live count comes from fills, regardless of these old switches.
    void adopt_script_count() {
        if (!(declared_ & kDeclaredSkipNoopMarket)) configuration_.skip_noop_market = true;
        if (!(declared_ & kDeclaredDeferPoocClose)) configuration_.defer_pooc_close = true;
        if (!(declared_ & kDeclaredCountPoocFullClose))
            configuration_.count_pooc_full_close = true;
    }
    std::uint8_t declared() const { return declared_; }
    // Selected-window replay seam (Pine compatibility, not a kernel policy):
    // writes back exactly the three configuration-owner fields and nothing
    // else. It is not attach(), adopt_script_count() or operator=(int), and it
    // never touches budget_, due_cause_ or next_action_, so no consumed-count
    // fact is rewound.
    void restore_replay_configuration(CapAttachment attachment,
                                      const CapConfiguration& configuration,
                                      std::uint8_t declared) noexcept {
        attachment_ = attachment;
        configuration_ = configuration;
        declared_ = declared;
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
        signed char roll = 0;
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
    static constexpr std::uint8_t kDeclaredSkipNoopMarket = 1;
    static constexpr std::uint8_t kDeclaredDeferPoocClose = 2;
    static constexpr std::uint8_t kDeclaredCountPoocFullClose = 4;
    CapAttachment attachment_;
    CapConfiguration configuration_;
    std::uint8_t declared_ = 0;
    IntradayOrderBudget budget_;
    std::optional<CloseCause> due_cause_;
    uint64_t next_action_ = 1;
};

} // namespace pineforge::compat::pine

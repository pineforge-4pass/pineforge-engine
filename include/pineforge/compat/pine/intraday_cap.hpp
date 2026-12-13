#pragma once

// TEMPORARY ENGINE-SIDE PINE COMPATIBILITY. Native engines start detached.
// New generated sources attach this component before host metadata arrives;
// old protected limit assignments remain an explicit legacy-source opt-in.
// The source facade and physical package location remain migration boundaries.
#include "intraday_order_budget.hpp"
#include "../../position_close_obligation.hpp"
#include "../../session_time.hpp"
#include "../../timeframe.hpp"
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pineforge::compat::pine {

enum class CapAttachment { LegacySource, None };
enum class Placement { Allow, Deny };
enum class OrderKind { Market, Entry, Other };
enum class Side { Flat, Long, Short };

struct CapConfiguration {
    int limit = 0;
    bool skip_noop_market = false;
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
    static bool has_timed_session(const std::string& session) {
        return session.size() >= 9 && session[4] == '-'
            && hhmm_to_minutes(session.substr(0, 4)) >= 0
            && hhmm_to_minutes(session.substr(5, 4)) >= 0;
    }
    static OrderRiskDay risk_day(const CapClock& clock) {
        return {session_day_key(clock.timestamp, clock.session, clock.timezone)};
    }
    // Each session range starts a risk day. The trading-day index steps at the
    // first open; shifting that clock to each later open adds one step per leg.
    // With a single range the trading-day index itself is the key.
    static std::int64_t session_day_key(std::int64_t timestamp, const std::string& session,
                                        const std::string& timezone) {
        if (!has_timed_session(session)) return exchange_day_key(timestamp, timezone);
        const std::int64_t day = internal::session_trading_day_index(timestamp, timezone, session);
        const std::string_view ranges(session);
        const std::size_t ranges_end = ranges.find(':');
        const int first_open = hhmm_minutes_at(ranges, 0);
        std::int64_t key = day;
        for (std::size_t comma = ranges.find(','); comma < ranges_end;
             comma = ranges.find(',', comma + 1)) {
            const int open = hhmm_minutes_at(ranges, comma + 1);
            if (open < 0) continue;
            const std::int64_t lag_minutes = (open - first_open + 24 * 60) % (24 * 60);
            key += internal::session_trading_day_index(
                timestamp - lag_minutes * 60'000, timezone, session);
        }
        return key;
    }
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
    // The minutes of the HHMM that starts at `at` in `text`, or -1.
    static int hhmm_minutes_at(std::string_view text, std::size_t at) noexcept {
        if (at > text.size() || text.size() - at < 4) return -1;
        int digits = 0;
        for (std::size_t i = at; i < at + 4; ++i) {
            if (text[i] < '0' || text[i] > '9') return -1;
            digits = digits * 10 + (text[i] - '0');
        }
        return digits / 100 < 24 && digits % 100 < 60 ? digits / 100 * 60 + digits % 100 : -1;
    }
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

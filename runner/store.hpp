// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/run_failure.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::live {

inline constexpr std::uint64_t kDefaultReportCheckpointInterval = 1024;

// How somebody begins anew: one wording for the whole program.
inline constexpr const char* kBeginAnew =
    "look into your account, and begin anew by steps 3 and 5 under \"Before you name an address for the orders\" on "
    "https://github.com/pineforge-4pass/pineforge-engine/issues/1810";

// A refusal that leads somebody to a new ledger, for the same line does not go on with this one. A new one knows of no
// order: whatever is handed in again leaves again. main() says so behind each of them, where there is a ledger.
struct LedgerCannotGoOn : std::runtime_error {
    // Only for the end of a run. A saved state that is turned down for the same reason ends nothing.
    std::string advice;
    explicit LedgerCannotGoOn(const std::string& reason, std::string what_to_do = {})
        : std::runtime_error(reason), advice(std::move(what_to_do)) {}
};

// For somebody who only wants to look, or to send what is missing: it names no run as the way, but says what one does.
inline constexpr const char* kOldestLayout =
    "a much older version wrote this ledger, and it can't be read like this. A run with it brings it up to date, and thirty seconds "
    "behind its start it sends whatever hasn't been taken";

// Behind a replay that doesn't give what the ledger holds. A day that is named too late is the usual cause.
inline constexpr const char* kReplayDiffers =
    ": with this line the ledger's own inputs don't give the same as before. Put back what you have changed, to the letter, "
    "such as a day off or a short day that has passed already, and start the old line again, or begin anew";

struct LedgerOptions {
    // First boundary; later boundaries double: K, 2K, 4K, ...
    std::uint64_t report_checkpoint_interval = kDefaultReportCheckpointInterval;
    // When true, a report checkpoint payload above 1 MiB is written into
    // its row in pieces and stored as a BLOB, so the
    // payload is never one string in memory. When false it is built as one
    // string and stored as TEXT, as in 1.13.0. Same bytes and hash either way.
    // A first report above 1 MiB and large checkpoints built over it are
    // always written in pieces.
    bool stream_large_checkpoints = false;
};

class ReportByteSink; // report_spool.hpp
// Writes one report text to the sink in pieces: the same text at every call.
using ReportPayloadSource = std::function<void(ReportByteSink&)>;

enum class CheckpointFailureCode {
    missing_integrity,
    integrity_mismatch,
    previous_hash_mismatch,
    payload_hash_mismatch,
    invalid_payload,
    write_failed,
};

const char* checkpoint_failure_code_name(CheckpointFailureCode code) noexcept;

class CheckpointFailure final : public std::runtime_error {
public:
    CheckpointFailure(CheckpointFailureCode code, std::uint64_t cursor,
                      const std::string& message)
        : std::runtime_error(message), code_(code), cursor_(cursor) {}
    CheckpointFailureCode code() const noexcept { return code_; }
    std::uint64_t cursor() const noexcept { return cursor_; }

private:
    CheckpointFailureCode code_;
    std::uint64_t cursor_;
};

enum class CheckpointWriteFailureReason { budget, build, io };
const char* checkpoint_write_failure_reason_name(CheckpointWriteFailureReason reason) noexcept;

struct CheckpointDiagnostic {
    CheckpointFailureCode code;
    std::uint64_t cursor = 0;
    std::string message;
    std::uint64_t count = 0;
    std::optional<CheckpointWriteFailureReason> reason = std::nullopt;
    std::uint64_t budget_count = 0;
    std::uint64_t build_count = 0;
    std::uint64_t io_count = 0;
};

struct ReportReadStats {
    std::uint64_t checkpoint_rows = 0;
    // Includes the report snapshot read to verify a checkpoint's witness.
    std::uint64_t delta_rows = 0;
};

// Pending deployment-policy decision; this release keeps both defaults unlimited.
inline constexpr bool service_requires_ledger_budget = false;
void validate_ledger_budget(bool service_enabled, std::uint64_t limit, bool unbounded);
#ifdef PINEFORGE_LIVE_LEGACY_TEST_API
void validate_ledger_budget(bool service_enabled, std::uint64_t limit, bool unbounded,
                            bool require_service_budget);
#endif

class LedgerBudgetExceeded : public coded<std::runtime_error> {
public:
    LedgerBudgetExceeded(std::uint64_t used, std::uint64_t requested, std::uint64_t limit);
    const std::uint64_t used;
    const std::uint64_t requested;
    const std::uint64_t limit;
};

struct Event {
    std::string id;
    std::string payload;
    std::optional<std::string> target_id = "default";
    std::string delivery_id;
};

struct StoredEvent : Event {
    std::uint64_t ordinal = 0; // Global outbox ordering, beginning at one.
    std::uint32_t attempts = 0;
};

struct RecordedInput {
    std::uint64_t index = 0; // Input ordering, beginning at zero.
    std::string canonical_json;
    std::string state_hash; // Decimal uint64; SQLite signed integers are insufficient.
    std::string report_json;
    std::vector<StoredEvent> events;
};

struct DeliveryAttempt {
    StoredEvent event;
    std::uint32_t attempt = 0;
    std::uint64_t started_at = 0;
    std::string request_id;
};

struct RequestedDelivery {
    StoredEvent event;
    std::uint64_t request_order = 0;
    std::string request_id;
};

struct DeliveryScan {
    StoredEvent event;
    bool unsent = false;
};

// An action that its target has never taken: none of its attempts was answered
// with 200 to 299. Or one that an open request sends once more, taken or not.
struct UndeliveredAction : StoredEvent {
    bool taken = false;
    bool unsent = false; // Not taken, and no attempt has finished: a run sends it by itself.
    std::uint64_t requests = 0; // Accepted requests for it that are open: a run sends it once for each of them.
    bool maybe_arrived = false; // An attempt was cut short or got no answer.
    std::uint64_t ended_at = 0; // The end of its last finished attempt, epoch ms.
    std::uint64_t http_status = 0; // The answer to that attempt, 0 for none.
};
// Told action by action, in their order. False ends it.
using UndeliveredVisitor = std::function<bool(const UndeliveredAction&)>;

// One process owns a ledger for its entire lifetime. All exceptions are fatal
// to an advanced in-memory strategy: recreate it and replay durable inputs.
// Payloads are opaque bytes and are never reserialized or changed on delivery.
class Ledger {
public:
    Ledger(const std::string& path, const std::string& deployment_identity,
           std::uint64_t max_bytes = 0, LedgerOptions options = {});
    Ledger(const std::string& path, const std::string& deployment_identity,
           LedgerOptions options);
    ~Ledger();
    Ledger(const Ledger&) = delete;
    Ledger& operator=(const Ledger&) = delete;
    Ledger(Ledger&&) = delete;
    Ledger& operator=(Ledger&&) = delete;

    std::uint64_t input_count() const;
    bool has_sent() const; // Has any order ever begun to leave from this ledger?
    std::uint64_t last_order() const; // The place of the newest one, 0 without any.
    std::uint64_t input_index(std::uint64_t ordinal) const; // Of the input that has brought this order.
    std::uint64_t report_cursor() const;
    std::optional<RecordedInput> input(std::uint64_t index) const;
    // Keep the immutable row alive through verify_report so it can use the
    // same bytes if the database still has the same version.
    std::shared_ptr<const RecordedInput> replay_input(std::uint64_t index) const;
    // A repeated index is accepted only if input, state and ordered events all
    // match the existing transaction byte for byte. No new identity is adopted.
    void commit_input(std::uint64_t index, const std::string& canonical_json,
                      std::uint64_t state_hash, const std::vector<Event>& events,
                      const std::string& report_json = {});
    void verify_report(std::uint64_t cursor, const std::string& report_json,
                       const std::function<std::string()>& legacy_report = {});
    // verify_report(0, text) for a text that arrives in pieces: the same row
    // bytes, digest and refusals. The text is compared and hashed in pieces. Up
    // to 1 MiB it is stored as TEXT, above that in pieces, as a BLOB.
    void verify_first_report(const ReportPayloadSource& report,
                             const std::function<std::string()>& legacy_report = {});
    // The newest checkpoint up to `target`. A run that was loaded stands behind `loaded` inputs
    // and plays none of them again. A checkpoint of these is of no use to it and is not read.
    std::optional<std::uint64_t> verified_report_checkpoint(std::uint64_t target,
                                                            std::uint64_t loaded = 0) const;
    void verify_report_checkpoint(std::uint64_t cursor, const std::string& report_json) const;
    void verify_report_checkpoint(std::uint64_t cursor, const ReportPayloadSource& report) const;
    // Startup retry after replay has populated legacy reports or digests.
    void checkpoint_recovered_report(std::uint64_t cursor) noexcept;
    std::optional<CheckpointDiagnostic> checkpoint_diagnostic() const;

#ifdef PINEFORGE_LIVE_LEGACY_TEST_API
    void set_byte_budget(std::uint64_t max_bytes);
    std::optional<StoredEvent> pending_event() const;
    std::uint64_t pending_count(std::uint64_t* steps = nullptr) const;
    // Persist the attempt before sending. A crash leaves an unacknowledged
    // attempt; the receiver must deduplicate using the immutable event id.
    void begin_delivery(const std::string& event_id);
    void record_delivery_failure(const std::string& event_id,
                                 const std::string& error_category);
    void acknowledge(const std::string& event_id);
#endif
    void bind_routing(const std::string& document);
    std::vector<StoredEvent> unsent_events(std::uint64_t after, std::size_t limit = 256) const;
    std::optional<DeliveryScan> next_delivery_event(std::uint64_t after,
                                                   std::uint64_t* steps = nullptr) const;
    DeliveryAttempt start_attempt(const StoredEvent& event, std::uint64_t started_at,
                                  const std::string& request_id = {});
    void finish_attempt(const DeliveryAttempt& attempt, std::uint64_t ended_at,
                        long http_status, bool success, const std::string& error);
    std::uint64_t unsent_count(std::uint64_t* steps = nullptr) const;
    void visit_undelivered(const std::string& target, std::uint64_t from,
                           const UndeliveredVisitor& visit) const;
    std::string delivery_metrics_json(std::uint64_t now, std::uint64_t* steps = nullptr) const;
    std::uint64_t request_redelivery(const std::string& request_id, const std::string& target,
                                     std::uint64_t from, bool failed_only);
    std::optional<RequestedDelivery> next_redelivery_event(std::uint64_t request_order,
                                                          std::uint64_t after) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class LedgerView {
public:
    explicit LedgerView(const std::string& path);
    ~LedgerView();
    LedgerView(const LedgerView&) = delete;
    LedgerView& operator=(const LedgerView&) = delete;
    std::string identity() const;
    std::string routing_document() const;
    std::vector<StoredEvent> actions_after(std::uint64_t after, std::size_t limit = 256) const;
    std::vector<StoredEvent> redelivery_events(const std::string& target,
                                              std::uint64_t from, bool failed_only) const;
    void visit_undelivered(const std::string& target, std::uint64_t from,
                           const UndeliveredVisitor& visit) const;
    bool has_sent() const;
    std::string status_json(std::uint64_t* steps = nullptr) const;
    std::string report_json(std::optional<std::uint64_t> cursor = std::nullopt,
                            ReportReadStats* stats = nullptr) const;
    std::string report_json_full(std::optional<std::uint64_t> cursor = std::nullopt,
                                 ReportReadStats* stats = nullptr) const;
    std::optional<CheckpointDiagnostic> checkpoint_diagnostic() const;
    std::uint64_t input_count() const;
    std::string report_delta_base_json(std::optional<std::uint64_t> cursor = std::nullopt,
                                       bool verify_full = false) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace pineforge::live

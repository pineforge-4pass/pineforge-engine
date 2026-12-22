#pragma once
// The TradingView market-admission observation journal: every field of
// `Configuration` is a strategy() declaration parameter and every event is a
// TradingView admission review, so this is source-layer state (the source-runtime extraction:
// moved from include/pineforge/market_admission.hpp, where no kernel
// translation unit consumed it). It is hashed through the source host's
// extension fold (src/source/pine_state_hash.cpp), never by the kernel.
#include <pineforge/order_birth.hpp>
#include <pineforge/detail/scratch_readback.hpp>
#include <pineforge/detail/pinned_bytes.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pineforge::detail { class CommandScratchStore; }

namespace pineforge::admission {
inline namespace market_admission_v2 {
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
enum class CommandKind : int64_t { Entry, Raw, Cancel, CancelAll };
enum class Outcome : int64_t {
    Admitted, NoAdmission, IgnoredTradingWindow, IgnoredIntradayLoss,
    RejectedIntradayCap, RejectedFrozenMarketCap, RejectedAffordability,
    RejectedPricedCap, OpeningRejectedReductionAdmitted, CancelCompleted
};
enum class Checkpoint : int64_t { DefaultGross, ExplicitPair, TerminalGross };

// Immutable observed configuration, not selectable compatibility profiles.
struct Configuration {
    bool process_on_close = false;
    bool calc_on_fills = false;
    bool magnifier = false;
    bool fill_recalculation = false;
    bool scheduler = false;
    int slippage = 0;
    int pyramiding = 0;
    int default_quantity_type = 0;
    double default_quantity_value = 0;
    double long_margin = 0;
    double short_margin = 0;
    double commission_value = 0;
    int commission_type = 0;
    double pointvalue = 1;
    double fx = 1;
    double quantity_step = 0;
    double mintick = 0;
    int risk_direction = 0;
    int loss_days_limit = 0;
    double drawdown_limit = 0;
    double intraday_loss_limit = 0;
    double position_limit = 0;
    bool fill_cap_active = false;
    bool risk_halted = false;
};
struct PriceRequest {
    double limit = absent;
    double stop = absent;
};
struct CurrentPrices {
    double limit = absent;
    double stop = absent;
    double trail_points = absent;
    double trail_price = absent;
    double trail_offset = absent;
};
struct SizingObservation {
    double quantity = absent;
    double equity = absent;
    double price = absent;
    double mark = absent;
    double fx = absent;
};
struct CommandObservation {
    uint64_t command = 0;
    CommandKind kind = CommandKind::Entry;
    OrderBirth birth;
    std::string id;
    double requested_quantity = absent;
    int quantity_type = -1;
    bool buy = false;
    PriceRequest prices;
    std::string oca_name;
    int oca_type = 0;
    Configuration configuration;
    int bar = -1;
    int placement_side = 0;
    int64_t placement_cycle = 0;
    double prior_close_quantity = 0;
    double held_quantity = 0;
    int held_entries = 0;
    double realized_equity = 0;
    double placement_equity = 0;
    double signal_close = absent;
    double quantized_fixed_quantity = absent;
    std::optional<SizingObservation> original_sizing;
    double explicit_equity = absent;
    double explicit_price = absent;
};
struct ReviewReceipt {
    uint64_t sequence = 0;
    Checkpoint checkpoint = Checkpoint::DefaultGross;
    int bar = -1;
    // Zero only for the batch review; per-order receipts name their origin.
    uint64_t target_command = 0;
};
struct SizingRevision {
    uint64_t sequence = 0;
    uint64_t cause_fill = 0;
    int bar = -1;
    uint64_t target_command = 0;
};

class Draft {
public:
    void bind(std::shared_ptr<const CommandObservation> observation);
    void reviewed(ReviewReceipt receipt);
    void sizing_revised(SizingRevision receipt);
    const std::shared_ptr<const CommandObservation>& observation() const { return observation_; }
    const std::optional<ReviewReceipt>& review() const { return review_; }
    const std::optional<SizingRevision>& sizing_revision() const { return sizing_revision_; }
private:
    std::shared_ptr<const CommandObservation> observation_;
    std::optional<ReviewReceipt> review_;
    std::optional<SizingRevision> sizing_revision_;
};
struct BookObservation {
    uint64_t incarnation = 0;
    int64_t priority = 0;
    int bar = -1;
    int type = 0;
    int placement_side = 0;
    // Raw requested direction captured with the physical book row. This is
    // needed to reconstruct a flat-born MARKET peer; placement_side is the
    // held position side and is FLAT for that peer.
    bool buy = false;
    std::string id;
    std::string oca_name;
    int oca_type = 0;
    OrderBirth birth;
    CurrentPrices prices;
    Draft draft;
};
struct CommandEvent {
    std::shared_ptr<const CommandObservation> observation;
    Outcome outcome = Outcome::NoAdmission;
    uint64_t admitted_incarnation = 0;
    std::vector<BookObservation> before;
    std::vector<uint64_t> removed;
};
// Actual resolution output kinds. No selector/member bit is retained.
enum class ResolutionKind : int64_t { Original, Rejected, PairedTransaction };
struct InstructionResolution {
    uint64_t incarnation = 0;
    ResolutionKind kind = ResolutionKind::Original;
    uint64_t peer_incarnation = 0;
    int64_t own_priority = 0;
    int64_t peer_priority = 0;
    double transaction_quantity = absent;
};
struct ReviewEvent {
    ReviewReceipt receipt;
    Configuration configuration;
    double open_price = absent;
    int position_side = 0;
    int64_t position_cycle = 0;
    std::vector<BookObservation> book;
    std::vector<BookObservation> reviewed;
    std::vector<InstructionResolution> resolutions;
    std::vector<uint64_t> causes;
};
struct SizingEvent {
    SizingRevision receipt;
    uint64_t incarnation = 0;
    SizingObservation before;
    SizingObservation after;
    double affordability_equity_before = absent;
    double affordability_equity_after = absent;
};
using Event = std::variant<CommandEvent, ReviewEvent, SizingEvent>;
using FieldValue = std::variant<uint64_t, int64_t, double, std::string>;
struct Field { std::string path; FieldValue value; };
using FieldVisitor = std::function<void(const Field&)>;
// Views live only through the callback. Text, including the empty string,
// starts at offset zero. length is the complete byte count, zero for scalars.
struct FieldPart {
    std::string_view path;
    std::variant<uint64_t, int64_t, double, std::string_view> value;
    std::size_t offset = 0, length = 0;
};
using PartVisitor = std::function<void(const FieldPart&)>;
void visit_draft(const Draft&, std::size_t window_bytes, const PartVisitor&);
void reflect(const Draft& value, const std::string& path, const FieldVisitor& visit);
void reflect(const Event& value, const std::string& path, const FieldVisitor& visit);

class JournalRecordSource final : public detail::ScratchByteSource {
public:
    explicit JournalRecordSource(const Event&) noexcept;
    std::uint64_t size() const noexcept override { return length_; }
    detail::ScratchStatus read(std::uint64_t, detail::ScratchBuffer) const noexcept override;
private:
    const Event* event_;
    std::uint64_t length_ = 0;
    std::uint64_t rows_ = 0;
    detail::ScratchStatus status_ = detail::ScratchStatus::ok;
    // Resume at a field boundary. Only Event has arrays (at most four);
    // BookObservation/Draft/CommandObservation contain no nested arrays.
    mutable std::uint64_t next_offset_ = 0;
    mutable std::uint64_t next_row_ = 0;
    mutable std::array<std::uint64_t, 4> array_elements_{};
    mutable std::array<std::uint64_t, 4> array_rows_{};
};
JournalRecordSource encode_journal_record(const Event&) noexcept;
detail::ScratchStatus decode_journal_record(const detail::ScratchByteSource&,
    detail::ScratchBuffer, Event&);
detail::ScratchStatus visit_journal_record(const detail::ScratchByteSource&,
    detail::ScratchBuffer, const PartVisitor&);
class Journal;
void bind_journal_codec(Journal&, detail::CommandScratchStore&);
detail::ScratchStatus append_journal_record(Journal&, const detail::ScratchByteSource&) noexcept;
const detail::ScratchReadback& journal_readback(const Journal&);

class Allocation;
class Journal {
public:
    // The retired window's fold, not a second event history. The rejection
    // bar is an index into the same folded observations, for the command gate.
    struct Prefix {
        std::size_t count = 0;
        uint64_t digest = 1469598103934665603ULL;
        uint64_t last_sequence = 0;
        int last_rejected_command_bar = -1;
    };
    Journal() noexcept;
    explicit Journal(std::size_t admission_cache_bytes);
    ~Journal();
    Journal(const Journal& other);
    Journal& operator=(const Journal& other);
    Journal(Journal&& other);
    Journal& operator=(Journal&& other);
    // Raw allocations must be appended or abandoned. Production producers use
    // reserve() so failed construction/unwinding abandons the unfinished event.
    uint64_t next_sequence();
    Allocation reserve();
    void abandon(uint64_t sequence) noexcept;
    void append(Event event);
    // The caller owns this diagnostic snapshot. Walks use visit_events.
    std::vector<Event> events() const;
    // Each retained record starts with event.kind. No snapshot is installed.
    void visit_events(std::size_t window_bytes, const PartVisitor&) const;
    std::size_t resident_events() const noexcept { return events_.size(); }
    std::size_t resident_sequences() const noexcept { return outstanding_sequences_.size(); }
    uint64_t sequence_frontier() const { return next_sequence_; }
    void reset();
    // Keep actual causes still referenced by history, instructions or settlement.
    void retain(const std::vector<uint64_t>& sequences);
    void reflect(const std::string& path, const FieldVisitor& visit) const;
    const Prefix& retired_prefix() const { return retired_prefix_; }
    std::size_t event_count() const;
    bool has_unfinished_events() const {
        return active_allocations_ != 0 || outstanding_count_ != 0;
    }
    // Explicit diagnostic projection, like the native Full event observer.
    // Install before a run; keeps original reflection paths for tools which
    // deliberately inspect every event. Execution and hash bytes are equal
    // under both storage policies. Ordinary hosts always use the window.
    void retain_full_observation_history();
    // Called only at a completed script-bar boundary, after every retained
    // event has entered the fold and no producer can insert before it.
    void retire_prefix(std::size_t count, uint64_t digest, uint64_t last_sequence);
    // Current continuation, read fieldwise without an owning event snapshot.
    // Filtering requires a validated nonzero prefix and an unchanged rejection
    // gate before its surviving tail can be refolded. Only reset starts a new
    // lifetime.
    Prefix folded_window() const;
    int last_rejected_command_bar() const;
private:
    friend class Allocation;
    friend void bind_journal_codec(Journal&, detail::CommandScratchStore&);
    friend detail::ScratchStatus append_journal_record(Journal&,
        const detail::ScratchByteSource&) noexcept;
    friend const detail::ScratchReadback& journal_readback(const Journal&);
    struct CodecState;
    std::unique_ptr<CodecState> codec_;
    void spill();
    void release_allocation(uint64_t sequence) noexcept;
    uint64_t next_sequence_ = 1;
    uint64_t active_allocations_ = 0;
    uint64_t outstanding_count_ = 0;
    std::vector<uint64_t> outstanding_sequences_;
    std::vector<Event> events_; // resident only until spill
    Prefix retired_prefix_;
    mutable Prefix folded_window_;
    mutable bool fold_valid_ = false;
    mutable bool filtered_ = false;
    // Derived on successful append; sequence order, not the greatest bar.
    struct RejectionGate {
        uint64_t sequence = 0;
        int bar = -1;
        bool valid = true;
    };
    mutable RejectionGate rejection_gate_;
    // Observation-only configuration, persistent across reset like recording;
    // not independent broker state and deliberately absent from the fold.
    bool retain_full_observation_history_ = false;
};
// Ephemeral ownership of an unfinished event. Completed/reclaimed IDs cannot
// be re-created by keeping this handle: append consumes the journal allocation.
class Allocation {
public:
    Allocation(const Allocation&) = delete;
    Allocation& operator=(const Allocation&) = delete;
    Allocation(Allocation&& other) noexcept;
    Allocation& operator=(Allocation&&) = delete;
    ~Allocation() noexcept;
    uint64_t sequence() const { return sequence_; }
private:
    friend class Journal;
    Allocation(Journal& journal, uint64_t sequence) noexcept
        : journal_(&journal), sequence_(sequence) {}
    Journal* journal_;
    uint64_t sequence_;
};
// Ephemeral call frame; only its completed immutable record enters the journal.
class CommandCapture {
public:
    CommandCapture(Allocation allocation, CommandObservation input, std::vector<BookObservation> before,
                   std::function<void(CommandEvent)> complete);
    CommandCapture(Allocation, CommandObservation, std::vector<BookObservation>,
                   std::function<void(CommandEvent)>, std::size_t payload_bytes);
    std::size_t resident_bytes() const;
    CommandCapture(const CommandCapture&) = delete;
    CommandCapture& operator=(const CommandCapture&) = delete;
    ~CommandCapture() noexcept(false);
    const CommandObservation& input() const { return input_; }
    void outcome(Outcome outcome) { outcome_ = outcome; }
    void bind(Draft& draft, std::optional<SizingObservation> sizing,
              double explicit_equity, double explicit_price);
private:
    Allocation allocation_;
    CommandObservation input_;
    std::vector<BookObservation> before_;
    Outcome outcome_ = Outcome::NoAdmission;
    std::function<void(CommandEvent)> complete_;
    detail::PinnedBytes pins_;
};
class ReviewCapture {
public:
    ReviewCapture(Allocation allocation, ReviewEvent event,
                  std::function<void(ReviewEvent)> complete);
    ReviewCapture(Allocation, ReviewEvent, std::function<void(ReviewEvent)>, std::size_t payload_bytes);
    std::size_t resident_bytes() const;
    ReviewCapture(const ReviewCapture&) = delete;
    ReviewCapture& operator=(const ReviewCapture&) = delete;
    ~ReviewCapture() noexcept(false);
    ReviewReceipt receipt_for(const Draft& draft) const;
    void reject(uint64_t incarnation) {
        InstructionResolution result;result.incarnation=incarnation;result.kind=ResolutionKind::Rejected;
        append(result);
    }
    InstructionResolution transaction(uint64_t incarnation,uint64_t peer,int64_t priority,
                                      int64_t peer_priority,double quantity) {
        InstructionResolution result{incarnation,ResolutionKind::PairedTransaction,peer,priority,peer_priority,quantity};
        append(result);return result;
    }
private:
    Allocation allocation_;
    ReviewEvent event_;
    std::function<void(ReviewEvent)> complete_;
    void append(InstructionResolution);
    std::size_t allowance_ = 0, fixed_bytes_ = 0;
    detail::PinnedBytes pins_;
};
std::vector<Field> fields(const Draft& draft);
uint64_t read_unsigned(const std::vector<Field>& fields, const std::string& path);
int64_t read_integer(const std::vector<Field>& fields, const std::string& path);
double read_double(const std::vector<Field>& fields, const std::string& path);
std::string read_string(const std::vector<Field>& fields, const std::string& path);
uint64_t sequence(const Event& event);
} // inline namespace market_admission_v2
} // namespace pineforge::admission
namespace pineforge { using MarketAdmissionDraft = admission::Draft; using MarketAdmissionJournal = admission::Journal; }

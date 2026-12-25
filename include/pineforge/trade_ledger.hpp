#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <pineforge/lent_text.hpp>

namespace pineforge {
struct CacheCapacity;
class LedgerCachePolicy;

struct Trade;
namespace detail { struct TradeLedgerStorageProbe; }
namespace report { class TradeSourceV1; }

// The 1.11 public layout change updates the shared engine epoch once.
// This SIDE source deliberately does not perform a separate local bump.
inline namespace engine_script_run_v23 {
class NativeStrategyHost;
class StrategyTrades;

// Exact global row space. base() is the publication/fold boundary; an
// unsealed exit-time group can have arbitrary length and cannot be retired.
// A kResidentRows descriptor window and an equally sized fixed byte tail of
// the string payload stay in memory. All four string payloads and all older
// mutable/sealed descriptors use the existing run-owned positional scratch
// files. In a run's shared file each of the two goes out when its place is
// full. A separate, budgeted read cache retains numeric records and up to
// kCacheStringBytes of decoded string bytes per row. A size that somebody sets
// is a fixed byte allowance with associative eviction, independent of retained
// history. A run without one keeps the newest rows and as many more as its
// readers come back to, up to the most that it may take (set_cache_auto).
// Wider rows retain their numeric records in the cache and use scratch only
// for string reads.
// Owning Trade values still belong to readers.
//
// Reads own their values. No reference or contiguous pointer into an
// evictable page escapes. The rows that Front counts are in no such page:
// their texts are lent where they lie. Iteration visits [base(),size()) as before, now
// by value; read()/visit()/previous() also read the sealed history, except
// when a sink run explicitly admits physical history retirement.
class TradeLedger {
public:
    using size_type = std::size_t;
    using value_type = Trade;
    // The fixed descriptor width is part of the ledger I/O contract. The
    // implementation asserts it against State::Record after that private
    // storage type is complete.
    static constexpr size_type kRecordBytes = 216;
    static constexpr size_type kResidentRows = 64;
    // ledger_cache_max_bytes bounds optional hot storage. Each entry contains a
    // 216-byte numeric/extent record, a global key and generation/flags,
    // and exactly 128 inline string bytes (all four strings combined).
    // String validity, short-ID length and replacement rank share the generation
    // word; no separate replacement directory exists. On 64-bit targets:
    // 216 + 16 + 128 = 360 bytes, with no additional alignment padding.
    // Byte allowances include both entries and the private page directory.
    // No per-entry heap allocation or growing offset/string directory.
    static constexpr size_type kCacheStringBytes = 128;
    static constexpr size_type kLedgerEntryBytes =
        kRecordBytes + 2 * sizeof(size_type) + kCacheStringBytes;
    static constexpr size_type kCachePageSlots = 256;
    static constexpr size_type kCacheWays = 4;
    // Provisional source candidate; measurement/disposition must freeze it.
    static constexpr size_type kDefaultLedgerCacheMaxBytes = 67108864;
    static constexpr size_type kDefaultMaterializedCacheBytes = 64 * 1024;
    // Existing explicit row-setting geometry/range, not the default byte cap.
    static constexpr size_type kDefaultCacheRows = 65536;
    static constexpr size_type kMaxCacheRows = 1048576;
    static constexpr size_type cache_capacity_bytes(size_type rows) noexcept {
        return rows * kLedgerEntryBytes
            + (rows / kCachePageSlots + (rows % kCachePageSlots != 0)) * sizeof(void*);
    }
    // Retry arithmetic is shared by directory/page failures. A failure at zero
    // first becomes eligible at one; an unrepresentable doubling never retries.
    static constexpr bool cache_retry_population_reached(
            size_type failed, size_type population) noexcept {
        return failed == 0 ? population != 0
            : failed <= std::numeric_limits<size_type>::max() / 2
                && population >= failed * 2;
    }
    // Sole byte-to-row conversion, shared by the host and standalone setters.
    static size_type cache_rows_for_capacity(CacheCapacity capacity) noexcept;
    // Compatibility constant for an explicitly selected legacy sink row cap.
    // Omitted sink/array policies both use kDefaultLedgerCacheMaxBytes instead.
    static constexpr size_type kSinkCacheRows = kDefaultCacheRows;
    using Visitor = std::function<bool(size_type, const Trade&)>;

    class const_iterator {
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = Trade;
        using difference_type = std::ptrdiff_t;
        using reference = Trade;
        using pointer = void;
        const_iterator() = default;
        Trade operator*() const;
        const_iterator& operator++() { ++index_; return *this; }
        const_iterator operator++(int) { auto old = *this; ++*this; return old; }
        bool operator==(const const_iterator& other) const {
            return ledger_ == other.ledger_ && index_ == other.index_;
        }
        bool operator!=(const const_iterator& other) const { return !(*this == other); }
    private:
        friend class TradeLedger;
        const_iterator(const TradeLedger* ledger, size_type index)
            : ledger_(ledger), index_(index) {}
        const TradeLedger* ledger_ = nullptr;
        size_type index_ = 0;
    };
    using iterator = const_iterator;

    TradeLedger();
    explicit TradeLedger(size_type cache_rows);
    explicit TradeLedger(CacheCapacity capacity);
    // Preserve omission intent instead of implicitly converting AUTO to bytes.
    explicit TradeLedger(const LedgerCachePolicy& policy);
    ~TradeLedger();
    TradeLedger(const TradeLedger&);
    TradeLedger& operator=(const TradeLedger&);
    TradeLedger(TradeLedger&&);
    TradeLedger& operator=(TradeLedger&&);

    // Bind before the first spill. No mapping or in-memory offset directory.
    void set_scratch_directory(const std::string&);
    const std::string& scratch_directory() const;
    // Configure before the first append/spill; clear() preserves policy intent.
    // At most so many bytes, taken as readers need them. A run has this when nobody has set a size for its
    // ledger: up to the provisional default, or up to the ledger's share of one limit for all stores. It keeps
    // the newest rows, three pages of them at first, and two pages of older rows for a reader who passes by.
    // One who walks again over rows that had to go gets all pages from there on kept; one who time and again
    // reads further back than what stays gets twice as many. No row that is kept moves for that. Where there
    // isn't room for these five pages, rows fill what there is, as with a size that somebody sets.
    void set_cache_auto(size_type most = kDefaultLedgerCacheMaxBytes);
    // Inclusive bytes for entry payload, tags, packed replacement ranks and
    // the directory. All size_type values [0,SIZE_MAX] are valid. Zero or less
    // than one complete entry+pointer bypasses; otherwise round down to the
    // largest fitting row geometry. There is no legacy row ceiling here.
    // Geometry is fixed until clear/reconfiguration; pages allocate lazily.
    // Failed optional allocations retain old hits and retry only after the
    // retained population doubles since the failed attempt. No value/history
    // limit is introduced. Configuration is frozen after append/spill.
    void set_ledger_cache_max_bytes(size_type bytes);
    size_type ledger_cache_max_bytes() const;
    // The row constructor/setter always select a finite budget. Zero bypasses
    // the decoded cache. Optional table/page allocation failure selects
    // backing reads for this ledger without retrying the failed allocation.
    // Valid rows: [0,1048576]; invalid/late settings throw a coded
    // std::invalid_argument (setting_rejected, reason value_above_maximum
    // or frozen). Legacy initial geometry: 65,536; maximum: 1,048,576.
    // On 64-bit targets, entries plus the page directory cost 23,595,008 B
    // at 65,536 rows and 377,520,128 B at maximum, plus the fixed base.
    void set_cache_rows(size_type rows);
    // Standalone inclusive byte allowance for entries plus owning pointers.
    // Selects the largest row cap that fits, without the legacy row ceiling;
    // allowances below one entry plus one pointer bypass. The host policy
    // uses this same conversion, with the existing row-setting ceiling.
    // Frozen after the first append/spill.
    void set_cache_capacity(CacheCapacity capacity);
    size_type cache_rows() const;
    // Accounted storage: sizeof(TradeLedger)+sizeof(State)+rows*kLedgerEntryBytes
    // + ceil(rows/256)*sizeof(void*). Excludes allocator overhead, scratch/OS pages,
    // configured directory strings, returned owning Trades and the explicit
    // materialize() cache. Validates the same row range as the setter.
    static size_type resident_cache_bytes(size_type rows);
    // Actual allocation: fixed base + ceil(cache_rows()/256) owning pointers
    // after first read + min(256,cache_rows()-256*p)*kLedgerEntryBytes per page p.
    // Placement follows the row count: up to cache_rows() rows, row n owns slot n (one way);
    // with more rows, four-way sets (a final partial set is permitted) use bounded rank
    // replacement. A crossing drops the cached rows, keeps the pages. Writes only fill an
    // existing cache; no rebuild or coexisting allocation. Retirement may release every hot page,
    // so a ledger that gives its rows up caches a new row only when it leaves the window of
    // descriptors before anybody has read it.
    // After set_cache_auto() all pages are whole. Row n lies in the page of its number, and only the
    // newest pages and up to two older ones are here at a time, never more than the size allows.
    // The fixed base (with the zero-row read workspace), directory and entry pages count once.
    size_type cache_resident_bytes() const;
    enum class CacheBypassReason : std::uint32_t { none, allocation_failed };
    struct CacheStats {
        std::uint64_t allocation_bypass_count = 0;
        CacheBypassReason bypass_reason = CacheBypassReason::none;
        std::uint64_t allocation_attempt_count = 0;
        std::uint64_t hot_hit_count = 0, cold_miss_count = 0;
        std::uint64_t lookup_probe_count = 0;
        std::uint64_t descriptor_read_count = 0, descriptor_read_bytes = 0;
        std::uint64_t string_read_count = 0, string_read_bytes = 0;
        size_type failed_population = 0;
        bool allocation_retry_blocked = false;
    };
    // Every real failed optional allocation increments the failure count and
    // diagnostics sink; every attempt is separately observable. Counters
    // saturate at UINT64_MAX. Representability does not fabricate a failure.
    // Explicit finite legacy policies retain sticky allocation bypass.
    // The byte-bound/default path retries on population doubling. Rewind does
    // not reset that threshold. Copy starts fresh; clear starts fresh.
    bool cache_allocation_failed() const noexcept;
    CacheStats read_cache_stats() const noexcept;
    // Occupied decoded entries only; separate from resident_size()'s legacy
    // descriptor/materialization accounting.
    size_type cache_size() const;
    void clear();
    void reserve(size_type);
    size_type size() const { return state_.front().end; }
    size_type base() const;
    // Cached fixed descriptors plus explicitly materialized legacy values.
    // No retained string payload belongs to the normal descriptor window.
    size_type resident_size() const;
    size_type resident_base() const;
    bool empty() const { return size() == 0; }

    // read()/at()/[] span the retained source, including sealed rows on a
    // non-retiring ledger. An explicitly retiring ledger refuses reads below
    // base() with a coded std::logic_error (engine_invariant).
    // Writers still reject sealed rows below the publication boundary.
    // Hits allocate only the owning strings already required by read().
    // A miss reads at most one direct-addressed ordinal descriptor and the
    // requested text bytes, with at most 128 B of packed small-text prefetch.
    // Associative eviction never scans/rebuilds history.
    // A caller's history loop still costs O(T), plus its requested text bytes.
    Trade read(size_type global) const;
    Trade operator[](size_type global) const;
    Trade at(size_type global) const;
    Trade back() const;
    // Same retained-row read contract as at(). numeric_at() returns every numeric field and flag
    // with empty strings, reading only the descriptor. shown_at() does so with the profit that the
    // report shows. entry_id_at() returns only that string and shares the field read cache.
    Trade numeric_at(size_type global) const;
    Trade shown_at(size_type global) const;
    std::string entry_id_at(size_type global) const;
    // Pine field reads use the same check(global) as at(). A numeric
    // hit reads the Record from its private cache entry without
    // constructing a Trade or owning string. A string hit constructs only
    // the requested string from its packed bytes.
    // Misses retain the numeric record and all strings fitting the allowance.
    double pnl_at(size_type global) const;
    double pnl_pct_at(size_type global) const;
    double commission_at(size_type global) const;
    std::int32_t entry_bar_index_at(size_type global) const;
    std::int32_t exit_bar_index_at(size_type global) const;
    std::uint64_t entry_incarnation_at(size_type global) const;
    double entry_price_at(size_type global) const;
    double exit_price_at(size_type global) const;
    std::int64_t entry_time_at(size_type global) const;
    std::int64_t exit_time_at(size_type global) const;
    double qty_at(size_type global) const;
    double max_runup_at(size_type global) const;
    double max_drawdown_at(size_type global) const;
    bool is_long_at(size_type global) const;
    std::string entry_comment_at(size_type global) const;
    std::string exit_comment_at(size_type global) const;
    std::string exit_id_at(size_type global) const;
    // Same checked retained-row contract as the owning text getters. Compare
    // exact bytes (including NUL); empty fields equal an empty rhs. Return a
    // plain bool: no pointer escapes. Warm reads allocate no owning strings;
    // oversized text uses fixed stack chunks and consumes the whole extent,
    // even on mismatch, so later I/O errors propagate. As with existing const
    // reads, all access to the same ledger requires external synchronization.
    bool entry_id_equals(size_type global, std::string_view rhs) const;
    bool exit_id_equals(size_type global, std::string_view rhs) const;
    bool entry_comment_equals(size_type global, std::string_view rhs) const;
    bool exit_comment_equals(size_type global, std::string_view rhs) const;
    void replace(size_type global, const Trade&);
    void modify(size_type global, const std::function<void(Trade&)>&);
    // Bulk row edits refold the percentages once, at publication. Call
    // finish_replacements() before appending, resizing, sealing, copying,
    // or reading aggregates. Lookup of individual rows stays available.
    void replace_deferred(size_type global, const Trade&);
    void finish_replacements();

    /// Append at the logical global end (3.4:613-616).
    void push_back(const Trade& trade);
    void push_back(Trade&& trade);
    // Keep the fees still held at this close for later amendments.
    void push_back(const Trade& trade, double outstanding);

    // A rewind can cross the resident window, but not the published base.
    void resize(size_type global_end);

    const_iterator begin() const;
    const_iterator end() const;
    void visit(size_type first, size_type end, const Visitor&) const;
    // Initialize cursor=size(); each success decrements it and returns that
    // global index's exact row, newest resident first and then scratch.
    // Independent cursors may interleave and retain the returned values.
    bool previous(size_type& cursor, Trade& value) const;

    // Set before appending. Evict the oldest copy first. Zero or a row
    // larger than the allowance uses only the current result slot.
    void set_materialized_cache_bytes(size_type bytes);
    // A borrowed row is valid until the next ledger read. Copy it or use
    // read() to keep it longer. Execution and reports use owning reads.
    const Trade& materialize(size_type global) const;

    // Published C strings live until the next run, independently of eviction.
    enum class ReportText { EntryId, EntryComment, ExitId, ExitComment };
    // A presentation is either a constant or a prefix and a slice of one
    // ledger field. All views name static text, never a temporary row.
    struct TextProjection {
        ReportText field;
        std::string_view prefix{};
        size_type skip = 0;
        bool literal = false;
        std::string_view empty_prefix{};
    };
    using ProjectText = TextProjection (*)(const TradeLedger&, size_type, ReportText);
    void set_text_projection(ProjectText project);
    static const char* report_text(const NativeStrategyHost& engine, int index, ReportText field);

    // Publication still requires a sink and streamable policy, returned
    // applied notifications, finalized phase/money folds and old exit times.
    // Keep the last exit-time block, its predecessor and a short-seed opening
    // that can still be relabelled. The publisher writes T and advances the
    // report folds before moving this boundary; seal saves the percentage
    // fold at the new base before releasing any row storage.
    // Those predicates may pin every row; physical eviction is independent.
    // Historical bytes remain readable unless the engine admitted retirement
    // from an explicit no-history generated-module capability.
    void seal(size_type global_end);

    // Signed-index comparisons: an index outside [0,size()) compares as empty.
    // Valid indices keep the checked retained-row contract of *_equals.
    bool entry_id_matches(int index, std::string_view rhs) const;
    bool exit_id_matches(int index, std::string_view rhs) const;
    bool entry_comment_matches(int index, std::string_view rhs) const;
    bool exit_comment_matches(int index, std::string_view rhs) const;

private:
    friend class StrategyTrades;
    friend class NativeExecutionConsumer;
    friend class NativeStrategyHost;
    friend struct detail::TradeLedgerStorageProbe;
    struct State;
    // The exit time of a row where it lies, without a decoded copy.
    std::int64_t seal_time(size_type global) const;
    // A row on its way into the report, which wants each one once. A ledger that gives its rows
    // up or that nobody has given a size reads it where it lies and keeps no decoded copy.
    Trade report_row(size_type global) const;

    struct CloseFacts {
        std::uint64_t closes_before_entry : 56;
        std::uint64_t cause : 3;
        std::uint64_t exit_intent : 2;
        std::uint64_t is_long : 1;
        std::uint64_t exit_from_bracket : 1;
        std::uint64_t open_at_end : 1;
    };
    // A row without its texts, as it lies in the window and in the file. Who closes a lot
    // fills it once, and only a reader has a Trade made of it. Until the row is booked its
    // texts belong to the live lot and the current fill. No field has a default: room for
    // the rows of a large fill is made without writing to it.
    struct Numbers {
        std::int64_t entry_time, exit_time;
        double entry_price, exit_price, qty, pnl, pnl_pct;
        std::int32_t entry_bar_index, exit_bar_index;
        double max_runup, max_drawdown, commission;
        std::uint64_t entry_incarnation;
        CloseFacts close;
        double entry_commission, exit_commission;
        // The result of all rows with this one, and the entry fees still held behind it.
        double cumulative_pnl, outstanding;
        double sampled_max_runup_pct, sampled_max_drawdown_pct;
    };
    static Numbers numbers_of(const Trade& row, double outstanding = 0.0) noexcept;
    static Trade trade_of(const Numbers& numbers);
    // The numbers of a row for a caller whose index need not be a row's: then null. The same
    // refusals as at(), and good until the ledger is read again or changes.
    const Numbers* numbers(int index) const;

    struct StringExtent { std::uint64_t offset = 0, length = 0; };
    // A row as its file has it: its numbers, and where its texts lie among those of all rows.
    struct Record : Numbers {
        StringExtent entry_id, entry_comment, exit_comment, exit_id;
    };
    // Packed owning string bytes, rather than std::strings whose capacities
    // could exceed the advertised bound. Record retains exact numeric bits
    // and four string lengths; offsets remain scratch-only metadata.
    struct CacheEntry {
        Record record{};
        size_type global = 0, generation = 0;
        std::array<char, kCacheStringBytes> strings{};
        // Bits 0..7: strings_valid and min(entry_id.length,127) << 1.
        // Bits 8..9: bounded replacement rank. Generations step by 1024.
        [[gnu::always_inline]] bool strings_valid() const { return (generation & size_type{1}) != 0; }
    };
    // One text of a row whose texts are valid. They lie one behind the other.
    [[gnu::always_inline]] static std::string_view text_in(const CacheEntry& entry, ReportText field) noexcept {
        const auto& row = entry.record;
        const char* text = entry.strings.data();
        auto length = row.entry_id.length;
        if (field != ReportText::EntryId) {
            text += length;
            length = row.entry_comment.length;
            if (field != ReportText::EntryComment) {
                text += length;
                length = row.exit_comment.length;
                if (field != ReportText::ExitComment) {
                    text += length;
                    length = row.exit_id.length;
                }
            }
        }
        return {text, static_cast<size_type>(length)};
    }

    // The hidden state begins with this, so that a script finds a row at hand without a call: it
    // may read every row on every bar.
    struct Front {
        size_type end = 0; // the number of rows
        // So many of the newest rows are at hand: each lies in the cache at its own number, and stays
        // there while a page of further rows is booked. So this falls to zero a page before the rows
        // no longer fit there one for one. Where only the newest pages are kept it never reaches back
        // to the first of these. Where rows are given up it is always zero.
        mutable size_type at_hand = 0;
        mutable CacheEntry** cache = nullptr; // the pages of rows
        size_type direct_trades = 0; // rows the host booked itself; their count travels with the rows
    };
    // Owns the hidden state.
    class Hidden {
        Front* front_;

    public:
        explicit Hidden(std::unique_ptr<State> state) noexcept;
        ~Hidden();
        Hidden(const Hidden&) = delete;
        Hidden& operator=(const Hidden&) = delete;
        void swap(Hidden& other) noexcept { std::swap(front_, other.front_); }
        const Front& front() const noexcept { return *front_; }
        inline State& operator*() const noexcept;
        inline State* operator->() const noexcept;
    };
    // An index below zero lies far behind the last row.
    [[gnu::always_inline]] bool at_hand(size_type row) const noexcept {
        const auto& front = state_.front();
        return front.end - 1 - row < front.at_hand;
    }
    // Reading one is no look into the cache, so the counters leave it out.
    [[gnu::always_inline]] const CacheEntry& row_at_hand(size_type row) const noexcept {
        return state_.front().cache[row / kCachePageSlots][row % kCachePageSlots];
    }
    // Sixteen visits at about 7 ns each give about 112 ns of lead time,
    // roughly two cache-miss latencies.
    static constexpr size_type kSendAhead = 16;
    // Who goes through all trades finds the next rows ready: this sends for the same part of a row
    // some places on. Behind a page's last row that names memory that isn't the ledger's, and to
    // ask for that does nothing.
    [[gnu::always_inline]] static void send_for_next(const void* part) noexcept {
#if defined(__GNUC__) || defined(__clang__)
        __builtin_prefetch(reinterpret_cast<const void*>(
            reinterpret_cast<std::uintptr_t>(part) + kSendAhead * sizeof(CacheEntry)));
#endif
    }
    // A text of any row that may be read: where it lies in a row at hand, else a copy.
    LentText lend(size_type global, ReportText field) const;
    // A row that was read, as the report shows it. A run can ask that a trade which closed at a price
    // of exactly 0 shows no profit; its row here keeps what it has made.
    Trade shown(Trade row) const;
    // Whether there is such a trade, so that the rows of the report leave a profit out.
    bool hides_a_profit() const noexcept;
    struct PercentFold {
        // Keep the signed list sum with the ordered percentage sums so a
        // seal or a rewind preserves the exact sequence of additions.
        double pnl_sum = 0.0, gains = 0.0, losses = 0.0;
        double all_sum = 0.0, win_sum = 0.0, loss_sum = 0.0;
        size_type all_count = 0, win_count = 0, loss_count = 0;
        size_type zero_closes = 0; // so many closed at a price of exactly 0
        void add(const Numbers& row) noexcept {
            add(row.pnl, row.pnl_pct);
            zero_closes += row.exit_price == 0.0;
        }
        // Without a jump: nobody can foretell whether the next row wins. No sum is ever
        // minus zero, so adding zero leaves it as it is.
        void add(double pnl, double pct) noexcept {
            const bool won = pnl > 0.0, lost = pnl < 0.0;
            pnl_sum += pnl;
            gains += won ? pnl : 0.0;
            losses += won ? 0.0 : pnl;
            all_sum += pct;
            win_sum += won ? pct : 0.0;
            loss_sum += lost ? pct : 0.0;
            ++all_count;
            win_count += won;
            loss_count += lost;
        }
    };
    const PercentFold& percent_fold() const;
    void rebuild_close_totals(size_type first_row);

    // A row's four texts, read where their owners keep them.
    struct Texts { std::string_view entry_id, entry_comment, exit_comment, exit_id; };
    // The place in the window where the next row will stay, for a caller that can build its
    // numbers there. append() then has nothing to copy. The ledger counts the row only once it
    // is appended. Null if a row with these texts has to go straight to its files.
    Numbers* room(const Texts& texts);
    void append(const Numbers& numbers, const Texts& texts);

    // Run-begin policy and non-public storage census; neither changes this
    // installed object's layout or the logical trade/hash representation.
    void set_history_retirement(bool);
    void release() noexcept;
    bool released() const noexcept;
    void check_not_released() const;
    template <class T>
    T unavailable_read(T fallback) const {
        check_not_released();
        return fallback;
    }
    // Legacy file/arena extents; a retained capability's fstat extent enters
    // the first slot once, with zero in the second. Never RSS/charge/blocks.
    std::array<std::uint64_t, 2> scratch_storage_bytes() const;
    // Private composition proposal, not a shipping resource/config default.
    // The supplier transfers one exclusively owned O_RDWR/CLOEXEC capability
    // of exactly extent bytes; copies/clear require a fresh distinct resource.
    // Extent and decoded-cache capacity are independent. No fallback or resize.
    using HistoryFactory = std::function<int(std::uint64_t)>;
    void bind_retained_history(HistoryFactory, std::uint64_t extent);
    // {declared extent, index bytes, payload bytes, pending/committed high water}.
    // Logical/reservation facts only; none is a resident-memory observation.
    std::array<std::uint64_t, 4> retained_history_bytes() const;
    std::unique_ptr<report::TradeSourceV1> retained_trade_source() const;
    class Source;
    Hidden state_;
};

} // inline namespace engine_script_run_v23
} // namespace pineforge

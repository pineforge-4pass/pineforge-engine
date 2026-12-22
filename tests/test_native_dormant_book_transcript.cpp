// Record existing eager behaviour through public interfaces for comparison
// with dormant matching, byte for byte, including callbacks and state hashes.
// Other test executables define PINEFORGE_DORMANT_BOOK_NO_MAIN when including
// this translation unit to share exactly the same transcript generator.
#include "../src/native_execution_consumer.hpp"
#include "native_match_book_fixture.hpp"
#include "native_order_full_fold.hpp"

#include <pineforge/native_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <exception>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// The dormant-join capability macro marks builds with the required adapters.
// Enable path-coverage assertions only when those interfaces are available.
#if defined(PINEFORGE_TEST_DORMANT_JOIN_REACHABLE) && !defined(PINEFORGE_TEST_DORMANT_BOOK_PATCHED)
#define PINEFORGE_TEST_DORMANT_BOOK_PATCHED 1
#endif

namespace dormant_test {
using namespace pineforge;
namespace no = pineforge::native_order;
constexpr std::size_t resident = 4096;
constexpr std::int64_t start = 1736121600000LL;

inline void require(bool value, const char* text) {
    if (!value) throw std::runtime_error(text);
}

struct Trace {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> words;
    void add(std::uint64_t tag, std::uint64_t value) { words.emplace_back(tag, value); }
    void print(const char* name) const {
        for (std::size_t i = 0; i < words.size(); ++i)
            std::printf("%s %zu %llu %016llx\n", name, i,
                        static_cast<unsigned long long>(words[i].first),
                        static_cast<unsigned long long>(words[i].second));
    }
};

inline void record_allowance(Trace& trace, std::uint64_t tag,
                             const no::Allowance& allowance) {
    trace.add(tag, allowance.index());
    if (const auto* units = std::get_if<no::AllowanceUnits>(&allowance)) {
        std::uint64_t initial = 0;
        std::uint64_t left = 0;
        std::memcpy(&initial, &units->initial, sizeof(initial));
        std::memcpy(&left, &units->left, sizeof(left));
        trace.add(tag + 1, units->point_ordinal);
        trace.add(tag + 2, initial);
        trace.add(tag + 3, left);
    } else if (const auto* all = std::get_if<no::AllowanceAllScope>(&allowance)) {
        trace.add(tag + 1, all->point_ordinal);
    } else if (const auto* deferred =
                   std::get_if<no::AllowanceDeferred>(&allowance)) {
        trace.add(tag + 1, deferred->point_ordinal);
    }
}

template <class Host>
void snapshot(Host& h, Trace& trace, std::uint64_t tag) {
    trace.add(tag, h.native_continuation_hash());
    full_fold::Fold f;
    const auto& core = h.consumer().request_core();
    f.u(core.live_size());
    for (const auto& row : core.live()) full_fold::fold(f, row);
    trace.add(tag + 1, f.h);
}

inline std::uint64_t trade_word(const Trade& t) {
    full_fold::Fold f;
    f.i(t.entry_time); f.i(t.exit_time);
    f.d(t.entry_price); f.d(t.exit_price); f.d(t.qty);
    f.d(t.pnl); f.d(t.pnl_pct); f.b(t.is_long);
    f.i(t.entry_bar_index); f.i(t.exit_bar_index);
    f.s(t.entry_id); f.s(t.entry_comment); f.s(t.exit_comment); f.s(t.exit_id);
    f.b(t.exit_from_bracket); f.d(t.max_runup); f.d(t.max_drawdown);
    f.d(t.commission); f.u(t.entry_incarnation); f.b(t.open_at_end); f.e(t.close_cause);
    return f.h;
}

template <class Host>
void finish(Host& h, Trace& trace) {
    trace.add(70, static_cast<std::uint64_t>(h.native_state().kind));
    trace.add(71, h.native_continuation_hash());
    trace.add(72, h.broker_state_hash());
    full_fold::Fold error;
    error.s(h.last_error());
    error.e(h.native_state().failure.code);
    error.e(h.native_state().failure.operation);
    trace.add(73, error.h);
    // Every retained market record, including every command payload member.
    full_fold::Fold record_prefix;
    const auto events = h.native_events(0);
    trace.add(74, events.size());
    for (const auto& row : events) {
        full_fold::Fold f;
        f.e(row.kind); f.u(row.ordinal);
        f.b(row.command.has_value());
        if (row.command) full_fold::fold(f, *row.command);
        f.b(row.driver.has_value());
        if (row.driver) {
            full_fold::fold(f, row.driver->coordinate);
            f.d(row.driver->raw_price);
            f.b(row.driver->sequence.has_value());
            if (row.driver->sequence) f.u(*row.driver->sequence);
            f.b(row.driver->matching); f.b(row.driver->excursion);
        }
        f.b(row.account.has_value());
        if (row.account) {
            f.u(row.account->ordinal); f.i(row.account->effective_time_ms);
            f.d(row.account->marked_equity); f.d(row.account->realized_balance);
            f.d(row.account->signed_units);
        }
        trace.add(75, f.h);
        record_prefix.u(f.h);
        trace.add(76, record_prefix.h);
    }
    const auto& core = h.consumer().request_core();
    trace.add(77, core.live_size());
    for (const auto& row : core.live()) {
        full_fold::Fold f;
        full_fold::fold(f, row);
        trace.add(78, f.h);
    }
    trace.add(79, static_cast<std::uint64_t>(h.trade_count()));
    for (int i = 0; i < h.trade_count(); ++i) trace.add(80, trade_word(h.get_trade(i)));
    trace.add(81, full_fold::core_value(core)); // Includes group/cohort receipts.
    for (const auto hash : h.recorded_hashes()) trace.add(82, hash);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    const auto& c = h.consumer();
    // Keep counters on stderr so they do not affect transcript comparisons.
    // The class-guard count records actual trigger/driver policy rejections.
    std::fprintf(stderr, "dormant matching counters joined=%llu scanned=%llu fast=%llu eager=%llu "
                 "projected=%llu woken=%llu grid=%llu class_guards=%llu exits=%llu\n",
                 static_cast<unsigned long long>(c.dormant_rows()),
                 static_cast<unsigned long long>(c.scanned_rows()),
                 static_cast<unsigned long long>(c.fast_points()),
                 static_cast<unsigned long long>(c.eager_points()),
                 static_cast<unsigned long long>(c.projected_reads()),
                 static_cast<unsigned long long>(c.wakes_by_price()),
                 static_cast<unsigned long long>(c.grid_points()),
                 static_cast<unsigned long long>(c.class_guard_failures()),
                 static_cast<unsigned long long>(c.fast_path_exits()));
#endif
}

inline no::Request remote(std::size_t i) {
    const bool buy = (i & 1) == 0;
    const auto kind = (i / 2) % 3;
    no::Request r{no::Transact{buy ? 1.0 : -1.0}, "remote", ""};
    const double low = 20.0 + static_cast<double>(i % 16) * 0.25;
    const double high = 200.0 + static_cast<double>(i % 16) * 0.25;
    if (kind == 0) r.trigger = no::Limit{buy ? low : high};
    else if (kind == 1) r.trigger = no::Stop{buy ? high : low};
    else r.trigger = no::StopLimit{buy ? high : low, buy ? high + 1 : low - 1};
    return r;
}

inline NativeRunSpec specification(bool grid = false) {
    NativeRunSpec s;
    s.identity = {"c3-dormant-transcript", 1};
    s.input_tf = "5"; s.script_tf = "5";
    s.tickerid = "TEST:DORMANT"; s.timezone = "UTC"; s.session = "24x7";
    s.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    s.initial_capital = 1.0e9; s.point_value = 1; s.account_fx = 1; s.price_tick = 0.25;
    s.event_retention = NativeEventRetention::Full;
    if (grid) s.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    return s;
}

inline std::vector<Bar> tape() {
    const double prices[][4] = {
        {100, 101, 100, 100}, {100, 101, 100, 100}, {100, 101, 100, 100},
        {98, 104, 97, 101}, {101, 105, 96, 100}, {100, 103, 95, 101},
        {102, 106, 94, 100}, {100, 103, 97, 101}
    };
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < std::size(prices); ++i)
        bars.push_back({prices[i][0], prices[i][1], prices[i][2], prices[i][3], 1,
                        start + static_cast<std::int64_t>(i) * 300000});
    return bars;
}

class Host : public NativeStrategyHost {
public:
    Host(std::uint64_t seed, bool prepared, bool enabled = true,
         bool callback_failure = false, bool cross_boundary = true)
        : rng_(seed), callback_failure_(callback_failure), cross_boundary_(cross_boundary) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    bool crossed_up = false;
    bool crossed_down = false;
    mutable bool ring_before = false;
    bool ring_after = false;
    std::size_t callback_commands = 0;

    NativeExecutionConsumer& consumer() {
        return as_native_consumer(execution_consumer());
    }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++bar_;
        snapshot(*this, trace, 10);
        if (bar_ == 1) {
            // No spill before the first resident batch has a chance to join.
            for (std::size_t i = 0; i < resident; ++i) {
                auto r = remote(i);
                // Two real winners surround victim's priority. They first
                // become reachable at the fourth bar's opening gap.
                if (i == 3999 || i == 4002) {
                    r = no::Request{no::Transact{1}, i == 3999 ? "ring-a" : "ring-b", ""};
                    r.trigger = no::Limit{99};
                }
                const auto handle = put(r);
                original_.push_back(handle);
                if (i == 4000) victim_ = handle;
            }
        } else if (bar_ == 2) {
            for (std::size_t i = resident; i < resident + 512; ++i) put(remote(i));
            crossed_up = consumer().request_core().book_spilled();
        } else if (bar_ == 3) {
            no::Request skip{no::Transact{1}, "skip", ""};
            skip.trigger = no::Limit{99.5};
            put(skip); // A refused t=0 match must leave the sweep able to reach later winners.
            no::Request later{no::Transact{1}, "later", ""};
            later.trigger = no::Limit{97.5};
            put(later); // First nonzero-t winner completes the sweep.
        } else if (bar_ == 4 && cross_boundary_) {
            for (std::size_t i = 0; i < 1024; ++i) note(cancel(original_[i]));
            crossed_down = consumer().request_core().live_size() < resident;
        } else if (bar_ == 5 && cross_boundary_) {
            for (std::size_t i = 0; i < 1024; ++i) put(remote(resident + 512 + i));
            require(consumer().request_core().book_spilled(),
                    "resident boundary: resubmission did not spill the book");
        }
        if (bar_ >= 5 && ring_after) churn();
        observe_dormancy();
    }

    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        const auto& label = e.definition->request.label;
        if (label == "ring-a") {
            require(e.cursor.t == 0, "spill watermark: first winner did not fill at t=0");
            // Mutate rows on both sides of the victim and force a spill
            // before the second notification reads the fresh allowance.
            note(cancel(original_[100]));
            auto changed = remote(4050);
            changed.trigger = no::Limit{99.25}; // A real wake/reprice into the remaining path.
            no::ReplaceOptions opts;
            opts.keep_handle = true;
            note(replace(original_[4050], changed, opts));
            for (std::size_t i = 0; i < 4; ++i) put(remote(9000 + i));
            callback_commands += 6;
            snapshot(*this, trace, 20);
            victim_rank_ = rank_of(victim_);
            read_all_interfaces(victim_rank_);
        } else if (label == "ring-b") {
            require(ring_before && e.cursor.t == 0, "spill watermark: second winner callback missing or not at t=0");
            const auto& core = consumer().request_core();
            const auto lookup_before = core.book_lookup_reads().rows;
            const auto held = core.hold_live(victim_);
            require(static_cast<bool>(held), "spill watermark: second callback lost the target row");
            const auto now = std::get<no::AllowanceUnits>(held->allowance);
            // The second winner follows the victim, so the sweep has now
            // reached it even if the callback moved it to backing storage.
            require(now.point_ordinal > before_allowance_.point_ordinal
                        && now.point_ordinal == e.cursor.point.ordinal,
                    "spill watermark: fresh decode did not reflect the advanced sweep");
            require(now.initial == before_allowance_.initial && now.left == before_allowance_.left,
                    "spill watermark: projected refresh changed initial or remaining units");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
            if (consumer().eager_points() == 0)
                require(core.book_lookup_reads().rows > lookup_before,
                        "spill watermark: second read did not decode a spilled row");
#else
            (void)lookup_before;
#endif
            trace.add(30, before_allowance_.point_ordinal);
            trace.add(31, now.point_ordinal);
            read_all_interfaces(victim_rank_);
            ring_after = true;
            note(cancel(original_[200]));
            no::ReplaceOptions opts;
            opts.retain_trigger_state = true;
            note(replace(original_[4060], remote(4060), opts));
            callback_commands += 2;
            snapshot(*this, trace, 22);
            if (callback_failure_) throw std::runtime_error("deliberate failure after spill watermark callbacks");
        } else {
            snapshot(*this, trace, 24);
        }
        observe_dormancy();
    }

    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        // The first winner has advanced the sweep up to its own priority.
        // The second is about to advance it past the intervening row.
        if (view.definition && view.definition->request.label == "ring-b"
            && view.phase == NativePrecommitPhase::Fill) {
            const auto held = NativeExecutionConsumer::bound(*this).request_core().hold_live(victim_);
            require(static_cast<bool>(held), "spill watermark: precommit lost the spilled row");
            before_allowance_ = std::get<no::AllowanceUnits>(held->allowance);
            require(before_allowance_.point_ordinal < view.cursor.point.ordinal,
                    "spill watermark: later priority refreshed before the second turn");
            ring_before = true;
        }
        // Definitions are public facts; Refuse is an actual host verdict.
        return view.definition && view.definition->request.label == "skip"
            ? NativePrecommitVerdict::Refuse : NativePrecommitVerdict::Admit;
    }

    void assert_fast_witness() {
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        const auto& c = consumer();
        require(saw_dormant_, "dormant path coverage: no row became dormant");
        require(c.fast_points() > 0, "dormant path coverage: no fast matching point ran");
        require(c.projected_reads() > 0, "dormant path coverage: no read projected a dormant row");
        require(c.wakes_by_price() > 0, "dormant path coverage: no price crossing woke a row");
        require(c.scanned_rows() > 0, "dormant path coverage: no active row was scanned");
        require(c.eager_points() == 0, "dormant path coverage: unquantized run used eager matching");
        require(c.grid_points() == 0, "dormant path coverage: unquantized run used a price grid");
#endif
    }

private:
    no::RequestHandle put(const no::Request& r) {
        const auto answer = submit(r);
        full_fold::Fold f;
        f.e(answer.status); f.u(answer.event_ordinal);
        full_fold::fold_optional(f, answer.handle);
        trace.add(40, f.h);
        require(answer.handle.has_value(), "spill watermark setup: valid request submission refused");
        return *answer.handle;
    }
    void note(const no::CancelResult& r) {
        full_fold::Fold f;
        f.e(r.status); f.u(r.event_ordinal);
        trace.add(41, f.h);
    }
    void note(const no::ReplaceResult& r) {
        full_fold::Fold f;
        f.e(r.status); f.u(r.event_ordinal);
        full_fold::fold_optional(f, r.successor);
        trace.add(42, f.h);
    }
    std::size_t rank_of(const no::RequestHandle& handle) {
        std::size_t rank = 0;
        for (const auto& row : consumer().request_core().live()) {
            if (row.handle() == handle) return rank;
            ++rank;
        }
        throw std::runtime_error("spill watermark lookup: target row absent from live view");
    }
    void read_all_interfaces(std::size_t rank) {
        const auto& core = consumer().request_core();
        full_fold::Fold f;
        const auto* found = core.find_live(victim_);
        require(found != nullptr, "spill watermark lookup: find_live missed the target row");
        full_fold::fold(f, *found);
        const auto held = core.hold_live(victim_);
        require(static_cast<bool>(held), "spill watermark lookup: hold_live missed the target row");
        full_fold::fold(f, *held);
        const auto& ranked = core.live_at(rank);
        require(ranked.handle() == victim_, "spill watermark lookup: live_at returned another row");
        full_fold::fold(f, ranked);
        // LiveView::back is the public path through private live_back.
        full_fold::fold(f, core.live().back());
        trace.add(32, f.h);
    }
    void churn() {
        // Fixed xorshift choices, with all replacement options exercised
        // deterministically rather than hoping one seed chooses them.
        const auto& core = consumer().request_core();
        for (int choice = 0; choice < 4; ++choice) {
            const auto rank = static_cast<std::size_t>(rng_.next() % core.live_size());
            const auto held = core.hold_live(core.live_at(rank).handle());
            require(static_cast<bool>(held), "replacement churn: held lookup lost the chosen row");
            auto r = held->request();
            if (auto* limit = std::get_if<no::Limit>(&r.trigger)) limit->price += 0.25;
            no::ReplaceOptions opts;
            opts.keep_handle = choice == 1;
            opts.retain_trigger_state = choice == 2;
            opts.keep_binding = choice == 3;
            note(replace(held->handle(), r, opts));
        }
    }
    void observe_dormancy() {
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        saw_dormant_ = saw_dormant_ || consumer().dormant_rows() > 0;
#endif
    }
    k3_book::Rng rng_;
    bool callback_failure_;
    bool cross_boundary_;
    bool saw_dormant_ = false;
    int bar_ = 0;
    std::vector<no::RequestHandle> original_;
    no::RequestHandle victim_;
    std::size_t victim_rank_ = 0;
    mutable no::AllowanceUnits before_allowance_{};
};

inline Trace run_fast(std::uint64_t seed, bool prepared, bool enabled = true,
                      bool fail_callback = false, bool grid = false) {
    Host h(seed, prepared, enabled, fail_callback);
    require(h.configure_native(specification(grid)).status == NativeSetupStatus::Applied,
            "spill watermark run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == (fail_callback ? NativeLifecycleKind::Failed
                                                  : NativeLifecycleKind::Completed),
            h.last_error().c_str());
    require(h.crossed_up && h.ring_before && h.ring_after && h.callback_commands > 0,
            "spill watermark run: spill, both callbacks or callback commands missing");
    if (!fail_callback) require(h.crossed_down, "resident boundary: cancellation did not shrink below resident capacity");
    // derived from the declared-tick rule: the index uses the same tick on both runs.
    if (enabled) h.assert_fast_witness();
    finish(h, h.trace);
    return std::move(h.trace);
}

// Compare mixed active paths using the existing xorshift generator: brackets,
// both OCO effects, trails, BookClose, rosters, gaps and callback submissions.
class MixedHost final : public k3_book::BookHost {
public:
    MixedHost(const k3_book::BookConfig& c, bool prepared, bool enabled)
        : k3_book::BookHost(c) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& ctx) override {
        k3_book::BookHost::on_native_bar(bar, ctx);
        // Add real keep-binding/keep-handle/retained replacements to the
        // fixture's plain replaces. Observe a row before issuing its command.
        const auto& core = consumer().request_core();
        if (core.live_size() != 0) {
            const auto row = core.hold_live(core.live_at(0).handle());
            auto r = row->request();
            no::ReplaceOptions opts;
            opts.keep_handle = (++bars_ % 3) == 0;
            opts.keep_binding = (bars_ % 3) == 1;
            opts.retain_trigger_state = (bars_ % 3) == 2;
            const auto result = replace(row->handle(), r, opts);
            trace.add(43, static_cast<std::uint64_t>(result.status));
            after_command();
        }
        // ULP/tick edge levels on both sides of the next path's start.
        if (bars_ <= 2) {
            const double ulp = std::nextafter(bar.low, std::numeric_limits<double>::infinity())
                - bar.low;
            for (const int k : {-2, -1, 0, 1, 2}) {
                for (const double step : {ulp, 0.25}) {
                    no::Request r{no::Transact{k < 0 ? -1.0 : 1.0}, "edge", ""};
                    r.trigger = no::Limit{bar.low + k * step};
                    const auto result = submit(r);
                    trace.add(44, static_cast<std::uint64_t>(result.status));
                    after_command();
                }
            }
        }
        snapshot(*this, trace, 12);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext& ctx) override {
        k3_book::BookHost::on_native_applied(e, ctx);
        snapshot(*this, trace, 26);
    }
protected:
    void after_command() override { snapshot(*this, trace, 14); }
private:
    int bars_ = 0;
};

inline Trace run_mixed(std::uint64_t seed, bool grid, bool prepared, bool enabled = true) {
    k3_book::BookConfig c;
    c.seed = seed; c.live = 32; c.bars = 24; c.quantize = grid;
    c.path = (seed & 1) ? k3_book::Path::Synthesized : k3_book::Path::Lower;
    MixedHost h(c, prepared, enabled);
    const auto result = k3_book::run_book(h, c);
    require(result.completed, result.error.c_str());
    require(result.accepted > 0 && result.applied > 0, "mixed orders: expected accepted and applied requests");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    // derived from the declared-tick rule: the legacy word cannot force a grid scan.
    require(h.consumer().grid_points() == 0, "mixed orders: unexpected grid scan");
#endif
    finish(h, h.trace);
    return std::move(h.trace);
}
// A gap leaves matching to the real prints on either side.
inline Trace run_carried(bool prepared, bool enabled = true) {
    Host h(0x31415926, prepared, enabled, false, false);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "carried-open run: native configuration refused");
    const auto bars = tape();
    require(h.stream_begin(bars.data(), 3, "5", "5"), "carried-open stream: begin failed");
    require(h.stream_push_tick({start + 900000, 1, 100, 1}), "carried-open stream: initial tick refused");
    require(h.stream_advance_time(start + 1500000), "carried-open stream: quiet interval advance failed");
    require(h.stream_push_tick({start + 1500001, 2, 98, 1}), "carried-open stream: gap tick refused");
    require(h.stream_end(false), "carried-open stream: end failed");
    std::size_t carried = 0;
    for (const auto& event : h.native_events(0))
        if (event.driver && event.driver->coordinate.provenance == NativePriceProvenance::CarriedOpen)
            ++carried;
    // Source: derived: rules :224, one interval without a print contributes zero drivers.
    require(carried == 0 && h.ring_before && h.ring_after, "unexpected driver or missing watermark callback");
    if (enabled) h.assert_fast_witness();
    finish(h, h.trace);
    return std::move(h.trace);
}

// Spilled BookClose rows under an open position force eager matching, while
// a spilled t=0 winner lies between their priorities. Check the per-scan
// active-spill guard and bulk close refresh without changing callback order.
class ActiveHost final : public NativeStrategyHost {
public:
    explicit ActiveHost(bool prepared, bool enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    bool saw_signal = false;
    bool spilled_closes = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_run_begin() override {
        require(submit(no::Request{no::Transact{2}, "open", ""}).handle.has_value(),
                "active spill setup: opening request refused");
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 50);
        if (++bar_ != 1) return;
        require(physical_position().signed_units == 2, "active spill setup: opening request did not establish the position");
        for (std::size_t i = 0; i < resident + 512; ++i) {
            if (i == resident + 128) {
                no::Request signal{no::Transact{1}, "active-signal", ""};
                signal.trigger = no::Limit{99};
                require(submit(signal).handle.has_value(), "active spill setup: gap signal refused");
            }
            no::Request close{no::Reduce{no::ExplicitUnits{1}}, "bound-close", ""};
            close.trigger = no::Limit{1000};
            require(submit(close).handle.has_value(), "active spill setup: bound close request refused");
        }
        spilled_closes = consumer().request_core().book_spilled();
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        if (e.definition->request.label == "active-signal") {
            require(e.cursor.t == 0, "active spill: signal did not fill at the opening gap");
            saw_signal = true;
        }
        snapshot(*this, trace, 52);
    }
private:
    int bar_ = 0;
};

inline Trace run_active(bool prepared, bool enabled = true) {
    ActiveHost h(prepared, enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "active spill run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), 5);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.spilled_closes && h.saw_signal, "active spill run: spilled closes or gap signal missing");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    if (enabled)
        require(h.consumer().eager_points() > 0 && h.consumer().scanned_rows() > 0,
                "active spill run: expected eager points and scanned rows from the spill guard");
#endif
    finish(h, h.trace);
    return std::move(h.trace);
}

// Spill active rows during a fast matching point so eligibility must be
// checked again on the next scan. The print hook at the first crossing consumes
// all dormant spill candidates, then spills active grouped rows, including
// one eligible on that same point's remaining suffix.
class OverflowHost final : public NativeStrategyHost {
public:
    OverflowHost(bool prepared, bool enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    bool overflowed = false;
    bool target_filled = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 54);
        if (++bar_ != 1) return;
        for (std::size_t i = 0; i < 512; ++i) {
            no::Request r{no::Transact{1}, i == 256 ? "overflow-parent" : "rest", ""};
            r.trigger = no::Limit{i == 256 ? 99.0 : 50.0};
            require(submit(r).handle.has_value(), "midpoint spill setup: parent population refused");
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        const auto& label = e.definition->request.label;
        if (label == "overflow-parent") {
            require(e.cursor.t > 0 && e.cursor.t < 1,
                    "midpoint spill: parent did not fill inside a continuous segment");
            parent_point_ = e.cursor.point.ordinal;
            parent_t_ = e.cursor.t;
        } else if (label == "overflow-target") {
            // Hand oracle: 97.5 is on the remaining falling suffix after
            // the parent's 99 crossing, in the SAME point, later in t.
            require(e.cursor.point.ordinal == parent_point_ && e.cursor.t > parent_t_,
                    "midpoint spill: active target missed the parent point's remaining suffix");
            require(e.resolved_price == 97.5, "midpoint spill: active target booked the wrong price");
            target_filled = true;
        }
        snapshot(*this, trace, 56);
    }
    void on_native_print_end(const NativeDecisionContext&) override {
        const auto at = current_execution_point();
        require(at.has_value(), "midpoint spill: missing print");
        if (at->price != 99) return;
        for (std::size_t i = 0; i < resident + 512; ++i) {
            const bool target = i == resident + 510;
            no::Request r{no::Transact{1}, target ? "overflow-target" : "grouped", ""};
            r.trigger = no::Limit{target ? 97.5 : 50.0};
            no::Member member;
            member.group = 100000 + i;
            r.group = member; // Never dormant, even though most cannot fill.
            require(submit(r).handle.has_value(), "midpoint spill callback: grouped request refused");
        }
        overflowed = consumer().request_core().book_spilled();
    }
private:
    int bar_ = 0;
    std::uint64_t parent_point_ = 0;
    double parent_t_ = 0;
};

inline Trace run_overflow(bool prepared, bool enabled = true) {
    OverflowHost h(prepared, enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "midpoint spill run: native configuration refused");
    const std::array<Bar, 3> bars{{
        {100, 101, 100, 100, 1, start},
        {100, 101, 100, 100, 1, start + 300000},
        {100, 101, 97, 100, 1, start + 600000}
    }};
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.overflowed && h.target_filled, "midpoint spill run: active overflow or target fill missing");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    if (enabled)
        require(h.consumer().fast_points() > 0 && h.consumer().eager_points() > 0
                    && h.consumer().fast_path_exits() > 0,
                "midpoint spill run: expected a fast point followed by eager matching and a fast-path exit");
#endif
    finish(h, h.trace);
    return std::move(h.trace);
}

// Keep exactly one row spilled so held copies survive a sweep watermark
// advance without callback commands or a large spilled-tier walk. Between
// callbacks the eager path scans and holds that row, then promotes it into
// the first winner's vacancy; the fast path decodes none. Fewer than the
// keepalive ring's kSide=8 slots are reused, so a weak owner detects an
// unexpected ring clear before any raw pointer is dereferenced.
class RingWindowHost final : public NativeStrategyHost {
public:
    RingWindowHost(bool prepared, bool enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    mutable Trace trace;
    mutable bool before = false;
    bool after = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const NativeExecutionConsumer& consumer() const { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 90);
        if (++bar_ == 1) {
            for (std::size_t i = 0; i < resident; ++i) {
                no::Request r{no::Transact{1}, i + 2 == resident ? "ring-first" : "ring-rest", ""};
                r.trigger = no::Limit{i + 2 == resident ? 99.0 : 50.0};
                const auto result = submit(r);
                require(result.handle.has_value(), "decoded keepalive setup: resident request refused");
                if (i + 1 == resident) victim_ = *result.handle;
            }
        } else if (bar_ == 2) {
            no::Request r{no::Transact{1}, "ring-second", ""};
            r.trigger = no::Limit{99};
            require(submit(r).handle.has_value(), "decoded keepalive setup: second winner refused");
            require(consumer().request_core().book_spilled(), "decoded keepalive setup: target row never spilled");
        }
    }
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        const auto& core = consumer().request_core();
        if (view.phase == NativePrecommitPhase::Fill && view.definition->request.label == "ring-second") {
            // Prime after the first winner and before the second advances
            // the watermark. No command is issued by the precommit reader.
            snapshot(*this, trace, 92); // All whole-book reads precede priming.
            std::size_t rank = 0;
            for (const auto& row : core.live()) {
                if (row.handle() == victim_) break;
                ++rank;
            }
            require(rank < core.live_size(), "decoded keepalive: target row absent from live view");
            const auto reads = core.book_lookup_reads().rows;
            raw_find_ = core.find_live(victim_);
            require(raw_find_ != nullptr, "decoded keepalive: find_live missed the spilled row");
            raw_rank_ = &core.live_at(rank);
            require(raw_rank_->handle() == victim_, "decoded keepalive: live_at returned another row");
            held_ = core.hold_live(victim_);
            require(static_cast<bool>(held_), "decoded keepalive: hold_live missed the spilled row");
            // Each API MUST decode the spilled row, not accidentally read
            // an already resident row. The hand count is one read per API.
            require(core.book_lookup_reads().rows - reads == 3,
                    "decoded keepalive: expected one spilled decode per lookup interface");
            saved_ = std::get<no::AllowanceUnits>(held_->allowance);
            require(saved_.point_ordinal != view.cursor.point.ordinal,
                    "decoded keepalive: row beyond the watermark refreshed too early");
            {
                const auto ring_only = core.hold_live(victim_);
                lifetime_ = ring_only;
            }
            trace.add(94, saved_.point_ordinal);
            before = true;
        }
        return NativePrecommitVerdict::Admit;
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        if (e.request().label == "ring-first") {
            require(e.cursor.t == 0, "decoded keepalive: first winner did not fill at t=0");
        } else if (e.request().label == "ring-second") {
            const auto& core = consumer().request_core();
            require(before && e.cursor.t == 0, "decoded keepalive: second winner missing or not at t=0");
            require(!lifetime_.expired(), "decoded keepalive: watermark advance released the retained decode");
            for (const auto* copy : {held_.get(), raw_find_, raw_rank_}) {
                const auto units = std::get<no::AllowanceUnits>(copy->allowance);
                require(units.point_ordinal == saved_.point_ordinal
                            && units.initial == saved_.initial && units.left == saved_.left,
                        "decoded keepalive: watermark advance changed an existing copy");
                trace.add(95, units.point_ordinal);
            }
            const auto fresh = core.hold_live(victim_);
            require(static_cast<bool>(fresh), "decoded keepalive: fresh lookup lost the target row");
            const auto units = std::get<no::AllowanceUnits>(fresh->allowance);
            require(units.point_ordinal == e.cursor.point.ordinal
                        && units.initial == saved_.initial && units.left == saved_.left,
                    "decoded keepalive: fresh lookup disagrees with eager allowance refresh");
            trace.add(96, units.point_ordinal);
            after = true;
            snapshot(*this, trace, 98);
        }
    }
private:
    int bar_ = 0;
    no::RequestHandle victim_{};
    mutable no::AllowanceUnits saved_{};
    mutable std::shared_ptr<const no::LiveRequest> held_;
    mutable std::weak_ptr<const no::LiveRequest> lifetime_;
    mutable const no::LiveRequest* raw_find_ = nullptr;
    mutable const no::LiveRequest* raw_rank_ = nullptr;
};

inline Trace run_ring_window(bool prepared, bool enabled = true) {
    RingWindowHost h(prepared, enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "decoded keepalive run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), 4);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.before && h.after, "decoded keepalive run: sweep never passed the held row between callbacks");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    if (enabled)
        require(h.consumer().dormant_rows() > 0 && h.consumer().fast_points() > 0
                    && h.consumer().projected_reads() > 0 && h.consumer().wakes_by_price() > 0
                    && h.consumer().scanned_rows() > 0 && h.consumer().eager_points() == 0,
                "decoded keepalive run: missing join, fast point, projection, wake or scan, or eager fallback used");
#endif
    finish(h, h.trace);
    return std::move(h.trace);
}

// Read at the second winner's precommit. The first has advanced the
// sweep, but later priorities still belong to the preceding point.
// The reply replaces the same resident row after the sweep.
struct ResidentWindowTrace {
    Trace trace;
    Trace callback_allowance;
};

class ResidentWindowHost final : public NativeStrategyHost {
public:
    ResidentWindowHost(bool prepared, bool enabled) : enabled_(enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    Trace callback_allowance;
    bool callback = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 145);
        if (++bar_ == 1) {
            for (std::size_t i = 0; i != resident; ++i) {
                const char* label = i == winner_index ? "resident-window-winner"
                    : (i == victim_index ? "resident-window-victim" : "resident-window-rest");
                no::Request r{no::Transact{1}, label, ""};
                r.trigger = no::Limit{i == winner_index || i + 1 == winner_index ? 99.0 : 50.0};
                const auto result = submit(r);
                require(result.handle.has_value(), "resident-window population refused");
                if (i == victim_index) victim_ = *result.handle;
            }
        } else if (bar_ == 2) {
            for (std::size_t i = 0; i != spill_rows; ++i) {
                no::Request r{no::Transact{1}, "resident-window-spill", ""};
                r.trigger = no::Limit{50.0};
                require(submit(r).handle.has_value(), "resident-window spill refused");
            }
            require(consumer().request_core().book_spilled(),
                    "resident-window fixture did not spill its suffix");
        }
    }

    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        if (view.phase != NativePrecommitPhase::Fill || view.definition->request.label != "resident-window-winner")
            return NativePrecommitVerdict::Admit;
        const auto& run = NativeExecutionConsumer::bound(*this);
        const auto& core = run.request_core();
        require(core.book_spilled(), "resident-window callback lost the spilled suffix");

        bool public_found = false;
        for (const auto& row : native_working_requests()) {
            if (row.definition && row.definition->handle == victim_) {
                public_found = true;
                break;
            }
        }
        require(public_found, "resident-window public working view missed the victim");

        const auto lookup_before = core.book_lookup_reads().rows;
        const auto* found = core.find_live(victim_);
        require(found != nullptr, "resident-window find_live missed the victim");
        require(core.book_lookup_reads().rows == lookup_before,
                "resident-window victim was spilled instead of resident");

        std::size_t rank = 0;
        bool ranked = false;
        for (const auto& row : core.live()) {
            if (row.handle() == victim_) {
                ranked = true;
                break;
            }
            ++rank;
        }
        require(ranked, "resident-window live view missed the victim");
        const auto& live_at_rank = core.live_at(rank);
        require(&live_at_rank == found, "resident-window live_at did not return the resident row");
        std::uint64_t watermark = 0;
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        if (enabled_) {
            watermark = run.dormant_watermark_for_test();
            require(watermark > 0, "resident-window sweep did not pass the first winner");
            require(live_at_rank.priority() > watermark,
                    "resident-window victim was not beyond the sweep watermark");
        }
#endif
        const auto* units = std::get_if<no::AllowanceUnits>(&live_at_rank.allowance);
        std::fprintf(stderr,
                     "resident-window allowance: is_units=%d point_ordinal=%llu cursor_ordinal=%llu initial=%.17g left=%.17g watermark=%llu priority=%llu\n",
                     units ? 1 : 0,
                     units ? static_cast<unsigned long long>(units->point_ordinal) : 0ULL,
                     static_cast<unsigned long long>(view.cursor.point.ordinal),
                     units ? units->initial : -1.0, units ? units->left : -1.0,
                     static_cast<unsigned long long>(watermark),
                     static_cast<unsigned long long>(live_at_rank.priority()));
        require(units != nullptr, "resident-window callback allowance was not units");
        require(units->point_ordinal < view.cursor.point.ordinal,
                "resident-window later allowance already advanced at precommit");
        observed_ = live_at_rank.allowance;
        return NativePrecommitVerdict::Admit;
    }

    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        if (e.definition->request.label != "resident-window-winner") return;
        require(!callback, "resident-window callback executed twice");
        require(e.cursor.t == 0, "resident-window winner was not consumed at t=0");
        const auto* units = std::get_if<no::AllowanceUnits>(&observed_);
        require(units != nullptr, "resident-window precommit was not observed");
        record_allowance(callback_allowance, 150, observed_);
        record_allowance(trace, 150, observed_);
        no::Request replacement{no::Transact{units->left}, "resident-window-replaced", ""};
        replacement.trigger = no::Limit{50.0};
        const auto result = replace(victim_, replacement);
        require(result.status == no::ReplaceStatus::Replaced && result.successor,
                "resident-window replace-by-id failed");
        trace.add(156, static_cast<std::uint64_t>(result.status));
        const auto successor = consumer().request_core().hold_live(*result.successor);
        require(static_cast<bool>(successor), "resident-window replacement disappeared");
        require(std::holds_alternative<no::AllowanceUnset>(successor->allowance),
                "resident-window replacement did not restart allowance");
        record_allowance(trace, 160, successor->allowance);
        snapshot(*this, trace, 162);
        callback = true;
    }

private:
    // New rows are active in the bar callback, so dormant matching spills an
    // old dormant row per submission. The surviving prefix ends at resident -
    // spill_rows (exclusive); keep winner < victim < that cut for resident reads.
    static constexpr std::size_t spill_rows = 512;
    static constexpr std::size_t winner_index = resident - spill_rows - 2;
    static constexpr std::size_t victim_index = resident - spill_rows - 1;
    mutable no::Allowance observed_ = no::AllowanceUnset{};
    bool enabled_ = true;
    int bar_ = 0;
    no::RequestHandle victim_{};
};

inline ResidentWindowTrace run_resident_window(bool prepared, bool enabled = true) {
    ResidentWindowHost h(prepared, enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "resident-window configure refused");
    const auto bars = tape();
    h.run(bars.data(), 4);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.callback, "resident-window notification callback never executed");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    if (enabled) {
        require(h.consumer().dormant_rows() > 0,
                "resident-window fixture made no dormant rows");
        require(h.consumer().fast_points() > 0,
                "resident-window fixture made no fast points");
    }
#endif
    finish(h, h.trace);
    return {std::move(h.trace), std::move(h.callback_allowance)};
}

// Three rows win at the open. Leave one vacancy before the two new
// submissions: the first occupies it and the second forces make_book_room
// with the highest-priority dormant row in the middle.
// Any safe spill choice must preserve retained candidates: the core may
// spill an active tail row or the dormant middle row at a safe boundary.
// All original fills must keep their identities, order, point and price.
class MiddleSpillHost final : public NativeStrategyHost {
public:
    MiddleSpillHost(bool prepared, bool enabled, bool force_eager)
        : enabled_(enabled), force_eager_(force_eager) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    std::size_t filled = 0;
    bool spilled = false;
    bool middle_spilled = false;
    bool forced_eager = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 100);
        ++bar_;
        if (bar_ == 4 && force_eager_) {
            // The notification's two new remote rows have now joined on
            // later points. Two grouped rows occupy the vacancies from the
            // later fills, leaving those newer dormant rows in the middle.
            // An eager next point must promote the earlier spilled victim
            // while these higher-priority dormant rows still remain.
            for (std::size_t i = 0; i < 2; ++i) {
                no::Request r{no::Transact{1}, "middle-active-tail", ""};
                r.trigger = no::Limit{50};
                no::Member member;
                member.group = 900000 + i;
                r.group = member;
                require(submit(r).handle.has_value(), "middle spill setup: grouped tail request refused");
            }
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
            consumer().set_match_dormant(false);
#endif
            forced_eager = true;
        }
        if (bar_ != 1) return;
        for (std::size_t i = 0; i < resident; ++i) {
            const bool winner = i == resident - 6 || i >= resident - 2;
            no::Request r{no::Transact{winner ? static_cast<double>(i - (resident - 7)) : 1},
                          winner ? "middle-winner" : "middle-rest", ""};
            r.trigger = no::Limit{winner ? 99.0 : 50.0};
            const auto result = submit(r);
            require(result.handle.has_value(), "middle spill setup: initial request refused");
            if (winner) winners_[next_++] = *result.handle;
            if (i == resident - 3) middle_ = *result.handle;
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        require(e.request().label == "middle-winner" && filled < winners_.size(),
                "middle spill: unexpected or extra fill");
        require(e.handle() == winners_[filled] && e.cursor.t == 0 && e.resolved_price == 98,
                "middle spill: retained candidate changed identity, cursor or price");
        // Hand arithmetic from population: indices 4090,4094,4095 carry
        // quantities 1,5,6 respectively; derive it from each accepted request.
        require(e.opened_units == std::get<no::Transact>(e.request().intent).signed_units,
                "middle spill: fill quantity belongs to another resident row");
        if (filled++ == 0) {
            point_ = e.cursor.point.ordinal;
            const auto& core = consumer().request_core();
            require(e.terminal && core.find_live(e.handle()) == nullptr,
                    "middle spill callback: winner had not been consumed before notification");
            const auto before = core.book_lookup_reads().rows;
            require(static_cast<bool>(core.hold_live(middle_)),
                    "middle spill callback: dormant middle row missing before submissions");
            require(core.book_lookup_reads().rows == before,
                    "middle spill callback: middle row was spilled before submissions");
            // A completed round has three vacancies instead of one.
            // Occupy the two additional slots just for the spill.
            std::vector<no::RequestHandle> padding;
            const auto vacant = resident - core.live_size();
            require(vacant == 1 || vacant == winners_.size(), "middle spill: unexpected vacancy count");
            for (std::size_t i = 1; i < vacant; ++i) {
                no::Request pad{no::Transact{1}, "middle-pad", "", no::Limit{50}};
                const auto placed = submit(pad);
                require(placed.handle.has_value(), "middle spill: padding request refused");
                padding.push_back(*placed.handle);
            }
            for (std::size_t i = 0; i < 2; ++i) {
                no::Request r{no::Transact{1}, "middle-new", ""};
                r.trigger = no::Limit{50};
                require(submit(r).handle.has_value(), "middle spill callback: new remote request refused");
            }
            spilled = core.book_spilled();
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
            if (enabled_) {
                const auto reads = core.book_lookup_reads().rows;
                require(static_cast<bool>(core.hold_live(middle_)),
                        "middle spill callback: submissions lost the dormant middle row");
                require(core.book_lookup_reads().rows == reads + 1,
                        "middle spill callback: submissions did not spill the dormant middle row");
                middle_spilled = true;
            }
#endif
            for (const auto& handle : padding)
                require(cancel(handle).status == no::CancelStatus::Cancelled,
                        "middle spill: padding cancellation refused");
        }
        require(e.cursor.point.ordinal == point_, "middle spill: later candidate moved to another matching point");
        snapshot(*this, trace, 102);
    }
private:
    int bar_ = 0;
    bool enabled_;
    bool force_eager_;
    std::size_t next_ = 0;
    std::uint64_t point_ = 0;
    std::array<no::RequestHandle, 3> winners_{};
    no::RequestHandle middle_{};
};

inline Trace run_middle_spill(bool prepared, bool enabled = true, bool force_eager = false) {
    MiddleSpillHost h(prepared, enabled, force_eager);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "middle spill run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), force_eager ? 5 : 4);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.spilled && h.filled == 3, "middle spill run: spill or one of the three expected fills missing");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    if (enabled) {
        require(h.middle_spilled, "middle spill run: callback did not confirm a spilled middle row");
        require(h.consumer().dormant_rows() > 0 && h.consumer().fast_points() > 0
                    && h.consumer().scanned_rows() > 0,
                "middle spill run: missing dormant join, fast point or scanned row");
        if (force_eager)
            require(h.forced_eager && h.consumer().eager_points() > 0,
                    "middle spill followup: eager matching did not exercise retained-candidate promotion");
    }
#endif
    finish(h, h.trace);
    return std::move(h.trace);
}

// The first interior fill has the lowest priority, so stopping the sweep
// there would leave later-priority dormant allowances stale. Inspect them
// in its callback before another point can hide an incomplete refresh.
class CompleteHost final : public NativeStrategyHost {
public:
    CompleteHost(bool prepared, bool enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    bool checked = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 170);
        if (++bar_ != 1) return;
        for (std::size_t i = 0; i < 64; ++i) {
            no::Request r{no::Transact{1}, i == 0 ? "complete-first" : "complete-rest", ""};
            r.trigger = no::Limit{i == 0 ? 99.0 : 50.0};
            require(submit(r).handle.has_value(), "interior fill setup: request population refused");
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        require(e.request().label == "complete-first" && e.cursor.t > 0 && e.cursor.t < 1,
                "interior fill: expected the first request to fill inside a continuous segment");
        std::size_t inspected = 0;
        for (const auto& row : consumer().request_core().live()) {
            const auto units = std::get<no::AllowanceUnits>(row.allowance);
            // Hand arithmetic: all 63 remote rows were Evaluate winners at
            // t=0, before the first interior fill; their units stay one.
            require(units.point_ordinal == e.cursor.point.ordinal
                        && units.initial == 1 && units.left == 1,
                    "interior fill: later-priority dormant row lacks the current allowance");
            ++inspected;
        }
        require(inspected == 63, "interior fill: remote row count changed");
        checked = true;
        snapshot(*this, trace, 172);
    }
private:
    int bar_ = 0;
};

inline Trace run_complete(bool prepared, bool enabled = true) {
    CompleteHost h(prepared, enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "interior fill run: native configuration refused");
    const std::array<Bar, 3> bars{{
        {100, 101, 100, 100, 1, start},
        {100, 101, 100, 100, 1, start + 300000},
        {100, 101, 98, 100, 1, start + 600000}
    }};
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.checked, "interior fill run: allowance-inspection callback never ran");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    if (enabled)
        require(h.consumer().dormant_rows() > 0 && h.consumer().fast_points() > 0
                    && h.consumer().wakes_by_price() > 0 && h.consumer().eager_points() == 0,
                "interior fill run: expected dormant joins, fast points and price wakes without eager matching");
#endif
    finish(h, h.trace);
    return std::move(h.trace);
}

// A deterministic trailing-stop path checks observations while other rows sleep.
// Hand oracle: sell trail arms at 100, initial stop is 100-2=98. The third
// bar reaches 106 without touching 98, raises best to 106, then crosses
// 106-2=104. Skipping active trail observation leaves stop 98 and misses it.
class TrailHost final : public NativeStrategyHost {
public:
    TrailHost(bool prepared, bool enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    bool tracked = false;
    bool filled = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_run_begin() override {
        require(submit({no::Transact{1}, "trail-entry", ""}).handle.has_value(),
                "trailing stop setup: entry refused");
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 180);
        if (++bar_ == 1) {
            for (std::size_t i = 0; i < 8; ++i)
                require(submit(remote(i)).handle.has_value(), "trailing stop setup: remote request refused");
            no::Request r{no::Reduce{no::ExplicitUnits{1}}, "active-trail", ""};
            no::Trail trail;
            trail.offset = 2;
            trail.arm_price = 100;
            r.trigger = trail;
            const auto result = submit(r);
            require(result.handle.has_value(), "trailing stop setup: trail request refused");
            trail_ = *result.handle;
        } else if (bar_ == 2) {
            const auto row = consumer().request_core().hold_live(trail_);
            require(static_cast<bool>(row), "trailing stop: request disappeared before the excursion");
            const auto* state = std::get_if<no::TrailTrack>(&row->trigger_state);
            require(state && state->best == 100, "trailing stop: initial tracking state did not retain the arm price");
            tracked = true;
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        if (e.request().label == "trail-entry") {
            require(e.opened_units == 1, "trailing stop setup: long lot missing");
            return;
        }
        require(tracked && !filled && e.handle() == trail_,
                "trailing stop: fill preceded tracking, used another request or repeated");
        require(e.resolved_price == 104,
                "trailing stop: fill missed the hand-derived 106-2 stop price");
        // expectation corrected: opened one unit short -> closed the long lot,
        // because the request is a Reduce of 1 and the lot holds 1.
        require(e.opened_units == 0
                    && e.closed_units == 1 && e.terminal,
                "trailing stop: sell fill did not close the lot and end");
        filled = true;
        snapshot(*this, trace, 182);
    }
private:
    int bar_ = 0;
    no::RequestHandle trail_{};
};

inline Trace run_trail(bool prepared, bool enabled = true) {
    TrailHost h(prepared, enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "trailing stop run: native configuration refused");
    const std::array<Bar, 3> bars{{
        {100, 100, 100, 100, 1, start},
        {100, 100, 100, 100, 1, start + 300000},
        {100, 106, 99, 100, 1, start + 600000}
    }};
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.tracked && h.filled && h.physical_position().signed_units == 0,
            "trailing stop run: tracking or fill missing, or the book is not empty");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
    if (enabled)
        require(h.consumer().dormant_rows() > 0 && h.consumer().fast_points() > 0
                    && h.consumer().scanned_rows() > 0 && h.consumer().eager_points() == 0,
                "trailing stop run: expected dormant joins and fast scans without eager matching");
#endif
    finish(h, h.trace);
    return std::move(h.trace);
}

using DriverCounts = std::array<std::array<std::uint64_t, 2>, 7>;

// Observed prices, ticks after calculation, confirmed opens and
// excursions admit all priced orders. A carried open admits limits.
// A targeted activation can arm a pending stop-limit without making
// it eligible for ordinary fills.
inline bool base_priced_permission(no::DriverEligibilityClass driver, bool limit,
                                  bool current_pending_stop_limit = false) {
    switch (driver) {
    case no::DriverEligibilityClass::ObservedPrint:
    case no::DriverEligibilityClass::TickAfterCalculation:
    case no::DriverEligibilityClass::ConfirmedOpen:
    case no::DriverEligibilityClass::ConfirmedExcursion:
        return true;
    case no::DriverEligibilityClass::CarriedOpen:
        return limit;
    case no::DriverEligibilityClass::ConfirmedAfterCalculationClose:
        // The confirmed close gives only markets another turn.
        return false;
    case no::DriverEligibilityClass::CurrentExecution:
        return current_pending_stop_limit;
    }
    throw std::runtime_error("driver policy oracle: unknown eligibility class");
}

inline no::DriverEligibilityClass recorded_driver_class(const NativeDriverPoint& point,
                                                        bool observed_mode) {
    using C = no::DriverEligibilityClass;
    switch (point.coordinate.provenance) {
    case NativePriceProvenance::CurrentExecution: return C::CurrentExecution;
    case NativePriceProvenance::ObservedPrint: return C::ObservedPrint;
    case NativePriceProvenance::CarriedOpen: return C::CarriedOpen;
    case NativePriceProvenance::AfterCalculationClose:
        return observed_mode ? C::TickAfterCalculation : C::ConfirmedAfterCalculationClose;
    case NativePriceProvenance::ModeledOHLCOpen: return C::ConfirmedOpen;
    case NativePriceProvenance::Confirmed:
        return point.coordinate.path_phase == NativePathPhase::Open
            ? C::ConfirmedOpen : C::ConfirmedExcursion;
    case NativePriceProvenance::ModeledOHLCClose:
        return point.excursion ? C::ConfirmedExcursion : C::ConfirmedAfterCalculationClose;
    case NativePriceProvenance::Calculation:
    case NativePriceProvenance::PartialFinalized:
        return C::ConfirmedAfterCalculationClose;
    }
    throw std::runtime_error("driver classification: unknown recorded price provenance");
}

class DriverMatrixHost final : public NativeStrategyHost {
public:
    DriverMatrixHost(bool prepared, bool enabled) : enabled_(enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        consumer().set_match_dormant(enabled);
#else
        (void)enabled;
#endif
    }
    Trace trace;
    bool current = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_run_begin() override {
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            no::Request r{no::Transact{1}, "matrix-priced", ""};
            if (i == 0) r.trigger = no::Limit{20};
            else if (i == 1) r.trigger = no::Stop{200};
            else if (i == 2) r.trigger = no::StopLimit{200, 201};
            // Stop already through the print, limit well below every print:
            // this real activation yields StopLimitLive, never an execution.
            else r.trigger = no::StopLimit{90, 50};
            const auto result = submit(r);
            require(result.handle.has_value(), "driver permissions setup: priced request refused");
            rows_[i] = *result.handle;
        }
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 110);
        if (++bar_ != 2) return;
        std::array<no::AllowanceUnits, 4> before{};
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto row = consumer().request_core().hold_live(rows_[i]);
            require(static_cast<bool>(row), "driver permissions: priced row missing before current execution");
            before[i] = std::get<no::AllowanceUnits>(row->allowance);
        }
        const auto result = submit(no::Request{no::Transact{0.125}, "matrix-current", ""});
        require(result.handle.has_value(), "driver permissions setup: current-execution target refused");
        const auto executed = execute_current(NativeCurrentExecution{*result.handle});
        const auto* applied = std::get_if<no::ExecutionAppliedEvent>(&executed);
        require(applied && applied->cursor.point.provenance == NativePriceProvenance::CurrentExecution,
                "driver permissions: target did not produce a CurrentExecution event");
        current = true;
        // Hand oracle: CurrentExecution consumes ONLY its named market target.
        // Unrelated priced rows retain all three allowance words.
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto row = consumer().request_core().hold_live(rows_[i]);
            require(static_cast<bool>(row), "driver permissions: current execution consumed an unrelated priced row");
            const auto now = std::get<no::AllowanceUnits>(row->allowance);
            require(now.point_ordinal == before[i].point_ordinal
                        && now.initial == before[i].initial && now.left == before[i].left,
                    "driver permissions: current execution changed an unrelated allowance");
        }
        snapshot(*this, trace, 112);
    }
    void on_native_tick(const Bar&, const NativeTickContext&) override {
        // Captures carried-open/after-calculation changes before the next
        // observed point can overwrite a wrong allowance.
        snapshot(*this, trace, 114);
    }
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override {
        snapshot(*this, trace, 116);
    }
    void inspect_drivers(bool forward, std::uint64_t confirmed_through,
                         DriverCounts& visits, DriverCounts& refused) {
        const auto& core = consumer().request_core();
        std::array<std::shared_ptr<const no::LiveRequest>, 4> rows;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            rows[i] = core.hold_live(rows_[i]);
            require(static_cast<bool>(rows[i]), "driver permissions: priced witness missing during event inspection");
        }
        require(std::holds_alternative<no::StopLimitLive>(rows[3]->trigger_state),
                "driver permissions: stop-limit witness never entered its live state");
        for (const auto& event : native_events(0)) {
            if (!event.driver) continue;
            const auto& point = *event.driver;
            // The final warmup close and the first tick can share a time.
            // The recorded event boundary, not its timestamp, distinguishes
            // ConfirmedAfterCalculationClose from TickAfterCalculation.
            const bool observed = forward && event.ordinal > confirmed_through;
            const auto driver = recorded_driver_class(point, observed);
            no::EvaluationContext context;
            context.cursor.point = point.coordinate;
            context.driver_class = driver;
            context.existing_matching_bit = point.matching;
            for (const auto& row : rows) {
                const bool limit = std::holds_alternative<no::Limit>(row->request().trigger);
                const auto cls = static_cast<std::size_t>(driver);
                const auto kind = limit ? 0U : 1U;
                const auto facts = core.eligibility_facts(*row, context);
                // Raw permission admits a guarded pending activation; ordinary
                // current evaluation still requires its existing market shape.
                const bool pending = std::holds_alternative<no::StopLimit>(row->request().trigger)
                    && std::holds_alternative<no::StopLimitPending>(row->trigger_state);
                require(core.trigger_permits_driver(row->request().trigger, row->trigger_state,
                            driver, point.matching)
                            == base_priced_permission(driver, limit, pending && point.matching),
                        "driver permissions: raw activation permission disagrees with the trigger table");
                const bool expected = base_priced_permission(driver, limit);
                require(facts.driver_ok == expected,
                        "driver permissions: eager eligibility disagrees with the independent trigger table");
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
                // The base policy above is independent of the derived class
                // guard. Check that guard on every recorded cell as well:
                // suppressing a permitted class can otherwise hide behind
                // successful joins in the other class.
                require(consumer().dormant_driver_permitted(context, limit) == expected,
                        "driver permissions: dormant eligibility disagrees with the independent trigger table");
#endif
                ++visits[cls][kind];
                if (!facts.driver_ok) ++refused[cls][kind];
                trace.add(118 + 2 * cls + kind, facts.driver_ok);
            }
        }
#ifdef PINEFORGE_TEST_DORMANT_BOOK_PATCHED
        if (enabled_)
            require(consumer().dormant_rows() > 0 && consumer().fast_points() > 0
                        && consumer().scanned_rows() > 0 && consumer().eager_points() == 0,
                    "driver permissions: expected dormant joins and fast scans without eager matching");
#endif
    }
private:
    int bar_ = 0;
    bool enabled_;
    std::array<no::RequestHandle, 4> rows_{};
};

inline Trace run_driver_matrix(bool prepared, bool enabled = true) {
    Trace result;
    DriverCounts visits{}, refused{};
    for (const bool forward : {false, true}) {
        DriverMatrixHost h(prepared, enabled);
        auto spec = specification();
        spec.close_execution = NativeCloseExecution::AfterCalculation;
        require(h.configure_native(spec).status == NativeSetupStatus::Applied,
                "driver permissions run: native configuration refused");
        const auto bars = tape();
        std::uint64_t confirmed_through = 0;
        if (forward) {
            require(h.stream_begin(bars.data(), 3, "5", "5"), "driver permissions stream: begin failed");
            for (const auto& event : h.native_events(0))
                confirmed_through = std::max(confirmed_through, event.ordinal);
            require(h.stream_push_tick({start + 900000, 1, 100, 1}), "driver permissions stream: first observed tick refused");
            require(h.stream_advance_time(start + 1500000), "driver permissions stream: quiet interval advance failed");
            require(h.stream_push_tick({start + 1500001, 2, 100, 1}), "driver permissions stream: later observed tick refused");
            require(h.stream_end(true), "driver permissions stream: end failed");
        } else {
            h.run(bars.data(), 4);
        }
        require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
        require(h.current, "driver permissions run: current-execution witness missing");
        h.inspect_drivers(forward, confirmed_through, visits, refused);
        finish(h, h.trace);
        result.words.insert(result.words.end(), h.trace.words.begin(), h.trace.words.end());
    }
    for (std::size_t c = 0; c < visits.size(); ++c) {
        for (std::size_t kind = 0; kind < 2; ++kind) {
            // Source: derived: rules :224, neither trigger sees a carried open.
            const bool carried = c == static_cast<std::size_t>(no::DriverEligibilityClass::CarriedOpen);
            require(carried ? visits[c][kind] == 0 : visits[c][kind] > 0,
                    "driver permissions coverage: unexpected driver-class/trigger presence");
            const bool allowed = base_priced_permission(
                static_cast<no::DriverEligibilityClass>(c), kind == 0);
            require(allowed ? refused[c][kind] == 0 : refused[c][kind] == visits[c][kind],
                    "driver permissions coverage: observed refusals disagree with the trigger table");
            result.add(140 + 2 * c + kind, visits[c][kind]);
            result.add(160 + 2 * c + kind, refused[c][kind]);
        }
    }
    return result;
}
} // namespace dormant_test

#ifndef PINEFORGE_DORMANT_BOOK_NO_MAIN
int main(int argc, char** argv) {
    try {
        using namespace dormant_test;
        if (argc == 2 && std::strcmp(argv[1], "--resident-window") == 0) {
            for (const bool prepared : {false, true}) {
                const auto off = run_resident_window(prepared, false);
                const auto on = run_resident_window(prepared, true);
                require(off.callback_allowance.words == on.callback_allowance.words,
                        "resident-window callback allowance differs from eager");
                require(off.trace.words == on.trace.words,
                        "resident-window eager/dormant transcript bytes differ");
                on.trace.print(prepared ? "resident-window-prepared" : "resident-window-direct");
            }
            return 0;
        }
        if (argc == 2 && std::strcmp(argv[1], "--notification-middle-spill") == 0) {
            for (const bool prepared : {false, true}) {
                const auto off = run_middle_spill(prepared, false, true);
                const auto on = run_middle_spill(prepared, true, true);
                require(off.words == on.words,
                        "middle spill comparison: eager and dormant transcript bytes differ");
                on.print(prepared ? "notification-middle-prepared" : "notification-middle-direct");
            }
            return 0;
        }
        require(argc == 1, "transcript selection: unknown argument or extra arguments");
        run_fast(0x12345678, false).print("fast-a");
        run_fast(0x9abcdef0, false).print("fast-b");
        run_fast(0x12345678, false, true, false, true).print("spilled-grid");
        run_fast(0x12345678, false, true, true).print("partial-failure");
        for (const std::uint64_t seed : {7, 18, 43, 70}) {
            run_mixed(seed, false, false).print("mixed-raw");
            run_mixed(seed, true, false).print("mixed-grid");
        }
        run_carried(false).print("carried");
        run_active(false).print("active-spill");
        run_overflow(false).print("mid-point-active-spill");
        run_ring_window(false).print("ring-keepalive");
        run_middle_spill(false).print("middle-spill");
        run_driver_matrix(false).print("driver-matrix");
        run_complete(false).print("complete-before-interior");
        run_trail(false).print("active-trail");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_native_dormant_book_transcript: %s\n", e.what());
        return 1;
    }
}
#endif

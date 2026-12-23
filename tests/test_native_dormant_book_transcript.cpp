// Whole runs with thousands of waiting orders, written down through public
// interfaces: callbacks, what each order says at each moment, trades and state
// hashes. An order that a price only passes stays as it was, in memory and in
// the file, also between two fills of one price.
#include "../src/native_execution_consumer.hpp"
#include "native_match_book_fixture.hpp"
#include "native_order_full_fold.hpp"

#include <pineforge/native_host.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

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
    explicit Host(std::uint64_t seed, bool callback_failure = false, bool cross_boundary = true)
        : rng_(seed), callback_failure_(callback_failure), cross_boundary_(cross_boundary) {
        set_broker_state_hash_recording(true);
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
            // As many orders as stay in memory; the next bar's go beyond that.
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
            put(skip); // A refused fill at t=0 leaves the turns behind it to the orders there.
            no::Request later{no::Transact{1}, "later", ""};
            later.trigger = no::Limit{97.5};
            put(later); // The first fill behind t=0: by then the price has passed every order.
        } else if (bar_ == 4 && cross_boundary_) {
            for (std::size_t i = 0; i < 1024; ++i) note(cancel(original_[i]));
            crossed_down = consumer().request_core().live_size() < resident;
        } else if (bar_ == 5 && cross_boundary_) {
            for (std::size_t i = 0; i < 1024; ++i) put(remote(resident + 512 + i));
            require(consumer().request_core().book_spilled(),
                    "resident boundary: resubmission did not spill the book");
        }
        if (bar_ >= 5 && ring_after) churn();
    }

    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        const auto& label = e.definition->request.label;
        if (label == "ring-a") {
            require(e.cursor.t == 0, "between two fills: first winner did not fill at t=0");
            // Change orders on both sides of the victim and send more, so that
            // one leaves memory before the second notification reads the victim.
            note(cancel(original_[100]));
            auto changed = remote(4050);
            changed.trigger = no::Limit{99.25}; // Re-priced into the rest of the way.
            no::ReplaceOptions opts;
            opts.keep_handle = true;
            note(replace(original_[4050], changed, opts));
            for (std::size_t i = 0; i < 4; ++i) put(remote(9000 + i));
            callback_commands += 6;
            snapshot(*this, trace, 20);
            victim_rank_ = rank_of(victim_);
            read_all_interfaces(victim_rank_);
        } else if (label == "ring-b") {
            require(ring_before && e.cursor.t == 0, "between two fills: second winner callback missing or not at t=0");
            const auto& core = consumer().request_core();
            const auto lookup_before = core.book_lookup_reads().rows;
            const auto held = core.hold_live(victim_);
            require(static_cast<bool>(held), "between two fills: second callback lost the target row");
            // The second winner stands behind the victim, so the price has
            // passed the victim now.
            require(full_fold::value(*held) == before_, "between two fills: the passing price changed the row");
            require(core.book_lookup_reads().rows > lookup_before,
                    "between two fills: the target row was not read from the file");
            trace.add(30, before_);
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
    }

    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        // At the first fill the price came as far as that order.
        // The second fill takes it past the row between the two.
        if (view.definition && view.definition->request.label == "ring-b") {
            const auto held = NativeExecutionConsumer::bound(*this).request_core().hold_live(victim_);
            require(static_cast<bool>(held), "between two fills: precommit lost the target row");
            before_ = full_fold::value(*held);
            ring_before = true;
        }
        // Definitions are public facts; Refuse is an actual host verdict.
        return view.definition && view.definition->request.label == "skip"
            ? NativePrecommitVerdict::Refuse : NativePrecommitVerdict::Admit;
    }

private:
    no::RequestHandle put(const no::Request& r) {
        const auto answer = submit(r);
        full_fold::Fold f;
        f.e(answer.status); f.u(answer.event_ordinal);
        full_fold::fold_optional(f, answer.handle);
        trace.add(40, f.h);
        require(answer.handle.has_value(), "between two fills setup: valid request submission refused");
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
        throw std::runtime_error("between two fills lookup: target row absent from live view");
    }
    void read_all_interfaces(std::size_t rank) {
        const auto& core = consumer().request_core();
        full_fold::Fold f;
        const auto* found = core.find_live(victim_);
        require(found != nullptr, "between two fills lookup: find_live missed the target row");
        full_fold::fold(f, *found);
        const auto held = core.hold_live(victim_);
        require(static_cast<bool>(held), "between two fills lookup: hold_live missed the target row");
        full_fold::fold(f, *held);
        const auto& ranked = core.live_at(rank);
        require(ranked.handle() == victim_, "between two fills lookup: live_at returned another row");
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
    k3_book::Rng rng_;
    bool callback_failure_;
    bool cross_boundary_;
    int bar_ = 0;
    std::vector<no::RequestHandle> original_;
    no::RequestHandle victim_;
    std::size_t victim_rank_ = 0;
    mutable std::uint64_t before_ = 0; // the victim's row ahead of the second fill
};

inline Trace run_fast(std::uint64_t seed, bool fail_callback = false, bool grid = false) {
    Host h(seed, fail_callback);
    require(h.configure_native(specification(grid)).status == NativeSetupStatus::Applied,
            "between two fills run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == (fail_callback ? NativeLifecycleKind::Failed
                                                  : NativeLifecycleKind::Completed),
            h.last_error().c_str());
    require(h.crossed_up && h.ring_before && h.ring_after && h.callback_commands > 0,
            "between two fills run: rows in the file, both callbacks or callback commands missing");
    if (!fail_callback) require(h.crossed_down, "resident boundary: cancellation did not shrink below resident capacity");
    finish(h, h.trace);
    return std::move(h.trace);
}

// Mixed orders from the existing xorshift generator: brackets, both OCO
// effects, trails, BookClose, rosters, gaps and callback submissions.
class MixedHost final : public k3_book::BookHost {
public:
    explicit MixedHost(const k3_book::BookConfig& c) : k3_book::BookHost(c) {
        set_broker_state_hash_recording(true);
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

inline Trace run_mixed(std::uint64_t seed, bool grid) {
    k3_book::BookConfig c;
    c.seed = seed; c.live = 32; c.bars = 24; c.quantize = grid;
    c.path = (seed & 1) ? k3_book::Path::Synthesized : k3_book::Path::Lower;
    MixedHost h(c);
    const auto result = k3_book::run_book(h, c);
    require(result.completed, result.error.c_str());
    require(result.accepted > 0 && result.applied > 0, "mixed orders: expected accepted and applied requests");
    finish(h, h.trace);
    return std::move(h.trace);
}
// A quiet interval matches at its opening and keeps the callback order.
inline Trace run_carried() {
    Host h(0x31415926, false, false);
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
    // Source: this row as version 1.16.0 has it. expectation corrected: no
    // carried open -> at least one, because the clock makes the bars.
    require(carried > 0 && h.ring_before && h.ring_after, "carried-open run: carried point or a fill's callback missing");
    finish(h, h.trace);
    return std::move(h.trace);
}

// More closes of an open position than memory keeps, and between them in the
// file an order that fills at an opening gap.
class ActiveHost final : public NativeStrategyHost {
public:
    ActiveHost() { set_broker_state_hash_recording(true); }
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

inline Trace run_active() {
    ActiveHost h;
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "active spill run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), 5);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.spilled_closes && h.saw_signal, "active spill run: spilled closes or gap signal missing");
    finish(h, h.trace);
    return std::move(h.trace);
}

// The print hook at the first crossing sends more orders than memory keeps:
// first the waiting ones go to the file, then new ones. One of these, in the
// file by then, fills on the rest of the same way.
class OverflowHost final : public NativeStrategyHost {
public:
    OverflowHost() { set_broker_state_hash_recording(true); }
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
            r.group = member;
            require(submit(r).handle.has_value(), "midpoint spill callback: grouped request refused");
        }
        overflowed = consumer().request_core().book_spilled();
    }
private:
    int bar_ = 0;
    std::uint64_t parent_point_ = 0;
    double parent_t_ = 0;
};

inline Trace run_overflow() {
    OverflowHost h;
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "midpoint spill run: native configuration refused");
    const std::array<Bar, 3> bars{{
        {100, 101, 100, 100, 1, start},
        {100, 101, 100, 100, 1, start + 300000},
        {100, 101, 97, 100, 1, start + 600000}
    }};
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.overflowed && h.target_filled, "midpoint spill run: overflow or target fill missing");
    finish(h, h.trace);
    return std::move(h.trace);
}

// Keep exactly one row in the file: copies that a reader holds stay as they
// were read while the price passes that row, and a fresh read says the same.
// No callback command and no walk over many spilled rows lies between, and the
// first winner's place in memory stays empty. Fewer than the keepalive ring's
// kSide=8 slots are reused, so a weak owner detects an unexpected ring clear
// before any raw pointer is dereferenced.
class RingWindowHost final : public NativeStrategyHost {
public:
    RingWindowHost() { set_broker_state_hash_recording(true); }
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
        if (view.definition->request.label == "ring-second") {
            // Prime after the first winner and before the second takes the
            // price past the row. No command is issued by the precommit reader.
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
            saved_ = full_fold::value(*held_);
            {
                const auto ring_only = core.hold_live(victim_);
                lifetime_ = ring_only;
            }
            trace.add(94, saved_);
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
            require(!lifetime_.expired(), "decoded keepalive: the passing price released the retained decode");
            for (const auto* copy : {held_.get(), raw_find_, raw_rank_})
                require(full_fold::value(*copy) == saved_,
                        "decoded keepalive: the passing price changed an existing copy");
            const auto fresh = core.hold_live(victim_);
            require(static_cast<bool>(fresh), "decoded keepalive: fresh lookup lost the target row");
            require(full_fold::value(*fresh) == saved_,
                    "decoded keepalive: a fresh lookup says something else than the copies");
            after = true;
            snapshot(*this, trace, 98);
        }
    }
private:
    int bar_ = 0;
    no::RequestHandle victim_{};
    mutable std::uint64_t saved_ = 0;
    mutable std::shared_ptr<const no::LiveRequest> held_;
    mutable std::weak_ptr<const no::LiveRequest> lifetime_;
    mutable const no::LiveRequest* raw_find_ = nullptr;
    mutable const no::LiveRequest* raw_rank_ = nullptr;
};

inline Trace run_ring_window() {
    RingWindowHost h;
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "decoded keepalive run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), 4);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.before && h.after, "decoded keepalive run: the price never passed the held row between callbacks");
    finish(h, h.trace);
    return std::move(h.trace);
}

// Read a row that stays in memory at the second winner's precommit, when the
// price has come to the first one. The second winner's callback replaces it.
class ResidentWindowHost final : public NativeStrategyHost {
public:
    ResidentWindowHost() { set_broker_state_hash_recording(true); }
    Trace trace;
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
        if (view.definition->request.label != "resident-window-winner")
            return NativePrecommitVerdict::Admit;
        const auto& core = NativeExecutionConsumer::bound(*this).request_core();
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
        const auto* units = std::get_if<no::RemainingUnits>(&live_at_rank.remaining);
        require(units != nullptr, "resident-window row has no units left at precommit");
        observed_ = units->q;
        return NativePrecommitVerdict::Admit;
    }

    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        if (e.definition->request.label != "resident-window-winner") return;
        require(!callback, "resident-window callback executed twice");
        require(e.cursor.t == 0, "resident-window winner was not consumed at t=0");
        require(observed_ == 1, "resident-window precommit was not observed");
        no::Request replacement{no::Transact{observed_}, "resident-window-replaced", ""};
        replacement.trigger = no::Limit{50.0};
        const auto result = replace(victim_, replacement);
        require(result.status == no::ReplaceStatus::Replaced && result.successor,
                "resident-window replace-by-id failed");
        trace.add(156, static_cast<std::uint64_t>(result.status));
        const auto successor = consumer().request_core().hold_live(*result.successor);
        require(static_cast<bool>(successor), "resident-window replacement disappeared");
        snapshot(*this, trace, 162);
        callback = true;
    }

private:
    // Each order sent beyond what memory keeps puts the newest order of the first
    // bar into the file. The surviving prefix ends at resident - spill_rows
    // (exclusive); keep winner < victim < that cut for resident reads.
    static constexpr std::size_t spill_rows = 512;
    static constexpr std::size_t winner_index = resident - spill_rows - 2;
    static constexpr std::size_t victim_index = resident - spill_rows - 1;
    mutable double observed_ = 0; // the units of that row
    int bar_ = 0;
    no::RequestHandle victim_{};
};

inline Trace run_resident_window() {
    ResidentWindowHost h;
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "resident-window configure refused");
    const auto bars = tape();
    h.run(bars.data(), 4);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.callback, "resident-window notification callback never executed");
    finish(h, h.trace);
    return std::move(h.trace);
}

// Three rows win at the open. Leave one vacancy before the two new
// submissions: the first occupies it and the second forces make_book_room.
// The row behind the winners, the newest one from before this open, leaves
// memory for it; the winners, which still wait for their turns, stay.
// All original fills must keep their identities, order, point and price.
class MiddleSpillHost final : public NativeStrategyHost {
public:
    MiddleSpillHost() { set_broker_state_hash_recording(true); }
    Trace trace;
    std::size_t filled = 0;
    bool spilled = false;
    bool middle_spilled = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 100);
        if (++bar_ != 1) return;
        for (std::size_t i = 0; i < resident; ++i) {
            const bool winner = i == resident - 6 || i == resident - 3 || i == resident - 2;
            no::Request r{no::Transact{winner ? static_cast<double>(i - (resident - 7)) : 1},
                          winner ? "middle-winner" : "middle-rest", ""};
            r.trigger = no::Limit{winner ? 99.0 : 50.0};
            const auto result = submit(r);
            require(result.handle.has_value(), "middle spill setup: initial request refused");
            if (winner) winners_[next_++] = *result.handle;
            if (i == resident - 1) middle_ = *result.handle;
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        require(e.request().label == "middle-winner" && filled < winners_.size(),
                "middle spill: unexpected or extra fill");
        require(e.handle() == winners_[filled] && e.cursor.t == 0 && e.resolved_price == 98,
                "middle spill: retained candidate changed identity, cursor or price");
        // Hand arithmetic from population: indices 4090,4093,4094 carry
        // quantities 1,4,5 respectively; derive it from each accepted request.
        require(e.opened_units == std::get<no::Transact>(e.request().intent).signed_units,
                "middle spill: fill quantity belongs to another resident row");
        if (filled++ == 0) {
            point_ = e.cursor.point.ordinal;
            const auto& core = consumer().request_core();
            require(e.terminal && core.find_live(e.handle()) == nullptr,
                    "middle spill callback: winner had not been consumed before notification");
            const auto before = core.book_lookup_reads().rows;
            require(static_cast<bool>(core.hold_live(middle_)),
                    "middle spill callback: middle row missing before submissions");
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
            const auto reads = core.book_lookup_reads().rows;
            require(static_cast<bool>(core.hold_live(middle_)),
                    "middle spill callback: submissions lost the middle row");
            require(core.book_lookup_reads().rows == reads + 1,
                    "middle spill callback: submissions did not spill the middle row");
            middle_spilled = true;
            for (const auto& handle : padding)
                require(cancel(handle).status == no::CancelStatus::Cancelled,
                        "middle spill: padding cancellation refused");
        }
        require(e.cursor.point.ordinal == point_, "middle spill: later candidate moved to another matching point");
        snapshot(*this, trace, 102);
    }
private:
    int bar_ = 0;
    std::size_t next_ = 0;
    std::uint64_t point_ = 0;
    std::array<no::RequestHandle, 3> winners_{};
    no::RequestHandle middle_{};
};

inline Trace run_middle_spill() {
    MiddleSpillHost h;
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "middle spill run: native configuration refused");
    const auto bars = tape();
    h.run(bars.data(), 4);
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.spilled && h.filled == 3, "middle spill run: spill or one of the three expected fills missing");
    require(h.middle_spilled, "middle spill run: callback did not confirm a spilled middle row");
    finish(h, h.trace);
    return std::move(h.trace);
}

// A deterministic trailing-stop path checks observations while other orders wait.
// Hand oracle: sell trail arms at 100, initial stop is 100-2=98. The third
// bar reaches 106 without touching 98, raises best to 106, then crosses
// 106-2=104. Skipping the trail's observation leaves stop 98 and misses it.
class TrailHost final : public NativeStrategyHost {
public:
    TrailHost() { set_broker_state_hash_recording(true); }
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

inline Trace run_trail() {
    TrailHost h;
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
    finish(h, h.trace);
    return std::move(h.trace);
}

// A current execution trades only the order that it names. The orders that wait
// for a price stay as they were, in a run over bars and in a stream.
class CurrentExecutionHost final : public NativeStrategyHost {
public:
    CurrentExecutionHost() { set_broker_state_hash_recording(true); }
    Trace trace;
    bool current = false;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_run_begin() override {
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            no::Request r{no::Transact{1}, "current-beside", ""};
            if (i == 0) r.trigger = no::Limit{20};
            else if (i == 1) r.trigger = no::Stop{200};
            else if (i == 2) r.trigger = no::StopLimit{200, 201};
            // Stop already through the print, limit well below every print:
            // this real activation yields StopLimitLive, never an execution.
            else r.trigger = no::StopLimit{90, 50};
            const auto result = submit(r);
            require(result.handle.has_value(), "current execution setup: priced request refused");
            rows_[i] = *result.handle;
        }
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 110);
        if (++bar_ != 2) return;
        std::array<std::uint64_t, 4> before{};
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto row = consumer().request_core().hold_live(rows_[i]);
            require(static_cast<bool>(row), "current execution: a priced row was missing before it");
            before[i] = full_fold::value(*row);
        }
        const auto result = submit(no::Request{no::Transact{0.125}, "current-target", ""});
        require(result.handle.has_value(), "current execution setup: its target was refused");
        const auto executed = execute_current(NativeCurrentExecution{*result.handle});
        const auto* applied = std::get_if<no::ExecutionAppliedEvent>(&executed);
        require(applied && applied->cursor.point.provenance == NativePriceProvenance::CurrentExecution,
                "current execution: target did not produce a CurrentExecution event");
        current = true;
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto row = consumer().request_core().hold_live(rows_[i]);
            require(static_cast<bool>(row), "current execution: it consumed an unrelated priced row");
            require(full_fold::value(*row) == before[i], "current execution: it changed an unrelated priced row");
        }
        snapshot(*this, trace, 112);
    }
    void on_native_tick(const Bar&, const NativeTickContext&) override {
        snapshot(*this, trace, 114);
    }
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override {
        snapshot(*this, trace, 116);
    }
    void inspect_rows() {
        const auto& core = consumer().request_core();
        std::array<std::shared_ptr<const no::LiveRequest>, 4> rows;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            rows[i] = core.hold_live(rows_[i]);
            require(static_cast<bool>(rows[i]), "current execution: a priced row was missing at the end");
        }
        require(std::holds_alternative<no::StopLimitLive>(rows[3]->trigger_state),
                "current execution: the stop-limit beside it never entered its live state");
    }
private:
    int bar_ = 0;
    std::array<no::RequestHandle, 4> rows_{};
};

inline Trace run_current_execution() {
    Trace result;
    for (const bool forward : {false, true}) {
        CurrentExecutionHost h;
        auto spec = specification();
        spec.close_execution = NativeCloseExecution::AfterCalculation;
        require(h.configure_native(spec).status == NativeSetupStatus::Applied,
                "current execution run: native configuration refused");
        const auto bars = tape();
        if (forward) {
            require(h.stream_begin(bars.data(), 3, "5", "5"), "current execution stream: begin failed");
            require(h.stream_push_tick({start + 900000, 1, 100, 1}), "current execution stream: first observed tick refused");
            require(h.stream_advance_time(start + 1500000), "current execution stream: quiet interval advance failed");
            require(h.stream_push_tick({start + 1500001, 2, 100, 1}), "current execution stream: later observed tick refused");
            require(h.stream_end(true), "current execution stream: end failed");
        } else {
            h.run(bars.data(), 4);
        }
        require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
        require(h.current, "current execution run: it never took place");
        h.inspect_rows();
        finish(h, h.trace);
        result.words.insert(result.words.end(), h.trace.words.begin(), h.trace.words.end());
    }
    return result;
}

// A close that waits in the file stays bound, between two fills, to the position
// at the price at which it met its lots. 4095 waiting buys are older than both
// closes. The first close is the newest order that a price has seen when the
// signal is sent, so it leaves memory for the signal. The last buy leaves for
// the second close. The gap reaches only the signal.
class SpilledCloseHost final : public NativeStrategyHost {
public:
    SpilledCloseHost() { set_broker_state_hash_recording(true); }
    Trace trace;
    bool saw_signal = false;
    std::size_t spilled_book_closes = 0;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }

    void on_native_run_begin() override {
        put(no::Request{no::Transact{2}, "spilled-close-open", ""});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++bar_ == 1) {
            for (std::size_t i = 0; i < resident - 1; ++i) {
                no::Request entry{no::Transact{1.0}, "spilled-close-entry", ""};
                entry.trigger = no::Limit{97};
                entries_.push_back(put(entry));
            }
            closes_[0] = put(close_request("spilled-close-first"));
        } else if (bar_ == 2) {
            const auto& core = consumer().request_core();
            const auto first = core.hold_live(closes_[0]);
            require(first && std::holds_alternative<no::BookClose>(first->authority),
                    "spilled-close first close was not bound before spilling");
            no::Request signal{no::Transact{1.0}, "spilled-close-signal", ""};
            signal.trigger = no::Limit{98.5};
            put(signal);
            closes_[1] = put(close_request("spilled-close-tail"));
            require(core.live_size() > resident && core.book_spilled(),
                    "spilled-close population did not exceed kBookMax");
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        if (e.request().label != "spilled-close-signal") return;
        // "An opening or a print that has reached the limit trades it at that price"
        // (native_run_spec.hpp, limit_fill_penetration_ticks).
        require(!saw_signal && e.cursor.t == 0 && e.resolved_price == 98,
                "spilled-close signal missed the opening gap");
        require(physical_position().signed_units == 3,
                "spilled-close signal did not add one unit to two");
        const auto& core = consumer().request_core();
        const auto tail = core.hold_live(entries_.back());
        const auto* remaining = tail ? std::get_if<no::RemainingUnits>(&tail->remaining) : nullptr;
        require(e.terminal && remaining && remaining->q == 1
                    && core.live_size() == resident + 1,
                "spilled-close signal did not leave the expected working orders");
        std::array<std::uint64_t, 2> met{}; // the points at which the two closes met their lots
        for (std::size_t i = 0; i < closes_.size(); ++i) {
            const auto reads = core.book_lookup_reads().rows;
            const auto held = core.hold_live(closes_[i]);
            require(held && std::holds_alternative<no::BookClose>(held->authority),
                    "spilled-close comparison lost a bound close");
            const auto& bound = std::get<no::BookClose>(held->authority);
            require(bound.cycle == e.cycle_after && bound.side == no::Side::Long,
                    "spilled-close comparison bound to the wrong cycle or side");
            if (core.book_lookup_reads().rows > reads) ++spilled_book_closes;
            const auto* units = std::get_if<no::RemainingUnits>(&held->remaining);
            // Neither unreachable sell limit can spend its quarter unit.
            require(units && units->q == 0.25,
                    "spilled-close units differ from hand arithmetic");
            met[i] = bound.binding_cursor.point.ordinal;
            require(met[i] < e.cursor.point.ordinal,
                    "spilled-close was bound again before comparison");
        }
        // Record both points before cancelling any waiting buy.
        trace.add(160, e.cursor.point.ordinal);
        trace.add(161, met[0]);
        trace.add(162, met[1]);
        trace.add(170, native_continuation_hash());
        trace.add(171, broker_state_hash());
        saw_signal = true;
        // The other buys still wait for 97.
        for (const auto& entry : entries_)
            require(cancel(entry).status == no::CancelStatus::Cancelled,
                    "spilled-close cancellation answer differs");
    }

private:
    static no::Request close_request(const char* label) {
        no::Request close{no::Reduce{no::ExplicitUnits{0.25}}, label, ""};
        close.trigger = no::Limit{1000};
        return close;
    }
    no::RequestHandle put(const no::Request& request) {
        const auto result = submit(request);
        require(result.status == no::SubmitStatus::Accepted && result.handle.has_value(),
                "spilled-close request submission refused");
        return *result.handle;
    }
    int bar_ = 0;
    std::vector<no::RequestHandle> entries_;
    std::array<no::RequestHandle, 2> closes_{};
};

inline Trace run_spilled_close() {
    SpilledCloseHost h;
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "spilled-close run configuration refused");
    const std::array<Bar, 4> bars{{
        {100, 101, 100, 100, 1, start},
        {100, 101, 100, 100, 1, start + 300000},
        {100, 101, 100, 100, 1, start + 600000},
        {98, 100, 98, 98, 1, start + 900000}
    }};
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.saw_signal, "spilled-close comparison callback did not run");
    require(h.spilled_book_closes > 0, "spilled-close run had no bound close in the file at comparison");
    finish(h, h.trace);
    return std::move(h.trace);
}
} // namespace dormant_test

int main() {
    try {
        using namespace dormant_test;
        run_fast(0x12345678).print("fast-a");
        run_fast(0x9abcdef0).print("fast-b");
        run_fast(0x12345678, false, true).print("spilled-grid");
        run_fast(0x12345678, true).print("partial-failure");
        for (const std::uint64_t seed : {7, 18, 43, 70}) {
            run_mixed(seed, false).print("mixed-raw");
            run_mixed(seed, true).print("mixed-grid");
        }
        run_carried().print("carried");
        run_active().print("active-spill");
        run_overflow().print("mid-point-active-spill");
        run_ring_window().print("ring-keepalive");
        run_middle_spill().print("middle-spill");
        run_current_execution().print("current-execution");
        run_trail().print("active-trail");
        run_resident_window().print("resident-window");
        run_spilled_close().print("spilled-close");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_native_dormant_book_transcript: %s\n", e.what());
        return 1;
    }
}

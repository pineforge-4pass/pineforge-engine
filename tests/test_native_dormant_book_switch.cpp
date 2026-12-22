// Eager and dormant matching must produce identical transcripts and hashes.
// NativeExecutionConsumer::set_match_dormant(bool) selects the path, with
// read-only counters proving both paths run without hashing that choice.
#define PINEFORGE_DORMANT_BOOK_NO_MAIN
#include "test_native_dormant_book_transcript.cpp"

#include <string_view>

namespace {
using namespace dormant_test;

Trace switched(bool enabled, bool prepared) {
    Host h(0x12345678, prepared, enabled);
    // Select matching explicitly so both executions share the same inputs.
    // The switch itself must not alter the recorded state or transcript.
    h.consumer().set_match_dormant(enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "matching switch run configuration refused");
    const auto bars = tape();
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.crossed_up && h.crossed_down && h.ring_before && h.ring_after,
            "matching switch boundary crossings or ring callbacks did not run");
    if (enabled) {
        require(h.consumer().dormant_rows() > 0, "enabled matching switch run had no dormant rows");
        require(h.consumer().fast_points() > 0, "enabled matching switch run took no fast point");
        require(h.consumer().projected_reads() > 0, "enabled matching switch run did no projection");
        require(h.consumer().wakes_by_price() > 0, "enabled matching switch run did no price wake");
        require(h.consumer().eager_points() == 0, "enabled matching switch run unexpectedly used eager matching");
    } else {
        require(h.consumer().dormant_rows() == 0, "disabled matching switch run joined dormant rows");
        require(h.consumer().fast_points() == 0, "disabled matching switch run took a fast point");
        require(h.consumer().eager_points() > 0, "disabled matching switch run matched no eager point");
    }
    finish(h, h.trace);
    return std::move(h.trace);
}

// Keep 4095 waiting buys older than both closes. At the gap the dormant
// index wakes higher buy limits first, but only the signal meets its
// required depth. Its fill frees one slot: checking the second bound close
// for expiry spills the first again before the callback.
class SpilledCloseHost final : public NativeStrategyHost {
public:
    SpilledCloseHost(bool prepared, bool enabled) {
        set_broker_state_hash_recording(true);
        consumer().set_direct_mutation(!prepared);
        consumer().set_match_dormant(enabled);
    }
    Trace trace;
    bool saw_signal = false;
    std::size_t spilled_book_closes = 0;
    std::uint64_t dormant_rows_at_comparison = 0;
    std::uint64_t fast_points_at_comparison = 0;
    std::uint64_t wakes_at_comparison = 0;
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }

    void on_native_run_begin() override {
        put(no::Request{no::Transact{2}, "spilled-close-open", ""});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++bar_ == 1) {
            for (std::size_t i = 0; i < resident - 1; ++i) {
                no::Request entry{no::Transact{1.0}, "spilled-close-entry", ""};
                entry.trigger = no::Limit{99};
                entries_.push_back(put(entry));
            }
            closes_[0] = put(close_request("spilled-close-first"));
        } else if (bar_ == 2) {
            const auto& core = consumer().request_core();
            const auto first = core.hold_live(closes_[0]);
            require(first && std::holds_alternative<no::BookClose>(first->authority),
                    "spilled-close first close was not bound before spilling");
            // Eager spills the first close and then the signal. Dormant
            // spills the last two buys, which wake ahead of the signal.
            no::Request signal{no::Transact{1.0}, "spilled-close-signal", ""};
            signal.trigger = no::Limit{98.5, false, true};
            put(signal);
            closes_[1] = put(close_request("spilled-close-tail"));
            require(core.live_size() > resident && core.book_spilled(),
                    "spilled-close population did not exceed kBookMax");
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        if (e.request().label != "spilled-close-signal") return;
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
        std::array<no::Allowance, 2> allowances{};
        for (std::size_t i = 0; i < closes_.size(); ++i) {
            const auto reads = core.book_lookup_reads().rows;
            const auto held = core.hold_live(closes_[i]);
            require(held && std::holds_alternative<no::BookClose>(held->authority),
                    "spilled-close comparison lost a bound close");
            const auto& bound = std::get<no::BookClose>(held->authority);
            require(bound.cycle == e.cycle_after && bound.side == no::Side::Long,
                    "spilled-close comparison bound to the wrong cycle or side");
            if (core.book_lookup_reads().rows > reads) ++spilled_book_closes;
            const auto* units = std::get_if<no::AllowanceUnits>(&held->allowance);
            // Neither unreachable sell limit can spend its quarter unit.
            require(units && units->initial == 0.25 && units->left == 0.25,
                    "spilled-close allowance quantity differs from hand arithmetic");
            require(units->point_ordinal == bound.binding_cursor.point.ordinal
                        && units->point_ordinal < e.cursor.point.ordinal,
                    "spilled-close allowance was refreshed before comparison");
            allowances[i] = held->allowance;
        }
        dormant_rows_at_comparison = consumer().dormant_rows();
        fast_points_at_comparison = consumer().fast_points();
        wakes_at_comparison = consumer().wakes_by_price();
        // Record both binding allowances before cancelling any waiting buy.
        trace.add(160, e.cursor.point.ordinal);
        trace.add(161, std::min(std::get<no::AllowanceUnits>(allowances[0]).point_ordinal,
                                std::get<no::AllowanceUnits>(allowances[1]).point_ordinal));
        record_allowance(trace, 162, allowances[0]);
        record_allowance(trace, 166, allowances[1]);
        trace.add(170, native_continuation_hash());
        trace.add(171, broker_state_hash());
        saw_signal = true;
        // The other buys still need 99 - 5 * .25 = 97.75.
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

Trace switched_spilled_close(bool prepared, bool enabled) {
    SpilledCloseHost h(prepared, enabled);
    auto spec = specification();
    spec.limit_fill_penetration_ticks = 5;
    require(h.configure_native(spec).status == NativeSetupStatus::Applied,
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
    const auto spill_message = std::string("spilled-close comparison: switch ")
        + (enabled ? "on" : "off") + (prepared ? ", prepared: " : ", unprepared: ")
        + std::to_string(h.spilled_book_closes) + " of 2 BookClose rows on disk";
    require(h.spilled_book_closes > 0, spill_message.c_str());
    if (enabled) {
        require(h.dormant_rows_at_comparison > 0, "enabled spilled-close run had no dormant rows at comparison");
        require(h.fast_points_at_comparison > 0, "enabled spilled-close run took no fast point before comparison");
        require(h.wakes_at_comparison > 0, "enabled spilled-close run did no price wake before comparison");
    } else {
        require(h.dormant_rows_at_comparison == 0, "disabled spilled-close run joined dormant rows before comparison");
        require(h.fast_points_at_comparison == 0, "disabled spilled-close run took a fast point before comparison");
    }
    finish(h, h.trace);
    return std::move(h.trace);
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view group = argc > 1 ? argv[1] : "";
    if (argc > 2 || (argc == 2 && group != "unprepared" && group != "prepared")) return 2;
    try {
        for (const bool prepared : {false, true}) {
            if (argc == 2 && prepared != (group == "prepared")) continue;
            const auto off = switched(false, prepared);
            const auto on = switched(true, prepared);
            require(off.words == on.words, "eager/dormant matching switch transcript bytes differ");
            const auto active_off = dormant_test::run_active(prepared, false);
            const auto active_on = dormant_test::run_active(prepared, true);
            require(active_off.words == active_on.words,
                    "active-spill eager/dormant transcript bytes differ");
            const auto close_off = switched_spilled_close(prepared, false);
            const auto close_on = switched_spilled_close(prepared, true);
            require(close_off.words == close_on.words,
                    "spilled-close eager/dormant transcript bytes differ");
            const auto overflow_off = dormant_test::run_overflow(prepared, false);
            const auto overflow_on = dormant_test::run_overflow(prepared, true);
            require(overflow_off.words == overflow_on.words,
                    "mid-point active-spill eager/dormant transcript bytes differ");
            const auto ring_off = dormant_test::run_ring_window(prepared, false);
            const auto ring_on = dormant_test::run_ring_window(prepared, true);
            require(ring_off.words == ring_on.words, "keepalive eager/dormant transcript bytes differ");
            const auto middle_off = dormant_test::run_middle_spill(prepared, false);
            const auto middle_on = dormant_test::run_middle_spill(prepared, true);
            require(middle_off.words == middle_on.words, "middle-spill eager/dormant transcript bytes differ");
            const auto drivers_off = dormant_test::run_driver_matrix(prepared, false);
            const auto drivers_on = dormant_test::run_driver_matrix(prepared, true);
            require(drivers_off.words == drivers_on.words, "driver-matrix eager/dormant transcript bytes differ");
            const auto complete_off = dormant_test::run_complete(prepared, false);
            const auto complete_on = dormant_test::run_complete(prepared, true);
            require(complete_off.words == complete_on.words,
                    "completion before interior points changed eager/dormant transcript bytes");
            const auto trail_off = dormant_test::run_trail(prepared, false);
            const auto trail_on = dormant_test::run_trail(prepared, true);
            require(trail_off.words == trail_on.words, "active-trail eager/dormant transcript bytes differ");
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_native_dormant_book_switch: %s\n", e.what());
        return 1;
    }
}

#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/native_execution_consumer.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
using Phase = NativePathPhase;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60000;

struct Fill {
    char kind;
    int bar;
    int sub;
    Phase phase;
    double fraction;
    double price;
};

class Walk final : public source::PineStrategyHost {
public:
    explicit Walk(bool use_order) : use_order_(use_order) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    std::vector<Fill> fills;

private:
    bool use_order_;

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext& context) override {
        fills.push_back({fill.closed_units == 0.0 ? 'E' : fill.opened_units == 0.0 ? 'C' : '?',
                         fill.interval_index(), context.sub_index, fill.cursor.point.path_phase,
                         fill.cursor.t, fill.resolved_price});
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && !current_partial_bar()) {
            strategy_entry("unit", true, missing, missing, 1.0);
        } else if (bar_index_ == 1) {
            // On a chart path the second close fills on the last leg, so the
            // closing calculation sends the next entry.
            if (physical_position().signed_units == 0.0) {
                strategy_entry("unit", true, missing, missing, 1.0);
            } else if (closed_trade_count() < 2) {
                if (use_order_ && closed_trade_count() == 1)
                    strategy_order("reduce", false, 1.0);
                else
                    strategy_close("unit", "", missing, missing, false, 1);
            }
        }
    }
};

bool check(const char* name, bool flat, bool lower, bool use_order) {
    // A tie walks low first. The distinct control walks high first.
    const Bar fill_bar = flat ? Bar{73, 73, 73, 73, 8, 10 * minute}
                              : Bar{71, 74, 63, 68, 8, 10 * minute};
    std::vector<Bar> bars;
    if (lower) {
        // A ten-minute chart walks one-minute inputs. Its first lower bar holds
        // both extremes; the next lower open is distinct and on the same chart bar.
        for (int i = 0; i < 30; ++i) {
            const double price = i < 10 ? 67.0 : 81.0;
            bars.push_back({price, price, price, price, 8, i * minute});
        }
        bars[10] = fill_bar;
    } else {
        bars = {{67, 69, 62, 66, 8, 0}, fill_bar, {81, 85, 79, 83, 8, 20 * minute}};
    }
    Walk script(use_order);
    script.run(bars.data(), static_cast<int>(bars.size()), lower ? "1" : "10", "10", lower);
    const auto& got = script.fills;
    if (!script.last_error().empty() || got.size() != 5) {
        std::fprintf(stderr, "FAIL [%s] NOT COMPARED: expected 5 fills and no run error; "
                     "got %zu and '%s'\n", name, got.size(), script.last_error().c_str());
        return false;
    }
    const Phase first = flat ? Phase::Low : Phase::High;
    const Phase second = flat ? Phase::High : Phase::Low;
    const double first_price = flat ? fill_bar.low : fill_bar.high;
    const double second_price = flat ? fill_bar.high : fill_bar.low;
    // A lower path calculates at the fill itself. A chart path calculates at
    // the end of the leg, so the order fills at the start of the next one, at
    // the same price. Derived from that rule, not measured.
    const Fill expected[] = {
        {'E', 1, 0, Phase::Open, 0.0, fill_bar.open},
        {'C', 1, 0, lower ? Phase::Open : first, 0.0, fill_bar.open},
        {'E', 1, 0, lower ? first : second, lower ? 1.0 : 0.0, first_price},
        {'C', 1, 0, lower ? second : Phase::Close, lower ? 1.0 : 0.0, second_price},
        {'E', lower ? 1 : 2, lower ? 1 : 0, Phase::Open, 0.0, 81.0},
    };
    bool ok = true;
    for (std::size_t i = 0; i < got.size(); ++i) {
        const auto& a = got[i];
        const auto& e = expected[i];
        if (a.kind == e.kind && a.bar == e.bar && a.sub == e.sub && a.phase == e.phase
            && a.fraction == e.fraction && a.price == e.price) continue;
        std::fprintf(stderr, "FAIL [%s] fill %zu: expected %c bar %d/%d phase %d t=%g at %g; "
                     "got %c bar %d/%d phase %d t=%g at %g\n", name, i + 1,
                     e.kind, e.bar, e.sub, static_cast<int>(e.phase), e.fraction, e.price,
                     a.kind, a.bar, a.sub, static_cast<int>(a.phase), a.fraction, a.price);
        ok = false;
    }
    if (ok) std::printf("PASS [%s]: five fills at their expected points\n", name);
    return ok;
}

class SpillWalk final : public NativeStrategyHost {
public:
    bool accepted = false;
    bool acceptance_retired = false;
    bool spilled = false;
    std::uint64_t reads = 0;
    std::size_t fills = 0;
    Phase phase = Phase::None;
    int bar = -1;
    double fraction = missing;
    bool destination_kept = false;

private:
    const native_order::PathPoint destination_{1, 0, 2};
    native_order::RequestHandle handle_{};
    std::uint64_t acceptance_ = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index != 0) return;
        // The newest resident spills on the next submit. No price on the
        // walk reaches a filler, so the applied event can only be the order.
        native_order::Request filler{native_order::Transact{1.0}, "rest", ""};
        filler.trigger = native_order::Limit{7.0};
        for (int i = 0; i < 4095; ++i)
            if (!submit(filler).handle) return;
        native_order::Request order{native_order::Transact{1.0}, "later", ""};
        order.destination = destination_;
        const auto placed = submit(order);
        if (!placed.handle || !submit(filler).handle) return;
        handle_ = *placed.handle;
        acceptance_ = placed.event_ordinal;
        accepted = true;
    }

    void on_native_bar_open(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index != 1 || !accepted) return;
        // Without the original journal definition the book must supply the
        // destination from the spilled bytes, even if the prices all agree.
        acceptance_retired = native_event_window_start() > acceptance_;
        const auto& book = as_native_consumer(execution_consumer()).request_core();
        const auto before = book.book_lookup_reads().rows;
        const auto restored = book.hold_live(handle_);
        reads = book.book_lookup_reads().rows - before;
        spilled = book.book_spilled() && restored && restored->handle() == handle_;
    }

    void on_native_applied(const native_order::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        ++fills;
        phase = fill.cursor.point.path_phase;
        bar = fill.interval_index();
        fraction = fill.cursor.t;
        destination_kept = fill.request().label == "later" && fill.request().destination
            && *fill.request().destination == destination_;
    }
};

// the rule's consequence; no TradingView reading (engine-only)
bool spill_round_trip() {
    NativeRunSpec spec;
    spec.identity = {"spill-walk", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "AAA:XXX";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 5000;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    SpillWalk walk;
    const auto setup = walk.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "FAIL [spill] NOT COMPARED: expected setup status %d, got %d\n",
                     static_cast<int>(NativeSetupStatus::Applied), static_cast<int>(setup.status));
        return false;
    }
    const Bar bars[] = {{67, 69, 62, 66, 8, minute}, {73, 73, 73, 73, 8, 2 * minute}};
    walk.run(bars, 2, "1", "1");
    if (!walk.last_error().empty() || !walk.accepted || !walk.acceptance_retired ||
        !walk.spilled || walk.reads != 1 || walk.fills != 1) {
        std::fprintf(stderr, "FAIL [spill] NOT COMPARED: expected accepted/retired/spilled/reads/fills "
                     "1/1/1/1/1, no error; got %d/%d/%d/%llu/%zu, '%s'\n", walk.accepted,
                     walk.acceptance_retired, walk.spilled, static_cast<unsigned long long>(walk.reads),
                     walk.fills, walk.last_error().c_str());
        return false;
    }
    const bool ok = walk.destination_kept && walk.bar == 1 && walk.phase == Phase::High
        && walk.fraction == 1.0;
    std::printf("%s [spill]: expected same destination at bar 1 phase %d t=1; "
                "got kept=%d bar %d phase %d t=%g\n", ok ? "PASS" : "FAIL",
                static_cast<int>(Phase::High), walk.destination_kept, walk.bar,
                static_cast<int>(walk.phase), walk.fraction);
    return ok;
}
} // namespace

int main() {
    // the rule's consequence; no TradingView reading (engine-only)
    const bool repeated = check("equal chart extremes", true, false, false);
    // the rule's consequence; no TradingView reading (engine-only)
    const bool lower = check("equal lower extremes", true, true, false);
    // the rule's consequence; no TradingView reading (engine-only)
    const bool order = check("order at the second extreme", true, false, true);
    const bool distinct = check("distinct chart extremes", false, false, false);
    const bool spill = spill_round_trip();
    return repeated && lower && order && distinct && spill ? 0 : 1;
}

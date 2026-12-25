// R5 lane PERF-L2: the fused settlement allocates nothing.
//
// A fill of the common case -- an opening from flat, the whole lot closing, a
// transaction or a ReverseTo through flat -- is inspected, previewed and
// settled in one pass on the stack
// (BacktestEngine::NativeSettlementStage::OneLot,
// src/engine_execution.cpp). Before the lane each of those calls staged the
// settlement into a NativeSettlementStage whose vectors (the closing lots,
// their quantities, the quoted costs, the survivors) and whose close rows
// (NativeSettlementRows) were heap-allocated per call: 12 to 15 allocations
// per closing fill across inspect, preview and settle, and 3 per opening.
//
// This row counts every allocation (global_allocation_replacement.hpp) around
// each call on a warm engine -- its ledger backing is open, lot and stream
// vectors hold room, the identifiers fit the string's inline buffer, and the precommit
// preview writes into a vector with room -- and requires zero for every call,
// fill shape and fee form. The test picks the cuts itself (planted_lots.hpp),
// outside the counted calls. It then reports, without a bound, the
// allocations per fill of two whole runs through the matcher (a market book
// and a bracket book), whose other per-fill work (plans, events, receipts)
// is not this lane's.
//
// A close is also counted with texts wider than that buffer. The ledger packs
// them from the lot and the fill, so the closed row needs no copy of its own.
//
// Fail-before: the row compiles on the lane's base, where every call
// allocates (the counts are in the lane's report). Source-free, so it also
// runs in the kernel-only profile.
#include "global_allocation_replacement.hpp"
#include "../src/engine_settlement_stage.hpp"
#include "planted_lots.hpp"

#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace ex = pineforge::execution;
namespace no = pineforge::native_order;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

class Warm final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    // Lot/action capacity; direct_calls also warms the paged trade backing.
    Warm(CommissionType fee, double value, bool stream) {
        commission_type_ = fee;
        commission_value_ = value;
        stream_observe_actions_ = stream;
        trades_.reserve(64);
        pyramid_entries_.reserve(8);
        stream_order_actions_.reserve(64);
        current_bar_.timestamp = 60000;
    }

    void widen_texts() {
        lot_id_.assign(40, 'a');
        lot_comment_.assign(40, 'b');
        fill_id_.assign(40, 'c');
        fill_comment_.assign(40, 'd');
    }
    bool newest_row_has_texts() const {
        const auto row = trades_.back();
        return row.entry_id == lot_id_ && row.entry_comment == lot_comment_
            && row.exit_id == fill_id_ && row.exit_comment == fill_comment_;
    }

    void hold(bool is_long, double qty) {
        PyramidEntry lot{100.0, 1000, qty, lot_id_, 0, lot_comment_};
        lot.entry_incarnation = 7;
        lot.entry_commission_paid = 0.1;
        pyramid_entries_.clear();
        pyramid_entries_.push_back(lot);
        position_side_ = is_long ? PositionSide::LONG : PositionSide::SHORT;
        position_qty_ = qty;
        position_entry_price_ = 100.0;
        position_entry_count_ = 1;
        position_cycle_seq_ = 4;
        next_position_cycle_seq_ = 5;
    }

    void flat() {
        pyramid_entries_.clear();
        position_side_ = PositionSide::FLAT;
        position_qty_ = 0.0;
        position_entry_count_ = 0;
        position_cycle_seq_ = 0;
    }

    struct Counts {
        std::size_t inspect = 0;
        std::size_t preview = 0;
        std::size_t settle = 0;
        ex::Status status = ex::Status::NoEffect;
    };

    // One fill through the three entries in the consumer's order, counting
    // each call's allocations. The settlement takes the stage itself, or the
    // one its preview kept.
    Counts fill(const planted::Action& action, bool keep) {
        Counts counts;
        ex::Fill fill{120.0, fill_id_, fill_comment_, 100};
        ex::PhysicalExecutionContext context;
        context.effective_time_ms = 120000;
        context.interval_index = 3;
        const double fx = planted::Engine::rate(*this, {});

        const auto quoted = planted::Engine::cuts(*this, action, fill, fx);
        std::size_t before = global_allocation::allocations;
        const auto inspection = quoted.inspect(*this, fill);
        counts.inspect = global_allocation::allocations - before;
        CHECK(inspection.status == ex::Status::Applied);

        fill.commission_account = inspection.current_ticket;
        auto stage = planted::Engine::cuts(*this, action, fill, fx);
        detail::Room<NativeSettlementStage::OneLot> kept;
        before = global_allocation::allocations;
        const auto readiness = stage.preview(*this, fill, context, account_, row_pnl_,
                                             keep ? &kept : nullptr);
        counts.preview = global_allocation::allocations - before;
        CHECK(readiness == ex::Status::Applied);
        CHECK(static_cast<bool>(kept) == keep);
        if (static_cast<bool>(kept) != keep) return counts;

        planted::Engine::Rows booked;
        planted::Engine::book(*this, stage, fill, booked);
        if (keep) kept->booked_cuts = stage.booked_cuts;
        before = global_allocation::allocations;
        const auto result = keep ? kept->settle_kept(*this, fill, context)
                                 : commit_native_settlement_stage(stage, fill, context);
        counts.settle = global_allocation::allocations - before;
        counts.status = result.status;
        return counts;
    }

private:
    std::string lot_id_ = "E", lot_comment_, fill_id_ = "X", fill_comment_ = "c";
    ex::AccountEffectProjection account_;
    std::vector<double> row_pnl_ = std::vector<double>(4);
};

void direct_calls() {
    struct Shape {
        const char* name;
        bool held;
        bool is_long;
        planted::Action action;
        bool keep;  // the settlement takes the stage its preview kept
    };
    const Shape shapes[] = {
        {"open long from flat", false, true, order_action::Transact{2.0}, false},
        {"open short from flat", false, true, order_action::Transact{-2.0}, false},
        {"flatten the lot", true, true, ex::Flatten{}, false},
        {"reduce the whole lot", true, false, order_action::Reduce{2.0}, false},
        {"transact to flat", true, true, order_action::Transact{-2.0}, false},
        {"transact through flat", true, false, order_action::Transact{3.0}, false},
        {"reverse to a target", true, true, ex::ReverseTo{-1.5}, true},
    };
    const CommissionType fees[] = {CommissionType::PERCENT, CommissionType::CASH_PER_ORDER,
                                   CommissionType::CASH_PER_CONTRACT};
    int calls = 0;
    std::size_t total = 0;
    for (const auto fee : fees) {
        for (const bool stream : {false, true}) {
            Warm engine(fee, fee == CommissionType::PERCENT ? 0.1 : 1.5, stream);
            // reserve() does not open the paged ledger's index/payload files.
            // Complete a real close before the census of warmed calls.
            engine.hold(true, 2.0);
            const auto warm = engine.fill(ex::Flatten{}, false);
            CHECK(warm.status == ex::Status::Applied);
            CHECK(engine.trade_count() == 1);
            for (const auto& shape : shapes) {
                if (shape.held) engine.hold(shape.is_long, 2.0);
                else engine.flat();
                const auto counts = engine.fill(shape.action, shape.keep);
                CHECK(counts.status == ex::Status::Applied);
                const std::size_t sum = counts.inspect + counts.preview + counts.settle;
                if (sum != 0) {
                    std::printf("  %s (fee %d, stream %d): inspect %zu, preview %zu, "
                                "settle %zu allocations\n", shape.name, static_cast<int>(fee),
                                stream ? 1 : 0, counts.inspect, counts.preview, counts.settle);
                }
                CHECK(counts.inspect == 0);
                CHECK(counts.preview == 0);
                CHECK(counts.settle == 0);
                calls += 3;
                total += sum;
            }
        }
    }
    std::printf("direct calls: %d settlement calls on warm engines, %zu allocations\n", calls,
                total);
}

void closes_with_wide_texts() {
    // In a run the row waits in the ledger's window. Alone it goes to its files.
    for (const bool in_run : {false, true}) {
        const detail::ScratchRun::Scope scope(
            in_run ? std::make_shared<detail::ScratchRun>(1 << 20) : nullptr);
        Warm engine(CommissionType::PERCENT, 0.1, false);
        engine.widen_texts();
        for (int close = 0; close < 3; ++close) {
            engine.hold(true, 2.0);
            const auto counts = engine.fill(ex::Flatten{}, close == 2);
            CHECK(counts.status == ex::Status::Applied);
            if (close == 0) continue; // The first row opens the ledger's files.
            const std::size_t sum = counts.inspect + counts.preview + counts.settle;
            if (sum != 0) {
                std::printf("  wide texts (in a run %d): inspect %zu, preview %zu, "
                            "settle %zu allocations\n", in_run ? 1 : 0, counts.inspect,
                            counts.preview, counts.settle);
            }
            CHECK(sum == 0);
        }
        CHECK(engine.newest_row_has_texts());
    }
}

// PERF0-K's common-case books, run through the matcher: a market entry and a
// flatten every fifth bar, and a market entry whose fill arms a take-profit
// and a stop-loss on its own lot in one OCA group.
class Book final : public NativeStrategyHost {
public:
    explicit Book(bool bracket) : bracket_(bracket) {}
    long fills = 0;
    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        ++bars_;
        const double position = physical_position().signed_units;
        if (!bracket_) {
            if (bars_ % 5 == 0) {
                no::Request request;
                if (position == 0.0) request.intent = no::Transact{1.0};
                else request.intent = no::Flatten{};
                request.label = "m";
                (void)submit_market(request);
            }
            return;
        }
        if (position != 0.0 || bars_ % 5 != 0) return;
        const auto parent = submit(no::Request{no::Transact{1.0}, "E", ""});
        if (!parent.handle) return;
        no::WaitForApplied wait;
        wait.parent = *parent.handle;
        no::Member member;
        member.group = static_cast<std::uint64_t>(bars_);
        no::Request take{no::Reduce{no::ExplicitUnits{1.0}}, "x", ""};
        take.trigger = no::Limit{bar.close * 1.004};
        take.owner = wait;
        take.group = member;
        no::Request stop{no::Reduce{no::ExplicitUnits{1.0}}, "x", ""};
        stop.trigger = no::Stop{bar.close * 0.996};
        stop.owner = wait;
        stop.group = member;
        (void)submit(take);
        (void)submit(stop);
    }
    void on_native_applied(const no::ExecutionAppliedEvent&, const NativeDecisionContext&) override {
        ++fills;
    }

private:
    bool bracket_;
    long bars_ = 0;
};

std::vector<Bar> tape(int count) {
    std::vector<Bar> bars;
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    double price = 100.0;
    for (int index = 0; index < count; ++index) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        const double move = static_cast<double>(static_cast<int>(state % 9) - 4) * 0.25;
        const double open = price;
        const double close = price + move;
        Bar bar{};
        bar.open = open;
        bar.close = close;
        bar.high = (open > close ? open : close) + 0.25;
        bar.low = (open < close ? open : close) - 0.25;
        bar.volume = 1.0;
        bar.timestamp = 1736121600000LL + static_cast<std::int64_t>(index) * 300000;
        bars.push_back(bar);
        price = close;
    }
    return bars;
}

void matcher_runs() {
    for (const bool bracket : {false, true}) {
        NativeRunSpec spec;
        spec.identity = {"l2-alloc", 1};
        spec.input_tf = "5";
        spec.script_tf = "5";
        spec.tickerid = "TEST:L2ALLOC";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
        spec.initial_capital = 1.0e6;
        spec.point_value = 1.0;
        spec.account_fx = 1.0;
        spec.price_tick = 0.25;
        spec.fee_kind = NativeFeeKind::Percent;
        spec.fee_value = 0.05;
        const auto bars = tape(2000);
        Book host(bracket);
        CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
        const std::size_t before = global_allocation::allocations;
        host.run(bars.data(), static_cast<int>(bars.size()));
        const std::size_t allocations = global_allocation::allocations - before;
        CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
        CHECK(host.fills > 100);
        std::printf("%s book: %ld fills, %zu allocations in the run, %.2f per fill "
                    "(reported, not bounded)\n", bracket ? "bracket" : "market", host.fills,
                    allocations, host.fills ? static_cast<double>(allocations) / host.fills : 0.0);
    }
}

}  // namespace

int main() {
    direct_calls();
    closes_with_wide_texts();
    matcher_runs();
    std::printf("%d checks\n", checks);
    if (failures != 0) {
        std::printf("test_native_fused_settlement_allocations: %d of %d checks failed\n",
                    failures, checks);
        return 1;
    }
    std::printf("test_native_fused_settlement_allocations: ok\n");
    return 0;
}

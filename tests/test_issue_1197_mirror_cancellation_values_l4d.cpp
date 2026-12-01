// Issue #1197: pin the exact values of all ten cancellation fields in the
// C order mirror (pf_pending_order_v1_t) read through strategy_pending_order_get.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/pineforge.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;
using pineforge::source::L4dCancellationReceiptView;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { \
    std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); ++failures; \
} } while (0)

class Probe final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true);
    }

    using Mutation = std::function<void(L4dCancellationReceiptView&)>;

    void mutate(const Mutation& mutation) {
        CHECK(!pending_orders_.empty());
        if (pending_orders_.empty()) return;
        auto* receipt = adapter_.fixture_mutable_cancellation(0);
        CHECK(receipt != nullptr);
        if (!receipt) return;
        L4dCancellationReceiptView view(*receipt);
        mutation(view);
    }

    bool read_receipt_enums(int32_t& cause, int32_t& state,
                            int32_t& close_claim_release) {
        if (pending_orders_.empty()) return false;
        if (auto* receipt = adapter_.fixture_mutable_cancellation(0)) {
            cause = static_cast<int32_t>(receipt->cause);
            state = static_cast<int32_t>(receipt->state);
            close_claim_release = static_cast<int32_t>(receipt->close_claim_release);
            return true;
        }
        return false;
    }
};

void fresh(Probe& p) {
    const Bar bar{100, 101, 99, 100, 1, 0};
    p.run(&bar, 1); // market entry remains pending until a second bar
}

pf_pending_order_v1_t mirror(Probe& p) {
    pf_pending_order_v1_t out{};
    CHECK(strategy_pending_order_get(&p, 0, &out, sizeof(out)) == 0);
    return out;
}

CancellationTarget target(uint64_t inc, int64_t owner, uint64_t revision) {
    return CancellationTarget{inc, owner, revision};
}

template <typename Receipt>
void cancel_with(Receipt& c, CancellationCause cause,
                 uint64_t source, int64_t sequence,
                 CancellationTarget t) {
    CHECK(c.cancel(cause, source, sequence, t, t) == CancellationResult::Applied);
}

void check_mirror_cancellation_exact_values() {
    Probe p;
    fresh(p);

    constexpr uint64_t kSourceIncarnation = 7001;
    constexpr int64_t kSourceSequence = 4;
    const CancellationTarget kTarget = target(701, 3, 9);
    constexpr double kCloseClaimConsumed = 2.5;
    constexpr double kCloseClaimRetired = 0.25;

    p.mutate([&](L4dCancellationReceiptView& c) {
        CHECK(c.bind_close_claim(kCloseClaimConsumed, kCloseClaimRetired));
        cancel_with(c, CancellationCause::Dependency,
                    kSourceIncarnation, kSourceSequence, kTarget);
    });

    int32_t receipt_cause = -1;
    int32_t receipt_state = -1;
    int32_t receipt_release = -1;
    CHECK(p.read_receipt_enums(receipt_cause, receipt_state, receipt_release));

    // Hand-derived expected values from the calls above and
    // L4dCancellationReceiptView (tests/l4d_native_route_guard.hpp:150-191):
    //  1. cancellation_cause:
    //     cancel() stores static_cast<PineCancellationCause>(CancellationCause::Dependency)
    //     in receipt.cause (l4d_native_route_guard.hpp:171), matching
    //     static_cast<int32_t>(CancellationCause::Dependency) and receipt_cause.
    //  2. cancellation_state:
    //     cancel() transitions receipt.state from 0 (active) to 1 (Cancelled)
    //     (l4d_native_route_guard.hpp:161,172), matching receipt_state == 1.
    //  3. cancellation_close_claim_release:
    //     bind_close_claim(2.5, 0.25) satisfies valid_claim (both finite, 2.5 > 0,
    //     0.25 >= 0) and sets receipt.close_claim_release = 2 (Pending)
    //     (l4d_native_route_guard.hpp:184-189), matching
    //     static_cast<int32_t>(CloseClaimRelease::Pending) and receipt_release == 2;
    //     cancel() leaves the claim unreleased, so it stays Pending.
    //  4. cancellation_source_incarnation:
    //     cancel() stores source_incarnation = 7001 (l4d_native_route_guard.hpp:173).
    //  5. cancellation_source_sequence:
    //     cancel() stores source_sequence = 4 (l4d_native_route_guard.hpp:174).
    //  6. cancellation_target_incarnation:
    //     cancel() stores target.incarnation = 701 (l4d_native_route_guard.hpp:175).
    //  7. cancellation_target_owner:
    //     cancel() stores target.owner = 3 (l4d_native_route_guard.hpp:176).
    //  8. cancellation_target_revision:
    //     cancel() stores target.revision = 9 (l4d_native_route_guard.hpp:177).
    //  9. cancellation_close_claim_consumed:
    //     bind_close_claim(2.5, 0.25) stores 2.5 (exact IEEE-754 binary double: 5 * 2^-1)
    //     (l4d_native_route_guard.hpp:187).
    // 10. cancellation_close_claim_retired:
    //     bind_close_claim(2.5, 0.25) stores 0.25 (exact IEEE-754 binary double: 1 * 2^-2)
    //     (l4d_native_route_guard.hpp:188).
    CHECK(receipt_cause == static_cast<int32_t>(CancellationCause::Dependency));
    CHECK(receipt_state == 1);
    CHECK(receipt_release == static_cast<int32_t>(CloseClaimRelease::Pending));
    CHECK(receipt_release == 2);

    const pf_pending_order_v1_t cm = mirror(p);
    CHECK(cm.cancellation_cause == receipt_cause);
    CHECK(cm.cancellation_state == receipt_state);
    CHECK(cm.cancellation_close_claim_release == receipt_release);
    CHECK(cm.cancellation_source_incarnation == kSourceIncarnation);
    CHECK(cm.cancellation_source_sequence == kSourceSequence);
    CHECK(cm.cancellation_target_incarnation == kTarget.incarnation);
    CHECK(cm.cancellation_target_owner == kTarget.owner);
    CHECK(cm.cancellation_target_revision == kTarget.revision);
    CHECK(cm.cancellation_close_claim_consumed == kCloseClaimConsumed);
    CHECK(cm.cancellation_close_claim_retired == kCloseClaimRetired);
}
}

int main() {
    check_mirror_cancellation_exact_values();
    std::printf("issue #1197 mirror cancellation exact values: %d failures\n", failures);
    return failures ? 1 : 0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost

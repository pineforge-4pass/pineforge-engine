#include <pineforge/source/pine_native_host.hpp>
#include <pineforge/pending_order_mirror.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

using namespace pineforge;
namespace {
int failures = 0;
#define CHECK(value) do { if (!(value)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #value); } } while (0)

class MirrorProbe final : public source::PineNativeHost {
public:
    int call_bar = -1;
    bool chart_call = false;
    MirrorProbe() {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 10;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("L", true, 50.0);
            strategy_exit("X", "L", 105.0, std::numeric_limits<double>::quiet_NaN(),
                          10.0, std::numeric_limits<double>::quiet_NaN(),
                          std::numeric_limits<double>::quiet_NaN(), 100.0);
            link_.standing_orders([&](const auto& order) {
                if (order.id == "X" && order.from_entry == "L") {
                    chart_call = !adapter_.fixture_coof_recalc_active();
                    call_bar = pine_bar_index();
                }
                return true;
            });
        }
    }
};

class DualStopProbe final : public source::PineNativeHost {
public:
    NativePathPhase first = NativePathPhase::None;
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (first == NativePathPhase::None) first = event.cursor.point.path_phase;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("L", true, std::numeric_limits<double>::quiet_NaN(), 105.0);
            strategy_entry("S", false, std::numeric_limits<double>::quiet_NaN(), 95.0);
        }
    }
};

void projection_comes_from_live_facts() {
    MirrorProbe probe;
    const Bar bars[] = {{100,100,100,100,1,1000}, {100,100,100,100,1,2000},
                        {100,100,100,100,1,3000}};
    probe.run(bars, 3);
    CHECK(probe.last_error().empty());
    const auto& view = probe.pending_intent_view();
    // The buy limit rests below every bar. X has a request but no lot yet.
    CHECK(view.size() == 2);
    pf_pending_order_v1_t entry{}, row{};
    CHECK(view.copy_v1(0, &entry) == 0);
    CHECK(std::strcmp(entry.id, "L") == 0 && entry.is_long == 1);
    // Rule 18: only the limit was written; the declared one unit is made at
    // the call and the view shows it. expectation corrected: NaN -> 1.
    CHECK(entry.limit_price == 50.0 && entry.qty == 1.0);
    double units = 0;
    int close_only = -1, partition = -1;
    CHECK(view.probe_fill_qty(0, 50.0, &units, &close_only, &partition) == 0);
    CHECK(!close_only && units == 1.0);
    CHECK(view.copy_v1(1, &row) == 0);
    CHECK(row.struct_version == 1 && row.size == sizeof(row));
    CHECK(std::strcmp(row.id, "X") == 0 && std::strcmp(row.from_entry, "L") == 0);
    CHECK(row.limit_price == 105.0 && row.qty_percent == 100.0);
    CHECK(std::isnan(row.qty) && view.level_resolved(1) == 0);
    CHECK(probe.chart_call);
    // Derived from rule 9 (machine play); no TradingView reading; probe row.
    CHECK(probe.call_bar == 0);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-waiting-limit filed
    CHECK(row.birth_cause == static_cast<std::int32_t>(OrderBirthCause::Unattributed));
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-waiting-limit filed
    CHECK(row.birth_bar == -1 && row.coof_cascade_seg_i == -1);
    CHECK(row.cancellation_state == 0);
    double stop = 0.0, limit = 0.0, trail_activation = 0.0;
    CHECK(view.effective_levels(1, &stop, &limit, &trail_activation) == 0);
    CHECK(std::isnan(stop) && limit == row.limit_price && std::isnan(trail_activation));
}

void tied_extremes_fill_the_short_stop_first() {
    DualStopProbe probe;
    const Bar bars[] = {{100,101,99,100,1,1000}, {100,110,90,100,1,2000}};
    probe.run(bars, 2);
    CHECK(probe.last_error().empty());
    CHECK(probe.first == NativePathPhase::Low);
    // 100 - 90 = 110 - 100 = 10, so the low comes first (derived from rule 1).
    // expectation corrected: 0 -> 2, because both stops fill and the short at 95 precedes the long at 105.
    CHECK(probe.last_bar_dual_entry_path() == 2);
}
} // namespace

int main() {
    projection_comes_from_live_facts();
    tied_extremes_fill_the_short_stop_first();
    std::printf("L4c live pending mirror: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}

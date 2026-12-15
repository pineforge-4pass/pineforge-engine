#include <pineforge/compat/pine/exit_activation.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

using namespace pineforge;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(expression) do { ++checks; if (!(expression)) { \
    ++failures; std::fprintf(stderr, "FAIL %s:%d: %s\n", \
                             __FILE__, __LINE__, #expression); } } while (false)

class LaterSameOpenRoute final : public source::PineStrategyHost {
public:
    LaterSameOpenRoute() {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 4;
        config.calc_on_order_fills = true;
        config.margin_long = 0.0;
        config.margin_short = 0.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0 && !seeded_) {
            seeded_ = true;
            strategy_entry("E", true, kNaN, kNaN, 1.0);
            return;
        }
        if (pine_bar_index() != 1) return;
        if (broker_fill_event_seq_ == 1 && !same_open_add_) {
            same_open_add_ = true;
            strategy_entry("A", true, kNaN, kNaN, 1.0);
            return;
        }
        if (broker_fill_event_seq_ < 2 || exit_issued_) return;
        exit_issued_ = true;
        strategy_exit("X", "E", 99.0, kNaN);
        const auto& view = pending_intent_view();
        for (int index = 0; index < view.size(); ++index) {
            pf_pending_order_v1_t candidate{};
            if (view.copy_v1(index, &candidate) == 0
                && std::strcmp(candidate.id, "X") == 0) {
                mirror_ = candidate;
                fill_reply = adapter_.fixture_coof_recalc_active();
                if (const auto point = current_execution_point())
                    phase = point->decision.coordinate.path_phase;
                captured_ = true;
                break;
            }
        }
    }

    bool captured() const noexcept { return captured_; }
    bool fill_reply = false;
    NativePathPhase phase = NativePathPhase::None;
    const pf_pending_order_v1_t& mirror() const noexcept { return mirror_; }

private:
    bool seeded_ = false;
    bool same_open_add_ = false;
    bool exit_issued_ = false;
    bool captured_ = false;
    pf_pending_order_v1_t mirror_{};
};

// Derived, not measured: the open has one calculation. Its add trades
// on the fall, so the low's calculation places the exit.
void native_route_later_same_open() {
    LaterSameOpenRoute route;
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 1'000},
        {100, 112, 94, 100, 1, 2'000},
        {100, 100, 100, 100, 1, 3'000},
    };
    route.run(bars, 3);
    CHECK(route.last_error().empty());
    CHECK(route.captured());
    if (!route.captured()) return;
    const auto& row = route.mirror();
    CHECK(route.fill_reply);
    // Derived from rule 3 (machine play); no TradingView reading; probe row.
    CHECK(route.phase == NativePathPhase::Low);
    CHECK(std::strcmp(row.id, "X") == 0 && std::strcmp(row.from_entry, "E") == 0);
    CHECK(row.is_long == 0 && row.qty == 1.0);
    CHECK(row.limit_price == 99.0 && std::isnan(row.stop_price));
    // Even during the fill calculation the queue only describes the working limit.
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-exit-birth filed
    CHECK(row.birth_cause == static_cast<std::int32_t>(OrderBirthCause::Unattributed));
    CHECK(row.birth_bar == -1 && row.birth_cursor_index == -1 && std::isnan(row.birth_cursor_price));
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-exit-birth filed
    CHECK(row.pine_birth_reach == 0);
    CHECK(row.pine_exit_activation_present == 0U);
    CHECK(row.pine_exit_activation_limit_continuation_present == 0U);
    CHECK(row.pine_exit_activation_limit_continuation_cause == 0);
    CHECK(row.pine_exit_activation_entry_bar_at_birth == 0);
    CHECK(row.leg_activation_limit_first_bar == 0);
}
} // namespace

int main() {
    native_route_later_same_open();
    std::printf("L8b exit activation: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

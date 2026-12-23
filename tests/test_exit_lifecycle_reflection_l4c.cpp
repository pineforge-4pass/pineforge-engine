#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <pineforge/pending_order_mirror.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

using namespace pineforge;

namespace {
int checks = 0;
int failed = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)
constexpr double na = std::numeric_limits<double>::quiet_NaN();

class ProjectionProbe final : public pineforge::source::PineStrategyHost {
public:
    ProjectionProbe() {
        initial_capital_ = 100000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", true, na, na, 1);
        if (bar_index_ == 1) {
            strategy_exit("X", "E", 110, 95, na, na, na, 100, "reflection");
            const auto& view = pending_intent_view();
            // expectation corrected: 2 -> 1, because the host shows one row per exit with both prices.
            // The machine keeps two orders (rule 11).
            CHECK(view.size() == 1);
            CHECK(view.copy_v1(0, &exit_row) == 0);
            CHECK(std::strcmp(exit_row.id, "X") == 0);
            CHECK(std::strcmp(exit_row.from_entry, "E") == 0);
        }
    }
    pf_pending_order_v1_t exit_row{};
};

void reflection_contract() {
    ProjectionProbe probe;
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,111,94,100,1,120000}};
    probe.run(bars, 3);
    const auto& row = probe.exit_row;
    CHECK(probe.last_error().empty());
    CHECK(row.struct_version == PF_PENDING_ORDER_STRUCT_VERSION
          && row.size == sizeof(pf_pending_order_v1_t));
    CHECK(row.type == 2);
    CHECK(row.is_long == 0);
    // expectation corrected: NaN -> 110, because the stop row also carries the limit.
    CHECK(std::abs(row.limit_price - 110) < 1e-9);
    CHECK(std::abs(row.stop_price - 95) < 1e-9);
    // expectation corrected: unattributed -> chart, because the script calls X on bar 1.
    CHECK(row.birth_cause == static_cast<int>(OrderBirthCause::ChartEvaluation));
    CHECK(row.birth_bar == 1);
    // expectation corrected: absent -> 110 and 95, because the exit keeps both original prices.
    CHECK(row.legs_definition_value_present == 1);
    CHECK(row.legs_definition_stop_price == 95);
    CHECK(row.legs_definition_limit_price == 110);
}

class DefinitionProbe final : public pineforge::source::PineStrategyHost {
public:
    DefinitionProbe() {
        initial_capital_ = 100000;
        set_syminfo_mintick(0.25);
    }

    void on_source_bar(const Bar&) override {
        const auto& view = pending_intent_view();
        pf_pending_order_v1_t row{};
        if (bar_index_ == 0) {
            strategy_entry("E", true, 101, na, 4);
            CHECK(view.copy_v1(0, &row) == 0);
            CHECK(row.limit_price == 101 && row.legs_definition_value_present == 0);
            CHECK(std::isnan(row.legs_definition_limit_price));

            strategy_exit("trail", "E", na, na, 12, 3, 120, na, "", 1);
            CHECK(view.copy_v1(1, &row) == 0);
            CHECK(row.legs_definition_value_present == 1);
            CHECK(row.legs_definition_trail_points == 12 && row.legs_definition_trail_offset == 3);
            CHECK(row.legs_definition_trail_price == 120);
        }
        if (bar_index_ != 1) return;
        strategy_exit("ticks", "E", na, na, na, na, na, na, "", 2, "", 8, 6);
        CHECK(view.copy_v1(1, &row) == 0);
        CHECK(row.legs_definition_value_present == 1);
        CHECK(row.legs_definition_profit_ticks == 8 && row.legs_definition_loss_ticks == 6);
        CHECK(std::isnan(row.legs_definition_limit_price) && std::isnan(row.legs_definition_stop_price));

        // The earlier exits took three units. The last call still asked for four.
        strategy_exit("rest", "E", 115, 90, na, na, na, na, "", 4);
        CHECK(view.copy_v1(2, &row) == 0);
        CHECK(row.legs_definition_value_present == 1);
        CHECK(row.legs_definition_limit_price == 115 && row.legs_definition_stop_price == 90);
        CHECK(row.quantity_intent_kind == 2 && row.quantity_intent_units == 4);
        CHECK(row.qty == 1 && !row.requested_partial && !row.quantity_reservation_present);
        const auto id = row.legs_definition_incarnation;
        const auto revision = row.legs_definition_revision;
        CHECK(id != 0 && revision != 0);
        strategy_exit("rest", "E", 116, na, na, na, na, na, "", 4);
        CHECK(view.copy_v1(2, &row) == 0);
        CHECK(row.legs_definition_incarnation == id && row.legs_definition_revision > revision);
        CHECK(row.legs_definition_limit_price == 116 && std::isnan(row.legs_definition_stop_price));
    }
};

void definition_contract() {
    DefinitionProbe probe;
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000}};
    probe.run(bars, 2);
    CHECK(probe.last_error().empty());
}
} // namespace

int main() {
    reflection_contract();
    definition_contract();
    std::printf("canonical reflection: %d checks, %d failures\n", checks, failed);
    return failed ? 1 : 0;
}

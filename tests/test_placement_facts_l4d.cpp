#include "l8d_twin_support.hpp"
#include <cstdio>

using namespace pineforge;
using namespace pineforge::l8d_test;
namespace {
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)
bool placement_has_prior_close(const pf_pending_order_v1_t& row) {
    return row.created_after_position_close_in_bar != 0;
}

class Probe final : public source::L4dPineHost {
public:
    Probe() { configure_pine_strategy(fixed_config()); }
    pf_pending_order_v1_t row{}; bool copied = false;
    int placed_bar = -1;
    std::uint64_t place = 0;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("E", true, missing, 110.0, 1.0);
        placed_bar = pine_bar_index();
        place = standing_place("E");
        const auto rows = pending_rows(this);
        if (!rows.empty()) { row = rows.front(); copied = true; }
    }
};
} // namespace
int main() {
    Probe probe; const Bar bar = point(100, 60'000); probe.run(&bar, 1);
    const auto& order = probe.row;
    const bool expected_close = false;
    CHECK(placement_has_prior_close(order)==expected_close);
    CHECK(probe.last_error().empty());
    CHECK(probe.copied);
    CHECK(std::strcmp(order.id, "E") == 0);
    CHECK(order.is_long == 1 && order.qty == 1.0);
    CHECK(order.stop_price == 110.0 && std::isnan(order.limit_price));
    // expectation corrected: -1 -> 0, because E was called on the only input bar.
    CHECK(order.birth_bar == probe.placed_bar && order.created_bar == probe.placed_bar);
    // expectation corrected: 0 -> the ticket read at placement, before any price change.
    CHECK(order.incarnation == probe.place && order.created_seq == 0);
    CHECK(probe.placed_bar == 0);
    CHECK(probe.place != 0);
    CHECK(probe.place == 1);
    return failures == 0 ? 0 : 1;
}

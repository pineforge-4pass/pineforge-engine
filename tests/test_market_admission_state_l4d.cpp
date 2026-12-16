// Check distinct admission paths and the orders visible after placement.
#include "l8d_twin_support.hpp"

#include <cmath>
#include <cstdio>
#include <set>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)
struct Field { std::string path; };

void unique_paths(const std::vector<Field>& fields) {
    std::set<std::string> names;
    for (const auto& f : fields) CHECK(names.insert(f.path).second);
}

class ModelBook final : public source::L4dPineHost {
public:
    ModelBook() { configure_pine_strategy(fixed_config()); }
    std::vector<FixtureIntentRow> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("A", true, missing, 110.0, 3.0);
        const auto original = standing_place("A");
        CHECK(original != 0);
        strategy_entry("A", true, missing, 111.0, 2.0);
        CHECK(standing_place("A") > original);
        CHECK(pending_order_count() == 1);
        rows = source_pending_view();
    }
};

// A default entry has no written quantity but does have executable units.
class DefaultEntry final : public source::L4dPineHost {
public:
    DefaultEntry() { configure_pine_strategy(fixed_config()); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("A", true, missing, missing, missing);
        const auto& pending = source_pending_view();
        // main's value: the waiting row reports the quantity written at the call.
        CHECK(pending.size() == 1 && std::isnan(pending.front().qty));
        rows = pending_rows(this);
    }
};

void default_entry_observation() {
    DefaultEntry book; const Bar bar = point(100, 60'000); book.run(&bar, 1);
    CHECK(book.last_error().empty());
    const auto* row = find(book.rows, "A");
    CHECK(row != nullptr);
    if (!row) return;
    CHECK(row->pine_frozen_market_instruction_kind == 1);
    CHECK(row->is_long && std::isnan(row->qty));
    CHECK(std::isnan(row->market_admission_observation_requested_quantity));
    double units = missing;
    int close_only = -1, partition = -1;
    CHECK(book.probe_fill_qty(0, 100, &units, &close_only, &partition) == 0);
    // main's value: AT_FILL labels the fixed default alone, still one executable unit.
    CHECK(!close_only && units == fixed_config().default_qty_value);
    CHECK(partition == PF_FILL_QTY_PARTITION_AT_FILL);
}
} // namespace

int main() {
    unique_paths({{"observation.command"}, {"observation.created_seq"},
                  {"replacement.incarnation"}, {"sizing.equity"}});
    ModelBook book; const Bar bar = point(100, 60'000); book.run(&bar, 1);
    CHECK(book.last_error().empty());
    CHECK(!book.rows.empty());
    CHECK(book.rows.back().id == "A");
    CHECK(book.rows.back().qty == 2.0);
    default_entry_observation();
    return failures == 0 ? 0 : 1;
}

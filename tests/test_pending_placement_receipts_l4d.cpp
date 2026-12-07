// A29 native-route twin: replacement receipts retain incarnation and priority.
#include "l8d_twin_support.hpp"

#include <cstdio>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int passed = 0, failed = 0;
#define CHECK(value) do { if (value) ++passed; else { ++failed; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #value); } } while (0)

class Book final : public source::L4dPineHost {
public:
    Book() { configure_pine_strategy(fixed_config()); }
    std::vector<pf_pending_order_v1_t> rows;
    pf_pending_order_v1_t mirror(const std::string& id) const {
        pf_pending_order_v1_t result{};
        for (std::size_t i = 0; i < rows.size(); ++i) if (id == rows[i].id) {
            result = rows[i];
            CHECK(strategy_pending_order_get(static_cast<BacktestEngine*>(const_cast<Book*>(this)), static_cast<int>(i),&result,sizeof result)==0);
            return result;
        }
        return result;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("E", true, missing, 110.0, 1.0);
        strategy_entry("E", true, missing, 111.0, 2.0);
        rows = pending_rows(this);
        if (!rows.empty()) (void)mirror("E");
    }
};

// Ported from the retired test_pending_placement_receipts.cpp
// (entry_and_raw_predecessors, the same-family half): a same-id replacement
// names the order it replaced and keeps its priority within one family, and an
// entry issued again after a cancel starts afresh.
class ReplacementChain final : public source::L4dPineHost {
public:
    ReplacementChain() { configure_pine_strategy(fixed_config()); }
    pf_pending_order_v1_t first{}, entry{}, fresh{}, raw{}, raw_again{};
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("E", true, missing, 110.0, 1.0);
        first = only("E");
        strategy_entry("E", true, missing, 111.0, 2.0);
        entry = only("E");
        strategy_cancel("E");
        strategy_entry("E", true, missing, 112.0, 1.0);
        fresh = only("E");
        strategy_order("R", true, 1.0, missing, 110.0);
        raw = only("R");
        strategy_order("R", true, 2.0, missing, 115.0);
        raw_again = only("R");
    }
private:
    pf_pending_order_v1_t only(const char* id) {
        const auto rows = pending_rows(this);
        const auto* row = find(rows, id);
        return row ? *row : pf_pending_order_v1_t{};
    }
};

void same_family_predecessors() {
    ReplacementChain chain; const Bar bar = point(100, 60'000); chain.run(&bar, 1);
    CHECK(chain.last_error().empty());
    CHECK(chain.first.incarnation != 0 && chain.first.replaced_order_incarnation == 0);
    CHECK(chain.entry.replaced_order_incarnation == chain.first.incarnation);
    CHECK(chain.entry.created_seq == chain.first.created_seq);
    CHECK(chain.entry.incarnation > chain.first.incarnation);
    CHECK(chain.entry.created_by_same_id_replacement == 1);
    CHECK(chain.fresh.incarnation > chain.entry.incarnation);
    CHECK(chain.fresh.replaced_order_incarnation == 0);
    CHECK(chain.fresh.created_seq > chain.entry.created_seq);
    CHECK(chain.raw.incarnation != 0 && chain.raw.replaced_order_incarnation == 0);
    CHECK(chain.raw_again.replaced_order_incarnation == chain.raw.incarnation);
    CHECK(chain.raw_again.created_seq == chain.raw.created_seq);
    CHECK(chain.raw_again.created_by_same_id_replacement == 0);
}

// Ported from the retired test_pending_placement_receipts.cpp
// (entry_and_raw_predecessors, the cross-family half): a raw order issued
// with a live entry's id replaces it and names it without being flagged a
// same-id entry replacement, and an entry issued with the raw order's id
// replaces that and is flagged.
class CrossFamilyChain final : public source::L4dPineHost {
public:
    CrossFamilyChain() { configure_pine_strategy(fixed_config()); }
    pf_pending_order_v1_t entry{}, raw{}, raw_again{}, entry_again{};
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("E", true, missing, 110.0, 2.0);
        entry = only("E");
        strategy_order("E", false, 3.0, missing, 90.0);
        raw = only("E");
        strategy_order("E", true, 4.0, missing, 120.0);
        raw_again = only("E");
        strategy_entry("E", true, missing, 115.0, 1.0);
        entry_again = only("E");
    }
private:
    pf_pending_order_v1_t only(const char* id) {
        const auto rows = pending_rows(this);
        const auto* row = find(rows, id);
        return row ? *row : pf_pending_order_v1_t{};
    }
};

void cross_family_predecessors() {
    CrossFamilyChain chain; const Bar bar = point(100, 60'000); chain.run(&bar, 1);
    CHECK(chain.last_error().empty());
    CHECK(chain.entry.incarnation != 0);
    CHECK(chain.raw.replaced_order_incarnation == chain.entry.incarnation);
    CHECK(chain.raw.incarnation > chain.entry.incarnation);
    CHECK(chain.raw.created_by_same_id_replacement == 0);
    CHECK(chain.raw_again.replaced_order_incarnation == chain.raw.incarnation);
    CHECK(chain.entry_again.replaced_order_incarnation == chain.raw_again.incarnation);
    CHECK(chain.entry_again.created_by_same_id_replacement == 1);
}

// Ported from the retired test_pending_placement_receipts.cpp
// (physical_and_projected_placement, the held-position half): an add and an
// exit placed on a held long carry the long side and its cycle, and only the
// exit counts as created while in position.
class HeldPlacement final : public source::L4dPineHost {
public:
    HeldPlacement() { configure_pine_strategy(fixed_config()); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 2.0);
        if (pine_bar_index() != 1) return;
        strategy_entry("ADD", true, missing, 110.0, 1.0);
        strategy_exit("X", "E", 120.0, 80.0);
        rows = pending_rows(this);
    }
};

void held_position_placement() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldPlacement held; held.run(bars, 3, "1", "1");
    CHECK(held.last_error().empty());
    const auto* add = find(held.rows, "ADD");
    const auto* bracket = find(held.rows, "X");
    CHECK(add != nullptr && bracket != nullptr);
    if (!add || !bracket) return;
    const auto long_side = static_cast<std::int32_t>(PositionSide::LONG);
    CHECK(add->created_position_side == long_side);
    CHECK(add->created_position_cycle_seq > 0);
    CHECK(add->created_while_in_position == 0);
    CHECK(bracket->created_position_side == long_side);
    CHECK(bracket->created_position_cycle_seq == add->created_position_cycle_seq);
    CHECK(bracket->created_while_in_position == 1);
}
} // namespace

int main() {
    Book book; const Bar bar = point(100, 60'000); book.run(&bar, 1);
    CHECK(book.last_error().empty());
    CHECK(!book.rows.empty());
    const auto* row = find(book.rows, "E");
    CHECK(row != nullptr);
    if (row) {
        CHECK(row->incarnation != 0);
        CHECK(row->replaced_order_incarnation != 0);
        CHECK(row->created_seq != 0);
        CHECK(row->qty == 2.0);
    }
    same_family_predecessors();
    cross_family_predecessors();
    held_position_placement();
    return failed == 0 ? 0 : 1;
}

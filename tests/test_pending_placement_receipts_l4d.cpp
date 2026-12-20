#include "l8d_twin_support.hpp"

#include <algorithm>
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
        const auto before = standing_place("E");
        CHECK(before != 0);
        strategy_entry("E", true, missing, 111.0, 2.0);
        CHECK(standing_place("E") > before);
        rows = pending_rows(this);
        if (!rows.empty()) (void)mirror("E");
    }
};

// Compare the sole working order for each id on both sides of a change.
class ReplacementChain final : public source::L4dPineHost {
public:
    ReplacementChain() { configure_pine_strategy(fixed_config()); }
    pf_pending_order_v1_t first{}, entry{}, fresh{}, raw{}, raw_again{};
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        CHECK(standing_place("E") == 0);
        strategy_entry("E", true, missing, 110.0, 1.0);
        first = only("E");
        const auto first_place = standing_place("E");
        strategy_entry("E", true, missing, 111.0, 2.0);
        entry = only("E");
        const auto entry_place = standing_place("E");
        CHECK(entry_place > first_place);
        strategy_cancel("E");
        CHECK(standing_place("E") == 0 && pending_order_count() == 0);
        strategy_entry("E", true, missing, 112.0, 1.0);
        fresh = only("E");
        CHECK(standing_place("E") > entry_place);
        CHECK(standing_place("R") == 0);
        strategy_order("R", true, 1.0, missing, 110.0);
        raw = only("R");
        const auto raw_place = standing_place("R");
        strategy_order("R", true, 2.0, missing, 115.0);
        raw_again = only("R");
        CHECK(standing_place("R") > raw_place);

        // Switching functions is allowed while the side stays the same.
        const auto fresh_place = standing_place("E");
        strategy_order("E", true, 3.0, missing, 115.0);
        const auto plain = only("E");
        const auto plain_place = standing_place("E");
        CHECK(plain_place > fresh_place && plain.type == raw.type && plain.qty == 3.0);
        strategy_order("E", true, 4.0, missing, 120.0);
        const auto revised = only("E");
        const auto revised_place = standing_place("E");
        CHECK(revised_place > plain_place && revised.type == raw.type && revised.qty == 4.0);
        strategy_entry("E", true, missing, 115.0, 1.0);
        const auto back = only("E");
        CHECK(standing_place("E") > revised_place && back.type == first.type && back.qty == 1.0);
    }

private:
    pf_pending_order_v1_t only(const char* id) {
        const auto rows = pending_rows(this);
        CHECK(standing_place(id) != 0);
        CHECK(std::count_if(rows.begin(), rows.end(), [&](const auto& r) {
            return std::strcmp(r.id, id) == 0;
        }) == 1);
        const auto* row = find(rows, id);
        CHECK(row != nullptr);
        return row ? *row : pf_pending_order_v1_t{};
    }
};

void same_family_predecessors() {
    ReplacementChain chain; const Bar bar = point(100, 60'000); chain.run(&bar, 1);
    CHECK(chain.last_error().empty());
    CHECK(chain.first.stop_price == 110 && chain.first.qty == 1);
    CHECK(chain.entry.stop_price == 111 && chain.entry.qty == 2);
    CHECK(chain.fresh.stop_price == 112 && chain.fresh.qty == 1);
    CHECK(chain.raw.stop_price == 110 && chain.raw.qty == 1);
    CHECK(chain.raw_again.stop_price == 115 && chain.raw_again.qty == 2);
    CHECK(chain.first.type == chain.entry.type && chain.raw.type == chain.raw_again.type);
    CHECK(chain.entry.type != chain.raw.type);
}

class CrossFamilyChain final : public source::L4dPineHost {
public:
    CrossFamilyChain() { configure_pine_strategy(fixed_config()); }
    pf_pending_order_v1_t entry{};

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("E", true, missing, 110.0, 2.0);
        entry = only("E");
        CHECK(standing_place("E") != 0);
        strategy_order("E", false, 3.0, missing, 90.0);
    }

private:
    pf_pending_order_v1_t only(const char* id) {
        const auto rows = pending_rows(this);
        const auto* row = find(rows, id);
        CHECK(row != nullptr);
        return row ? *row : pf_pending_order_v1_t{};
    }
};

void cross_family_predecessors() {
    CrossFamilyChain chain; const Bar bar = point(100, 60'000); chain.run(&bar, 1);
    // The outstanding buy stop prevents a sell under the same id.
    CHECK(chain.last_error().find("cannot be changed") != std::string::npos);
    CHECK(chain.entry.is_long && chain.entry.stop_price == 110 && chain.entry.qty == 2);
    CHECK(chain.trade_count() == 0);
}

class HeldPlacement final : public source::L4dPineHost {
public:
    HeldPlacement() { configure_pine_strategy(fixed_config()); }
    std::vector<pf_pending_order_v1_t> rows;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 2.0);
        if (pine_bar_index() != 1) return;
        const auto cycle = position_cycle_seq();
        CHECK(cycle > 0 && live_position_size() == 2.0);
        strategy_entry("ADD", true, missing, 110.0, 1.0);
        CHECK(standing_place("ADD") != 0 && position_cycle_seq() == cycle);
        strategy_exit("X", "E", 120.0, 80.0);
        CHECK(position_cycle_seq() == cycle && live_position_size() == 2.0);
        rows = pending_rows(this);
        strategy_cancel_all();
        strategy_close("E");
        strategy_entry("after", true, missing, 115, 1);
        const auto closing = pending_rows(this);
        const auto* after = find(closing, "after");
        // A queued close empties the projected book before the physical fill.
        CHECK(after && after->created_position_side == static_cast<int>(PositionSide::FLAT));
        CHECK(after && after->created_position_cycle_seq == 0);
        CHECK(live_position_size() == 2 && position_cycle_seq() == cycle);
    }
};

void held_position_placement() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldPlacement held;
    held.run(bars, 3, "1", "1");

    CHECK(held.last_error().empty());
    const auto* add = find(held.rows, "ADD");
    const auto* bracket = find(held.rows, "X");
    CHECK(add != nullptr && bracket != nullptr);
    if (!add || !bracket) return;
    CHECK(add->is_long && add->stop_price == 110 && add->qty == 1);
    CHECK(add->created_position_side == static_cast<int>(PositionSide::LONG));
    CHECK(add->created_position_cycle_seq > 0);
    CHECK(!bracket->is_long && std::strcmp(bracket->from_entry, "E") == 0);
    CHECK(bracket->qty == 2);
    CHECK(bracket->created_position_cycle_seq == add->created_position_cycle_seq);
    CHECK(held.live_position_size() == 0);
}

class NamedCancel final : public source::L4dPineHost {
public:
    NamedCancel() { configure_pine_strategy(fixed_config()); }
    void on_source_bar(const Bar&) override {
        strategy_entry("E", true, missing, 110, 1);
        const auto original = standing_place("E");
        strategy_exit("X", "E", 120, 80);
        strategy_cancel("E");
        CHECK(original && !standing_place("E"));
        const auto waiting = pending_rows(this);
        CHECK(waiting.size() == 1 && find(waiting, "X"));
        strategy_entry("E", true, missing, 115, 1);
        CHECK(standing_place("E") > original);
        strategy_exit("X", "E", 125, 80);
        const auto amended = pending_rows(this);
        const auto* exit = find(amended, "X");
        CHECK(amended.size() == 2 && exit && exit->limit_price == 125);
        CHECK(exit && exit->replaced_order_incarnation == 0);
        strategy_cancel_all();
        strategy_exit("X", "E", 120, 80);
        CHECK(pending_order_count() == 0);
    }
};

class BoundExits final : public source::L4dPineHost {
public:
    BoundExits() { configure_pine_strategy(fixed_config(10'000, 1, 2)); }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 1);
        if (pine_bar_index() == 1) {
            strategy_entry("E", true, missing, missing, 2);
            bracket(120);
        }
        if (pine_bar_index() != 2) return;
        CHECK(live_position_size() == 3);
        // Each lot gets one unit, including after a repeat and a reprice.
        for (double price : {120.0, 125.0}) {
            bracket(price);
            const auto rows = pending_rows(this);
            CHECK(rows.size() == 2);
            int partial = 0;
            for (const auto& row : rows) {
                CHECK(std::strcmp(row.id, "X") == 0 && row.limit_price == price);
                CHECK(row.qty == 1 && row.quantity_intent_kind == 2 && row.quantity_intent_units == 1);
                partial += row.requested_partial;
            }
            CHECK(partial == 1);
        }
        // The two lots fill the cap. A refused entry cannot leave the old
        // plain order working under the same name.
        strategy_order("R", true, 1, missing, 110);
        CHECK(standing_place("R") != 0);
        strategy_entry("R", true, missing, 115, 1);
        CHECK(standing_place("R") == 0 && pending_order_count() == 2);
    }
private:
    void bracket(double price) {
        strategy_exit("X", "E", price, 80, missing, missing, missing, missing, "", 1);
    }
};
} // namespace

int main() {
    Book book; const Bar bar = point(100, 60'000); book.run(&bar, 1);
    CHECK(book.last_error().empty());
    CHECK(!book.rows.empty());
    const auto* row = find(book.rows, "E");
    CHECK(row != nullptr);
    if (row) {
        CHECK(book.rows.size() == 1);
        CHECK(row->is_long && row->stop_price == 111);
        CHECK(row->qty == 2.0);
    }
    same_family_predecessors();
    cross_family_predecessors();
    held_position_placement();
    NamedCancel cancel;
    cancel.run(&bar, 1, "1", "1");
    CHECK(cancel.last_error().empty());
    const Bar bars[] = {bar, point(100, 120'000), point(100, 180'000)};
    BoundExits bound;
    bound.run(bars, 3, "1", "1");
    CHECK(bound.last_error().empty() && bound.pending_order_count() == 2);
    bound.run(bars, 1, "1", "1");
    CHECK(bound.last_error().empty() && bound.pending_order_count() == 1);
    CHECK(bound.live_position_size() == 0);
    return failed == 0 ? 0 : 1;
}

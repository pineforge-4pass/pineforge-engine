// A29 native-route twin: paired-market admission is read from the real C mirror.
#include "order_link_replay.hpp"
#include "l8d_twin_support.hpp"
#include <cstdio>
#include <functional>
#include <utility>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)

class Matrix final : public source::L4dPineHost {
public:
    Matrix() {
        auto config = fixed_config(10'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    static constexpr double sell_units = 3.0, buy_units = 2.0;
    pf_pending_order_v1_t sell{}, buy{};
    bool copied = false;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("S", false, missing, missing, sell_units);
        strategy_entry("B", true, missing, missing, buy_units);
        copied = strategy_pending_order_get(this, 0, &sell, sizeof sell) == 0
            && strategy_pending_order_get(this, 1, &buy, sizeof buy) == 0;
        const auto& m = sell;
        CHECK(m.size==sizeof(m));
    }
};

using Rows = std::vector<pf_pending_order_v1_t>;

// The commands of the legacy Book (tests/admission_literal_book.hpp), placed
// from on_source_bar: a command placed on bar n fills at the open of bar n + 1,
// and the pending mirror is read with pending_rows right after the calls.
class Book final : public source::L4dPineHost {
public:
    using Script = std::function<void(Book&, int)>;
    Book(const source::PineStrategyConfig& config, Script script)
        : script_(std::move(script)) {
        configure_pine_strategy(config);
        qty_step_ = 1.0;
    }
    // The legacy order incarnation: the standing place read at placement, 0 once the order is gone.
    std::uint64_t standing_place_of(const char* id) const { return standing_place(id); }
    double projected_units() const {
        const auto& run = source::OrderLinkTest::active(link_);
        return order_machine::book_units(run.machine.projected(), run.market.step);
    }
    void on_source_bar(const Bar&) override { script_(*this, pine_bar_index()); }

private:
    Script script_;
};

// Legacy Book(): capital 1000, no commission or slippage, pyramiding 2, qty step 1.
source::PineStrategyConfig book_config(double equity = 1000.0) {
    return fixed_config(equity, 1.0, 2);
}
// Legacy default_mode(): percent of equity 100 and pyramiding 1.
source::PineStrategyConfig default_mode_config() {
    auto config = fixed_config(1000.0, 100.0, 1);
    config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    return config;
}
// Legacy terminal_mode(): process orders on close, calc on order fills, pyramiding 0.
source::PineStrategyConfig terminal_mode_config(double equity) {
    return fixed_config(equity, 1.0, 0, true, true);
}

// The legacy observe(): the mirror row of a standing order carries its own size.
void observe_row(const Rows& rows, const char* id) {
    const auto* row = find(rows, id);
    CHECK(row != nullptr);
    if (row) CHECK(row->size == sizeof *row);
}
bool row_present(const Rows& rows, const char* id) { return find(rows, id) != nullptr; }
// The legacy live(): a pair member keeps its frozen market instruction.
bool row_live(const Rows& rows, const char* id) {
    const auto* row = find(rows, id);
    return row != nullptr && row->pine_frozen_market_instruction_kind != 0;
}

// Ported from tests/test_market_admission_matrix.cpp:32.
// The legacy review of B at pair() is the admission at the second call here, so
// "B stands" is read from the pending rows right after the calls.
void source_order_and_budgets() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    for (bool buy_first : {false, true}) for (double equity : {450.0, 500.0, 1000.0}) {
        Rows rows;
        Book b(book_config(equity), [&](Book& host, int bar) {
            if (bar != 0) return;
            host.strategy_entry("A", buy_first, missing, missing, 3.0);
            host.strategy_entry("B", !buy_first, missing, missing, 2.0);
            rows = pending_rows(&host);
        });
        b.run(bars, 3, "1", "1");
        observe_row(rows, "A");
        CHECK(row_present(rows, "B") == (equity >= 500));
        if (row_present(rows, "B")) observe_row(rows, "B");
        if (equity < 500) CHECK(b.live_position_size() == (buy_first ? 3 : -3));
        else {
            CHECK(b.live_position_size() == (buy_first ? -2 : 2));
            CHECK(b.trade_count() == 1);
        }
    }
    {
        Rows rows;
        Book q(book_config(), [&](Book& host, int bar) {
            if (bar != 0) return;
            host.strategy_entry("A", true, missing, missing, 5.1);
            host.strategy_entry("B", false, missing, missing, 5.1);
            rows = pending_rows(&host);
        });
        q.run(bars, 3, "1", "1");
        const auto* first = find(rows, "A");
        const auto* second = find(rows, "B");
        CHECK(first != nullptr && second != nullptr);
        if (first && second)
            CHECK(first->pine_frozen_market_instruction_transaction_units == 5
                  && second->pine_frozen_market_instruction_transaction_units == 10);
        observe_row(rows, "A");
        observe_row(rows, "B");
        CHECK(q.live_position_size() == -5);
    }
    {
        // The price gaps from 100 to 210 at the open where both fill. Not ported:
        // the legacy review there kept S and refused B (!has("B") && has("S")),
        // a reading no public entry gives once B is refused and S has filled.
        const Bar gap_bars[] = {point(100, 60'000), point(210, 120'000), point(210, 180'000)};
        Rows rows;
        Book gap(book_config(), [&](Book& host, int bar) {
            if (bar != 0) return;
            host.strategy_entry("S", false, missing, missing, 3.0);
            host.strategy_entry("B", true, missing, missing, 2.0);
            rows = pending_rows(&host);
        });
        gap.run(gap_bars, 3, "1", "1");
        observe_row(rows, "S");
    }
}

// Ported from tests/test_market_admission_matrix.cpp:46.
// Not ported here: the legacy fx, pair and terminal sub-cases (they change the
// account fx and the point value after the commands, and the public entry applies
// both only at run start), and the intermediate position after A alone (A and B
// fill at one open).
void default_live_cap_and_current_fx() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    for (bool long_side : {false, true}) {
        Rows rows;
        Book b(default_mode_config(), [&](Book& host, int bar) {
            if (bar == 0) host.strategy_order("seed", long_side, 5.0);
            if (bar != 1) return;
            host.strategy_entry("A", true, missing, missing, missing);
            host.strategy_entry("B", false, missing, missing, missing);
            rows = pending_rows(&host);
        });
        b.run(bars, 3, "1", "1");
        // expectation corrected: A always stands -> A stands only against
        // the short. Five held plus ten at 100 exceeds 1000 (rules :210).
        CHECK(b.last_error().empty());
        CHECK(row_present(rows, "A") == !long_side);
        CHECK(row_present(rows, "B") == long_side);
        const char* turn = long_side ? "B" : "A";
        observe_row(rows, turn);
        const auto* order = find(rows, turn);
        CHECK(order && order->pine_frozen_market_instruction_transaction_units == 5 + 10);
        CHECK(b.live_position_size() == (long_side ? -10 : 10));
    }
}

// Ported from tests/test_market_admission_matrix.cpp:59.
// Not ported here: the oca group reduce (reduce_oca_group is owner-private) and
// the infinite-quantity command receipt (left out by the brief of this port).
void whole_book_and_command_receipts() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    {
        Rows rows;
        Book ordinary(book_config(), [&](Book& host, int bar) {
            if (bar != 0) return;
            host.strategy_entry("S", false, missing, missing, 3.0);
            host.strategy_exit("X", "S", 130, 90);
            host.strategy_entry("B", true, missing, missing, 2.0);
            rows = pending_rows(&host);
        });
        ordinary.run(bars, 3, "1", "1");
        CHECK(row_live(rows, "S") && row_live(rows, "B"));
        observe_row(rows, "S");
        observe_row(rows, "X");
        observe_row(rows, "B");
    }
    for (double equity : {450.0, 500.0}) {
        Rows rows;
        Book terminal(terminal_mode_config(equity), [&](Book& host, int bar) {
            if (bar != 0) return;
            host.strategy_entry("S", false, missing, missing, 3.0);
            host.strategy_exit("X", "S", 130, 90);
            host.strategy_entry("B", true, missing, missing, 2.0);
            rows = pending_rows(&host);
        });
        terminal.run(bars, 3, "1", "1");
        // expectation corrected: B present -> absent at 450. Its five
        // units cost 500 even with a bracket and orders on the close
        // (rules :84, :211; CHANGELOG.md:4813). Keep the funded control.
        CHECK(terminal.last_error().empty());
        CHECK(row_present(rows, "S") && row_present(rows, "B") == (equity >= 500));
        observe_row(rows, "S");
        observe_row(rows, "X");
        if (equity >= 500) observe_row(rows, "B");
    }
    {
        Rows rows;
        std::uint64_t canceled = 0;
        Book named(book_config(), [&](Book& host, int bar) {
            if (bar != 0) return;
            host.strategy_entry("P", true, missing, 120.0, 1.0);
            host.strategy_exit("X", "P", 130, 90);
            canceled = host.standing_place_of("P");
            host.strategy_cancel("P");
            host.strategy_entry("P", true, missing, missing, 100000.0);
            CHECK(!row_present(pending_rows(&host), "P"));
            host.strategy_entry("P", true, missing, missing, 1.0);
            rows = pending_rows(&host);
            CHECK(host.standing_place_of("P") != canceled);
        });
        named.run(bars, 3, "1", "1");
        const auto* again = find(rows, "P");
        CHECK(again != nullptr);
        if (again) CHECK(again->recreated_after_named_cancelled_entry_incarnation == 0);
        observe_row(rows, "P");
        observe_row(rows, "X");
    }
    {
        Rows rows;
        double flat_after_close = 1.0;
        Book closed(book_config(), [&](Book& host, int bar) {
            if (bar == 0) host.strategy_order("seed", true, 1.0);
            if (bar != 1) return;
            host.strategy_close("seed", "", 1.0, missing, true);
            // The close plays into the book now and settles after the
            // calculation (rules :94, :99).
            flat_after_close = host.projected_units();
            CHECK(host.physical_position().signed_units == 1.0);
            host.strategy_entry("A", true, missing, missing, 3.0);
            host.strategy_entry("B", false, missing, missing, 2.0);
            rows = pending_rows(&host);
        });
        closed.run(bars, 3, "1", "1");
        CHECK(flat_after_close == 0);
        const auto* first = find(rows, "A");
        const auto* second = find(rows, "B");
        CHECK(first != nullptr);
        // The old pair table is gone (CHANGELOG.md:105). Observe the
        // pair in the frozen transactions: B includes A's three units,
        // not just its own two (docs/pages/live-surface.md:343, rules :84).
        if (first) CHECK(first->pine_frozen_market_instruction_kind == 1
                         && first->explicit_flat_admission_candidate == 0);
        CHECK(first && first->is_long && first->pine_frozen_market_instruction_transaction_units == 3);
        CHECK(second && !second->is_long && second->pine_frozen_market_instruction_transaction_units == 5);
        CHECK(row_live(rows, "A") && row_live(rows, "B"));
        CHECK(closed.last_error().empty() && closed.live_position_size() == -2);
        observe_row(rows, "A");
        observe_row(rows, "B");
    }
}
} // namespace

int main() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    Matrix matrix; matrix.run(bars, 3, "1", "1");
    CHECK(matrix.copied);
    CHECK(std::strcmp(matrix.sell.id, "S") == 0 && !matrix.sell.is_long);
    CHECK(std::strcmp(matrix.buy.id, "B") == 0 && matrix.buy.is_long);
    CHECK(matrix.sell.pine_frozen_market_instruction_transaction_units == matrix.sell_units); // Derived from rule 4 (machine play); no TradingView reading
    CHECK(matrix.buy.pine_frozen_market_instruction_transaction_units == matrix.buy_units + matrix.sell_units); // Derived from rule 4 (machine play); no TradingView reading
    CHECK(matrix.live_position_size() == 2.0);
    CHECK(matrix.trade_count() == 1);
    source_order_and_budgets();
    default_live_cap_and_current_fx();
    whole_book_and_command_receipts();
    return failures == 0 ? 0 : 1;
}

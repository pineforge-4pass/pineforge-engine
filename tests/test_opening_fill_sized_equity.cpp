/*
 * A market turn or flat short opening sized at a default percent of equity under 100
 * gets only the float guard against its sizing equity at a later bar's fill. A flat
 * long opening keeps one lot of slack at admission and its previous margin rules at
 * the fill (#1465).
 *
 * Each row runs one book on synthetic bars of plain prices, with capital 100000,
 * margin 100 both ways, whole-unit lots, no commission and no slippage. Unless a row
 * says otherwise, the default size is 99 percent of equity and the point value is 1.
 *
 * F1: a market entry placed while flat on a close of 100.00 sizes 990 units.
 *     The next open gaps to 101.05, where they cost 100039.50: over the equity
 *     of 100000 by less than one lot. The short is refused and stays flat at the next open.
 *     The long fills 990 at 101.05; one is called there, and the other 989 close on bar 4.
 * F2: the same entry at a point value of 50 sizes 19 units (99000 / 5000 =
 *     19.8). The next open gaps to 106.00, where they cost 100700.00: over the
 *     equity of 100000 by less than one lot (5300.00). The short is refused and stays flat.
 *     The long fills 19 at 106.00 and closes all 19 on bar 4 without a margin call.
 * G1: the same entry with the next open at 101.00, where its units cost
 *     99990.00, within the equity. Both sides fill 990 and close on bar 4 without a margin call.
 * T1: a short of 990 filled at 100.00 places a market long, a turn, on a close
 *     of 99.00: equity 100990, own units 1009. The next open gaps to 99.58.
 *     There the own units cost 100476.22: within the equity they were sized
 *     from, but over the marked equity at the fill, 100415.80. The turn
 *     fills: the short closes through "Long", the long opens 1009, and the
 *     check at the fill calls 1 unit (the excess, 60.42, is under one unit's
 *     margin).
 * T2: the same turn with the next open at 100.20, where its own units cost
 *     101101.80, over the equity they were sized from: no turn, and the short
 *     is held.
 *
 * P1 to P6, not measured on TradingView: sizes other than a default percent under 100
 * keep the path they had before this rule.
 *
 * P1: F1's short uses a fixed default of 990 units. The cost at 101.05 is
 *     100039.50, over the equity by less than one lot. It is refused and stays flat.
 * P2: the default of 100 percent sizes 1000 units at 100.00. At 100.05 they
 *     cost 100050.00, over the equity by less than one lot. The short stays flat.
 * P3: F1's short asks for 990 units on the entry call. At 101.05 it costs
 *     too much under the explicit quantity check, so it stays flat.
 * P4: with the default at 100 percent, the short holds 1000 and the turn
 *     sizes 1020 from equity of 101000. At 100.20 the turn costs 102204 and
 *     is refused. The short is 400 under margin, so 12 units are called at
 *     the open and the remaining 988 close on bar 4.
 * P5: the short explicitly requests 990 so the turn can default to a fixed
 *     1009 units with T2's prices and equity. At 100.20 the turn can close
 *     the short but cannot fund the long. One row closes 990 with no margin call.
 * P6: F1's short uses a cash default of 99000, which sizes 990 units at 100.00.
 *     At 101.05 they cost 100039.50, over the equity by less than one lot. A cash
 *     default keeps that lot of slack, so all 990 fill and one is called.
 *
 * TradingView: measured on flat short openings (two readings) and a market turn (one reading);
 * flat long openings keep the previous allowance, not measured.
 */

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

namespace {

constexpr std::int64_t kEpoch = 946684800000LL;
constexpr std::int64_t kPeriod = 900000LL;

std::int64_t at(int index) { return kEpoch + index * kPeriod; }

constexpr double kCapital = 100000.0, kPercent = 99.0, kClose = 100.0;
constexpr double kOmitted = std::numeric_limits<double>::quiet_NaN();
constexpr int kBars = 6;

struct DefaultSize {
    QtyType type = QtyType::PERCENT_OF_EQUITY;
    double value = kPercent;
};

bool near(double a, double b) { return std::abs(a - b) < 1e-6; }

Bar flat_bar(int index, double price) { return {price, price, price, price, 1.0, at(index)}; }

// The book all rows share. `positions` holds the position each bar's script
// call sees, after that bar's fills.
class Book : public source::PineStrategyHost {
public:
    explicit Book(double point_value = 1.0, DefaultSize size = {}) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(size.type);
        config.default_qty_value = size.value;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(point_value);
        set_syminfo_metadata("qty_step", 1.0);
    }

    std::vector<double> positions;

    void feed(const std::vector<Bar>& bars) {
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        CHECK(last_error().empty());
        CHECK(positions.size() == bars.size());
    }

    double position_at(int index) const {
        return index < static_cast<int>(positions.size()) ? positions[index] : -1.0;
    }
};

// A market entry placed while flat on bar 0; whatever it opened is closed
// from bar 3.
class FlatOpening final : public Book {
public:
    explicit FlatOpening(bool is_long, double point_value = 1.0,
                         DefaultSize size = {}, double entry_qty = kOmitted)
        : Book(point_value, size), is_long_(is_long), entry_qty_(entry_qty) {}

    void on_source_bar(const Bar& bar) override {
        positions.push_back(signed_position_size());
        if (bar.timestamp == at(0))
            strategy_entry("Entry", is_long_, kOmitted, kOmitted, entry_qty_);
        if (bar.timestamp == at(3) && signed_position_size() != 0.0) strategy_close_all();
    }

private:
    bool is_long_;
    double entry_qty_;
};

std::vector<Bar> flat_bars(double gap_open) {
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i) bars.push_back(flat_bar(i, i == 1 ? gap_open : kClose));
    return bars;
}

void check_long_close(const Trade& trade, double fill, double held) {
    CHECK(trade.is_long && trade.entry_id == "Entry" && trade.qty == held);
    CHECK(trade.entry_time == at(1) && near(trade.entry_price, fill));
    CHECK(trade.exit_time == at(4) && near(trade.exit_price, kClose));
    CHECK(trade.exit_comment != "Margin call");
}

void flat_opening_over_sized_equity() {
    for (bool is_long : {true, false}) {
        // F1 long expectation corrected: 0 units, 0 rows -> 989 units, 2 rows, because
        // the 39.50 excess is under one lot at 101.05. All 990 fill and one is called.
        FlatOpening book(is_long);
        book.feed(flat_bars(101.05));
        const double held = is_long ? 989.0 : 0.0;
        CHECK(book.position_at(1) == held);
        CHECK(book.position_at(2) == held);
        CHECK(book.trade_count() == (is_long ? 2 : 0));
        if (!is_long || book.trade_count() != 2) continue;
        const Trade called = book.get_trade(0);
        CHECK(called.is_long && called.entry_id == "Entry" && called.qty == 1.0);
        CHECK(called.entry_time == at(1) && near(called.entry_price, 101.05));
        CHECK(called.exit_time == at(1) && near(called.exit_price, 101.05));
        CHECK(called.exit_comment == "Margin call");
        check_long_close(book.get_trade(1), 101.05, held);
    }
}

void flat_opening_over_sized_equity_at_point_value() {
    for (bool is_long : {true, false}) {
        // F2 long expectation corrected: 0 units, 0 rows -> 19 units, 1 row, because
        // the 700 excess fits the 5300 allowance. The fill check at this point value
        // does not call a flat long sized at 99 percent.
        FlatOpening book(is_long, 50.0);
        book.feed(flat_bars(106.0));
        const double held = is_long ? 19.0 : 0.0;
        CHECK(book.position_at(1) == held);
        CHECK(book.position_at(2) == held);
        CHECK(book.trade_count() == (is_long ? 1 : 0));
        if (is_long && book.trade_count() == 1) check_long_close(book.get_trade(0), 106.0, held);
    }
}

void flat_opening_within_sized_equity() {
    for (bool is_long : {true, false}) {
        // G1: 990 x 101.00 = 99990.00 is within the equity.
        FlatOpening book(is_long);
        book.feed(flat_bars(101.0));
        CHECK(book.position_at(1) == (is_long ? 990.0 : -990.0));
        CHECK(book.trade_count() == 1);
        if (book.trade_count() < 1) continue;
        const Trade t = book.get_trade(0);
        CHECK(t.is_long == is_long && t.entry_id == "Entry" && t.qty == 990.0);
        CHECK(t.entry_time == at(1) && near(t.entry_price, 101.0));
        CHECK(t.exit_time == at(4) && t.exit_comment != "Margin call");
    }
}

// A short placed while flat on bar 0 fills at 100.00 on bar 1; on that bar's
// close of 99.00 it places one market long, the turn. A long is closed on the
// next bar; a short still held is closed from bar 3.
class Turn final : public Book {
public:
    explicit Turn(DefaultSize size = {}, double short_qty = kOmitted)
        : Book(1.0, size), short_qty_(short_qty) {}

    void on_source_bar(const Bar& bar) override {
        positions.push_back(signed_position_size());
        if (bar.timestamp == at(0))
            strategy_entry("Short", false, kOmitted, kOmitted, short_qty_);
        if (bar.timestamp == at(1) && signed_position_size() < 0.0)
            strategy_entry("Long", true);
        if (bar.timestamp == at(2) && signed_position_size() > 0.0) strategy_close("Long");
        if (bar.timestamp == at(3) && signed_position_size() < 0.0) strategy_close_all();
    }

private:
    double short_qty_;
};

std::vector<Bar> turn_bars(double gap_open) {
    std::vector<Bar> bars;
    bars.push_back(flat_bar(0, kClose));
    bars.push_back({kClose, kClose, 99.0, 99.0, 1.0, at(1)});
    for (int i = 2; i < kBars; ++i) bars.push_back(flat_bar(i, gap_open));
    return bars;
}

void turn_within_sized_equity_over_marked() {
    // T1: 1009 x 99.58 = 100476.22, within the 100990 the turn was sized from
    // and over the 100415.80 marked at the fill.
    Turn book;
    book.feed(turn_bars(99.58));
    CHECK(book.position_at(1) == -990.0);
    CHECK(book.position_at(2) == 1008.0);  // the turn opened 1009; 1 called
    CHECK(book.trade_count() == 3);
    if (book.trade_count() < 3) return;
    const Trade closed_short = book.get_trade(0);
    CHECK(!closed_short.is_long && closed_short.entry_id == "Short");
    CHECK(closed_short.qty == 990.0 && near(closed_short.entry_price, 100.0));
    CHECK(closed_short.exit_time == at(2) && near(closed_short.exit_price, 99.58));
    CHECK(closed_short.exit_id == "Long");
    const Trade called = book.get_trade(1);
    CHECK(called.is_long && called.entry_id == "Long" && called.qty == 1.0);
    CHECK(called.entry_time == at(2) && near(called.entry_price, 99.58));
    CHECK(called.exit_time == at(2) && near(called.exit_price, 99.58));
    CHECK(called.exit_comment == "Margin call");
    const Trade rest = book.get_trade(2);
    CHECK(rest.is_long && rest.entry_id == "Long" && rest.qty == 1008.0);
    CHECK(rest.entry_time == at(2) && rest.exit_time == at(3));
    CHECK(rest.exit_comment != "Margin call");
}

void turn_over_sized_equity() {
    // T2: 1009 x 100.20 = 101101.80 is over the 100990 the turn was sized from.
    Turn book;
    book.feed(turn_bars(100.2));
    CHECK(book.position_at(2) == -990.0);  // no turn: the short is held
    CHECK(book.position_at(3) == -990.0);
    CHECK(book.trade_count() == 1);
    if (book.trade_count() < 1) return;
    const Trade t = book.get_trade(0);
    CHECK(!t.is_long && t.entry_id == "Short" && t.qty == 990.0);
    CHECK(t.exit_time == at(4) && t.exit_id != "Long");
    CHECK(t.exit_comment != "Margin call");
}

void flat_short_fixed_over_sized_equity() {
    // P1
    FlatOpening book(false, 1.0, {QtyType::FIXED, 990.0});
    book.feed(flat_bars(101.05));
    CHECK(book.position_at(1) == 0.0);
    CHECK(book.position_at(2) == 0.0);
    CHECK(book.trade_count() == 0);
}

void flat_short_all_in_over_sized_equity() {
    // P2
    FlatOpening book(false, 1.0, {QtyType::PERCENT_OF_EQUITY, 100.0});
    book.feed(flat_bars(100.05));
    CHECK(book.position_at(1) == 0.0);
    CHECK(book.position_at(2) == 0.0);
    CHECK(book.trade_count() == 0);
}

void flat_short_explicit_over_sized_equity() {
    // P3
    FlatOpening book(false, 1.0, {}, 990.0);
    book.feed(flat_bars(101.05));
    CHECK(book.position_at(1) == 0.0);
    CHECK(book.position_at(2) == 0.0);
    CHECK(book.trade_count() == 0);
}

void turn_all_in_over_sized_equity() {
    // P4
    Turn book({QtyType::PERCENT_OF_EQUITY, 100.0});
    book.feed(turn_bars(100.2));
    CHECK(book.position_at(1) == -1000.0);
    CHECK(book.position_at(2) == -988.0);
    CHECK(book.position_at(3) == -988.0);
    CHECK(book.position_at(4) == 0.0);
    CHECK(book.trade_count() == 2);
    if (book.trade_count() != 2) return;
    const Trade called = book.get_trade(0);
    CHECK(!called.is_long && called.entry_id == "Short" && called.qty == 12.0);
    CHECK(called.entry_time == at(1) && near(called.entry_price, kClose));
    CHECK(called.exit_time == at(2) && near(called.exit_price, 100.2));
    CHECK(called.exit_comment == "Margin call");
    const Trade rest = book.get_trade(1);
    CHECK(!rest.is_long && rest.entry_id == "Short" && rest.qty == 988.0);
    CHECK(rest.entry_time == at(1) && near(rest.entry_price, kClose));
    CHECK(rest.exit_time == at(4) && near(rest.exit_price, 100.2));
    CHECK(rest.exit_id != "Long" && rest.exit_comment != "Margin call");
}

void turn_fixed_over_sized_equity() {
    // P5
    Turn book({QtyType::FIXED, 1009.0}, 990.0);
    book.feed(turn_bars(100.2));
    CHECK(book.position_at(1) == -990.0);
    CHECK(book.position_at(2) == 0.0);
    CHECK(book.position_at(3) == 0.0);
    CHECK(book.trade_count() == 1);
    if (book.trade_count() != 1) return;
    const Trade closed_short = book.get_trade(0);
    CHECK(!closed_short.is_long && closed_short.entry_id == "Short");
    CHECK(closed_short.qty == 990.0 && near(closed_short.entry_price, kClose));
    CHECK(closed_short.entry_time == at(1) && closed_short.exit_time == at(2));
    CHECK(near(closed_short.exit_price, 100.2) && closed_short.exit_id == "Long");
    CHECK(closed_short.exit_comment != "Margin call");
}

void flat_short_cash_over_sized_equity() {
    // P6
    FlatOpening book(false, 1.0, {QtyType::CASH, 99000.0});
    book.feed(flat_bars(101.05));
    CHECK(book.position_at(1) == -989.0);
    CHECK(book.position_at(2) == -989.0);
    CHECK(book.trade_count() == 2);
    if (book.trade_count() != 2) return;
    const Trade called = book.get_trade(0);
    CHECK(!called.is_long && called.entry_id == "Entry" && called.qty == 1.0);
    CHECK(called.entry_time == at(1) && near(called.entry_price, 101.05));
    CHECK(called.exit_time == at(1) && near(called.exit_price, 101.05));
    CHECK(called.exit_comment == "Margin call");
    const Trade rest = book.get_trade(1);
    CHECK(!rest.is_long && rest.entry_id == "Entry" && rest.qty == 989.0);
    CHECK(rest.entry_time == at(1) && near(rest.entry_price, 101.05));
    CHECK(rest.exit_time == at(4) && near(rest.exit_price, kClose));
    CHECK(rest.exit_comment != "Margin call");
}

}  // namespace

int main() {
    std::printf("=== market entries at a later bar's opening price ===\n");
    std::printf("F1: flat short refused; flat long fills 990 and one is called\n");
    flat_opening_over_sized_equity();
    std::printf("F2: flat short refused; flat long fills and holds all 19\n");
    flat_opening_over_sized_equity_at_point_value();
    std::printf("G1: a flat market opening within that equity fills\n");
    flat_opening_within_sized_equity();
    std::printf("T1: a turn within that equity but over the marked equity fills and is called\n");
    turn_within_sized_equity_over_marked();
    std::printf("T2: a turn over that equity does not turn\n");
    turn_over_sized_equity();
    std::printf("P1-P6: other sizes keep the earlier path (not measured on TradingView)\n");
    flat_short_fixed_over_sized_equity();
    flat_short_all_in_over_sized_equity();
    flat_short_explicit_over_sized_equity();
    turn_all_in_over_sized_equity();
    turn_fixed_over_sized_equity();
    flat_short_cash_over_sized_equity();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}

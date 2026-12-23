/*
 * test_issue_1232_admitted_reversal_open_call.cpp -- an admitted plain
 * reversal at an adverse open fills first and closes the whole old short,
 * then one unit of the new long is closed by a margin call at that fill,
 * on that bar.
 *
 * R1m: the point-value-one order.
 * R1s: the smallest grid deficit.
 * R2: the close-owed call.
 * R2b: the rounding residual.
 * R3: the declined reversal.
 * R4: the long opened from flat.
 */

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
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

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

constexpr std::int64_t kEpoch = 946684800000LL;
constexpr std::int64_t kPeriod = 900000LL;

std::int64_t at(int index) { return kEpoch + index * kPeriod; }

constexpr double kContractStep = 1.0;

class OpeningBook final : public source::PineStrategyHost {
public:
    OpeningBook(double capital, double point_value, double tick, double percent, int slip = 0) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = percent;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = slip;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(point_value);
        set_syminfo_metadata("qty_step", kContractStep);
    }

    bool start_short = true;
    double short_qty = kNaN, long_qty = kNaN, cover_limit = kNaN;
    int signal_bar = 2, close_long_bar = -1, close_short_bar = -1;
    double signal_position = kNaN;
    std::vector<double> positions;

    void on_source_bar(const Bar& bar) override {
        positions.push_back(signed_position_size());
        if (bar.timestamp == at(0) && start_short)
            strategy_entry("Short", false, kNaN, kNaN, short_qty);
        if (bar.timestamp == at(close_long_bar) && positions.back() > 0) strategy_close("Long");
        if (bar.timestamp == at(close_short_bar) && positions.back() < 0) strategy_close_all();
        if (bar.timestamp != at(signal_bar)) return;
        signal_position = positions.back();
        if (std::isfinite(cover_limit)) strategy_exit("Cover", "Short", cover_limit, kNaN);
        else strategy_entry("Long", true, kNaN, kNaN, long_qty);
    }

    void feed(double entry, double signal, double open, double tick) {
        const Bar bars[] = {{entry, entry, entry, entry, 1.0, at(0)},
                            {entry, entry, entry, entry, 1.0, at(1)},
                            {signal, signal, signal, signal, 1.0, at(2)},
                            {open, open + tick, open - 2 * tick, open - tick, 1.0, at(3)}};
        run(bars, 4, "15", "15");
        CHECK(last_error().empty());
    }

    double position() const { return signed_position_size(); }

    void expect_trade(int i, bool is_long, double qty, int entry_bar, double entry_price,
                      int exit_bar, double exit_price, const char* exit_id) const {
        CHECK(i < trade_count());
        if (i >= trade_count()) return;
        const Trade t = get_trade(i);
        CHECK(t.is_long == is_long);
        CHECK(t.entry_id == (is_long ? "Long" : "Short"));
        CHECK(t.qty == qty);
        CHECK(t.entry_time == at(entry_bar));
        CHECK(t.entry_price == entry_price);
        CHECK(t.exit_time == at(exit_bar));
        CHECK(t.exit_price == exit_price);
        CHECK(t.exit_id == exit_id);
    }
};

constexpr double kSignal = 128.0, kTick = 1.0 / 256.0;
constexpr double kCapitalPerPoint = (1024.0 + 0.75) * kSignal;
constexpr double kAdmittedOpen = kSignal + 16 * kTick;
constexpr double kDeclinedOpen = kSignal + 25 * kTick;

void admitted_reversal(double point_value) {
    const double capital = kCapitalPerPoint * point_value;
    const double qty = std::floor(capital / (kSignal * point_value));
    const double open_cost = qty * kAdmittedOpen * point_value;
    const double open_equity = capital - qty * (kAdmittedOpen - kSignal) * point_value;
    CHECK(qty * kSignal * point_value < capital);
    CHECK(open_cost <= capital);
    CHECK(open_cost > open_equity);
    CHECK(open_cost - open_equity < kContractStep * kAdmittedOpen * point_value);
    OpeningBook book(capital, point_value, kTick, 100.0);
    book.feed(kSignal, kSignal, kAdmittedOpen, kTick);
    CHECK(book.signal_position == -qty);
    // R1: TradingView trade lists cited on 2026-12-03 (#1233, point values other than 1):
    // the reversal closes the whole short at the open, then one
    // unit of the new long is closed by a margin call at that fill, on that bar.
    // R1m: not measured on TradingView: point value 1; follows the measured R1 rule.
    CHECK(book.trade_count() == 2);
    book.expect_trade(0, false, qty, 1, kSignal, 3, kAdmittedOpen, "Long");
    book.expect_trade(1, true, kContractStep, 3, kAdmittedOpen, 3, kAdmittedOpen, "Close position order");
    CHECK(book.position() == qty - kContractStep);
}

void close_owed_before_cover() {
    // R2: measured. The first print of bar 2 finds a shortfall of an eighth
    // of one contract's margin, so one whole unit is called at the tick
    // price. Tested at the slipped price the call would trade at, what it
    // leaves does not fit the equity, so nothing fills on bar 2. The call
    // waits for the next open, where it fits at the slipped open.
    const double qty = 64.0, quote = 64.0, tick = 1.0, point_value = 4.0;
    const double entry = quote - tick, signal = quote + tick, open = quote - tick;
    const double deficit = signal * point_value / 8.0;
    const double capital = qty * (2 * signal - entry) * point_value - deficit;
    CHECK(deficit + qty * tick * point_value >= signal * point_value);
    CHECK(qty * (2 * open - entry) * point_value < capital);
    OpeningBook book(capital, point_value, tick, 100.0, 1);
    book.short_qty = qty;
    book.cover_limit = open;
    book.feed(quote, signal, open, tick);
    CHECK(book.signal_position == -64.0);
    CHECK(book.trade_count() == 2);
    book.expect_trade(0, false, 1.0, 1, entry, 3, open + tick, "Close position order");
    book.expect_trade(1, false, 63.0, 1, entry, 3, open, "Cover");
    CHECK(book.position() == 0.0);
}

void rounding_only_at_fill() {
    // R2b: the long costs exactly 33 tenths per contract. Multiplying its
    // price by the binary point value prices it one representable step higher.
    const double point_value = 11.0 / 10.0, open = 3.0, signal = 2.0;
    const double qty = 0x1p28, seed = 10.0;
    const double cash_at_fill = qty * (open * 11.0) / 10.0;
    const double capital = cash_at_fill + seed * (open - signal) * point_value;
    CHECK(qty * (open * point_value) == std::nextafter(cash_at_fill,
                                                       std::numeric_limits<double>::infinity()));
    OpeningBook book(capital, point_value, 0.25, 100.0);
    book.short_qty = seed;
    book.long_qty = qty;
    book.feed(signal, signal, open, 0.25);
    CHECK(book.signal_position == -seed);
    // TradingView, 2026-12-13: with a point value other than one, a long
    // that costs the whole equity has one whole unit called at the first
    // point after its fill where the equity lies one or more binary steps
    // below the need, and none where the two are equal. The price in money
    // per unit is the tick count times the tick's value in money. At 3.3
    // per contract the long fits exactly, so the turn sent on bar 2 closes
    // all ten shorts at bar 3's open. At the high the equity lies one
    // binary step below the need, so one whole contract is called there;
    // the low and the close are covered after it. The old value, no call,
    // had no TradingView reading.
    CHECK(book.trade_count() == 2);
    book.expect_trade(0, false, seed, 1, signal, 3, open, "Long");
    book.expect_trade(1, true, kContractStep, 3, open, 3, open + 0.25, "Close position order");
    CHECK(book.position() == qty - kContractStep);
}

void declined_reversal() {
    // R3: this open exceeds the long's frozen budget. The short keeps the
    // surviving units, with its first and only call priced at the open.
    const double point_value = 8.0, capital = kCapitalPerPoint * point_value;
    const double qty = std::floor(capital / (kSignal * point_value));
    const double cost = qty * kDeclinedOpen * point_value;
    const double equity = capital - qty * (kDeclinedOpen - kSignal) * point_value;
    CHECK(cost > capital);
    CHECK(cost - equity > 0.0 && cost - equity < kDeclinedOpen * point_value);
    OpeningBook book(capital, point_value, kTick, 100.0);
    book.feed(kSignal, kSignal, kDeclinedOpen, kTick);
    CHECK(book.signal_position == -qty);
    CHECK(book.trade_count() == 1);
    // Derived, not measured: the refused turn leaves the short under
    // margin by less than one contract, so one is cut at bar 3's open.
    book.expect_trade(0, false, kContractStep, 1, kSignal, 3, kDeclinedOpen, "Close position order");
    CHECK(book.position() == -(qty - kContractStep));
}

void turns_at_99_percent() {
    // Point value one, full margin, no fees. The short fills on bar 1:
    // floor(100,000 * .99 / 100) = 990. At the close it has gained 990 * (100 - 99).
    // The turn therefore asks for floor(100,990 * .99 / 99) = 1,009 new units.
    constexpr double sold = 990, bought = 1009;
    const struct {
        double open, after_turn;
    } cases[] = {
        // T1: 1,009 * 99.58 = 100,476.22 fits 100,990. Marked equity is
        // 100,000 + 990 * (100 - 99.58) = 100,415.80. The 60.42 deficit
        // is less than 99.58, so one unit is called at the open, leaving 1,008.
        {99.58, bought - kContractStep},
        // T2: 1,009 * 100.20 = 101,101.80 exceeds 100,990. The short needs
        // 990 * 100.20 = 99,198, below 100,000 - 990 * .20 = 99,802.
        {100.20, -sold},
    };
    for (const auto& row : cases) {
        OpeningBook book(100000, 1, .01, 99);
        book.signal_bar = 1;
        book.close_long_bar = 2;
        book.close_short_bar = 3;
        const double open = row.open;
        const Bar bars[] = {{100, 100, 100, 100, 1, at(0)},
                            {100, 100, 99, 99, 1, at(1)},
                            {open, open, open, open, 1, at(2)},
                            {open, open, open, open, 1, at(3)},
                            {open, open, open, open, 1, at(4)},
                            {open, open, open, open, 1, at(5)}};
        book.run(bars, 6, "15", "15");
        CHECK(book.last_error().empty());
        CHECK(book.signal_position == -sold);
        // The long closes on bar 3. A surviving short waits for bar 4.
        const double held = row.after_turn;
        CHECK((book.positions == std::vector<double>{0, -sold, held, held < 0 ? held : 0, 0, 0}));
        if (held > 0) {
            CHECK(book.trade_count() == 3);
            book.expect_trade(0, false, sold, 1, 100, 2, open, "Long");
            book.expect_trade(1, true, kContractStep, 2, open, 2, open, "Close position order");
            book.expect_trade(2, true, held, 2, open, 3, open, "Close entry(s) order Long");
            if (book.trade_count() == 3) {
                CHECK(book.get_trade(1).exit_comment == "Margin call");
                CHECK(book.get_trade(2).exit_comment != "Margin call");
            }
        } else {
            CHECK(book.trade_count() == 1);
            book.expect_trade(0, false, sold, 1, 100, 4, open, "Close position order");
            if (book.trade_count() == 1) CHECK(book.get_trade(0).exit_comment != "Margin call");
        }
    }
}

void adverse_open_from_flat() {
    // R4: derived from the rule; the old value had no TradingView reading.
    // expectation corrected: 1024 -> 0, because the adverse open exceeds
    // the send budget even though the shortfall is less than one unit.
    const double percent = 99.99, point_value = 8.0, capital = kCapitalPerPoint * point_value;
    const double qty = std::floor(capital * (percent / 100.0) / (kSignal * point_value));
    const double cost = qty * kDeclinedOpen * point_value;
    CHECK(cost > capital && cost - capital < kDeclinedOpen * point_value);
    OpeningBook book(capital, point_value, kTick, percent);
    book.start_short = false;
    book.feed(kSignal, kSignal, kDeclinedOpen, kTick);
    CHECK(book.signal_position == 0.0);
    CHECK(book.trade_count() == 0);
    CHECK(book.position() == 0.0);
}

void smallest_grid_deficit_reversal() {
    // R1s: the same TradingView trade lists cited on 2026-12-03 (#1233):
    // the reversal closes the whole short at the open, then one unit of the new long is closed
    // by a margin call at that fill, on that bar. This deficit is the smallest the price grid gives.
    const double point_value = 8.0;
    const double qty = std::floor(kCapitalPerPoint / kSignal);
    const double capital = qty * (2 * kAdmittedOpen - kSignal) * point_value
        - kContractStep * kTick * point_value;
    const double open_cost = qty * kAdmittedOpen * point_value;
    const double open_equity = capital - qty * (kAdmittedOpen - kSignal) * point_value;
    CHECK(std::floor(capital / (kSignal * point_value)) == qty);
    CHECK(open_cost - open_equity == kContractStep * kTick * point_value);
    CHECK(open_cost <= capital);
    OpeningBook book(capital, point_value, kTick, 100.0);
    book.feed(kSignal, kSignal, kAdmittedOpen, kTick);
    CHECK(book.signal_position == -qty);
    CHECK(book.trade_count() == 2);
    book.expect_trade(0, false, qty, 1, kSignal, 3, kAdmittedOpen, "Long");
    book.expect_trade(1, true, kContractStep, 3, kAdmittedOpen, 3, kAdmittedOpen, "Close position order");
    CHECK(book.position() == qty - kContractStep);
}

}  // namespace

int main() {
    std::printf("=== admitted plain reversal at an adverse open ===\n");
    std::printf("R1: admitted reversal closes the old short first\n");
    admitted_reversal(8.0);
    std::printf("R1m: point-value-one order\n");
    admitted_reversal(1.0);
    std::printf("R1s: smallest grid deficit\n");
    smallest_grid_deficit_reversal();
    std::printf("R2: close-owed call\n");
    close_owed_before_cover();
    std::printf("R2b: rounding residual\n");
    rounding_only_at_fill();
    std::printf("R3: declined reversal\n");
    declined_reversal();
    std::printf("T1 and T2: reversals sized at 99 percent of equity\n");
    turns_at_99_percent();
    std::printf("R4: long opened from flat\n");
    adverse_open_from_flat();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}

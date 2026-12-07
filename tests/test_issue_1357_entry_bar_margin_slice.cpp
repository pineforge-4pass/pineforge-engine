// A reversal and its outgoing short's bracket share a signal bar. Calling
// the outgoing short instead of the incoming long changes the profit carried
// into the next short and can hide that short's entry-bar margin call.
// Reversal first, the later bracket never fills: measured on TradingView with owned scripts (2026-12-07).
// R1 encodes an inferred path: the two books diverge at the reversal, then the open-time check reads the
// diverged balance and admits a later market entry that the corrected balance refuses. It is a made-up row
// and does not reproduce the strategy reported in issue #1422.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t at(int bar) { return 946684800000LL + bar * 900000LL; }
constexpr double kSeed = 100.0, kTurn = 101.0, kEntry = 117.0, kMove = 6.0;
constexpr double kPoint = 4.0;
constexpr int kSignalBar = 3, kEntryBar = 4;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

void expect(const char* row, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
    ++failures;
}

class EntryBook : public source::PineStrategyHost {
public:
    EntryBook(double capital, bool turn, bool enter_long) : turn_(turn), enter_long_(enter_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(kPoint);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (turn_ && bar == 0) strategy_entry("Seed", false);
        if (turn_ && bar == 1) {
            strategy_entry("Carry", true);
            strategy_exit("Cover", "Seed", 80.0, kTurn);
        }
        if (bar == kSignalBar) strategy_entry("Entry", enter_long_);
        if (bar == kEntryBar) {
            after_entry = signed_position_size();
            strategy_close("Entry", "script exit");
        }
    }

    double after_entry = kNaN;

private:
    bool turn_, enter_long_;
};

std::vector<Bar> entry_bars(bool enter_long) {
    return {
        {kSeed, kSeed, kSeed, kSeed, 1.0, at(0)},
        {kSeed, kSeed, kSeed, kSeed, 1.0, at(1)},
        {kTurn, kTurn, kTurn, kTurn, 1.0, at(2)},
        {kTurn, kEntry, kTurn, kEntry, 1.0, at(kSignalBar)},
        {kEntry, kEntry + (enter_long ? 2.0 : kMove),
                 kEntry - (enter_long ? kMove : 2.0), kEntry, 1.0, at(kEntryBar)},
        {kEntry, kEntry, kEntry, kEntry, 1.0, at(5)},
    };
}

void expect_entry_history(const char* row, const EntryBook& book, int trades,
                          bool turn, bool enter_long, int calls) {
    int entry_calls = 0, script_exits = 0, long_calls_at_turn = 0;
    for (int i = 0; i < trades; ++i) {
        const Trade trade = book.get_trade(i);
        if (turn && trade.is_long && trade.entry_id == "Carry" && trade.exit_comment == "Margin call") {
            ++long_calls_at_turn;
            expect(row, "long call size", trade.qty, 1.0);
            expect(row, "long call at the reversal open", trade.exit_time == at(2), true);
            expect(row, "long entry at the reversal open", trade.entry_time == at(2), true);
            expect(row, "long call price", trade.exit_price, kTurn);
            expect(row, "long fill price", trade.entry_price, kTurn);
        }
        if (turn && trade.entry_id == "Seed") {
            expect(row, "whole outgoing short", trade.qty, 10.0);
            expect(row, "seed close at the reversal open", trade.exit_time == at(2), true);
            expect(row, "seed close price", trade.exit_price, kTurn);
            expect(row, "seed closed by the reversal", trade.exit_id == "Carry", true);
        }
        if (trade.entry_id != "Entry") continue;
        expect(row, "entry side", trade.is_long, enter_long);
        expect(row, "entry time", trade.entry_time == at(kEntryBar), true);
        expect(row, "entry price", trade.entry_price, kEntry);
        if (trade.exit_comment == "Margin call") {
            ++entry_calls;
            expect(row, "call on the entry bar", trade.exit_time == at(kEntryBar), true);
            expect(row, "call at the high", trade.exit_price, kEntry + kMove);
            expect(row, "call size", trade.qty, 1.0);
        } else {
            ++script_exits;
            expect(row, "script exit reason", trade.exit_comment == "script exit", true);
            expect(row, "script exit next bar", trade.exit_time == at(5), true);
            expect(row, "script exit price", trade.exit_price, kEntry);
            expect(row, "script exit size", trade.qty, 9.0 - calls);
        }
    }
    expect(row, "entry-bar margin calls", entry_calls, calls);
    expect(row, "position after the entry bar", book.after_entry,
           (enter_long ? 1.0 : -1.0) * (9.0 - calls));
    expect(row, "script exits", script_exits, 1);
    if (turn) expect(row, "calls on the incoming long", long_calls_at_turn, 1);
    expect(row, "closed trades", trades, (turn ? 3 : 0) + 1 + calls);
}

void check(const char* row, double capital, bool turn, bool enter_long, int calls) {
    const int before = failures;
    EntryBook book(capital, turn, enter_long);
    const auto bars = entry_bars(enter_long);
    book.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!book.last_error().empty() || book.trade_count() == 0) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', trades %d expected at least 1\n",
                     row, book.last_error().c_str(), book.trade_count());
        ++failures;
        return;
    }
    expect_entry_history(row, book, book.trade_count(), turn, enter_long, calls);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

struct GapRow {
    const char* name;
    bool seed_long;
    double equity_percent, margin_percent, fee_percent;
    double seed_qty, turn_qty; // NaN uses the strategy default.
    double open, held, opened;
    bool bracket_first = false;
};

class GapBook final : public source::PineStrategyHost {
public:
    explicit GapBook(const GapRow& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1015.0 * kPoint;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = row.equity_percent;
        config.margin_long = config.margin_short = row.margin_percent;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = row.fee_percent;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.5);
        set_syminfo_pointvalue(kPoint);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("Held", row_.seed_long, kNaN, kNaN, row_.seed_qty);
            break;
        case 1:
            signal_position = signed_position_size();
            if (row_.bracket_first) bracket();
            strategy_entry("Turn", !row_.seed_long, kNaN, kNaN, row_.turn_qty);
            if (!row_.bracket_first) bracket();
            break;
        case 2:
            strategy_close("Turn", "finish");
            break;
        }
    }

    double signal_position = kNaN;

private:
    const GapRow& row_;
    void bracket() {
        strategy_exit("Guard", "Held", row_.seed_long ? 210.0 : 65.0,
                      row_.seed_long ? kSeed - 0.5 : kSeed + 0.5);
    }
};

void check_gap(const GapRow& row) {
    GapBook book(row);
    const Bar bars[] = {{kSeed, kSeed, kSeed, kSeed, 1.0, at(0)},
                        {kSeed, kSeed, kSeed, kSeed, 1.0, at(1)},
                        {row.open, row.open + 0.5, row.open - 0.5, row.open, 1.0, at(2)},
                        {row.open, row.open, row.open, row.open, 1.0, at(3)}};
    book.run(bars, 4, "15", "15");
    const double held = row.seed_long ? row.held : -row.held;
    if (!book.last_error().empty() || book.signal_position != held) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', signal position %.17g expected %.17g\n",
                     row.name, book.last_error().c_str(), book.signal_position, held);
        ++failures;
        return;
    }
    const int before = failures;
    int guard_fills = 0, turn_closes = 0, calls_on_held = 0;
    double turn_units = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.exit_id == "Guard") ++guard_fills;
        if (trade.entry_id == "Held" && trade.exit_comment == "Margin call") {
            ++calls_on_held;
            if (row.bracket_first) {
                expect(row.name, "old-side call at the open", trade.exit_time == at(2), true);
                expect(row.name, "old-side call price", trade.exit_price, row.open);
                expect(row.name, "old-side call size", trade.qty, 1.0);
            }
        }
        if (row.bracket_first) {
            if (trade.entry_id == "Held" && trade.exit_id == "Guard") {
                expect(row.name, "earlier bracket size", trade.qty, row.held - 1.0);
                expect(row.name, "earlier bracket at the open", trade.exit_time == at(2), true);
                expect(row.name, "earlier bracket price", trade.exit_price, row.open);
            }
            continue;
        }
        if (trade.entry_id == "Held" && trade.exit_id == "Turn") {
            ++turn_closes;
            expect(row.name, "whole outgoing position", trade.qty, row.held);
            expect(row.name, "outgoing side", trade.is_long, row.seed_long);
            expect(row.name, "reversal at next open", trade.exit_time == at(2), true);
            expect(row.name, "reversal price", trade.exit_price, row.open);
        }
        if (trade.entry_id == "Turn") {
            expect(row.name, "incoming side", trade.is_long, !row.seed_long);
            expect(row.name, "entry at next open", trade.entry_time == at(2), true);
            expect(row.name, "entry price", trade.entry_price, row.open);
            turn_units += trade.qty;
        }
    }
    expect(row.name, "calls on the outgoing position", calls_on_held, row.bracket_first ? 1 : 0);
    expect(row.name, "bracket fills", guard_fills, row.bracket_first ? 1 : 0);
    if (!row.bracket_first) {
        expect(row.name, "reversal closes the outgoing position once", turn_closes, 1);
        expect(row.name, "units opened by the reversal", turn_units, row.opened);
    }
    std::fprintf(stderr, "%s: %s\n", row.name, failures == before ? "PASS" : "FAIL");
}

class LaterShort final : public EntryBook {
public:
    LaterShort() : EntryBook(1015.0 * kPoint, true, false) {}

    void on_source_bar(const Bar& bar) override {
        EntryBook::on_source_bar(bar);
        const int index = pine_bar_index();
        if (index == 6) {
            at_signal = signed_position_size();
            balance = closed_trade_equity();
            prior_trades = trade_count();
            strategy_entry("Later", false);
            queued = pending_order_count();
        }
        if (index == 7) {
            after_open = signed_position_size();
            pending_after_open = pending_order_count();
        }
        if ((index == 7 || index == 8) && signed_position_size() < 0.0)
            strategy_close("Later", "finish");
    }

    double at_signal = kNaN, balance = kNaN, after_open = kNaN;
    int prior_trades = -1, queued = -1, pending_after_open = -1;
};

void later_short(const char* row, double open, bool fits) {
    const int before = failures;
    LaterShort book;
    auto bars = entry_bars(false); // C1 is already flat at the open of bar 5.
    bars.push_back({kEntry, kEntry, kEntry, kEntry, 1.0, at(6)});
    bars.push_back({open, open, open, open, 1.0, at(7)});
    bars.push_back({kEntry, kEntry, kEntry, kEntry, 1.0, at(8)});
    bars.push_back({kEntry, kEntry, kEntry, kEntry, 1.0, at(9)});
    book.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    const int trades = book.trade_count();
    if (!book.last_error().empty() || book.at_signal != 0.0 || book.queued != 1
        || book.prior_trades < 0 || book.prior_trades > trades) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', signal position %.17g expected 0, "
                     "open orders after signal %d expected 1, prior trades %d expected in [0,%d]\n",
                     row, book.last_error().c_str(), book.at_signal, book.queued, book.prior_trades, trades);
        ++failures;
        return;
    }
    // Cash, point value 4: both start with 4060 and lose 10 * (101 - 100) * 4 = 40.
    // Base: ten longs earn 16 each in points; the next nine shorts exit at entry.
    //   4020 + 10 * 16 * 4 = 4660.
    // Corrected: nine longs earn 16; one of the next shorts loses 6 points.
    //   4020 + 9 * 16 * 4 - 1 * 6 * 4 = 4572.
    // Both freeze nine units at 117. At 128 they cost 4608; at 126 they cost 4536.
    if (!fits) {
        expect(row, "flat after the gap open", book.after_open, 0.0);
        expect(row, "open orders after the gap open", book.pending_after_open, 0);
        expect(row, "closed trades after the signal", trades - book.prior_trades, 0);
        expect(row, "position after the return to the signal price", book.live_position_size(), 0.0);
        expect(row, "closed equity at the signal", book.balance, 4572.0);
        expect_entry_history(row, book, book.prior_trades, true, false, 1);
    } else {
        double units = 0.0;
        for (int i = book.prior_trades; i < trades; ++i) {
            const Trade trade = book.get_trade(i);
            if (trade.entry_id != "Later") continue;
            units += trade.qty;
            expect(row, "entry time", trade.entry_time == at(7), true);
            expect(row, "entry price", trade.entry_price, open);
        }
        expect(row, "filled quantity", units, 9.0);
    }
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    // In price units (cash / point value): 1015 funds ten longs at 101
    // before the turn. The old short loses 10; the new long is 5 short of
    // its 1010 cost and gives up one. Nine longs earning 16 leave 1149;
    // ten would leave 1165. Nine shorts need 1107 at 123, with marked
    // funds of 1095 and 1111 respectively.
    // Rule instance: C1, a market reversal beside the outgoing short's later bracket.
    check("C1 short after a reversal beside the outgoing bracket", 1015.0 * kPoint, true, false, 1);
    // Controls (not rule instances): C2-C4 have no reversal.
    check("C2 short from flat with a deficit at the high", 1149.0 * kPoint, false, false, 1);
    check("C3 short from flat funded through the high", 1165.0 * kPoint, false, false, 0);
    check("C4 full-margin long funded through the low", 1149.0 * kPoint, false, true, 0);
    const GapRow gaps[] = {
        // Rule instances: V1, V2, V3a, V3b and V4b place the reversal before the outgoing position's
        // bracket, the measured order, with one variation each. Control (not a rule instance): V4a,
        // whose old side meets margin through the gap even on the base.
        // At 102 the old short is under margin; the three-unit reversal is funded.
        {"V1 explicit reversal", false, 100, 100, 0, kNaN, 3, 102, 10, 3},
        {"V2 percent commission", false, 100, 100, 0.1, kNaN, kNaN, 101, 10, 10},
        // A full-margin long keeps its free cash as the price falls.
        {"V3a full-margin mirror", true, 100, 100, 0, kNaN, kNaN, 98, 10, 10},
        // The leveraged long needs 980 at 98, against 975 after the gap (cash / point value).
        {"V3b mirror with a deficit", true, 100, 50, 0, 20, kNaN, 98, 20, 10},
        // A half-equity short turning into the same size long meets margin
        // throughout this gap; no old-side call is due even on the base.
        {"V4a half equity", false, 50, 100, 0, kNaN, kNaN, 102, 5, 5},
        {"V4b half margin", false, 100, 50, 0, kNaN, kNaN, 138, 10, 10},
        // Unchanged base behavior, not measured on TradingView: with the bracket
        // issued first, the short takes its call and its earlier stop closes the rest.
        {"N earlier bracket", false, 100, 100, 0, kNaN, 3, 102, 10, 3, true},
    };
    for (const auto& row : gaps) check_gap(row);
    later_short("R1 gap exceeds the corrected balance", 128.0, false);
    later_short("R1 control: gap fits both balances", 126.0, true);
    return failures == 0 ? 0 : 1;
}

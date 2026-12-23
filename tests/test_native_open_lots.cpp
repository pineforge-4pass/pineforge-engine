// R5 gap lane N18: a source-free host observes its open lots through the
// public owning snapshot NativeStrategyHost::native_open_lots(mark) — the
// strategy.opentrades.* surface of a bare host. Every row is what the
// physical book already holds: the lot's identity (ordinal, entry
// incarnation, position cycle), its booking facts (entry label / comment /
// time / bar / price, signed units), the entry fee still on the lot, the
// live P&L at the mark and the excursion the kernel has sampled so far.
//
// The scenario pyramids a long three times, reduces it partially (FIFO: one
// lot closes, the next splits), reverses into a short and flattens. At every
// calculation the rows are cross-checked three ways: against the protected
// strategy.opentrades.* accessors at the same point, against
// native_marked_equity(mark) (the balance plus the rows' P&L is the marked
// equity), and — once each lot has closed — against the closed row it
// produced. Reading the snapshot moves nothing: a twin host that never reads
// it ends with the same continuation hash, broker hash, rows and events.
//
// Nothing here reaches a source or compat header: this TU builds and runs in
// the kernel-only profile.
#include "native_seeded_fixture.hpp"
#include <pineforge/order_money.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool bits_eq(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// Flat bars: every matching point's price is the bar's own price, so the
// excursion a lot can have sampled is exactly the run of closes since its
// entry, which is the independent oracle the expectations below are walked
// from. AfterCalculation close execution: a market request submitted in the
// calculation of bar k fills at bar k's close, after the callback returns.
//
//   idx:    0    1    2    3    4    5    6    7    8   9   10
const std::vector<double> kPrices = {100, 100, 102, 101, 104, 106, 103, 101, 99, 100, 100};
//
//   1: Transact +1 "L1"/"first"   -> lot @100
//   2: Transact +2 "L2"/"second"  -> lot @102
//   4: Transact +1 "L3"/"third"   -> lot @104
//   6: Reduce 1.5 "partial"       -> FIFO: all of L1 and half of L2 close @103
//   7: ReverseTo -1 "REV"/"flip"  -> the rest closes @101, a short lot opens @101
//   9: Flatten "flat"             -> the short closes @100
constexpr double kFee = 2.0;   // CashPerExecution: one ticket per execution

no::Request labelled(no::Request request, const char* label, const char* comment) {
    request.label = label;
    request.comment = comment;
    return request;
}

void rule(Host& h) {
    switch (h.calculations - 1) {
    case 1: put(h, labelled(tx(1.0), "L1", "first")); break;
    case 2: put(h, labelled(tx(2.0), "L2", "second")); break;
    case 4: put(h, labelled(tx(1.0), "L3", "third")); break;
    case 6: put(h, labelled(reduce(1.5), "partial", "")); break;
    case 7: put(h, labelled({no::ReverseTo{-1.0}, "", ""}, "REV", "flip")); break;
    case 9: put(h, labelled(flat(), "flat", "")); break;
    default: break;
    }
}

// The fixture host plus the protected strategy.opentrades.* accessors the
// snapshot is compared against, read at the same calculation point.
struct LotHost : Host {
    std::map<int, std::vector<NativeOpenLot>> snaps;   // by calculation index
    std::map<int, double> marked;                       // native_marked_equity at the mark
    std::map<int, std::size_t> closed_so_far;           // closed rows at that calculation

    double p_profit(int i) const { return open_trade_profit(i); }
    double p_commission(int i) const { return open_trade_commission(i); }
    double p_entry_price(int i) const { return open_trade_entry_price(i); }
    int64_t p_entry_time(int i) const { return open_trade_entry_time(i); }
    int p_entry_bar(int i) const { return open_trade_entry_bar_index(i); }
    std::string p_entry_id(int i) const { return open_trade_entry_id(i); }
    std::string p_entry_comment(int i) const { return open_trade_entry_comment(i); }
    double p_size(int i) const { return open_trade_size(i); }
    double p_runup(int i) const { return open_trade_max_runup(i); }
    double p_drawdown(int i) const { return open_trade_max_drawdown(i); }
    std::string p_direction(int i) const { return open_trade_direction(i); }
    uint64_t broker_hash() const { return broker_state_hash(); }
};

void observe(LotHost& h) {
    const int idx = h.calculations - 1;
    const double mark = kPrices[static_cast<std::size_t>(idx)];
    const auto rows = h.native_open_lots(mark);
    h.snaps[idx] = rows;
    h.marked[idx] = h.native_marked_equity(mark);
    h.closed_so_far[idx] = h.rows().size();

    // The snapshot is the book: one row per lot, in book order, and the
    // signed units sum to the physical position.
    const auto position = h.physical_position();
    CHECK(rows.size() == position.lot_count);
    CHECK(rows.size() == h.lots().size());
    double units = 0.0;
    double pnl = 0.0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const NativeOpenLot& row = rows[i];
        CHECK(row.ordinal == i);
        CHECK(row.cycle == h.cycle());
        CHECK(bits_eq(row.mark, mark));
        units += row.signed_units;
        pnl += row.unrealized_pnl;
        // The protected accessors read the same lot at the same point: the
        // bar's close is the mark here and it has already been sampled, so
        // the excursion agrees exactly and so does the fee-net P&L.
        const int k = static_cast<int>(i);
        CHECK(bits_eq(row.unrealized_pnl, h.p_profit(k)));
        CHECK(bits_eq(row.entry_commission, h.p_commission(k)));
        CHECK(bits_eq(row.entry_price, h.p_entry_price(k)));
        CHECK(row.entry_time_ms == h.p_entry_time(k));
        CHECK(row.entry_bar_index == h.p_entry_bar(k));
        CHECK(row.entry_label == h.p_entry_id(k));
        CHECK(row.entry_comment == h.p_entry_comment(k));
        CHECK(bits_eq(row.signed_units, h.p_size(k)));
        CHECK(bits_eq(row.favorable_excursion, h.p_runup(k)));
        CHECK(bits_eq(row.adverse_excursion, h.p_drawdown(k)));
        CHECK((row.side == no::Side::Long) == (h.p_direction(k) == "long"));
        CHECK((row.signed_units > 0.0) == (row.side == no::Side::Long));
        CHECK(row.entry_incarnation == h.lots()[i].entry_incarnation);
        CHECK(row.entry_incarnation != 0);
        CHECK(row.favorable_excursion >= 0.0 && row.adverse_excursion >= 0.0);
    }
    CHECK(bits_eq(units, position.signed_units));
    // Sum the open rows in book order before adding the balance.
    CHECK(bits_eq(h.balance() + pnl, h.marked[idx]));

    // A NaN mark keeps every booking fact and folds nothing: the three
    // marked fields are NaN and the excursion is the sampled one alone,
    // which at this point (the close already sampled) is the same value.
    const auto unmarked = h.native_open_lots(kNaN);
    CHECK(unmarked.size() == rows.size());
    for (std::size_t i = 0; i < unmarked.size() && i < rows.size(); ++i) {
        CHECK(std::isnan(unmarked[i].mark));
        CHECK(std::isnan(unmarked[i].unrealized_pnl));
        CHECK(unmarked[i].ordinal == rows[i].ordinal);
        CHECK(unmarked[i].entry_incarnation == rows[i].entry_incarnation);
        CHECK(unmarked[i].entry_label == rows[i].entry_label);
        CHECK(bits_eq(unmarked[i].entry_price, rows[i].entry_price));
        CHECK(bits_eq(unmarked[i].signed_units, rows[i].signed_units));
        CHECK(bits_eq(unmarked[i].entry_commission, rows[i].entry_commission));
        CHECK(bits_eq(unmarked[i].favorable_excursion, rows[i].favorable_excursion));
        CHECK(bits_eq(unmarked[i].adverse_excursion, rows[i].adverse_excursion));
    }
}

const NativeOpenLot* find_lot(const std::vector<NativeOpenLot>& rows, const char* label) {
    for (const auto& row : rows) if (row.entry_label == label) return &row;
    return nullptr;
}

// One closed row against the snapshot of its lot taken at the calculation
// whose close it exited at (the mark is that close, so the fold is the
// fill). `closed` is the row's quantity, `share` = closed / lot units.
void row_from_lot(const Trade& row, const NativeOpenLot& lot, double closed,
                  double expected_runup, double* exit_fee_seen) {
    const double share = closed / std::abs(lot.signed_units);
    CHECK(row.is_long == (lot.side == no::Side::Long));
    CHECK(bits_eq(row.qty, closed));
    CHECK(bits_eq(row.entry_price, lot.entry_price));
    CHECK(row.entry_time == lot.entry_time_ms);
    CHECK(row.entry_bar_index == lot.entry_bar_index);
    CHECK(row.entry_id == lot.entry_label);
    CHECK(row.entry_comment == lot.entry_comment);
    CHECK(row.entry_incarnation == lot.entry_incarnation);
    CHECK(bits_eq(row.exit_price, lot.mark));
    // Gross move of the closed slice == the lot's fee-net P&L at the mark plus
    // its entry fee, scaled to the slice; the row's own pnl is that gross
    // less the row's commission (entry share + exit ticket).
    const double gross_lot = lot.unrealized_pnl + lot.entry_commission;
    near(row.pnl + row.commission, gross_lot * share);
    const double entry_share = lot.entry_commission * share;
    CHECK(row.commission >= entry_share - 1e-12);
    *exit_fee_seen += row.commission - entry_share;
    // The closed row reports excursions on TradingView's net-open-profit
    // basis (kernel row builder): favorable less the entry share, floored at
    // zero; adverse plus the entry share. The snapshot reports the gross
    // price excursion in account currency, mark folded in.
    CHECK(row.max_runup == expected_runup);
    near(row.max_drawdown, std::max(0.0, lot.adverse_excursion * share + entry_share));
}

void expect_lot(const NativeOpenLot& row, no::Side side, const char* label,
                const char* comment, int entry_idx, double entry_price,
                double signed_units, double fee, double pnl, double fav, double adv) {
    CHECK(row.side == side);
    CHECK(row.entry_label == label);
    CHECK(row.entry_comment == comment);
    CHECK(row.entry_bar_index == entry_idx);
    // expectation corrected: index -> index + 1, because a lot carries the time of
    // its own fill, and these trade after the calculation, at the bar's close.
    CHECK(row.entry_time_ms == T + static_cast<int64_t>(entry_idx + 1) * 60000);
    near(row.entry_price, entry_price);
    near(row.signed_units, signed_units);
    near(row.entry_commission, fee);
    near(row.unrealized_pnl, pnl);
    near(row.favorable_excursion, fav);
    near(row.adverse_excursion, adv);
}

void equal_exit_shares() {
    for (int count : {3, 6}) {
        Host book{};
        for (int i = 1; i <= count; ++i) book.seed(1, 1, i);
        book.seed(-count, 2, count + 1, 1);
        REQUIRE(book.rows().size() == static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i)
            CHECK(book.rows()[i].exit_commission == (count == 3 ? 0.3333333333 : 0.1666666667));
    }
}

void equal_entry_shares() {
    LotHost book{};
    book.seed(3, 1, 1, 1);
    book.seed(-1, 2, 2);
    CHECK(book.p_commission(0) == 0.6666666667);
    book.seed(-1, 2, 3);
    CHECK(book.p_commission(0) == 0.3333333333);
    book.seed(-1, 2, 4);
    REQUIRE(book.rows().size() == 3);
    for (int i = 0; i < 3; ++i) {
        CHECK(book.rows()[i].entry_commission == 0.3333333333);
        CHECK(book.rows()[i].max_runup == 0.6666666667);
    }
}

void split_reversal_entry_fee() {
    // Rule 17: a ticket of 2 closes 2 units and opens 5. The opening owns
    // r(5/7 * 2) = 1.428571429. Its first unit pays r(1.428571429 / 5)
    // = r(0.2857142858) = 0.2857142858, not r((5/7 * 2) / 5) = 0.2857142857.
    // The last four pay r(4/5 * 1.428571429) = 1.142857143 independently.
    struct Expected { double units, entry, exit; };
    constexpr Expected rows[] = {{2, 2, 0.5714285714}, {1, 0.2857142858, 2}, {4, 1.142857143, 2}};
    for (int side : {-1, 1}) {
        Host h;
        auto settings = spec("split reversal", 2);
        settings.report_policy = NativeReportPolicy::KernelRecorded;
        settings.ten_digit_money = true; // as the account below counts by itself
        h.calculation = [side](Host& host) {
            switch (host.calculations) {
            case 1: put(host, tx(-2.0 * side)); break;
            case 2: put(host, tx(7.0 * side, "turn")); break;
            case 3:
                REQUIRE(host.lots().size() == 1);
                CHECK(host.lots()[0].entry_commission_account == 1.428571429);
                put(host, reduce(1));
                break;
            case 4: put(host, flat()); break;
            }
        };
        run(h, settings, {100, 100, 100, 100, 100});
        completed(h);

        order_machine::Account account({1, 1}, {settings.initial_capital, 1, 0, 0,
                                                order_machine::Terms::PerOrder, 2});
        account.booked({1, -2 * side, 100, true, 1, 2, {}}, 0);
        account.booked({1, -2 * side, 100, false, 2, 7, {{1, 2}}}, 0);
        account.booked({2, 5 * side, 100, true, 2, 7, {}}, 0);
        REQUIRE(account.state().lots.size() == 1);
        CHECK(account.state().lots.front().fee.amount == 1.428571429);
        account.booked({2, side, 100, false, 3, 1, {{2, 1}}}, 0);
        account.booked({2, 4 * side, 100, false, 4, 4, {{2, 4}}}, 0);
        const auto closed = account.closed();
        REQUIRE(closed.size() == 3);
        REQUIRE(h.rows().size() == 3);
        ReportC report{};
        h.fill_report(&report);
        CHECK(report.trades_len == 3);
        double net = 0;
        for (int i = 0; i < 3; ++i) {
            const auto& expected = rows[i];
            const double cost = expected.entry + expected.exit;
            net -= cost;
            CHECK(closed[i].entry_fee == expected.entry);
            CHECK(closed[i].exit_fee == expected.exit);
            CHECK(h.rows()[i].entry_commission == expected.entry);
            CHECK(h.rows()[i].exit_commission == expected.exit);
            if (i < report.trades_len) {
                const auto& row = report.trades[i];
                CHECK(row.qty == expected.units);
                CHECK(row.is_long == (i == 0 ? side < 0 : side > 0));
                CHECK(row.commission == cost);
                CHECK(row.pnl == -cost);
            }
        }
        // Each trade takes its own rounded share out of the 1.428571429 that the lot has
        // paid. What they leave over is no trade's. It stays among the losses, so it is in
        // the equity and in the total behind the last trade. The report of this run counts
        // a fee with its close, so its net profit is what the trades say
        // (docs/pages/native-engine.md, "How the account reckons").
        // expectation corrected: the total -8.0000000002 -> -8.0000000004, and the net
        // profit -8.0000000004 -> -8.0000000002, because the first close no longer books
        // what the lot bears less behind it.
        const double rest = 1.428571429 - 0.2857142858 - 1.142857143;
        CHECK(h.rows()[2].cumulative_pnl == -(rest - net));
        CHECK(report.net_profit == net);
        CHECK(h.balance() == settings.initial_capital + net);
        CHECK(h.native_marked_equity(100) == settings.initial_capital - (rest - net));
        CHECK(account.equity(100) == h.native_marked_equity(100));
        BacktestEngine::free_report(&report);
    }
}

void profit_after_both_fees() {
    Host book{};
    book.seed(1, 1, 1, 0.3);
    book.seed(-1, 2, 2, 0.3);
    REQUIRE(book.rows().size() == 1);
    CHECK(book.rows()[0].commission == 0.6);
    CHECK(book.rows()[0].pnl == 0.39999999999999997);
}

void profit_at_entry_price(double units, double price) {
    Host book{};
    auto settings = spec();
    settings.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    settings.report_policy = NativeReportPolicy::KernelRecorded;
    book.calculation = [units, price](Host& host) {
        if (host.calculations == 1) put(host, tx(units));
        if (host.calculations == 2) {
            const auto lots = host.native_open_lots(price);
            REQUIRE(lots.size() == 1);
            CHECK(lots[0].signed_units == units);
            CHECK(lots[0].entry_price == lots[0].mark);
            CHECK(bits_eq(lots[0].unrealized_pnl, 0.0));
        }
        if (host.calculations == 3) put(host, reduce(std::abs(units)));
    };
    run(book, settings, {price, price, price});
    completed(book);
    REQUIRE(book.rows().size() == 1);
    const auto& trade = book.rows()[0];
    CHECK(trade.entry_price == trade.exit_price);
    CHECK(bits_eq(trade.pnl, 0.0));
    CHECK(bits_eq(trade.pnl_pct, 0.0));

    ReportC report{};
    book.fill_report(&report);
    CHECK(report.equity_curve_len == 3 &&
          bits_eq(report.equity_curve[1].open_profit, 0.0));
    BacktestEngine::free_report(&report);
}

void balance_at_each_close() {
    // TradingView reading READ-running-1215: a close shows profits so far
    // less the entry fees that lots still open have already paid.
    // Buy 8 at 100, then sell 2 at 99 and 6 at 98. Each order pays 1.
    // The first close pays 2/8 of the entry fee and its own fee:
    // -2 - 0.25 - 1 = -3.25. The 6 units left still carry 0.75, so the
    // balance is -3.25 - 0.75 = -4. The last close pays that 0.75 and 1:
    // -12 - 0.75 - 1 = -13.75, and the balance ends at -17.
    Host partial{};
    partial.seed(8, 100, 1, 1);
    partial.seed(-2, 99, 2, 1);
    partial.seed(-6, 98, 3, 1);
    REQUIRE(partial.rows().size() == 2);
    CHECK(partial.rows()[0].cumulative_pnl == -4.0);
    CHECK(partial.rows()[1].cumulative_pnl == -17.0);

    CHECK(partial.rows()[0].cumulative_pnl == partial.rows()[0].pnl - (1.0 - 2.0 / 8));
    CHECK(partial.rows()[1].cumulative_pnl == partial.net());
}

void grouped_close_keeps_the_fee_until_its_lot_is_cut() {
    // Recorded on TradingView (2026-12-15): the lot keeps its opening charge, derived numbers
    // Derived: the ticket is 7/4 + 2^-52; its full share rounds to 7/4.
    constexpr double paid = 1.75 + 0x1p-52;
    constexpr double share = 21.0 / 32;
    constexpr double kept = 35.0 / 32;
    Host grouped{}, separate{};
    for (auto* h : {&grouped, &separate}) {
        h->seed(1, 1.5, 1);
        h->seed(8, 1, 2, paid);
    }
    grouped.seed(-4, 1.5, 3);
    separate.seed(-1, 1.5, 3);
    REQUIRE(separate.lots().size() == 1);
    // expectation corrected: 1.7500000000000002 -> 1.75, because rule 17 rounds the opened lot's share before a part of it is taken.
    CHECK(separate.lots()[0].entry_commission_account == 1.75);
    separate.seed(-3, 1.5, 4);
    for (auto* h : {&grouped, &separate}) {
        REQUIRE(h->lots().size() == 1);
        // expectation corrected: 1.7500000000000002 -> 1.75, because rule 17 rounds the opened lot's share before a part of it is taken.
        CHECK(h->lots()[0].entry_commission_paid == 1.75);
        CHECK(h->lots()[0].entry_commission_account == kept);
        h->seed(-5, 1, 5);
        REQUIRE(h->rows().size() == 3);
        CHECK(h->rows()[1].entry_commission == share);
        CHECK(h->rows()[2].entry_commission == kept);
    }
    // Gross gains are 0, 3/2 and 0. Adding back only the fee still
    // open at each close recovers the signed profits through that row.
    const double held[] = {1.75, kept, 0.0};
    double profit = 0.0;
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& row = grouped.rows()[i];
        profit += row.pnl;
        CHECK(row.cumulative_pnl == separate.rows()[i].cumulative_pnl);
        CHECK(row.cumulative_pnl + held[i] == profit);
    }
}

void list_profit_after_cancellation() {
    // The trade list adds each signed profit in order: the first two
    // cancel before the last dollar arrives. The account groups the two
    // gains first and loses that dollar to rounding.
    Host account{};
    constexpr double units = 0x1p26;
    constexpr double top = 1.0 + 0x1p27;
    account.seed(units, 1, 1);
    account.seed(-units, top, 2);
    account.seed(units, top, 3);
    account.seed(-units, 1, 4);
    account.seed(1, 1, 5);
    account.seed(-1, 2, 6);
    REQUIRE(account.rows().size() == 3);
    const auto& rows = account.rows();
    CHECK(rows[0].pnl + rows[1].pnl + rows[2].pnl == 1.0);
    CHECK(account.net() == 0.0);
    CHECK(rows[2].cumulative_pnl == 1.0);
}

// Recorded on TradingView (2026-12-15): a close shows profits so far less the entry fees that lots still open have already paid.
// Host amendment: "the kernel folds the rows from there again" (include/pineforge/native_host.hpp:1418-1422).
struct AmendingHost : Host {
    void amend_profit(std::size_t index, double profit) {
        trades_.modify(index, [profit](Trade& row) { row.pnl = profit; });
        native_closed_rows_amended(index);
    }
    void amend_text(std::size_t index) {
        trades_.modify(index, [](Trade& row) { row.exit_comment = "updated"; });
        native_closed_rows_amended(index);
    }
};

void amended_close_totals() {
    AmendingHost host{};
    for (int i = 0; i < 3; ++i) {
        host.seed(1, 1, 2 * i + 1);
        host.seed(-1, 2, 2 * i + 2);
    }
    const auto& rows = host.rows();
    REQUIRE(rows.size() == 3);
    host.amend_profit(1, 2.0);
    CHECK(rows[0].cumulative_pnl == 1.0);
    CHECK(rows[1].cumulative_pnl == 3.0);
    CHECK(rows[2].cumulative_pnl == 4.0);

    host.seed(1, 1, 7);
    host.seed(-1, 2, 8);
    REQUIRE(rows.size() == 4);
    CHECK(rows[3].cumulative_pnl == 5.0);
}

void amended_partial_close_totals() {
    AmendingHost first{}, second{};
    for (auto* host : {&first, &second}) {
        host->seed(8, 100, 1, 1);
        host->seed(-2, 99, 2, 1);
        host->seed(-6, 98, 3, 1);
        REQUIRE(host->rows().size() == 2);
        REQUIRE(host->rows()[0].pnl == -3.25);
        REQUIRE(host->rows()[1].pnl == -13.75);
    }
    first.amend_text(0);
    CHECK(first.rows()[0].cumulative_pnl == -4.0);
    CHECK(first.rows()[1].cumulative_pnl == -17.0);

    first.amend_profit(0, -2.25);
    CHECK(first.rows()[0].cumulative_pnl == -3.0);
    CHECK(first.rows()[1].cumulative_pnl == -16.0);

    second.amend_profit(1, -12.75);
    CHECK(second.rows()[0].cumulative_pnl == -4.0);
    CHECK(second.rows()[1].cumulative_pnl == -16.0);
    second.seed(1, 1, 4);
    second.seed(-1, 2, 5);
    REQUIRE(second.rows().size() == 3);
    CHECK(second.rows()[2].cumulative_pnl == -15.0);
}

void independent_open_marks() {
    // TradingView reading READ-running-1215: an open row shows the result
    // at the end of the run plus that row's own open profit.
    // With no fees the result is 150.5 - 100 = 50.5. At the last
    // price of 100 the open rows lose 20.3 and 10.7, so they show
    // 50.5 - 20.3 = 30.2 and 50.5 - 10.7 = 39.8, never a sum that carries
    // the first open row into the second.
    Host h;
    auto settings = spec("open marks");
    settings.price_tick = 0.1;
    settings.report_policy = NativeReportPolicy::KernelRecorded;
    settings.report_open_position_at_end = true;
    h.calculation = [](Host& host) {
        switch (host.calculations) {
        case 1: put(host, tx(1, "closed")); break;
        case 2: put(host, flat()); break;
        case 3: put(host, tx(1, "first")); break;
        case 4: put(host, tx(1, "second")); break;
        }
    };
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(std::tmpfile(), std::fclose);
    REQUIRE(file);
    REQUIRE(h.set_trade_totals_fd_v1(::fileno(file.get())) == 0);
    run(h, settings, {100, 150.5, 120.3, 110.7, 100, 100});
    completed(h);
    ReportC report{};
    h.fill_report(&report);
    const int count = report.trades_len;
    if (count == 3) {
        // expectation corrected: 50.5 -> 19.5, because the run asked for the
        // open rows, and a program's rows count: 50.5 - 20.3 - 10.7.
        CHECK(float(report.net_profit) == 19.5f);
        CHECK(report.trades[1].open_at_end && float(report.trades[1].pnl) == -20.3f);
        CHECK(report.trades[2].open_at_end && float(report.trades[2].pnl) == -10.7f);
    }
    BacktestEngine::free_report(&report);
    REQUIRE(count == 3);
    std::rewind(file.get());
    for (float expected : {50.5f, 30.2f, 39.8f}) {
        double amount;
        std::uint64_t before;
        REQUIRE(std::fread(&amount, sizeof amount, 1, file.get()) == 1);
        REQUIRE(std::fread(&before, sizeof before, 1, file.get()) == 1);
        CHECK(float(amount) == expected);
        CHECK(before == (expected == 50.5f ? 0u : 1u));
    }
    CHECK(std::fgetc(file.get()) == EOF);
}

void open_marks_after_a_partial_close_and_an_addition() {
    // TradingView reading READ-running-1215: each open row shows the
    // account's result at the end plus its own open profit.
    // Buy 4 at 100, paying 2 per order. Sell 2 at 105: the closed
    // profit is 2 * 5 - 1 - 2 = 7. The other two keep 1, so the
    // close shows 7 - 1 = 6. Buy 1 at 105 after that close.
    // Both marks start at 7 - (1 + 2) = 4. At 106 each profit still
    // includes its entry fee and the fee for closing at the mark:
    // 4 + (2 * 6 - 1 - 2) = 13 and 4 + (1 - 2 - 2) = 1.
    Host h;
    auto settings = spec("open fees", 2);
    settings.report_policy = NativeReportPolicy::KernelRecorded;
    settings.report_open_position_at_end = true;
    h.calculation = [](Host& host) {
        switch (host.calculations) {
        case 1: put(host, tx(4, "first")); break;
        case 2: put(host, reduce(2)); break;
        case 3: put(host, tx(1, "second")); break;
        }
    };
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(std::tmpfile(), std::fclose);
    REQUIRE(file);
    REQUIRE(h.set_trade_totals_fd_v1(::fileno(file.get())) == 0);
    run(h, settings, {100, 105, 105, 106, 106});
    completed(h);
    REQUIRE(h.closed_trade_count() == 1);
    REQUIRE(h.report_trade_count() == 3);
    ReportC report{};
    h.fill_report(&report);
    REQUIRE(report.trades_len == 3);
    // The sale pays 1 + 2. The two marks count like closes at 106: the
    // remaining half and the new entry, each with an exit's 2.
    // expectation corrected: 1, 2 and 6 -> 3, 4 and 10, because each mark's
    // profit already allows for that exit, and a program's row shows both fees.
    CHECK(report.trades[0].commission == 3.0);
    CHECK(report.trades[1].commission == 3.0);
    CHECK(report.trades[2].commission == 4.0);
    CHECK(report.metrics.all.commission_paid == 10.0);
    BacktestEngine::free_report(&report);
    std::rewind(file.get());
    int index = 0;
    for (double expected : {6.0, 13.0, 1.0}) {
        const auto row = h.get_report_trade(index++);
        CHECK(row.cumulative_pnl == expected);
        double total;
        std::uint64_t before;
        REQUIRE(std::fread(&total, sizeof total, 1, file.get()) == 1);
        REQUIRE(std::fread(&before, sizeof before, 1, file.get()) == 1);
        CHECK(total == expected);
        CHECK(before == row.closes_before_entry);
    }
}

void pyramided_partial_reversal() {
    LotHost h;
    h.calculation = [](Host& host) {
        auto& lots = static_cast<LotHost&>(host);
        observe(lots);
        rule(lots);
    };
    run(h, spec("n18-open-lots", kFee), {100, 100, 102, 101, 104, 106, 103, 101, 99, 100, 100});
    completed(h);
    REQUIRE(h.snaps.size() == kPrices.size());

    // idx 6, mark 103: three long lots. Samples since entry, ×qty:
    //   L1 @100 ×1: 100 102 101 104 106 103 -> fav 6, adv 0; pnl 3 - 2
    //   L2 @102 ×2: 102 101 104 106 103     -> fav 8, adv 2; pnl 2 - 2
    //   L3 @104 ×1: 104 106 103             -> fav 2, adv 1; pnl -1 - 2
    {
        const auto& rows = h.snaps.at(6);
        REQUIRE(rows.size() == 3);
        expect_lot(rows[0], no::Side::Long, "L1", "first", 1, 100.0, 1.0, kFee, 1.0, 6.0, 0.0);
        expect_lot(rows[1], no::Side::Long, "L2", "second", 2, 102.0, 2.0, kFee, 0.0, 8.0, 2.0);
        expect_lot(rows[2], no::Side::Long, "L3", "third", 4, 104.0, 1.0, kFee, -3.0, 2.0, 1.0);
        CHECK(rows[0].entry_incarnation < rows[1].entry_incarnation);
        CHECK(rows[1].entry_incarnation < rows[2].entry_incarnation);
        near(h.marked.at(6), 10000.0 + 1.0 + 0.0 - 3.0);
    }
    // idx 7, mark 101: the partial closed L1 and half of L2 at 103. The
    // survivor keeps L2's identity, 1.5 units, three quarters of the fee and
    // of the carried excursion; then 101 is sampled: (101-102)×1.5 = -1.5.
    //   L2' @102 ×1.5: carried fav 6, adv 1.5; sample 101 -> fav 6, adv 1.5; pnl -1.5 - 1.5
    //   L3  @104 ×1  : 104 106 103 101 -> fav 2, adv 3; pnl -3 - 2
    {
        const auto& rows = h.snaps.at(7);
        REQUIRE(rows.size() == 2);
        expect_lot(rows[0], no::Side::Long, "L2", "second", 2, 102.0, 1.5, 1.5, -3.0, 6.0, 1.5);
        expect_lot(rows[1], no::Side::Long, "L3", "third", 4, 104.0, 1.0, kFee, -5.0, 2.0, 3.0);
        CHECK(rows[0].entry_incarnation == h.snaps.at(6)[1].entry_incarnation);
        CHECK(rows[1].entry_incarnation == h.snaps.at(6)[2].entry_incarnation);
        CHECK(rows[0].cycle == h.snaps.at(6)[0].cycle);
        // Two closed rows so far: L1 (1.0) and the L2 slice (0.5), both at 103.
        CHECK(h.closed_so_far.at(7) == 2);
        CHECK(h.closed_so_far.at(6) == 0);
    }
    // idx 8, mark 99: the reversal closed L2' and L3 at 101 and opened a
    // short lot at 101 in a NEW position cycle. The reversal is ONE execution
    // of 3.5 units (2.5 closed, 1 opened), and its one cash ticket is split by
    // units over every slice: the short lot carries 2 × (1 / 3.5) of it.
    //   REV @101 ×-1: 101 99 -> fav 2, adv 0; pnl 2 - 4/7
    // expectation corrected: 0.5714285714 -> 2 * (1 / 3.5), and with it every share of
    // a fee below, because a run that does not ask for ten digits rounds no money
    // (docs/pages/native-engine.md, "How the account reckons").
    const double kRevFee = kFee * (1.0 / 3.5);
    {
        const auto& rows = h.snaps.at(8);
        REQUIRE(rows.size() == 1);
        expect_lot(rows[0], no::Side::Short, "REV", "flip", 7, 101.0, -1.0, kRevFee,
                   2.0 - kRevFee, 2.0, 0.0);
        CHECK(rows[0].cycle == h.snaps.at(7)[0].cycle + 1);
        CHECK(rows[0].entry_incarnation > h.snaps.at(7)[1].entry_incarnation);
        CHECK(h.closed_so_far.at(8) == 4);
        CHECK(h.closed_so_far.at(10) == 5);
    }
    // idx 9, mark 100: the short, marked one point in its favour.
    {
        const auto& rows = h.snaps.at(9);
        REQUIRE(rows.size() == 1);
        expect_lot(rows[0], no::Side::Short, "REV", "flip", 7, 101.0, -1.0, kRevFee,
                   1.0 - kRevFee, 2.0, 0.0);
    }
    // idx 10: flat. The book is empty and so is the snapshot, inside the run
    // and after it.
    CHECK(h.snaps.at(10).empty());
    CHECK(h.native_open_lots(100.0).empty());
    CHECK(h.physical_position().lot_count == 0);
    REQUIRE(h.rows().size() == 5);
    // TradingView reading READ-running-1215: a closed row shows profits
    // so far less the entry fees still held. At the first close
    // the two other lots hold 2 + 2 = 4. By the second, the two rows
    // earned 1 less the whole fee of their close. The lots hold 1.5 + 2.
    CHECK(h.rows()[0].cumulative_pnl == h.rows()[0].pnl - 4.0);
    near(h.rows()[1].cumulative_pnl, 1 - kFee - 3.5);

    // Every closed row against the snapshot of its lot at the calculation it
    // exited in: the partial's two rows (idx 6), the reversal's two (idx 7),
    // the flatten's one (idx 9). Each execution paid exactly one cash ticket,
    // split by units over every slice it touched: the partial's and the
    // flatten's over their closed rows, the reversal's over its two closed
    // rows AND the short lot it opened.
    {
        double exit_fee = 0.0;
        row_from_lot(h.rows()[0], *find_lot(h.snaps.at(6), "L1"), 1.0, 4, &exit_fee);
        row_from_lot(h.rows()[1], *find_lot(h.snaps.at(6), "L2"), 0.5, 1.5, &exit_fee);
        near(exit_fee, kFee);
        exit_fee = 0.0;
        row_from_lot(h.rows()[2], *find_lot(h.snaps.at(7), "L2"), 1.5, 4.5, &exit_fee);
        row_from_lot(h.rows()[3], *find_lot(h.snaps.at(7), "L3"), 1.0, 0, &exit_fee);
        near(exit_fee + h.snaps.at(8)[0].entry_commission, kFee);
        exit_fee = 0.0;
        row_from_lot(h.rows()[4], *find_lot(h.snaps.at(9), "REV"), 1.0, 2.0 - kRevFee, &exit_fee);
        near(exit_fee, kFee);
        // The reversal's close and its opening are one execution: the rows it
        // closed and the lot it opened share the exit / entry point.
        CHECK(h.rows()[3].exit_time == h.snaps.at(8)[0].entry_time_ms);
        CHECK(h.rows()[3].exit_bar_index == h.snaps.at(8)[0].entry_bar_index);
    }
}

// Reading the snapshot is an observation: a host that never reads it runs
// the same book to the same hashes, rows and events.
void reading_moves_nothing() {
    LotHost reader;
    reader.calculation = [](Host& host) {
        auto& lots = static_cast<LotHost&>(host);
        // Read at several marks, including outside the bar's range and NaN.
        (void)lots.native_open_lots(kPrices[static_cast<std::size_t>(lots.calculations - 1)]);
        (void)lots.native_open_lots(0.5);
        (void)lots.native_open_lots(1e6);
        (void)lots.native_open_lots(kNaN);
        rule(lots);
    };
    LotHost silent;
    silent.calculation = [](Host& host) { rule(host); };
    const std::vector<double> prices(kPrices.begin(), kPrices.end());
    run(reader, spec("n18-open-lots-twin", kFee), {100, 100, 102, 101, 104, 106, 103, 101, 99, 100, 100});
    run(silent, spec("n18-open-lots-twin", kFee), {100, 100, 102, 101, 104, 106, 103, 101, 99, 100, 100});
    completed(reader);
    completed(silent);
    CHECK(reader.native_continuation_hash() == silent.native_continuation_hash());
    CHECK(reader.broker_hash() == silent.broker_hash());
    CHECK(reader.native_events(0).size() == silent.native_events(0).size());
    REQUIRE(reader.rows().size() == silent.rows().size());
    for (std::size_t i = 0; i < reader.rows().size(); ++i) {
        const Trade& a = reader.rows()[i];
        const Trade& b = silent.rows()[i];
        CHECK(bits_eq(a.pnl, b.pnl));
        CHECK(bits_eq(a.commission, b.commission));
        CHECK(bits_eq(a.max_runup, b.max_runup));
        CHECK(bits_eq(a.max_drawdown, b.max_drawdown));
        CHECK(a.entry_incarnation == b.entry_incarnation);
        CHECK(a.exit_time == b.exit_time);
    }
    (void)prices;
}

// A host that never configured or ran has no book and no rows.
void empty_before_any_run() {
    LotHost h;
    CHECK(h.native_open_lots(100.0).empty());
    CHECK(h.native_open_lots(kNaN).empty());
}

// ── A kernel liquidation, seen through the lots (R5 gap lane P5) ────────
// The snapshot paired with NativeRunSpec::margin: a bare host watches the
// kernel's own liquidation arrive through native_open_lots() and nothing
// else. Hand arithmetic (point_value 1, fx 1, no fee; the formulas of
// test_native_margin_model.cpp):
//   capital 1000, 20 long @ 100, initial 0.5 (1000 <= 1000 admits), maintenance 0.375
//   level      L = (1000 - 20*100) / (20 * (0.375 - 1))         = 80
//   bar 1      {100, 101, 75, 78}: the adverse extreme 75 breaches
//   equity(75) = 1000 + 20*(75 - 100)                             = 500
//   required   = 20 * 75 * 0.375                                  = 562.5
//   restore    = (562.5 - 500) / (75 * 0.375)                     = 20/9
//   after cutting the slice to 2.22222222, 17.77777778 units remain.
//   Re-solve the level with the realized loss and the surviving units.
// The reduction rests at the level and fills there, so the lot is seen whole
// at the bar's open and shrunk to the survivor at the bar's calculation.
// 2.0.0 sizes every call from the shortfall times the model's multiple: a
// multiple far above the book flattens the lot. The host's ticket and note
// left with their settings.

struct LiqHost : Host {
    int opens = 0;
    std::vector<NativeOpenLot> at_open;            // bar 1, before its path
    std::optional<double> level_at_open;
    double marked_at_open = 0.0;
    std::map<int, std::vector<NativeOpenLot>> snaps;   // at the calculation, marked at the close
    std::map<int, double> marked;
    std::map<int, std::size_t> closed_so_far;
    std::vector<no::MarginCallEvent> margin_calls;

    void on_native_bar_open(const Bar& bar, const NativeDecisionContext&) override {
        if (opens++ == 1) {
            at_open = native_open_lots(bar.open);
            level_at_open = native_liquidation_price();
            marked_at_open = native_marked_equity(bar.open);
        }
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        // Read after the rule ran: bar 0's entry is still pending here (it
        // fills after the callback), bar 1's path has already been walked.
        const int idx = calculations - 1;
        snaps[idx] = native_open_lots(bar.close);
        marked[idx] = native_marked_equity(bar.close);
        closed_so_far[idx] = rows().size();
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

NativeRunSpec liquidating_spec(const char* key, double multiple) {
    NativeRunSpec s = spec(key, 0.0);
    s.initial_capital = 1000.0;
    NativeMarginModel m;
    m.initial_long = 0.5;
    m.initial_short = 0.5;
    m.maintenance_long = 0.375;
    m.maintenance_short = 0.375;
    m.margin_call_multiple = multiple;
    s.margin = m;
    return s;
}

void liquidation_seen_through_lots(const char* key, double multiple, double fill, double closed,
                                   double surviving) {
    LiqHost h;
    h.calculation = [](Host& host) {
        if (host.calculations - 1 == 0) put(host, labelled(tx(20.0), "entry", "leveraged"));
    };
    const std::vector<Bar> bars = {
        {100.0, 100.0, 100.0, 100.0, 1.0, T},
        {100.0, 101.0, 75.0, 78.0, 1.0, T + 60000},
    };
    REQUIRE(h.configure_native(liquidating_spec(key, multiple)).status == NativeSetupStatus::Applied);
    h.run(bars.data(), static_cast<int>(bars.size()));
    completed(h);

    // Bar 1's open: the whole lot, marked flat, and the solved level.
    REQUIRE(h.at_open.size() == 1);
    expect_lot(h.at_open[0], no::Side::Long, "entry", "leveraged", 0, 100.0, 20.0, 0.0, 0.0, 0.0, 0.0);
    CHECK(h.at_open[0].ordinal == 0);
    CHECK(h.at_open[0].entry_incarnation != 0);
    near(h.marked_at_open, 1000.0);
    REQUIRE(h.level_at_open.has_value());
    near(*h.level_at_open, 80.0);

    // Source: derived: rules :98, :99. The fill keeps the numbered notice id.
    // The side and the position before and after are the lots read here.
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 2);
    REQUIRE(h.margin_calls.size() == 1);
    const auto& call = h.margin_calls[0];
    CHECK(fills[0].request().label == "entry");
    CHECK(fills[1].request().label == call.id);
    // Source: derived: rules :99, :768. Every fill of a call carries the comment `Margin call`.
    // expectation corrected: "" -> "Margin call", because the fill keeps the call's comment.
    CHECK(fills[1].request().comment == "Margin call");
    near(fills[1].resolved_price, fill);
    near(fills[1].closed_units, closed);
    CHECK(fills[1].opened_units == 0.0);
    // The journal has the same row.
    const auto receipts = events<no::MarginCallEvent>(h);
    REQUIRE(receipts.size() == 1);
    CHECK(receipts[0].ordinal == call.ordinal);
    CHECK(call.side == no::Side::Long);
    CHECK(call.applied.ordinal == fills[1].ordinal);
    near(call.mark, fill);
    near(call.units, closed);
    near(call.position_before, 20.0);
    near(call.position_after, surviving);

    // Bar 1's calculation, at the close 78: the lot is gone, or it is the
    // same lot (identity kept) with the survivor's units, marked at 78. The
    // realized balance carries the slice's loss at `fill`.
    REQUIRE(h.snaps.count(1) == 1);
    const auto& after = h.snaps.at(1);
    CHECK(h.snaps.at(0).empty());   // the entry fills after bar 0's callback
    const double realized = closed * (fill - 100.0);
    near(h.balance(), 1000.0 + realized);
    {
        double open = 0.0;
        for (const auto& lot : after) open += lot.unrealized_pnl;
        CHECK(bits_eq(h.balance() + open, h.marked.at(1)));
    }
    if (surviving == 0.0) {
        CHECK(after.empty());
        CHECK(h.physical_position().lot_count == 0);
        CHECK(!h.native_liquidation_price().has_value());
        CHECK(call.liquidation_price == 0.0);
        near(h.marked.at(1), 1000.0 + realized);
    } else {
        REQUIRE(after.size() == 1);
        CHECK(after[0].entry_incarnation == h.at_open[0].entry_incarnation);
        CHECK(after[0].cycle == h.at_open[0].cycle);
        CHECK(after[0].ordinal == 0);
        CHECK(after[0].entry_label == "entry");
        near(after[0].entry_price, 100.0);
        near(after[0].signed_units, surviving);
        near(after[0].unrealized_pnl, surviving * (78.0 - 100.0));
        near(h.marked.at(1), 1000.0 + realized + surviving * (78.0 - 100.0));
        // The level re-solved for what is left, on the accessor, sits under
        // the extreme the breach was sized at.
        const double level = (1000.0 + realized - surviving * 100.0) / (surviving * (0.375 - 1.0));
        REQUIRE(h.native_liquidation_price().has_value());
        near(*h.native_liquidation_price(), level);
        near(call.liquidation_price, level);
        CHECK(*h.native_liquidation_price() < 75.0);
    }

    // The closed row is the liquidated slice of the lot seen at the open:
    // its identity, its entry, `fill` as the exit, the call's id as the
    // exit id with the call's comment, and the kernel's cause.
    REQUIRE(h.rows().size() == 1);
    const Trade& row = h.rows()[0];
    const NativeOpenLot& lot = h.at_open[0];
    CHECK(row.is_long);
    near(row.qty, closed);
    CHECK(bits_eq(row.entry_price, lot.entry_price));
    CHECK(row.entry_time == lot.entry_time_ms);
    CHECK(row.entry_bar_index == lot.entry_bar_index);
    CHECK(row.entry_id == lot.entry_label);
    CHECK(row.entry_comment == lot.entry_comment);
    CHECK(row.entry_incarnation == lot.entry_incarnation);
    CHECK(row.exit_bar_index == 1);
    near(row.exit_price, fill);
    // expectation corrected: "Close position order" -> the call's id,
    // because a native trade carries the order's numbered id.
    CHECK(row.exit_id == call.id);
    // Source: derived: rules :99, :768. A margin call's row has the exit comment `Margin call`.
    // expectation corrected: "" -> "Margin call", because the row keeps the call's comment.
    CHECK(row.exit_comment == "Margin call");
    CHECK(row.close_cause == ex::CloseCause::Liquidation);
    CHECK(row.commission == 0.0);
    near(row.pnl, closed * (fill - 100.0));
    CHECK(!row.open_at_end);
    CHECK(h.closed_so_far.at(0) == 0);
    CHECK(h.closed_so_far.at(1) == 1);
}

void liquidation_flattens_the_lot() {
    // A multiple far above the book asks for the whole lot: 20 close at the bar's low 75,
    // 20 * (75 - 100) = -500, so the balance is 500 and no lot survives.
    liquidation_seen_through_lots("p5-open-lots-flatten", 1.0e9, 75.0, 20.0, 0.0);
}

void liquidation_shrinks_the_lot() {
    // One call at the bar's low 75. The shortage is 20 * 75 * 0.375 - 500 = 62.5, worth
    // 62.5 / 0.375 = 166.666... of position. Four times that at 75 is 8.888... units, and
    // "a margin call sells the shortage times `margin_call_multiple`, cut to whole steps"
    // (docs/pages/native-engine.md), here steps of 1e-8.
    // expectation corrected: 8.88888889 -> 8.88888888 sold, 11.11111111 -> 11.11111112 left,
    // because a run that does not ask for ten digits rounds no money (the same page, "How the
    // account reckons").
    liquidation_seen_through_lots("p5-open-lots-restore", 4.0, 75.0, 8.88888888, 11.11111112);
}

}  // namespace

int main() {
    test("a short marked and closed at entry earns zero", [] { profit_at_entry_price(-1.0, 100.0); });
    test("a long marked and closed at entry earns zero", [] { profit_at_entry_price(1.0, 100.0); });
    test("a short closed at its negative entry price earns zero percent",
         [] { profit_at_entry_price(-1.0, -100.0); });
    test("a long closed at its negative entry price earns zero percent",
         [] { profit_at_entry_price(1.0, -100.0); });
    test("Recorded on TradingView (2026-12-15): each lot takes its own exit share, derived numbers",
         equal_exit_shares);
    test("Recorded on TradingView (2026-12-15): each close uses the whole opening, derived numbers",
         equal_entry_shares);
    test("each cut of a reversal uses the rounded opening share", split_reversal_entry_fee);
    test("Recorded on TradingView (2026-12-15): subtract entry then exit from profit, derived numbers",
         profit_after_both_fees);
    test("paid entry costs at each close", balance_at_each_close);
    test("a grouped close keeps the fee until its lot is cut",
         grouped_close_keeps_the_fee_until_its_lot_is_cut);
    test("the trade list cancels earlier profits before adding the last dollar",
         list_profit_after_cancellation);
    test("an amended profit updates this close and later totals", amended_close_totals);
    test("amended totals deduct fees held at each close", amended_partial_close_totals);
    test("each open mark adds only its own profit", independent_open_marks);
    test("each open mark includes the fees held after the last close",
         open_marks_after_a_partial_close_and_an_addition);
    test("pyramided-partial-reversal", pyramided_partial_reversal);
    test("reading-moves-nothing", reading_moves_nothing);
    test("empty-before-any-run", empty_before_any_run);
    test("liquidation-flattens-the-lot", liquidation_flattens_the_lot);
    test("liquidation-shrinks-the-lot", liquidation_shrinks_the_lot);
    std::printf("test_native_open_lots: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

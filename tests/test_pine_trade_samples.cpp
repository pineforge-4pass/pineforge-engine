#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/source/order_link_run.hpp"

#include <cmath>
#include <cstdio>
#include <string>

namespace pineforge::source {
struct OrderLinkTest {
    static void record_open(OrderLink& link, int bar, std::int64_t time) {
        link.run_->fill_bar_opens.emplace(bar, time);
    }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", what);
    }
}

void near(double value, double expected, const char* what) {
    if (std::abs(value - expected) <= 0.00005) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s: expected %.10g, got %.10g\n", what, expected, value);
}

struct Samples final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}

    // A missing trade has empty ids and comments.
    void missing(int i) const {
        check(open_trade_entry_id(i).empty(), "missing open id");
        check(open_trade_entry_comment(i).empty(), "missing open comment");
        check(closed_trade_entry_id(i).empty(), "missing closed id");
        check(closed_trade_entry_comment(i).empty(), "missing closed comment");
        check(closed_trade_exit_id(i).empty(), "missing exit id");
        check(closed_trade_exit_comment(i).empty(), "missing exit comment");
        check(closed_trade_entry_id_equals(i, "") && closed_trade_entry_comment_equals(i, ""),
              "missing entry text did not compare equal to empty text");
        check(closed_trade_exit_id_equals(i, "") && closed_trade_exit_comment_equals(i, ""),
              "missing exit text did not compare equal to empty text");
        check(is_na(open_trade_entry_time(i)) && is_na(open_trade_entry_bar_index(i)),
              "missing open time or bar");
        check(is_na(closed_trade_entry_time(i)) && is_na(closed_trade_entry_bar_index(i)),
              "missing closed time or bar");
        check(is_na(closed_trade_exit_time(i)), "missing exit time");
        // TradingView gives a missing closed trade zero profit in both units.
        check(closed_trade_profit(i) == 0 && closed_trade_profit_percent(i) == 0,
              "missing closed profit and percent");
        check(open_trade_max_runup(i) == 0 && open_trade_max_runup_percent(i) == 0
              && open_trade_max_drawdown(i) == 0 && open_trade_max_drawdown_percent(i) == 0,
              "missing open extremes");
        check(closed_trade_max_runup(i) == 0 && closed_trade_max_runup_percent(i) == 0
              && closed_trade_max_drawdown(i) == 0 && closed_trade_max_drawdown_percent(i) == 0,
              "missing closed extremes");
    }

    void empty_statistics() {
        // TradingView has no mean until the corresponding sample exists.
        check(is_na(avg_trade()) && is_na(avg_trade_percent()), "empty trade means");
        check(is_na(avg_winning_trade()) && is_na(avg_winning_trade_percent()), "empty win means");
        check(is_na(avg_losing_trade()) && is_na(avg_losing_trade_percent()), "empty loss means");
        initial_capital_ = 0;
        max_equity_ = max_runup_ = 0;
        check(max_runup_percent() == 0, "no recovery at zero capital");
        // TradingView reports the rise from zero to a positive balance as 100%.
        fold_equity_extreme(4.0);
        check(max_runup_percent() == 100, "gain from zero");
        check(grossprofit_percent() == 0 && grossloss_percent() == 0 && max_drawdown_percent() == 0,
              "zero capital gross percentages and drawdown");
    }

    void loss_at_negative_entry() {
        // TradingView counts the cash loss as a positive return on negative cost.
        Trade row{};
        row.qty = 1;
        row.entry_price = -2.57;
        row.max_drawdown = 58.38;
        trades_.push_back(row);
        near(closed_trade_max_runup_percent(0), 2271.5953307393, "negative entry gain");
        near(closed_trade_max_drawdown_percent(0), 0, "negative entry decline");
    }

    // A price sample belongs to one extreme. The other may still be
    // carried by the lot. Neither observation requires a rate schedule.
    void separate_open_samples() {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = 100;
        lot.qty = 1;
        lot.entry_commission_account = 0;
        lot.max_runup = 8;
        lot.max_drawdown = 6;
        lot.sampled_max_runup = 4;
        pyramid_entries_.push_back(lot);
        near(open_trade_max_runup_percent(0), 4, "sampled run-up");
        near(open_trade_max_drawdown_percent(0), 6, "carried drawdown");
        pyramid_entries_.front().sampled_max_runup = na<double>();
        pyramid_entries_.front().sampled_max_drawdown = 3;
        near(open_trade_max_runup_percent(0), 8, "carried run-up");
        near(open_trade_max_drawdown_percent(0), 3, "sampled drawdown");
    }

    // Only the opening fee is part of the cost of the four units.
    // A negative cost turns a loss into a positive percentage excursion.
    void percentages(double price, double mark, double exit, double fee, double open_loss, double closed_loss,
                     double open_profit_pct, double closed_profit_pct,
                     double open_up, double open_down, double closed_up, double closed_down) {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = price;
        lot.qty = 4;
        lot.entry_commission_account = fee / lot.qty;
        lot.max_drawdown = open_loss;
        pyramid_entries_.push_back(lot);
        current_bar_.close = mark;
        near(open_trade_profit_percent(0), open_profit_pct, "open profit percent");
        near(open_trade_max_runup_percent(0), open_up, "open run-up percent");
        near(open_trade_max_drawdown_percent(0), open_down, "open drawdown percent");
        Trade row = build_close_trade_with_costs(pyramid_entries_.front(), lot.qty,
                                                  exit, true, fee, fee, {});
        row.max_runup = 0;
        row.max_drawdown = closed_loss;
        trades_.push_back(row);
        near(closed_trade_profit_percent(0), closed_profit_pct, "closed profit percent");
        near(closed_trade_max_runup_percent(0), closed_up, "closed run-up percent");
        near(closed_trade_max_drawdown_percent(0), closed_down, "closed drawdown percent");
    }

    // TradingView shows no profit percentage at zero cost. With negative
    // cost the loss is a positive return and the cash extremes swap sides.
    void signed_returns() {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = -4.60;
        lot.qty = 3000;
        lot.entry_commission_account = 0;
        lot.max_drawdown = 107160;
        pyramid_entries_.push_back(lot);
        current_bar_.close = -37.11;
        auto row = build_close_trade_with_costs(pyramid_entries_.front(), lot.qty,
                                                current_bar_.close, true, 0, 0, {});
        trades_.push_back(row);
        near(row.pnl_pct, 706.7391304348, "signed return in the trade list");
        near(open_trade_profit_percent(0), 706.7391304348, "signed open return");
        near(closed_trade_profit_percent(0), 706.7391304348, "signed closed return");
        near(open_trade_max_runup_percent(0), 776.5217391304, "loss as open run-up");
        near(closed_trade_max_runup_percent(0), 776.5217391304, "loss as closed run-up");
        near(open_trade_max_drawdown_percent(0), 0, "open drawdown without cash gain");
        near(closed_trade_max_drawdown_percent(0), 0, "closed drawdown without cash gain");
    }

    void zero_cost() {
        // Both excursion percentages stay at zero when the entire entry
        // cost is zero, even when the price moves.
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.qty = 4;
        lot.entry_commission_account = 0;
        lot.max_drawdown = 64.9;
        pyramid_entries_.push_back(lot);
        Trade row{};
        row.qty = 4;
        row.max_drawdown = 129.7;
        trades_.push_back(row);
        check(is_na(open_trade_profit_percent(0)) && is_na(closed_trade_profit_percent(0)),
              "missing return at zero cost");
        check(open_trade_max_runup_percent(0) == 0 && open_trade_max_drawdown_percent(0) == 0
              && closed_trade_max_runup_percent(0) == 0 && closed_trade_max_drawdown_percent(0) == 0,
              "zero cost excursions");
    }

    void index_reads() {
        missing(0);
        missing(na<int>());
        position_side_ = PositionSide::LONG;
        // The hand-built rows bypass settlement, which records the fill bar's open.
        source::OrderLinkTest::record_open(link_, 4213, INT64_C(1690871400000));
        for (const char* name : {"First", "Blank", "Noted"}) {
            PyramidEntry lot{};
            Trade trade{};
            lot.entry_id = trade.entry_id = name;
            if (lot.entry_id == "Noted") lot.entry_comment = trade.entry_comment = "Memo";
            lot.price = trade.entry_price = 36.45;
            lot.qty = trade.qty = 5;
            lot.entry_commission_account = 0;
            lot.time = trade.entry_time = INT64_C(1690871400000);
            lot.entry_bar_index = trade.entry_bar_index = 4213;
            lot.max_runup = trade.max_runup = 0.27;
            lot.max_drawdown = trade.max_drawdown = 0.42;
            pyramid_entries_.push_back(lot);
            trades_.push_back(trade);
        }
        missing(-1);
        missing(3);
        // With three trades, an na index reads the first trade (First, bar
        // 4213, its entry time), both while open and after closing. The two
        // blank comments read First and Blank; Memo stays Memo. Each
        // percentage is the amount over the cost 36.45 * 5 with no fee.
        const auto index = na<int>();
        check(open_trade_entry_id(index) == "First" && closed_trade_entry_id(index) == "First",
              "na index selects the first trade");
        check(open_trade_entry_time(index) == INT64_C(1690871400000)
              && closed_trade_entry_time(index) == INT64_C(1690871400000)
              && open_trade_entry_bar_index(index) == 4213
              && closed_trade_entry_bar_index(index) == 4213, "first trade time and bar");
        check(open_trade_entry_comment(index) == "First" && closed_trade_entry_comment(index) == "First"
              && closed_trade_entry_comment_equals(index, "First")
              && !closed_trade_entry_comment_equals(index, ""), "omitted entry comment");
        check(open_trade_entry_comment(1) == "Blank" && closed_trade_entry_comment(1) == "Blank",
              "empty entry comment");
        check(closed_trade_entry_comment_equals(1, "Blank")
              && !closed_trade_entry_comment_equals(1, ""),
              "empty comment compares as its entry id");
        check(open_trade_entry_comment(2) == "Memo" && closed_trade_entry_comment(2) == "Memo",
              "authored entry comment");
        check(closed_trade_entry_comment_equals(2, "Memo")
              && !closed_trade_entry_comment_equals(2, "Noted"),
              "authored comment compares as text");
        const double cost = 36.45 * 5;
        near(open_trade_max_drawdown(index), 0.42, "first open drawdown");
        near(open_trade_max_drawdown_percent(index), 0.42 / cost * 100, "first open drawdown percent");
        near(open_trade_max_runup(index), 0.27, "first open run-up");
        near(open_trade_max_runup_percent(index), 0.27 / cost * 100, "first open run-up percent");
        pyramid_entries_.clear();
        position_side_ = PositionSide::FLAT;
        near(closed_trade_max_drawdown(index), 0.42, "first settled drawdown");
        near(closed_trade_max_drawdown_percent(index), 0.42 / cost * 100,
             "first settled drawdown percent");
        near(closed_trade_max_runup(index), 0.27, "first settled run-up");
        near(closed_trade_max_runup_percent(index), 0.27 / cost * 100, "first settled run-up percent");
    }
};
} // namespace

int main() {
    Samples{}.empty_statistics();
    Samples{}.loss_at_negative_entry();
    Samples{}.separate_open_samples();
    Samples{}.index_reads();
    Samples{}.zero_cost();
    Samples{}.signed_returns();
    // The four units cost 7.35 * 4 + 1.5 = 30.9 both before and after
    // closing: the exit fee is not part of the cost.
    Samples{}.percentages(7.35, 6.95, 6.40, 1.5, 2.1, 4.4, -310 / 30.9, -680 / 30.9,
                          0, 210 / 30.9, 0, 440 / 30.9);
    // At a zero price the cost is the opening fee alone, 2.5.
    Samples{}.percentages(0, -31.40, -62.80, 2.5, 62.6, 126.5, -5124, -10248, 0, 2504, 0, 5060);
    // A negative cost, -1.15 * 4 + 1.5 = -3.1, turns each loss into a gain.
    Samples{}.percentages(-1.15, -52.35, -103.70, 1.5, 204.8, 410.2, -206.3 / -3.1 * 100,
                          -413.2 / -3.1 * 100, 204.8 / 3.1 * 100, 0, 410.2 / 3.1 * 100, 0);
    // The extremes also swap sides at a negative cost without fees, -4.6.
    Samples{}.percentages(-1.15, -51.95, -103.70, 0, 203.2, 410.2, -203.2 / -4.6 * 100,
                          -410.2 / -4.6 * 100, 203.2 / 4.6 * 100, 0, 410.2 / 4.6 * 100, 0);
    return failures == 0 ? 0 : 1;
}

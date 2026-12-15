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

    // TradingView returned missing text and time but zero excursions for
    // index zero or na on an empty list, and for -1 or the list length.
    void missing(int i) const {
        const auto missing_text = [](const auto& text) { return is_na(text) && text != ""; };
        check(missing_text(open_trade_entry_id(i)), "missing open id");
        check(missing_text(open_trade_entry_comment(i)), "missing open comment");
        check(missing_text(closed_trade_entry_id(i)), "missing closed id");
        check(missing_text(closed_trade_entry_comment(i)), "missing closed comment");
        check(!closed_trade_entry_id_equals(i, "") && !closed_trade_entry_comment_equals(i, ""),
              "missing text compared equal to empty text");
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

    // TradingView includes only the opening fee in the cost of two shares.
    // A negative cost turns a loss into a positive percentage excursion.
    void percentages(double price, double mark, double exit, double fee, double open_loss, double closed_loss,
                     double open_profit_pct, double closed_profit_pct,
                     double open_up, double open_down, double closed_up, double closed_down) {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = price;
        lot.qty = 2;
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
        // TradingView keeps both excursion percentages at zero when the
        // entire entry cost is zero, even when the price moves.
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.qty = 2;
        lot.entry_commission_account = 0;
        lot.max_drawdown = 87.3;
        pyramid_entries_.push_back(lot);
        Trade row{};
        row.qty = 2;
        row.max_drawdown = 172.30;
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
        source::OrderLinkTest::record_open(link_, 6487, INT64_C(1704215700000));
        for (const char* name : {"Omit", "Empty", "WithNote"}) {
            PyramidEntry lot{};
            Trade trade{};
            lot.entry_id = trade.entry_id = name;
            if (lot.entry_id == "WithNote") lot.entry_comment = trade.entry_comment = "Note";
            lot.price = trade.entry_price = 48.12;
            lot.qty = trade.qty = 1;
            lot.entry_commission_account = 0;
            lot.time = trade.entry_time = INT64_C(1704215700000);
            lot.entry_bar_index = trade.entry_bar_index = 6487;
            lot.max_runup = trade.max_runup = 0.11;
            lot.max_drawdown = trade.max_drawdown = 0.14;
            pyramid_entries_.push_back(lot);
            trades_.push_back(trade);
        }
        missing(-1);
        missing(3);
        // With three trades, TradingView returned Omit, bar 6487 and
        // 1704215700000 for an na index, both while open and after closing.
        // The two blank comments read Omit and Empty; Note stayed Note.
        const auto index = na<int>();
        check(open_trade_entry_id(index) == "Omit" && closed_trade_entry_id(index) == "Omit",
              "na index selects the first trade");
        check(open_trade_entry_time(index) == INT64_C(1704215700000)
              && closed_trade_entry_time(index) == INT64_C(1704215700000)
              && open_trade_entry_bar_index(index) == 6487
              && closed_trade_entry_bar_index(index) == 6487, "first trade time and bar");
        check(open_trade_entry_comment(index) == "Omit" && closed_trade_entry_comment(index) == "Omit"
              && closed_trade_entry_comment_equals(index, "Omit"), "omitted entry comment");
        check(open_trade_entry_comment(1) == "Empty" && closed_trade_entry_comment(1) == "Empty",
              "empty entry comment");
        check(closed_trade_entry_comment_equals(1, "Empty")
              && !closed_trade_entry_comment_equals(1, ""),
              "empty comment compares as its entry id");
        check(open_trade_entry_comment(2) == "Note" && closed_trade_entry_comment(2) == "Note",
              "authored entry comment");
        check(closed_trade_entry_comment_equals(2, "Note")
              && !closed_trade_entry_comment_equals(2, "WithNote"),
              "authored comment compares as text");
        near(open_trade_max_drawdown(index), 0.14, "first open drawdown");
        near(open_trade_max_drawdown_percent(index), 0.2909393184, "first open drawdown percent");
        near(open_trade_max_runup(index), 0.11, "first open run-up");
        near(open_trade_max_runup_percent(index), 0.2285951787, "first open run-up percent");
        pyramid_entries_.clear();
        position_side_ = PositionSide::FLAT;
        near(closed_trade_max_drawdown(index), 0.14, "first settled drawdown");
        near(closed_trade_max_drawdown_percent(index), 0.2909393184, "first settled drawdown percent");
        near(closed_trade_max_runup(index), 0.11, "first settled run-up");
        near(closed_trade_max_runup_percent(index), 0.2285951787, "first settled run-up percent");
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
    // TradingView uses 12.76 for the two shares both before and after closing.
    Samples{}.percentages(5.88, 5.38, 4.88, 1, 1, 3, -200 / 12.76, -400 / 12.76,
                          0, 100 / 12.76, 0, 300 / 12.76);
    Samples{}.percentages(0, -43.65, -86.15, 1, 87.30, 173.30, -8830, -17430, 0, 8730, 0, 17330);
    Samples{}.percentages(-0.77, -44.23, -86.73, 1, 87.12, 172.92, 16281.4815, 32207.4074,
                          16133.3333, 0, 32022.2222, 0);
    // TradingView also reverses the extremes at negative cost without fees.
    Samples{}.percentages(-0.77, -43.83, -86.73, 0, 86.12, 171.92, 5592.2078, 11163.6364,
                          5592.2078, 0, 11163.6364, 0);
    return failures == 0 ? 0 : 1;
}

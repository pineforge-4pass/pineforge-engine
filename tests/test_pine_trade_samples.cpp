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

struct PercentagePath final : source::PineStrategyHost {
    PercentagePath() {
        source::PineStrategyConfig config;
        config.initial_capital = 100;
        config.margin_long = 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0 || i == 2 || i == 4) strategy_entry("one", true);
        if (i == 1 || i == 3) strategy_close("one");
        if (i == 4) {
            // The open dip to 20 did not lower the booked low of 100.
            // expectation corrected: 100 -> 50, because the rise ends at 200.
            check(max_runup_percent() == 50, "rise before the smaller recovery");
        }
        if (i == 5) {
            check(max_runup_ == 100 && max_drawdown_ == 150, "largest cash moves");
            // expectation corrected: 100 -> 80/130 * 100, because 50 to 130 beats 100 to 200.
            check(max_runup_percent() == 80.0 / 130 * 100, "smaller rise wins by percent");
            // expectation corrected: 150 -> 80, because 100 to 20 beats 200 to 50.
            check(max_drawdown_percent() == 80, "smaller drop wins by percent");
        }
    }

    void play() {
        const Bar bars[] = {
            {100, 100, 100, 100, 1,  60000}, {100, 100, 20, 100, 1, 120000},
            {200, 200, 200, 200, 1, 180000}, {200, 200, 200, 200, 1, 240000},
            { 50,  50,  50,  50, 1, 300000}, { 50, 130,  50,  50, 1, 360000},
        };
        run(bars, 6, "1", "1");
        check(last_error().empty() && closed_trade_count() == 2 && live_position_size() == 1,
              "two booked moves and one open recovery");
    }
};

struct LossMeans final : source::PineStrategyHost {
    int last_bar = 0, read_bar = -1;
    double amount = 0, percent = 0, engine_amount = 0, engine_percent = 0;

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == last_bar) {
            read_bar = i;
            amount = avg_losing_trade();
            percent = avg_losing_trade_percent();
            engine_amount = BacktestEngine::avg_losing_trade();
            engine_percent = BacktestEngine::avg_losing_trade_percent();
        } else if (i % 2 == 0) strategy_entry("one", true);
        else strategy_close("one");
    }

    void play(int losses) {
        // Next-open fills, one unit, no fees. Stop after the win or take both losses too.
        const double prices[] = {100, 100, 150, 100, 90, 200, 170};
        Bar bars[7];
        last_bar = 2 * (1 + losses);
        for (int i = 0; i <= last_bar; ++i) {
            const double p = prices[i];
            bars[i] = {p, p, p, p, 1, (i + 1) * 60000};
        }
        configure_pine_strategy(source::PineStrategyConfig{});
        run(bars, last_bar + 1, "1", "1");
        if (last_run_status() || read_bar != last_bar || count_wintrades() != 1 || count_losstrades() != losses) {
            ++failures;
            std::fprintf(stderr, "NOT COMPARED: status %d/0 read bar %d/%d wins %d/1 losses %d/%d\n",
                         last_run_status(), read_bar, last_bar, count_wintrades(), count_losstrades(), losses);
            return;
        }
        if (!losses) {
            // 150 - 100 = +50 only: no losing sample. Pine gives na, the engine gives +0.
            check(is_na(amount) && is_na(percent), "winner only: missing loss means");
            check(engine_amount == 0 && !std::signbit(engine_amount) && engine_percent == 0,
                  "winner only: zero engine loss means");
            return;
        }
        // Exclude the +50 win. ((100 - 90) + (200 - 170)) / 2 = 20.
        // ((-10 / 100) + (-30 / 200)) * 100 / 2 = (-10% - 15%) / 2 = -12.5%.
        check(amount == 20, "Pine mean loss amount is +20");
        // expectation corrected: +20 -> -20, because the engine's own losses are
        // below zero. The script reads the amount.
        check(engine_amount == -20, "engine mean loss amount is -20");
        check(percent == -12.5 && engine_percent == -12.5, "mean loss return is -12.5%");
    }
};

// A short bought back at its own price earns (40 - 40) * -1. "Adding zero
// clears the minus sign when a short earns zero" (order_money.hpp), so the
// list and the report print 0, never -0.
struct EvenShort final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("even", false);
        if (pine_bar_index() == 1) strategy_close("even");
    }

    void play() {
        const Bar bars[] = {{40, 40, 40, 40, 1, 60000}, {40, 40, 40, 40, 1, 120000},
                            {40, 40, 40, 40, 1, 180000}};
        configure_pine_strategy(source::PineStrategyConfig{});
        run(bars, 3, "1", "1");
        ReportC report{};
        fill_report(&report);
        if (last_run_status() || closed_trade_count() != 1 || report.trades_len != 1
            || report.trades[0].is_long || report.trades[0].commission != 0) {
            ++failures;
            std::fprintf(stderr, "NOT COMPARED: expected one closed short without a fee, got status %d, "
                         "%zu closed, %d rows\n", last_run_status(), closed_trade_count(), report.trades_len);
        } else {
            const auto plain_zero = [](double value) { return value == 0 && !std::signbit(value); };
            const auto& row = report.trades[0];
            check(plain_zero(closed_trade_profit(0)) && plain_zero(closed_trade_profit_percent(0)),
                  "an even short reads 0 in the trade list");
            check(plain_zero(row.pnl) && plain_zero(row.pnl_pct), "an even short's row reads 0 in the report");
            check(plain_zero(report.net_profit) && plain_zero(report.metrics.all.net_profit)
                  && plain_zero(report.metrics.shorts.net_profit), "an even short's sums read 0 in the report");
        }
        BacktestEngine::free_report(&report);
    }
};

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
        keep_extremes({}, 0, 0);
        check(max_runup_percent() == 0, "no recovery at zero capital");
        // The first rise still gives 4/4 * 100 = 100%; there is no drop.
        observe_equity(0.0, 0.0, 4.0);
        check(max_runup_percent() == 100, "gain from zero");
        check(grossprofit_percent() == 0 && grossloss_percent() == 0 && max_drawdown_percent() == 0,
              "zero capital gross percentages and drawdown");
        // From a booked -2 to +1, 3/1 beats the later, larger 8/6 rise.
        // expectation corrected: 100 -> 300, because the low is below zero.
        observe_lot(-2, 0, 0);
        observe_equity(-2, 0, 3);
        observe_equity(-2, 0, 8);
        check(max_runup_percent() == 300, "recovery across zero");
        // expectation corrected: 0 -> 50, because the booked peak is now 6.
        observe_lot(6, 0, 0);
        observe_equity(6, 0, -3);
        check(max_drawdown_percent() == 50, "drop after gaining from zero");
    }

    void loss_at_negative_entry() {
        Trade row{};
        row.qty = 1;
        row.entry_price = -4;
        row.max_drawdown = 50;
        trades_.push_back(row);
        // A cash loss on a negative cost is a positive return: -50 / -4.
        near(closed_trade_max_runup_percent(0), 1250, "negative entry gain");
        near(closed_trade_max_drawdown_percent(0), 0, "negative entry decline");
    }

    void negative_capital() {
        initial_capital_ = -3;
        keep_extremes({}, -3, -3);
        observe_equity(-3, 0, 2);
        check(max_runup_percent() == 0, "nonpositive high contributes zero");
        // expectation corrected: 0 -> 250, because 5/2 beats the later 10/7.
        observe_equity(-3, 0, 5);
        observe_lot(7, 0, 0);
        check(max_runup_percent() == 250, "recovery from a negative start");
        // expectation corrected: 0 -> 100/7, because the peak is now positive.
        observe_equity(7, 0, -1);
        check(max_drawdown_percent() == 1.0 / 7 * 100, "drop from a positive peak");
    }

    // A percentage sample belongs to one extreme. The other may still be
    // carried by the lot. Neither observation requires a rate schedule.
    void separate_open_samples() {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = 100;
        lot.qty = 1;
        lot.entry_commission_account = 0;
        lot.max_runup = 8;
        lot.max_drawdown = 6;
        lot.sampled_max_runup_pct = 4;
        pyramid_entries_.push_back(lot);
        near(open_trade_max_runup_percent(0), 4, "sampled run-up");
        near(open_trade_max_drawdown_percent(0), 6, "carried drawdown");
        pyramid_entries_.front().sampled_max_runup_pct = na<double>();
        pyramid_entries_.front().sampled_max_drawdown_pct = 3;
        near(open_trade_max_runup_percent(0), 8, "carried run-up");
        near(open_trade_max_drawdown_percent(0), 3, "sampled drawdown");
    }

    void separate_closed_samples() {
        // Selling half the lot leaves both percentages intact.
        pyramid_entries_.push_back({100, 0, 4, "entry", 0, "", 80, 40, false, false,
                                    0, 1, 12, 8});
        execution::PhysicalExecutionContext context{};
        context.account_fx = 2;
        context.preceding_exit_trail_peak = 105;
        auto row = build_close_trade_with_costs(pyramid_entries_.front(), 2, 99,
                                                true, 1, 3, context);
        trades_.push_back(row);
        // expectation corrected: 19 -> 12, because the lot's percentage is already measured.
        near(trades_.read(0).sampled_max_runup_pct, 12, "sampled trail run-up");
        // expectation corrected: 9 -> 8, because the slice takes the whole percentage.
        near(trades_.numeric_at(0).sampled_max_drawdown_pct, 8, "sampled slice drawdown");
        near(closed_trade_max_runup(0), row.max_runup, "booked run-up");
        near(closed_trade_max_drawdown(0), row.max_drawdown, "booked drawdown");
    }

    // Only the opening fee is part of the cost of the four units.
    void percentages(double price, double mark, double exit, double fee, double open_loss, double closed_loss,
                     double open_profit_pct, double closed_profit_pct,
                     double open_up, double open_down, double closed_up, double closed_down) {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = price;
        lot.qty = 4;
        lot.entry_commission_paid = fee / lot.qty;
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

    // A negative cost keeps its sign: the loss is a positive return, and
    // the two cash extremes swap sides.
    void signed_returns() {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = -5;
        lot.qty = 10;
        lot.entry_commission_account = 0;
        lot.max_drawdown = 300;
        pyramid_entries_.push_back(lot);
        current_bar_.close = -30;
        auto row = build_close_trade_with_costs(pyramid_entries_.front(), lot.qty,
                                                current_bar_.close, true, 0, 0, {});
        trades_.push_back(row);
        // Ten units cost -50. The loss is 250 now and was 300 at its worst.
        near(row.pnl_pct, 500, "signed return in the trade list");
        near(open_trade_profit_percent(0), 500, "signed open return");
        near(closed_trade_profit_percent(0), 500, "signed closed return");
        near(open_trade_max_runup_percent(0), 600, "loss as open run-up");
        near(closed_trade_max_runup_percent(0), 600, "loss as closed run-up");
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
    PercentagePath{}.play();
    LossMeans{}.play(2);
    LossMeans{}.play(0);
    EvenShort{}.play();
    Samples{}.empty_statistics();
    Samples{}.loss_at_negative_entry();
    Samples{}.separate_open_samples();
    Samples{}.separate_closed_samples();
    Samples{}.negative_capital();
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

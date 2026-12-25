// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/native_toolkit.hpp>

#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

// The opening costs 22 * 100000000.5 = 2200000011. Each 11-unit row
// reports 1100000005.5 rounded to 1100000006, also its own exit cost.
constexpr double price = 1'000'000'005;
constexpr double capital = 37'400'000'023;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

constexpr double cash_capital = 10'000'000'000;
constexpr double ticket = 2'000'000'001;

struct Readings {
    double first = none, second = none, net = none, drawdown = none;
};

struct CashScript final : source::PineStrategyHost {
    Readings seen;
    double held_loss = none, final_loss = none, loss_pct = none, mean_loss = none;
    CashScript() {
        source::PineStrategyConfig config;
        config.initial_capital = cash_capital;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = ticket;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar& bar) override {
        const auto i = pine_bar_index();
        if (i == 0) strategy_entry("buy", true, none, none, 2);
        if (i == 2) {
            seen.first = current_equity() + open_profit(bar.close);
            held_loss = gross_loss();
        }
        if (i == 1 || i == 2) strategy_close("buy", {}, 1);
        if (i == 3) {
            seen.second = current_equity() + open_profit(bar.close);
            seen.net = net_profit();
            seen.drawdown = max_drawdown_;
            final_loss = gross_loss();
            loss_pct = grossloss_percent();
            mean_loss = avg_losing_trade();
        }
    }
};

struct CashNative final : NativeStrategyHost {
    Readings seen;
    int step = 0;
    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        const int i = step++;
        if (i == 0) (void)submit({native_order::Transact{2}, "buy", ""});
        if (i == 2) seen.first = native_marked_equity(bar.close);
        if (i == 1 || i == 2)
            (void)submit({native_order::Reduce{native_order::ExplicitUnits{1}}, "sell", ""});
        if (i == 3) {
            seen.second = native_marked_equity(bar.close);
            seen.net = net_profit();
            seen.drawdown = max_drawdown_;
        }
    }
};

// `lost` is what the net profit and the report count, `drop` the drawdown at the last
// look of the strategy itself.
bool check_cash(const char* label, BacktestEngine& book, const Readings& seen, double lost, double drop) {
    if (book.last_run_status() || !book.last_error().empty() || book.closed_trade_count() != 2
        || book.live_position_size() != 0) {
        std::cerr << label << " NOT COMPARED: status " << book.last_run_status() << "/0 error '"
                  << book.last_error() << "'/'' rows " << book.closed_trade_count()
                  << "/2 position " << book.live_position_size() << "/0\n";
        return false;
    }
    // Rule 17: both list shares round 1000000000.5 up. The account paid one ticket.
    const auto a = book.closed_trade(0), b = book.closed_trade(1);
    if (a.qty != 1 || b.qty != 1 || a.entry_price != 100 || b.entry_price != 100
        || a.exit_price != 100 || b.exit_price != 100) {
        std::cerr << label << " NOT COMPARED: expected two 1-unit trades at 100 -> 100, got "
                  << a.qty << '@' << a.entry_price << " -> " << a.exit_price << " and "
                  << b.qty << '@' << b.entry_price << " -> " << b.exit_price << '\n';
        return false;
    }
    ReportC report{};
    book.fill_report(&report);
    const auto& all = report.metrics.all;
    const bool ok = seen.first == 5'999'999'998 && seen.second == 3'999'999'997
        && seen.net == -lost && seen.drawdown == drop
        && report.net_profit == seen.net && all.net_profit == -lost
        && all.commission_paid == lost
        && all.gross_profit == 0 && all.gross_loss == lost
        && report.metrics.equity.max_equity_drawdown == lost
        && a.entry_commission == 1'000'000'001 && b.entry_commission == 1'000'000'001
        && a.exit_commission == ticket && b.exit_commission == ticket
        && a.commission + b.commission == 6'000'000'004
        && a.pnl == -3'000'000'002 && b.pnl == -3'000'000'002;
    if (!ok)
        std::cerr << label << " FAIL: equity " << seen.first << "/5999999998 "
                  << seen.second << "/3999999997 net " << seen.net << '/' << -lost << " drawdown "
                  << seen.drawdown << '/' << drop << " report " << report.net_profit << ' '
                  << all.net_profit << ' ' << report.metrics.equity.max_equity_drawdown
                  << '/' << lost << " paid " << all.commission_paid << '/' << lost << " gross "
                  << all.gross_profit << "/0 loss " << all.gross_loss << '/' << lost
                  << " fees " << a.entry_commission << '+' << a.exit_commission << ' '
                  << b.entry_commission << '+' << b.exit_commission << '\n';
    BacktestEngine::free_report(&report);
    return ok;
}

bool cash_orders() {
    Bar bars[4];
    for (int i = 0; i < 4; ++i)
        bars[i] = {100, 100, 100, 100, 1, 1704067200000LL + i * 60000};
    CashScript script;
    script.run(bars, 4, "1", "1");
    const bool source_ok = check_cash("Pine", script, script.seen, 6'000'000'003, 6'000'000'003);
    // The remaining half still carries 1000000001 after the first sale.
    // The mean loss measures the two rows, each rounded independently.
    // expectation corrected: negative -> positive, because a loss total is an amount, as in the report.
    const bool losses_ok = script.held_loss == 4'000'000'002
        && script.final_loss == 6'000'000'003
        && script.loss_pct == 6'000'000'003.0 / cash_capital * 100.0
        && script.mean_loss == 3'000'000'002;
    if (source_ok && !losses_ok)
        std::cerr << "Pine FAIL: gross loss " << script.held_loss << "/4000000002 "
                  << script.final_loss << "/6000000003 percent " << script.loss_pct
                  << "/60.00000003 mean " << script.mean_loss << "/3000000002\n";

    NativeRunSpec spec;
    spec.identity = {"lot-fee", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:LOTS";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = cash_capital;
    spec.price_tick = spec.point_value = spec.account_fx = 1;
    spec.quantity_grid = 1;
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = ticket;
    spec.ten_digit_money = true; // both books round money alike
    CashNative native;
    const auto setup = native.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "native NOT COMPARED: setup " << static_cast<int>(setup.status) << '/'
                  << static_cast<int>(NativeSetupStatus::Applied) << '\n';
        return false;
    }
    native.run(bars, 4);
    // A program's extremes are measured at the closes. Its last look comes
    // before the last close, so it has seen the first sale alone: 1000000001
    // of the entry's ticket and one exit ticket.
    // expectation corrected: 6000000003 -> 3000000001, because the second
    // sale is measured at the close behind that look.
    // This run counts a fee with its close, so it counts the two trades as they
    // are listed. Its equity has paid the ticket once, as the script's.
    // expectation corrected: 6000000003 -> 6000000004 and 3000000001 ->
    // 3000000002, because the first sale no longer books what its lot bears less
    // behind it (docs/pages/native-engine.md, "How the account reckons").
    return check_cash("native", native, native.seen, 6'000'000'004, 3'000'000'002)
        && source_ok && losses_ok;
}

class Lot final : public source::PineStrategyHost {
    const bool buy_, split_;
    double first_ = none, flat_ = none;

    void on_source_bar(const Bar& bar) override {
        const auto i = pine_bar_index();
        if (i == 0) strategy_entry("lot", buy_, none, none, 22);
        // Each written close gets its own number. A partial exit spends
        // its id on this lot, so the second close needs its own place.
        if (i == 1 && split_) strategy_close("lot", "half", 11, none, false, 1);
        if (i == 2) {
            first_ = current_equity() + open_profit(bar.close);
            strategy_close("lot", {}, none, none, false, 2);
        }
        if (i == 3) flat_ = current_equity() + open_profit(bar.close);
        if (i == 4 && split_) strategy_entry("sized", true);
    }

public:
    Lot(bool buy, bool any, bool split) : buy_(buy), split_(split) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 10;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.close_entries_rule_any = any;
        config.margin_long = config.margin_short = 0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    bool check() {
        Bar bars[6];
        for (int i = 0; i < 6; ++i) {
            const double p = i < 4 ? price : 1000;
            bars[i] = {p, p, p, p, 1, (i + 1) * 60000};
        }
        run(bars, 6, "1", "1");
        const std::size_t expected = split_ ? 2 : 1;
        if (last_run_status() || !last_error().empty() || script_bars_processed() != 6
            || closed_trade_count() != expected) {
            std::cerr << "NOT COMPARED: status " << last_run_status() << "/0 error '"
                      << last_error() << "'/'' bars " << script_bars_processed()
                      << "/6 rows " << closed_trade_count() << '/' << expected << '\n';
            return false;
        }
        if (!split_) {
            constexpr double whole = 33'000'000'001;
            if (std::memcmp(&flat_, &whole, sizeof whole) == 0) return true;
            std::cerr << "FAIL: whole " << flat_ << '/' << whole << '\n';
            return false;
        }
        // 33000000000 / (1000 + 100) lands exactly on a whole step.
        const auto a = trades_[0], b = trades_[1];
        if (first_ == 34'100'000'006 && flat_ == 33'000'000'000
            && live_position_size() == 30'000'000
            && a.entry_commission == 1'100'000'006 && b.entry_commission == a.entry_commission
            && a.pnl == -2'200'000'012 && b.pnl == a.pnl
            // expectation corrected: -3300000018 -> -3300000017 and -4400000024 -> -4400000023,
            // because the total behind each trade is the net profit there, and one ticket of
            // 2200000011 is all that was paid at the entry (docs/order-machine.md, Equity).
            && a.cumulative_pnl == -3'300'000'017 && b.cumulative_pnl == -4'400'000'023
            // expectation corrected: -4400000024 -> 7400000023, because a loss is an amount,
            // the account pays one entry ticket and the new order has paid 3000000000.
            && gross_loss() == 7'400'000'023) return true;
        std::cerr << "FAIL: first " << first_ << "/34100000006 flat " << flat_
                  << "/33000000000 sized " << live_position_size() << "/30000000"
                  << " rows " << a.pnl << ',' << b.pnl << " totals " << a.cumulative_pnl
                  << ',' << b.cumulative_pnl << " gross loss " << gross_loss() << '\n';
        return false;
    }
};

// The equity is the capital plus one number: what was won, less what was lost together with what
// the open lots have paid. That is recorded on TradingView, the numbers here are our own. One unit
// loses its two fees, 0.2, and the two units still held have paid 0.2. Together that is 0.4, and
// 1,000,000 - 0.4 is the double nearest to 999,999.6. Taken off one after the other, the two leave
// the next double above it, which is less than 0.4 below the capital.
class SmallFees final : public source::PineStrategyHost {
    const bool limited_;
    double equity_ = none;

    void on_source_bar(const Bar& bar) override {
        const auto i = pine_bar_index();
        if (i == 0) {
            strategy_order("lost", true, 1);
            strategy_order("held", true, 2);
        }
        if (i == 1) strategy_close("lost");
        if (i == 2) equity_ = current_equity() + open_profit(bar.close);
    }

public:
    explicit SmallFees(bool limited) : limited_(limited) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 0.1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        // Derived: the limit looks at the same equity when the close has booked its fee.
        if (limited) set_pine_risk_max_drawdown(0.4, false);
    }

    bool check() {
        Bar bars[4];
        for (int i = 0; i < 4; ++i) bars[i] = {100, 100, 100, 100, 1, (i + 1) * 60000};
        run(bars, 4, "1", "1");
        const std::size_t closed = limited_ ? 2 : 1;
        const double held = limited_ ? 0 : 2;
        if (!last_run_status() && last_error().empty() && script_bars_processed() == 4
            && closed_trade_count() == closed && live_position_size() == held
            && (limited_ || equity_ == 999'999.6)) return true;
        std::cerr << "FAIL small fees" << (limited_ ? " with a drawdown limit" : "") << ": status "
                  << last_run_status() << "/0 error '" << last_error() << "'/'' bars "
                  << script_bars_processed() << "/4 rows " << closed_trade_count() << '/' << closed
                  << " held " << live_position_size() << '/' << held << " equity " << equity_;
        if (!limited_) std::cerr << '/' << 999'999.6;
        std::cerr << '\n';
        return false;
    }
};
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    const bool read = SmallFees(false).check(), limited = SmallFees(true).check();
    if (!read || !limited) return 1;
    if (!cash_orders()) return 1;
    if (!Lot(true, false, false).check()) return 1;
    for (bool any : {false, true})
        for (bool buy : {true, false})
            if (!Lot(buy, any, true).check()) {
                std::cerr << (buy ? "long " : "short ") << (any ? "ANY" : "FIFO") << '\n';
                return 1;
            }
}

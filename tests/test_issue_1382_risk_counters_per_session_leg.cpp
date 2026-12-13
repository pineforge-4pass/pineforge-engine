#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

using namespace pineforge;

namespace {
constexpr std::int64_t kBase = 1'743'379'200'000LL; // Monday, midnight UTC.
constexpr std::int64_t kHour = 3'600'000LL;
constexpr std::int64_t kDay = 24 * kHour;
constexpr std::int64_t kStep = kHour / 4;
constexpr char kSplit[] = "1500-0500,0845-1345";
constexpr char kAllDay[] = "0000-0000";

Bar flat(std::int64_t timestamp, double close) {
    return {close, close, close, close, 1.0, timestamp};
}

class LossScript final : public source::PineStrategyHost {
public:
    LossScript(bool is_long, const char* session, const char* setting, int second_bar = 2)
        : is_long_(is_long), second_bar_(second_bar) {
        source::PineStrategyConfig config{};
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session(session);
        if (setting != nullptr) set_syminfo_string("session_legs", setting);
        set_pine_risk_max_cons_loss_days(2);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("night", is_long_);
        if (i == 1) strategy_close("night");
        if (i == second_bar_) strategy_entry("day", is_long_);
        if (i == second_bar_ + 1) strategy_close("day");
        if (i == second_bar_ + 2) strategy_entry("next", is_long_);
        if (i == second_bar_ + 3) strategy_close("next");
    }

private:
    bool is_long_;
    int second_bar_;
};

std::vector<Bar> night_then_day_legs(bool is_long, int night_day, int day_day) {
    const double adverse = is_long ? 90.0 : 110.0;
    return {flat(kBase + night_day * kDay + 7 * kHour, 100.0),
            flat(kBase + night_day * kDay + 16 * kHour, adverse),
            flat(kBase + day_day * kDay + 3 * kStep, 100.0),
            flat(kBase + day_day * kDay + 7 * kStep, adverse),
            flat(kBase + day_day * kDay + 7 * kHour, 100.0),
            flat(kBase + day_day * kDay + 8 * kHour, adverse)};
}

std::vector<Bar> two_legs_after_weekend(bool is_long) {
    return night_then_day_legs(is_long, 4, 7);
}

std::vector<Bar> two_legs_one_trading_day(bool is_long) {
    return night_then_day_legs(is_long, 0, 1);
}

bool compare_count(const std::string& row, const source::PineStrategyHost& script, int expected) {
    if (!script.last_error().empty() || script.last_run_status() != 0
        || script.trade_count() != expected) {
        std::fprintf(stderr, "FAIL %s: trades NOT COMPARED: expected status 0, no error and %d "
                     "closed trades, got %d, '%s' and %d\n", row.c_str(), expected,
                     script.last_run_status(), script.last_error().c_str(), script.trade_count());
        return false;
    }
    return true;
}

bool compare_booking(const std::string& row, const Trade& trade, const char* id, bool is_long,
                     const Bar& entry, std::int64_t exit_time, const char* comment, double fees) {
    const double net = (is_long ? 1 : -1) * (trade.exit_price - entry.open) - fees;
    if (trade.entry_id == id && trade.is_long == is_long && trade.qty == 1 && !trade.open_at_end
        && trade.entry_time == entry.timestamp && trade.exit_time == exit_time
        && trade.entry_price == entry.open
        && trade.exit_comment == comment && trade.commission == fees && trade.pnl == net)
        return true;
    std::fprintf(stderr, "FAIL %s: expected %s %s 1 at %lld/%lld, entry %g, '%s', fees %g, "
                 "net %g at booked exit %g; "
                 "got %s %s %g at %lld/%lld, %g/%g, '%s', fees %g, net %g, open at end %d\n",
                 row.c_str(), id, is_long ? "long" : "short", static_cast<long long>(entry.timestamp),
                 static_cast<long long>(exit_time), entry.open, comment, fees, net, trade.exit_price,
                 trade.entry_id.c_str(), trade.is_long ? "long" : "short", trade.qty,
                 static_cast<long long>(trade.entry_time), static_cast<long long>(trade.exit_time),
                 trade.entry_price, trade.exit_price, trade.exit_comment.c_str(), trade.commission,
                 trade.pnl, trade.open_at_end);
    return false;
}

bool compare_trade(const std::string& row, const Trade& trade, const char* id, bool is_long,
                   const Bar& entry, const Bar& exit, const char* comment, double fees) {
    if (!compare_booking(row, trade, id, is_long, entry, exit.timestamp, comment, fees)) return false;
    if (trade.exit_price == exit.open) return true;
    std::fprintf(stderr, "FAIL %s: %s exit price expected %g, got %g\n",
                 row.c_str(), id, exit.open, trade.exit_price);
    return false;
}

bool check_loss_counter(bool is_long, const char* setting, bool one_trading_day, int expected,
                        const char* session = kSplit) {
    LossScript script(is_long, session, setting);
    const auto bars = one_trading_day ? two_legs_one_trading_day(is_long)
                                      : two_legs_after_weekend(is_long);
    script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    const std::string row = std::string(is_long ? "long " : "short ") + session
        + (one_trading_day ? " weekday loss " : " weekend loss ") + (setting ? setting : "default");
    if (!compare_count(row, script, expected)) return false;
    const char* ids[] = {"night", "day", "next"};
    for (int i = 0; i < expected; ++i)
        if (!compare_trade(row, script.get_trade(i), ids[i], is_long,
                           bars[2 * i], bars[2 * i + 1], "", 0)) return false;
    return true;
}

bool check_single_leg_guard(bool is_long) {
    LossScript script(is_long, "0900-1700", nullptr);
    const double adverse = is_long ? 90.0 : 110.0;
    const Bar bars[] = {
        flat(kBase + kHour, 100.0), flat(kBase + 2 * kHour, adverse),
        flat(kBase + kDay + kHour, 100.0), flat(kBase + kDay + 2 * kHour, adverse),
        flat(kBase + 2 * kDay + kHour, 100.0), flat(kBase + 2 * kDay + 2 * kHour, adverse),
    };
    script.run(bars, 6, "60", "60");
    const char* row = is_long ? "single leg loss long" : "single leg loss short";
    return compare_count(row, script, 2)
        && compare_trade(row, script.get_trade(0), "night", is_long, bars[0], bars[1], "", 0)
        && compare_trade(row, script.get_trade(1), "day", is_long, bars[2], bars[3], "", 0);
}

bool check_empty_leg(bool is_long) {
    LossScript script(is_long, kSplit, nullptr, 3);
    const double adverse = is_long ? 90.0 : 110.0;
    const Bar bars[] = {
        flat(kBase + 7 * kHour, 100), flat(kBase + 8 * kHour, adverse),
        flat(kBase + kDay + 3 * kStep, 100), // A day leg with a bar and no trade.
        flat(kBase + kDay + 7 * kHour, 100), flat(kBase + kDay + 8 * kHour, adverse),
        flat(kBase + 2 * kDay + 3 * kStep, 100), flat(kBase + 2 * kDay + 4 * kStep, adverse),
    };
    script.run(bars, 7, "15", "15");
    const char* row = is_long ? "empty leg long" : "empty leg short";
    return compare_count(row, script, 3)
        && compare_trade(row, script.get_trade(0), "night", is_long, bars[0], bars[1], "", 0)
        && compare_trade(row, script.get_trade(1), "day", is_long, bars[3], bars[4], "", 0)
        && compare_trade(row, script.get_trade(2), "next", is_long, bars[5], bars[6], "", 0);
}

class FillScript final : public source::PineStrategyHost {
public:
    FillScript(const char* setting, const char* session) {
        source::PineStrategyConfig config{};
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session(session);
        if (setting != nullptr) set_syminfo_string("session_legs", setting);
        set_pine_risk_max_intraday_filled_orders(2);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0 || index == 2 || index == 4)
            strategy_entry(index == 0 ? "first" : index == 2 ? "late" : "next", true);
        if (index == 1 || index == 3 || index == 5)
            strategy_close(index == 1 ? "first" : index == 3 ? "late" : "next");
    }
};

bool check_fill_counter(const char* setting, int expected, const char* session = kSplit) {
    FillScript script(setting, session);
    const auto night = kBase + 7 * kHour;
    const auto day = kBase + kDay + 3 * kStep;
    const Bar bars[] = {flat(night, 100), flat(night + kStep, 100),
                        flat(night + 2 * kStep, 100), flat(night + 3 * kStep, 100),
                        flat(day, 100), flat(day + kStep, 100)};
    script.run(bars, 6, "15", "15");
    const std::string row = std::string(session) + " fills " + (setting ? setting : "default");
    return compare_count(row, script, expected)
        && compare_trade(row, script.get_trade(0), "first", true, bars[0], bars[1], "", 0)
        && compare_trade(row, script.get_trade(1), "next", true, bars[4], bars[5], "", 0);
}

class IntradayLossScript final : public source::PineStrategyHost {
public:
    static constexpr double fee = 4.0;
    IntradayLossScript(bool is_long, const char* session) : is_long_(is_long) {
        source::PineStrategyConfig config{};
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.process_orders_on_close = false;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session(session);
        set_pine_risk_max_intraday_loss(7, false);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("first", is_long_);
        if (i == 1) strategy_close("first");
        if (i == 3) strategy_entry("retry", is_long_);
        if (i == 4) strategy_close("retry");
        if (i == 6) strategy_entry("next", is_long_);
        if (i == 7) strategy_close("next");
    }

private:
    bool is_long_;
};

bool check_intraday_loss(bool is_long, const char* session, bool capped_retry) {
    IntradayLossScript script(is_long, session);
    const auto night = kBase + 7 * kHour;
    const auto after_midnight = kBase + 17 * kHour;
    const auto day = kBase + kDay + 3 * kStep;
    const double win = is_long ? 93 : 67;
    const Bar bars[] = {flat(night, 80), flat(night + kStep, 80), flat(night + 2 * kStep, 80),
                        flat(after_midnight, 80), {80, 82, 79, 80, 1, after_midnight + kStep},
                        flat(after_midnight + 2 * kStep, win),
                        flat(day, 80), flat(day + kStep, 80), flat(day + 2 * kStep, win)};
    script.run(bars, 9, "15", "15");
    const std::string row = std::string(is_long ? "long " : "short ") + session + " intraday loss";
    if (!compare_count(row, script, 3)) return false;
    const double fees = 2 * IntradayLossScript::fee;
    bool ok = compare_trade(row, script.get_trade(0), "first", is_long, bars[1], bars[2], "", fees);
    const Trade retry = script.get_trade(1);
    if (capped_retry) {
        ok = compare_booking(row, retry, "retry", is_long, bars[4], bars[4].timestamp,
                             source::kIntradayLossComment, fees) && ok;
        std::printf("%s: halted exit price NOT COMPARED (#1382): bar open %g, booked exit %g\n",
                    row.c_str(), bars[4].open, retry.exit_price);
    } else {
        ok = compare_trade(row, retry, "retry", is_long, bars[4], bars[5], "", fees) && ok;
    }
    return compare_trade(row, script.get_trade(2), "next", is_long, bars[7], bars[8], "", fees) && ok;
}

class LastBarEntryScript final : public source::PineStrategyHost {
public:
    explicit LastBarEntryScript(const char* session) {
        source::PineStrategyConfig config{};
        config.process_orders_on_close = false;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session(session);
        set_pine_risk_max_intraday_loss(7, false);
    }

    void on_source_bar(const Bar& bar) override {
        switch (pine_bar_index()) {
        case 0: setup_placed = place("setup") == 1; break;
        case 2: strategy_close("setup"); break;
        case 4:
            signal_time = bar.timestamp;
            placements = place("last");
            break;
        case 5: strategy_close_all(); break;
        }
    }

    std::int64_t signal_time = -1;
    bool setup_placed = false;
    int placements = -1;

private:
    // The order is visible at the call. The journal reports the later fill.
    int place(const std::string& id) {
        strategy_entry(id, true);
        const auto& orders = source_pending_view();
        if (orders.empty()) return 0;
        const auto& order = orders.front();
        return orders.size() == 1 && order.id == id && order.is_long
            && order.frozen_market_transaction_units == 1 ? 1 : -1;
    }
};

bool check_last_bar_entry(const char* session, std::int64_t last, std::int64_t next, bool halted) {
    // Only the setup loss changes: the risk rule and all script commands are the same.
    const double mark = halted ? 62 : 74;
    const Bar bars[] = {
        flat(last - 4 * kStep, 75), flat(last - 3 * kStep, 75),
        flat(last - 2 * kStep, mark), flat(last - kStep, mark), flat(last, mark),
        {81, 84, 80, 83, 1, next}, flat(next + kStep, 85), flat(next + 2 * kStep, 86),
        flat(next + kDay, 88), flat(next + kDay + kStep, 89),
    };
    LastBarEntryScript script(session);
    script.fixture_retain_all_events();
    script.run(bars, 10, "15", "15");
    const std::string row = std::string(halted ? "B1 halted " : "C1 not halted ") + session;
    if (!compare_count(row, script, halted ? 1 : 2)) return false;
    if (script.signal_time != last) {
        std::fprintf(stderr, "%s NOT COMPARED: expected last-bar entry call at %lld, got %lld\n",
                     row.c_str(), static_cast<long long>(last), static_cast<long long>(script.signal_time));
        return false;
    }
    // A risk close before the signal establishes the halt; otherwise the script closed the setup.
    if (!compare_trade(row, script.get_trade(0), "setup", true, bars[1], halted ? bars[2] : bars[3],
                       halted ? source::kIntradayLossComment : "", 0)) return false;

    const int placements = script.placements;
    int fills = 0, fills_at_next_open = 0;
    bool saw_setup_fill = false;
    for (const auto& event : script.native_events(0)) {
        if (!event.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (fill && fill->request().label == "setup" && fill->opened_units == 1) saw_setup_fill = true;
        if (!fill || fill->request().label != "last") continue;
        ++fills;
        if (fill->interval_open_ms() == next && fill->cursor.point.path_phase == NativePathPhase::Open
            && fill->opened_units == 1 && fill->resolved_price == bars[5].open) ++fills_at_next_open;
    }
    if (!script.setup_placed || !saw_setup_fill) {
        std::fprintf(stderr, "%s NOT COMPARED: expected setup placement and fill, "
                     "got placement=%d fill=%d\n", row.c_str(), script.setup_placed, saw_setup_fill);
        return false;
    }
    const int expected = halted ? 0 : 1;
    if (placements != expected || fills != expected || fills_at_next_open != expected
        || script.live_position_size() != 0) {
        std::fprintf(stderr, "FAIL %s: expected placements/fills/next-open fills %d/%d/%d and flat; "
                     "got %d/%d/%d and position %g\n", row.c_str(), expected, expected, expected,
                     placements, fills, fills_at_next_open, script.live_position_size());
        return false;
    }
    if (!halted && !compare_trade(row, script.get_trade(1), "last", true, bars[5], bars[6], "", 0))
        return false;
    std::printf("PASS %s: placements %d, fills %d, next-open fills %d\n",
                row.c_str(), placements, fills, fills_at_next_open);
    return true;
}

bool check_last_bar_entries() {
    struct Session { const char* ranges; std::int64_t last, next; };
    // In local time: 16:45 to the next day's 09:00; night leg's 04:45 to the same day's 08:45.
    const Session sessions[] = {
        {"0900-1700", kBase + 9 * kHour - kStep, kBase + kDay + kHour},
        {kSplit, kBase + 21 * kHour - kStep, kBase + kDay + 3 * kStep},
    };
    for (const auto& session : sessions) {
        // B1: measured on TradingView (2026-12-09, 2026-12-11).
        if (!check_last_bar_entry(session.ranges, session.last, session.next, true)) return false;
        // C1: measured on TradingView (2026-12-09, 2026-12-11).
        if (!check_last_bar_entry(session.ranges, session.last, session.next, false)) return false;
    }
    return true;
}
} // namespace

int main() {
    if (!check_last_bar_entries()) return 1;
    bool ok = true;
    for (bool is_long : {true, false}) {
        // TradingView basis for the default and "leg" rows: issue #1382 (a losing Friday night
        // leg and Monday day leg count as two days; it halts).
        ok = check_loss_counter(is_long, nullptr, false, 2) && ok;
        ok = check_loss_counter(is_long, "leg", false, 2) && ok;
        // TradingView basis for the default and "leg" rows: issue #1382 (a losing Monday night leg
        // and Tuesday day leg of one trading day count as two days; it halts).
        ok = check_loss_counter(is_long, nullptr, true, 2) && ok;
        ok = check_loss_counter(is_long, "leg", true, 2) && ok;
        ok = check_single_leg_guard(is_long) && ok;
        // TradingView: a leg with bars but no closed trade breaks a losing streak.
        ok = check_empty_leg(is_long) && ok;
        // TradingView: the capped entry fills and closes on the same bar with both fees.
        // The following leg trades normally. The capped exit price stays open on #1382.
        ok = check_intraday_loss(is_long, kSplit, true) && ok;
        // In the all-day loss-count row both losses are booked on Tuesday. In the
        // intraday-loss row the retry is after midnight, with a fresh loss budget.
        ok = check_loss_counter(is_long, nullptr, true, 3, kAllDay) && ok;
        ok = check_intraday_loss(is_long, kAllDay, false) && ok;
    }
    // TradingView counts filled orders per session leg (issue #1382): the default and "leg" rows.
    ok = check_fill_counter(nullptr, 2) && ok;
    ok = check_fill_counter("leg", 2) && ok;
    ok = check_fill_counter(nullptr, 2, kAllDay) && ok;
    return ok ? 0 : 1;
}

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {
constexpr std::int64_t kBase = 1'743'379'200'000LL;
constexpr std::int64_t kHour = 3'600'000LL;
constexpr std::int64_t kDay = 24 * kHour;

Bar flat(std::int64_t timestamp, double close) {
    return {close, close, close, close, 1.0, timestamp};
}

class LossScript final : public source::PineStrategyHost {
public:
    LossScript(bool is_long, const char* session, const char* setting) : is_long_(is_long) {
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
        const int index = pine_bar_index();
        if (index == 0 || index == 2 || index == 4)
            strategy_entry(index == 0 ? "night" : index == 2 ? "day" : "next",
                           is_long_);
        if (index == 1 || index == 3 || index == 5)
            strategy_close(index == 1 ? "night" : index == 3 ? "day" : "next");
    }

private:
    bool is_long_;
};

// A losing trade in the night leg opened on night_day, a losing trade in the day leg of
// day_day, then a third entry at day_day's 15:00 night-leg open (local times, UTC+8; kBase is
// a Monday).
std::vector<Bar> night_then_day_legs(bool is_long, int night_day, int day_day) {
    const double adverse = is_long ? 90.0 : 110.0;
    return {flat(kBase + night_day * kDay + 7 * kHour, 100.0),
            flat(kBase + night_day * kDay + 16 * kHour, adverse),
            flat(kBase + day_day * kDay + 45 * 60'000, 100.0),
            flat(kBase + day_day * kDay + 105 * 60'000, adverse),
            flat(kBase + day_day * kDay + 7 * kHour, 100.0),
            flat(kBase + day_day * kDay + 8 * kHour, adverse)};
}

// Friday's night leg, then Monday's day leg.
std::vector<Bar> two_legs_after_weekend(bool is_long) {
    return night_then_day_legs(is_long, 4, 7);
}

// Monday's night leg, then Tuesday's day leg: two session legs of one trading day.
std::vector<Bar> two_legs_one_trading_day(bool is_long) {
    return night_then_day_legs(is_long, 0, 1);
}

bool compare_count(const char* row, int actual, int expected) {
    std::printf("%s: closed trades actual=%d expected=%d\n", row, actual, expected);
    return actual == expected;
}

bool check_loss_counter(bool is_long, const char* setting, bool one_trading_day, int expected) {
    LossScript script(is_long, "1500-0500,0845-1345", setting);
    const auto bars = one_trading_day ? two_legs_one_trading_day(is_long)
                                      : two_legs_after_weekend(is_long);
    script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!script.last_error().empty()) {
        std::printf("loss counter: run error actual=%s expected=empty\n",
                    script.last_error().c_str());
        return false;
    }
    std::string row = setting == nullptr ? "loss default" : setting;
    if (one_trading_day) row = "one trading day, " + row;
    return compare_count(row.c_str(), script.trade_count(), expected);
}

bool check_single_leg_guard(bool is_long) {
    LossScript script(is_long, "0900-1700", nullptr);
    const double adverse = is_long ? 90.0 : 110.0;
    const Bar bars[] = {
        flat(kBase + kHour, 100.0), flat(kBase + 2 * kHour, adverse),
        flat(kBase + kDay + kHour, 100.0), flat(kBase + kDay + 2 * kHour, adverse),
        flat(kBase + 2 * kDay + kHour, 100.0),
        flat(kBase + 2 * kDay + 2 * kHour, adverse),
    };
    script.run(bars, 6, "60", "60");
    if (!script.last_error().empty()) return false;
    return compare_count("loss single leg", script.trade_count(), 2);
}

class FillScript final : public source::PineStrategyHost {
public:
    explicit FillScript(const char* setting) {
        source::PineStrategyConfig config{};
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345");
        if (setting != nullptr) set_syminfo_string("session_legs", setting);
        set_pine_risk_max_intraday_filled_orders(2);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0 || index == 2 || index == 4)
            strategy_entry(index == 0 ? "night1" : index == 2 ? "day1" : "night2",
                           true);
        if (index == 1 || index == 3 || index == 5)
            strategy_close(index == 1 ? "night1" : index == 3 ? "day1" : "night2");
    }
};

bool check_fill_counter(const char* setting, int expected) {
    FillScript script(setting);
    const Bar bars[] = {
        flat(kBase + 7 * kHour, 100.0), flat(kBase + 7 * kHour + 15 * 60'000, 100.0),
        flat(kBase + 7 * kHour + 30 * 60'000, 100.0),
        flat(kBase + 7 * kHour + 45 * 60'000, 100.0),
        flat(kBase + kDay + 45 * 60'000, 100.0),
        flat(kBase + kDay + 60 * 60'000, 100.0),
    };
    script.run(bars, 6, "15", "15");
    if (!script.last_error().empty()) return false;
    return compare_count(setting == nullptr ? "fills default" : setting,
                         script.trade_count(), expected);
}
} // namespace

int main() {
    bool ok = true;
    for (bool is_long : {true, false}) {
        // TradingView basis for the default and "leg" rows: issue #1382 (a losing Friday night
        // leg and Monday day leg count as two days; it halts).
        ok = check_loss_counter(is_long, nullptr, false, 2) && ok;
        ok = check_loss_counter(is_long, "leg", false, 2) && ok;
        // expectation corrected: 3 -> 2. No TradingView basis: TradingView has no setting that
        // counts two legs as one day. Engine-only: the session declares no trading days, so all
        // seven trade, and Friday's night leg and Monday's day leg are two trading days.
        ok = check_loss_counter(is_long, "day", false, 2) && ok;
        // Two losing session legs of one trading day: each leg is its own day by default and
        // under "leg" (the limit of 2 halts the third entry); under the declared "day" setting
        // they are one day, and the third entry trades.
        // The default and "leg" rows follow TradingView's measured per-leg count (issue #1382:
        // it halts at 2 on a day leg then its night leg); this order, a night leg into the next
        // day leg, is not captured yet.
        ok = check_loss_counter(is_long, nullptr, true, 2) && ok;
        ok = check_loss_counter(is_long, "leg", true, 2) && ok;
        // No TradingView basis: TradingView has no setting that counts two legs as one day.
        ok = check_loss_counter(is_long, "day", true, 3) && ok;
        ok = check_single_leg_guard(is_long) && ok;
    }
    // TradingView counts filled orders per session leg (issue #1382): the default and "leg"
    // rows. No TradingView basis for "day": TradingView has no setting that counts two legs as
    // one day.
    ok = check_fill_counter(nullptr, 2) && ok;
    ok = check_fill_counter("leg", 2) && ok;
    ok = check_fill_counter("day", 1) && ok;
    return ok ? 0 : 1;
}

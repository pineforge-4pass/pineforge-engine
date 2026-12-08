#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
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

std::vector<Bar> two_legs_after_weekend(bool is_long) {
    const double adverse = is_long ? 90.0 : 110.0;
    return {flat(kBase + 4 * kDay + 7 * kHour, 100.0),
            flat(kBase + 4 * kDay + 16 * kHour, adverse),
            flat(kBase + 7 * kDay + 45 * 60'000, 100.0),
            flat(kBase + 7 * kDay + 105 * 60'000, adverse),
            flat(kBase + 7 * kDay + 7 * kHour, 100.0),
            flat(kBase + 7 * kDay + 8 * kHour, adverse)};
}

bool compare_count(const char* row, int actual, int expected) {
    std::printf("%s: closed trades actual=%d expected=%d\n", row, actual, expected);
    return actual == expected;
}

bool check_loss_counter(bool is_long, const char* setting, int expected) {
    LossScript script(is_long, "1500-0500,0845-1345", setting);
    const auto bars = two_legs_after_weekend(is_long);
    script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!script.last_error().empty()) {
        std::printf("loss counter: run error actual=%s expected=empty\n",
                    script.last_error().c_str());
        return false;
    }
    return compare_count(setting == nullptr ? "loss default" : setting,
                         script.trade_count(), expected);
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
        ok = check_loss_counter(is_long, nullptr, 2) && ok;
        ok = check_loss_counter(is_long, "leg", 2) && ok;
        ok = check_loss_counter(is_long, "day", 3) && ok;
        ok = check_single_leg_guard(is_long) && ok;
    }
    ok = check_fill_counter(nullptr, 2) && ok;
    ok = check_fill_counter("leg", 2) && ok;
    ok = check_fill_counter("day", 1) && ok;
    return ok ? 0 : 1;
}

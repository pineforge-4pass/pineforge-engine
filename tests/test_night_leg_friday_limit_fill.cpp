#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 24 * 60 * minute;
constexpr std::int64_t wednesday = 1'735'660'800'000LL;  // 2025-01-01 00:00 UTC+8

class Host final : public source::PineStrategyHost {
public:
    explicit Host(bool buy) : buy_(buy) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345:23456");
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar& bar) override {
        if (!placed && pine_bar_index() == 0) {
            placed = true;
            strategy_entry("entry", buy_, (bar.open + bar.close) / 2);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext& context) override {
        ++fills;
        fill_bar = context.script_bar_open_ms;
        fill_price = fill.resolved_price;
    }

    bool placed = false;
    int fills = 0;
    std::int64_t fill_bar = 0;
    double fill_price = 0;

private:
    bool buy_;
};

int check(const char* row, std::int64_t start, bool buy) {
    std::array<Bar, 45> bars{};
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        const double p = i < 15 ? 100 : (buy ? 96 : 97);
        bars[i] = {p, p, p, p, 10, start + i * minute};
    }
    if (buy) bars[14].high = bars[14].close = 104;
    else bars[14].low = bars[14].close = 96;
    bars[21].high = buy ? 104 : 102;
    // Only the buy can fill on the last minute of an overlong path, at its limit of 102.
    if (buy) bars.back() = {105, 106, 101, 105, 10, start + 44 * minute};

    Host host(buy);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
    if (host.last_run_status() != 0 || !host.last_error().empty() || !host.placed) {
        std::cerr << "NOT COMPARED " << row << ": expected status=0 error='' placed=1; actual status="
                  << host.last_run_status() << " error='" << host.last_error()
                  << "' placed=" << host.placed << '\n';
        return 2;
    }
    const auto expected_bar = start + 15 * minute;
    const double expected_price = buy ? 96 : 98;
    const bool ok = host.fills == 1 && host.fill_bar == expected_bar && host.fill_price == expected_price;
    std::cout << (ok ? "PASS " : "FAIL ") << row << ": expected fills=1 bar=" << expected_bar
              << " price=" << expected_price << "; actual fills=" << host.fills
              << " bar=" << host.fill_bar << " price=" << host.fill_price << '\n';
    return ok ? 0 : 1;
}
}  // namespace

int main() {
    const auto night = wednesday + (19 * 60 + 45) * minute;
    const auto morning = wednesday + (9 * 60 + 30) * minute;
    struct Row { const char* name; std::int64_t start; bool buy; };
    // Not measured on TradingView: each invented minute path ends with its chart bar;
    // a limit fills at the better opening quote or when that path first crosses its level.
    const Row rows[] = {
        // Friday 20:00 opens at 97; the minute high of 102 crosses the sell (100 + 96)/2 = 98.
        {"Friday night sell", night + 2 * day, false},
        // Friday 20:00 opens at 96, already below the buy (100 + 104)/2 = 102: pay 96.
        {"Friday night buy", night + 2 * day, true},
        // Wednesday 20:00: the move from 97 to 102 crosses the same sell limit at 98.
        {"Wednesday night sell", night, false},
        // Wednesday 20:00: the first quote is 96 < 102, before the later crossing.
        {"Wednesday night buy", night, true},
        // Thursday 20:00: the first move through 98 from 97 fills the sell at 98.
        {"Thursday night sell", night + day, false},
        // Thursday 20:00: the buy at 102 gets the better first quote of 96.
        {"Thursday night buy", night + day, true},
        // Friday 09:45: the day-leg high of 102 crosses 98 from below, so receive 98.
        {"Friday day sell", morning + 2 * day, false},
        // Friday 09:45: the day-leg open of 96 is below 102, so pay 96.
        {"Friday day buy", morning + 2 * day, true},
    };
    int result = 0;
    for (const auto& row : rows) {
        const int rc = check(row.name, row.start, row.buy);
        if (rc == 2) return rc;
        result |= rc;
    }
    return result;
}

#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t day = 86'400'000;
constexpr std::int64_t sep7 = 1788739200000LL;
constexpr std::int64_t nov23 = 1795392000000LL;
constexpr double step = 0.0001;
constexpr double tick = 0.01;
constexpr double capital = 100'000'000.0;

// August 31 opens the period containing the Wednesday start. The first
// entry comment starts "L b=0 t=1788739200000". The last close marks the long.
const std::vector<Bar> weeks = {
    {2500.00, 2500.00, 2500.00, 2500.00, 1, sep7 - 7 * day},
    {2513.47, 2666.00, 2403.33, 2513.47, 1, sep7},
    {2475.49, 2669.00, 2357.00, 2475.49, 1, 1789344000000LL},
    {2643.71, 2806.76, 2626.01, 2643.71, 1, 1789948800000LL},
    {2687.36, 2779.00, 2634.00, 2687.36, 1, 1790553600000LL},
    {2725.71, 2737.61, 2405.07, 2725.71, 1, 1791158400000LL},
    {2535.66, 2578.97, 2313.39, 2535.66, 1, 1791763200000LL},
    {2409.12, 2526.99, 2281.22, 2409.12, 1, 1792368000000LL},
    {2328.58, 2391.49, 2172.85, 2328.58, 1, 1792972800000LL},
    {2274.27, 2449.95, 2050.32, 2274.27, 1, 1793577600000LL},
    {2126.26, 2159.25, 1710.01, 2126.26, 1, 1794182400000LL},
    {1834.28, 1866.21, 1536.10, 1834.28, 1, 1794787200000LL},
    {1723.34, 1723.34, 1655.54, 1655.54, 1, nov23},
};

int failures = 0;

#define CHECK(expr) do { if (!(expr)) {                                        \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);             \
    ++failures;                                                                 \
} } while (false)

std::string comment(int index, std::int64_t time) {
    return std::string(index % 2 == 0 ? "L b=" : "S b=") + std::to_string(index)
        + " t=" + std::to_string(time);
}

struct Native final : NativeStrategyHost {
    std::vector<std::string> orders;

    explicit Native(const char* tf) {
        NativeRunSpec spec;
        spec.identity = {"bar-opens", 1};
        spec.input_tf = spec.script_tf = tf;
        spec.ticker = "MOCK";
        spec.tickerid = "TEST:MOCK";
        spec.type = "crypto";
        spec.currency = "USD";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = capital;
        spec.account_fx = spec.point_value = 1.0;
        spec.price_tick = tick;
        spec.quantity_grid = step;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        spec.report_open_position_at_end = true;
        CHECK(configure_native(spec).status == NativeSetupStatus::Applied);
    }

    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        const int index = ctx.coordinate.interval_index;
        const bool buy = index % 2 == 0;
        orders.push_back(comment(index, ctx.script_bar_open_ms));
        if (index == 0)
            (void)submit({native_order::Transact{step}, "L", orders.back()});
        else
            (void)submit({native_order::ReverseTo{buy ? step : -step},
                          buy ? "L" : "S", orders.back()});
    }
};

struct Pine final : source::PineStrategyHost {
    std::vector<std::string> orders;

    Pine() {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        strategy_set_syminfo_timezone(this, "UTC");
        strategy_set_syminfo_session(this, "24x7");
        strategy_set_syminfo_mintick(this, tick);
        strategy_set_syminfo_metadata(this, "mincontract", step);
    }

    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        const bool buy = index % 2 == 0;
        orders.push_back(comment(index, bar.timestamp));
        constexpr double market = std::numeric_limits<double>::quiet_NaN();
        strategy_entry(buy ? "L" : "S", buy, market, market, step, orders.back());
    }
};

void run_window(BacktestEngine& host, const std::vector<Bar>& bars, const char* tf,
                std::int64_t start, std::int64_t end) {
    const pf_selected_window_config_v1 window{sizeof(pf_selected_window_config_v1), 1, start, end};
    CHECK(strategy_set_selected_window_v1(&host, &window) == 0);
    host.run(bars.data(), static_cast<int>(bars.size()), tf, tf, false);
}

struct Report {
    ReportC data{};
    explicit Report(const BacktestEngine& host) { host.fill_report(&data); }
    ~Report() { BacktestEngine::free_report(&data); }
};

template<class Host>
void midweek(Host& host) {
    run_window(host, weeks, "1W", sep7 - 5 * day, nov23 + 2 * day);
    CHECK(!host.orders.empty() && host.orders.front() == "L b=0 t=1788739200000");
    CHECK(host.last_run_status() == 0);
    CHECK(host.orders.size() == 12);
    if (host.last_run_status() == 0) {
        pf_selected_window_counts_v1 counts{};
        counts.struct_size = sizeof counts;
        counts.version = 1;
        CHECK(strategy_selected_window_counts_v1(&host, &counts) == 0);
        CHECK(counts.fed_input_bars == 12);
        CHECK(counts.fed_script_bars == 12);
        CHECK(counts.preroll_input_bars == 0);
        CHECK(counts.preroll_script_bars == 0);
        CHECK(counts.window_script_bars == 12);
        CHECK(host.closed_trade_count() == 10);
        const Report result(host);
        const auto& report = result.data;
        CHECK(report.equity_curve_len == 13);
        if (report.equity_curve_len == 13) {
            CHECK(report.equity_curve[0].time_ms == sep7 - 5 * day);
            for (int i = 1; i <= 12; ++i)
                CHECK(report.equity_curve[i].time_ms == weeks[i].timestamp);
        }
        CHECK(report.trades_len == 11);
        for (int i = 0; i < report.trades_len && i < 11; ++i) {
            const auto& trade = report.trades[i];
            const auto& entry = weeks[i + 2];
            const auto& exit = i == 10 ? weeks.back() : weeks[i + 3];
            CHECK(trade.entry_time == entry.timestamp);
            // Compare the printed prices in ticks: a decimal literal and a
            // tick multiple can have different last bits.
            CHECK(std::llround(trade.entry_price / tick) == std::llround(entry.open / tick));
            CHECK(trade.entry_bar_index == i + 1);
            CHECK(trade.is_long == (i % 2 == 0));
            CHECK(trade.qty == step);
            CHECK(trade.exit_time == exit.timestamp);
            CHECK(std::llround(trade.exit_price / tick)
                  == std::llround((i == 10 ? 1655.54 : exit.open) / tick));
            CHECK(trade.open_at_end == (i == 10));
        }
    }
}

// Compare the bytes of the reported values, excluding pointers and padding.
template<class Host>
void aligned(Host& host, const char* tf, std::int64_t first, std::int64_t second,
             std::int64_t third, std::int64_t end) {
    const std::vector<Bar> bars = {
        {100, 100, 100, 100, 1, first},
        {100, 100, 100, 100, 1, second},
        {100, 100, 100, 100, 1, third},
    };
    run_window(host, bars, tf, first, end);
    CHECK(host.last_run_status() == 0);
    CHECK(host.orders.size() == 3);
    CHECK(std::string(strategy_get_last_error_code(&host)).empty());
    CHECK(std::string(strategy_get_last_error_args(&host)).empty());
    const Report result(host);
    const auto& report = result.data;
    const pf_equity_point_t curve[] = {
        {first, capital, 0}, {first, capital, 0}, {second, capital, 0}, {third, capital, 0},
    };
    CHECK(report.equity_curve_len == 4);
    if (report.equity_curve_len == 4)
        CHECK(std::memcmp(report.equity_curve, curve, sizeof curve) == 0);
    CHECK(report.trades_len == 2);
    for (int i = 0; i < report.trades_len && i < 2; ++i) {
        const auto& trade = report.trades[i];
        const std::int64_t actual[] = {trade.entry_time, trade.exit_time, trade.entry_bar_index,
                                       trade.exit_bar_index, trade.is_long, trade.open_at_end};
        const std::int64_t expected[] = {i == 0 ? second : third, third, i + 1, 2, 1 - i, i};
        CHECK(std::memcmp(actual, expected, sizeof expected) == 0);
        const double fills[] = {trade.entry_price, trade.exit_price, trade.qty, trade.commission};
        const double prices[] = {100, 100, step, 0};
        CHECK(std::memcmp(fills, prices, sizeof prices) == 0);
    }
}

void aligned_both(const char* tf, std::int64_t first, std::int64_t second,
                  std::int64_t third, std::int64_t end) {
    Native native(tf);
    aligned(native, tf, first, second, third, end);
    Pine pine;
    aligned(pine, tf, first, second, third, end);
}

// derived: one start rule for every path (a start off the period grid runs from the first whole period after it)
void plan_and_run_share_start() {
    constexpr auto hour = day / 24;
    const std::vector<Bar> bars = {
        {100, 100, 100, 100, 1, hour},
        {101, 101, 101, 101, 1, 2 * hour},
        {102, 102, 102, 102, 1, 3 * hour},
    };
    const SelectedPlanRequest request{hour + 60000, 4 * hour, hour, 0,
                                      "60", "60", "UTC", "UTC", "24x7"};
    const auto plan = plan_selected_primary(bars.data(), bars.size(), request);
    Pine host;
    run_window(host, bars, "60", request.start_ms, request.end_ms);
    CHECK(host.last_run_status() == 0);
    CHECK(plan.status == SelectedPlanStatus::Ok);
    CHECK(plan.trim_index == 1);
    CHECK(plan.window_first_data_ms == 2 * hour);
    CHECK(host.orders.size() == 2);
    CHECK(!host.orders.empty() && host.orders.front() == "L b=0 t=7200000");
    const Report result(host);
    CHECK(result.data.equity_curve_len == 3);
    if (result.data.equity_curve_len == 3)
        CHECK(plan.window_first_data_ms == result.data.equity_curve[1].time_ms);
    CHECK(plan.fed_input_bars == 2 && plan.fed_script_bars == host.orders.size());
}

}  // namespace

int main() {
    plan_and_run_share_start();
    Native native("1W");
    midweek(native);
    Pine pine;
    midweek(pine);
    // Source: cap-hcw1, case A (tv_trades.csv 72b6ff44, metrics.json 397b380f)
    aligned_both("1W", sep7, sep7 + 7 * day, sep7 + 14 * day, sep7 + 21 * day);
    const auto sep1 = sep7 - 6 * day;
    // Source: cap-hcm1, case A (tv_trades.csv 8f5d42f7, metrics.json 72a88bb3)
    aligned_both("1M", sep1, sep1 + 30 * day, sep1 + 61 * day, sep1 + 91 * day);
    return failures == 0 ? 0 : 1;
}

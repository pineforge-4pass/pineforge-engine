#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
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
constexpr double step = 0.0001;
constexpr double tick = 0.01;
constexpr double capital = 100'000'000.0;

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

    explicit Native(const char* tf, const char* zone = "UTC", const char* session = "24x7") {
        NativeRunSpec spec;
        spec.identity = {"bar-opens", 1};
        spec.input_tf = spec.script_tf = tf;
        spec.ticker = "MOCK";
        spec.tickerid = "TEST:MOCK";
        spec.type = "crypto";
        spec.currency = "USD";
        spec.timezone = zone;
        spec.session = session;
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

    explicit Pine(const char* zone = "UTC", const char* session = "24x7") {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        strategy_set_syminfo_timezone(this, zone);
        strategy_set_syminfo_session(this, session);
        // A chart is read on its market's clock; the default chart clock is UTC.
        if (std::string_view(zone) != "UTC") strategy_set_chart_timezone(this, zone);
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

// A start inside the first of three bars. The range begins with the second one, the next
// whole bar. One bar of warm-up is the bar right before it, which the start cuts; without
// a warm-up that bar isn't run.
// Source: docs/pages/public-contract.md, "Public request and capability surface".
struct Cut {
    const char* tf;
    std::int64_t first, start, second, third, end;
    const char* zone = "UTC";
    const char* session = "24x7";
};

void plan_and_run_share_start(NativeStrategyHost& host, const std::vector<std::string>& bars_run,
                              const Cut& cut, std::uint32_t warmup) {
    const std::vector<Bar> bars = {
        {100, 100, 100, 100, 1, cut.first},
        {101, 101, 101, 101, 1, cut.second},
        {102, 102, 102, 102, 1, cut.third},
    };
    const SelectedPlanRequest request{cut.start, cut.end, cut.first, warmup,
                                      cut.tf, cut.tf, cut.zone, cut.zone, cut.session};
    const auto plan = plan_selected_primary(bars.data(), bars.size(), request);
    CHECK(plan.status == SelectedPlanStatus::Ok);
    CHECK(plan.trim_index == 1 - warmup);
    CHECK(plan.used_script_bars == warmup);
    CHECK(plan.window_first_data_ms == cut.second);

    const std::vector<Bar> kept(bars.begin() + static_cast<std::ptrdiff_t>(plan.trim_index),
                                bars.end());
    run_window(host, kept, cut.tf, request.start_ms, request.end_ms);
    CHECK(host.last_run_status() == 0);
    std::vector<std::string> expected;
    for (const Bar& bar : kept)
        expected.push_back(comment(static_cast<int>(expected.size()), bar.timestamp));
    CHECK(bars_run == expected);

    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    CHECK(strategy_selected_window_counts_v1(&host, &counts) == 0);
    CHECK(counts.preroll_script_bars == warmup);
    CHECK(counts.window_script_bars == 2);
    CHECK(counts.fed_input_bars == plan.fed_input_bars);
    CHECK(counts.fed_script_bars == plan.fed_script_bars);

    // One point at the start itself, then one for each bar of the range.
    const Report result(host);
    const std::int64_t points[] = {cut.start, cut.second, cut.third};
    CHECK(result.data.equity_curve_len == 3);
    for (int i = 0; i < 3 && i < result.data.equity_curve_len; ++i)
        CHECK(result.data.equity_curve[i].time_ms == points[i]);
}

// The data begin with a Monday whose night has no row, and the range begins on the Sunday before it. A bar of
// that day "goes by the other weekends of the run, if the hours name no days"
// (docs/pages/native-engine.md). The next Monday's night lies on Sunday's evening. So the first bar opens on
// Sunday's evening, too, and belongs to the range, for the plan as for the run.
void plan_and_run_share_a_monday() {
    constexpr std::int64_t minute = 60'000, start = sep7 - day, end = sep7 + 9 * day;
    const char* const hours = "1900-0745,0830-1320";
    std::vector<Bar> rows;
    const auto trade = [&](std::int64_t from, std::int64_t until) {
        for (auto at = from; at < until; at += 30 * minute) rows.push_back({100, 100, 100, 100, 1, at});
    };
    for (const int date : {0, 1, 2, 3, 4, 7, 8}) {
        const auto midnight = sep7 + date * day;
        if (date) trade(midnight - 300 * minute, midnight + 465 * minute);
        trade(midnight + 510 * minute, midnight + 800 * minute);
    }
    const auto plan = plan_selected_primary(rows.data(), rows.size(),
                                            {start, end, start, 5, "30", "1D", "UTC", "UTC", hours});
    CHECK(plan.status == SelectedPlanStatus::Ok);
    CHECK(plan.available_script_bars == 0);
    CHECK(plan.window_script_bars == 7);

    Pine pine("UTC", hours);
    const pf_selected_window_config_v1 window{sizeof(pf_selected_window_config_v1), 1, start, end};
    CHECK(strategy_set_selected_window_v1(&pine, &window) == 0);
    pine.run(rows.data(), static_cast<int>(rows.size()), "30", "1D", false);
    CHECK(pine.last_run_status() == 0);
    CHECK(pine.orders.size() == 7);
    CHECK(!pine.orders.empty() && pine.orders.front() == comment(0, sep7 - 300 * minute));
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    CHECK(strategy_selected_window_counts_v1(&pine, &counts) == 0);
    CHECK(counts.preroll_script_bars == 0);
    CHECK(counts.window_script_bars == 7);
}

}  // namespace

int main() {
    constexpr std::int64_t second = 1000;
    constexpr std::int64_t minute = 60 * second;
    constexpr std::int64_t hour = 60 * minute;
    const auto evening = sep7 + 22 * hour;  // 17:00 in Chicago, 7 September 2026
    const Cut cuts[] = {
        {"60", hour, hour + minute, 2 * hour, 3 * hour, 4 * hour},
        {"45", sep7, sep7 + minute, sep7 + 45 * minute, sep7 + 90 * minute, sep7 + 135 * minute},
        {"2", sep7, sep7 + minute, sep7 + 2 * minute, sep7 + 4 * minute, sep7 + 6 * minute},
        {"15S", sep7, sep7 + second, sep7 + 15 * second, sep7 + 30 * second, sep7 + 45 * second},
        // A day's last bar of seven minutes has five, from 23:55. Midnight opens a whole bar.
        {"7", sep7 - 5 * minute, sep7 - 3 * minute, sep7, sep7 + 7 * minute, sep7 + 14 * minute},
        // A daily chart, and a night market's: its day opens the evening before.
        {"1D", sep7, sep7 + minute, sep7 + day, sep7 + 2 * day, sep7 + 3 * day},
        {"1D", evening, evening + minute, evening + day, evening + 2 * day, evening + 3 * day,
         "America/Chicago", "1700-1600"},
    };
    for (const Cut& cut : cuts)
        for (const std::uint32_t warmup : {1u, 0u}) {
            Native native(cut.tf, cut.zone, cut.session);
            plan_and_run_share_start(native, native.orders, cut, warmup);
            Pine pine(cut.zone, cut.session);
            plan_and_run_share_start(pine, pine.orders, cut, warmup);
        }
    plan_and_run_share_a_monday();
    aligned_both("7", sep7 - 12 * minute, sep7 - 5 * minute, sep7, sep7 + 7 * minute);
    aligned_both("2", sep7, sep7 + 2 * minute, sep7 + 4 * minute, sep7 + 6 * minute);
    aligned_both("45", sep7, sep7 + 45 * minute, sep7 + 90 * minute, sep7 + 135 * minute);
    aligned_both("360", sep7, sep7 + 6 * hour, sep7 + 12 * hour, sep7 + 18 * hour);
    aligned_both("1S", sep7, sep7 + second, sep7 + 2 * second, sep7 + 3 * second);
    aligned_both("90S", sep7, sep7 + 90 * second, sep7 + 180 * second, sep7 + 270 * second);
    aligned_both("1D", sep7, sep7 + day, sep7 + 2 * day, sep7 + 3 * day);
    // Source: cap-hcw1, case A (tv_trades.csv 72b6ff44, metrics.json 397b380f)
    aligned_both("1W", sep7, sep7 + 7 * day, sep7 + 14 * day, sep7 + 21 * day);
    const auto sep1 = sep7 - 6 * day;
    // Source: cap-hcm1, case A (tv_trades.csv 8f5d42f7, metrics.json 72a88bb3)
    aligned_both("1M", sep1, sep1 + 30 * day, sep1 + 61 * day, sep1 + 91 * day);
    return failures == 0 ? 0 : 1;
}

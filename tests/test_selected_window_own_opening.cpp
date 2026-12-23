// A date with hours of its own opens at its own time, and the run counts its chart bars from
// that opening. The plan of a range, told the same hours, has to count the same bars.
#include <pineforge/native_host.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;
constexpr Stamp hour = 60 * minute;
constexpr Stamp day = 24 * hour;
constexpr Stamp start = 1'612'137'600'000 + 9 * hour;  // Monday 2021-02-01 09:00 UTC
constexpr Stamp thursday = start + 3 * day;
constexpr Stamp end = start + 28 * day;
constexpr char regular[] = "0900-1700:23456";
constexpr int date = 20210204;  // that Thursday
constexpr char own_hours[] = "1100-1600";

struct Native final : NativeStrategyHost {
    std::uint64_t callbacks = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++callbacks; }
};

struct Pine final : source::PineStrategyHost {
    std::uint64_t callbacks = 0;
    void on_source_bar(const Bar&) override { ++callbacks; }
};

template<class Host>
bool compare(Host& host, const std::string& name, const std::vector<Bar>& bars,
             const pf_selected_plan_request_v1& request, const pf_selected_plan_result_v1& plan,
             std::uint64_t window_bars) {
    const pf_selected_window_config_v1 window{sizeof window, 1, start, end};
    auto* handle = static_cast<BacktestEngine*>(&host);
    const int set = strategy_set_selected_window_v1(handle, &window);
    if (set != 0) {
        std::cerr << name << " NOT COMPARED: expected window status 0, got " << set << '\n';
        return false;
    }
    handle->run(bars.data() + plan.trim_index, static_cast<int>(bars.size() - plan.trim_index),
                request.input_tf, request.script_tf, false);
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    const int get = strategy_selected_window_counts_v1(handle, &counts);
    if (host.last_run_status() || get || !host.last_error().empty()) {
        std::cerr << name << " NOT COMPARED: expected run/counts 0/0 and no error, got "
                  << host.last_run_status() << '/' << get << " '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto check = [&](const char* field, std::uint64_t planned, std::uint64_t observed,
                           std::uint64_t expected) {
        if (planned == observed && observed == expected) return;
        std::cerr << name << " FAIL " << field << ": plan " << planned << ", run " << observed
                  << ", expected " << expected << '\n';
        ok = false;
    };
    check("window bars", plan.window_script_bars, counts.window_script_bars, window_bars);
    check("fed bars", plan.fed_script_bars, counts.fed_script_bars, window_bars + 1);
    check("warm-up bars", plan.used_script_bars, counts.preroll_script_bars, 1);
    check("callbacks", plan.fed_script_bars, host.callbacks, window_bars + 1);
    return ok;
}

bool both(const char* tf, std::uint64_t window_bars) {
    const std::string name = std::string("own opening ") + tf;
    // A warm-up row, Thursday 12:30 and 13:30, and Friday's first row.
    std::vector<Bar> bars;
    std::vector<pf_bar_t> wire;
    for (Stamp at : {start - 7 * day, thursday + 3 * hour + 30 * minute,
                     thursday + 4 * hour + 30 * minute, thursday + day}) {
        bars.push_back({10, 10, 10, 10, 1, at});
        wire.push_back({10, 10, 10, 10, 1, at});
    }
    const pf_selected_plan_request_v1 request{
        sizeof request, 1, start, end, start - 7 * day, 1, 1, "1", tf, "UTC", "UTC", regular};
    const pf_session_correction_v1 correction{date, own_hours};
    pf_selected_plan_days_v1 days{};
    days.struct_size = sizeof days;
    days.version = 1;
    days.symbol_type = "";
    days.corrections = &correction;
    days.correction_count = 1;
    pf_selected_plan_result_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    const int rc = pf_plan_selected_primary_with_days_v1(&request, &days, wire.data(),
                                                         wire.size(), &plan);
    if (rc || plan.status || plan.trim_index != 0) {
        std::cerr << name << " NOT COMPARED: expected bridge/status/trim 0/0/0, got " << rc
                  << '/' << plan.status << '/' << plan.trim_index << ' ' << plan.option << '\n';
        return false;
    }

    NativeRunSpec spec;
    spec.identity = {"own-opening", 1};
    spec.input_tf = request.input_tf;
    spec.script_tf = tf;
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.tickerid = "TEST:MOCK";
    spec.initial_capital = 10'000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.timezone = spec.chart_timezone = "UTC";
    spec.session = regular;
    spec.session_corrections = {{date, own_hours}};
    Native native;
    const auto setup = native.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << name << " NOT COMPARED: expected native setup applied, got "
                  << static_cast<int>(setup.status) << ' ' << native.last_error() << '\n';
        return false;
    }
    const bool ok = compare(native, name + " native", bars, request, plan, window_bars);

    // What a converted script's run is given.
    Pine pine;
    pine.set_syminfo_timezone("UTC");
    pine.set_syminfo_session(regular);
    const int set = strategy_add_syminfo_session_correction(
        static_cast<BacktestEngine*>(&pine), date, own_hours);
    if (set) {
        std::cerr << name << " NOT COMPARED: expected correction status 0, got " << set << '\n';
        return false;
    }
    return compare(pine, name + " Pine", bars, request, plan, window_bars) && ok;
}
}  // namespace

int main() {
    // Counted from 11:00, one bar of 240 minutes holds 12:30 and 13:30; counted from the usual
    // 09:00 they fall in two. A bar of 60 minutes holds one of them either way.
    bool ok = both("240", 1);
    ok &= both("60", 2);
    return ok ? 0 : 1;
}

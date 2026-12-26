#include <pineforge/native_host.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;
constexpr Stamp hour = 60 * minute;
constexpr Stamp day = 24 * hour;

// June 1, February 1 and March 1 are all Mondays and month starts.
constexpr Stamp start = 1'612'137'600'000 + 9 * hour;  // 2021-02-01 09:00 UTC
constexpr Stamp first = start - 245 * day;            // 2020-06-01 09:00 UTC
constexpr Stamp end = start + 28 * day;
constexpr Stamp friday = start + 4 * day;
constexpr char regular[] = "0900-1700:23456";
constexpr char dated[] = "0900-1700:23456#20210203/#20210204/0900-1700:23456"
                         "#20210205/0900-1300:23456#20210206/1000-1200:7"
                         "#20210207/0900-1700:23456";
constexpr char clipped[] = "0900-1700:23456#20210205/0900-1235:23456#20210206/0900-1700:23456";
// The own hours of two dates, given beside the session string.
const SessionCorrections listed{{20210205, "0900-1300"}, {20210206, "1000-1200"}};

struct Native final : NativeStrategyHost {
    std::uint64_t callbacks = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++callbacks; }
};

struct Pine final : source::PineStrategyHost {
    std::uint64_t callbacks = 0;
    void on_source_bar(const Bar&) override { ++callbacks; }
};

struct Case {
    const char* name;
    const char* session;
    std::vector<Stamp> window;
    std::uint64_t scripts;
    SessionCorrections corrections = listed;
};

template<class Host>
bool compare(Host& host, const std::string& name, const std::vector<Bar>& bars,
             const pf_selected_plan_request_v1& request, const pf_selected_plan_result_v1& plan,
             const Case& row) {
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

    // Keep the January bar for warm-up. The June bar was trimmed.
    bool ok = true;
    const auto check = [&](const char* field, std::uint64_t planned, std::uint64_t observed,
                           std::uint64_t expected) {
        if (planned == observed && observed == expected) return;
        std::cerr << name << " FAIL " << field << ": plan " << planned << ", run " << observed
                  << ", expected " << expected << '\n';
        ok = false;
    };
    check("fed inputs", plan.fed_input_bars, counts.fed_input_bars, row.window.size() + 1);
    check("fed bars", plan.fed_script_bars, counts.fed_script_bars, row.scripts + 1);
    check("warm-up inputs", plan.preroll_input_bars, counts.preroll_input_bars, 1);
    check("warm-up bars", plan.used_script_bars, counts.preroll_script_bars, 1);
    check("window inputs", plan.window_input_bars, counts.window_input_bars, row.window.size());
    check("window bars", plan.window_script_bars, counts.window_script_bars, row.scripts);
    check("callbacks", plan.fed_script_bars, host.callbacks, row.scripts + 1);
    return ok;
}

bool both(const char* tf, const Case& row) {
    const std::string name = std::string(row.name) + " " + tf;
    std::vector<Bar> bars;
    std::vector<pf_bar_t> wire;
    const auto append = [&](Stamp at) {
        bars.push_back({10, 10, 10, 10, 1, at});
        wire.push_back({10, 10, 10, 10, 1, at});
    };
    append(first);
    append(start - 7 * day);
    for (Stamp at : row.window) append(at);

    const pf_selected_plan_request_v1 request{
        sizeof request, 1, start, end, first, 1, 1, "1", tf, "UTC", "UTC", row.session};
    // The plan is told the market's own days, as the run is.
    const std::int32_t closed = 20210203;
    std::vector<pf_session_correction_v1> own;
    for (const auto& [date, hours] : row.corrections) own.push_back({date, hours.c_str()});
    pf_selected_plan_days_v1 days{};
    days.struct_size = sizeof days;
    days.version = 1;
    days.symbol_type = "";
    days.holidays = &closed;
    days.holiday_count = 1;
    days.corrections = own.data();
    days.correction_count = own.size();
    pf_selected_plan_result_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    const int rc = pf_plan_selected_primary_with_days_v1(&request, &days, wire.data(),
                                                         wire.size(), &plan);
    if (rc || plan.status || plan.trim_index != 1) {
        std::cerr << name << " NOT COMPARED: expected bridge/status/trim 0/0/1, got " << rc
                  << '/' << plan.status << '/' << plan.trim_index << ' ' << plan.option << '\n';
        return false;
    }

    NativeRunSpec spec;
    spec.identity = {"days-off", 1};
    spec.input_tf = request.input_tf;
    spec.script_tf = tf;
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.tickerid = "TEST:MOCK";
    spec.initial_capital = 10'000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.timezone = spec.chart_timezone = "UTC";
    spec.session = row.session;
    spec.country = "US";
    spec.session_holidays = {closed};
    spec.session_corrections = row.corrections;
    Native native;
    const auto setup = native.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << name << " NOT COMPARED: expected native setup applied, got "
                  << static_cast<int>(setup.status) << ' ' << native.last_error() << '\n';
        return false;
    }
    const bool ok = compare(native, name + " native", bars, request, plan, row);

    Pine pine;
    pine.set_syminfo_timezone(spec.timezone);
    pine.set_syminfo_session(spec.session);
    auto* handle = static_cast<BacktestEngine*>(&pine);
    const int country = strategy_set_syminfo_string(handle, "country", spec.country.c_str());
    const int holiday = strategy_add_syminfo_session_holiday(handle, spec.session_holidays.front());
    if (country || holiday) {
        std::cerr << name << " NOT COMPARED: expected country/holiday 0/0, got "
                  << country << '/' << holiday << '\n';
        return false;
    }
    for (const auto& [date, hours] : spec.session_corrections) {
        const int result = strategy_add_syminfo_session_correction(handle, date, hours.c_str());
        if (result) {
            std::cerr << name << " NOT COMPARED: expected correction status 0 for " << date
                      << ", got " << result << '\n';
            return false;
        }
    }
    return compare(pine, name + " Pine", bars, request, plan, row) && ok;
}
}  // namespace

int main() {
    bool ok = true;
    constexpr auto close = friday + 4 * hour;
    constexpr auto early = friday + 3 * hour + 35 * minute;
    for (const char* tf : {"15", "60", "240"}) {
        // expectation corrected: "correction only" 1 -> 2, because the plan now knows the
        // listed days as the run does.
        // A date's own 13:00 close makes 13:00 a closing print, whether a correction or
        // the session string says it.
        ok &= both(tf, {"correction only", regular, {close - minute, close}, 2});
        ok &= both(tf, {"closing print", dated, {close - minute, close}, 2});
        // A row behind that close is no print at it, and none of the date's own hours are left
        // for it to end: its bar is never complete.
        ok &= both(tf, {"after close", dated, {close - minute, close + minute}, 1});
        ok &= both(tf, {"two prints", dated, {close, close + minute}, 0});
        // 12:35 falls inside a bar. Both inputs belong to that one bar.
        // input corrected: the date's own hours beside the string 0900-1300 -> 0900-1235, because these count and not
        // the string's: "a trading date with exactly these hours" (docs/pages/timeframes.md).
        ok &= both(tf, {"clipped bar", clipped, {early - minute, early}, 1,
                        {{20210205, "0900-1235"}, {20210206, "1000-1200"}}});
        // The same cut from the date's own hours alone, with no mark in the session string.
        ok &= both(tf, {"own clipped bar", regular, {early - minute, early}, 1,
                        {{20210205, "0900-1235"}, {20210206, "1000-1200"}}});
    }

    // Wednesday is a holiday, Friday is short, Saturday opens by correction and Sunday
    // is closed. Keep even the rows on closed dates. Only Monday's first two minutes
    // share an intraday bar. Three weeks have rows; the final Friday finishes February.
    const std::vector<Stamp> rows{
        start, start + minute, start + 2 * day, close - minute, start + 5 * day + 2 * hour,
        start + 6 * day + 2 * hour, start + 7 * day, start + 25 * day + 8 * hour - minute};
    constexpr std::pair<const char*, unsigned> charts[] = {
        {"1", 8}, {"15", 7}, {"60", 7}, {"240", 7}, {"1W", 3}, {"1M", 1}};
    for (const auto& [tf, count] : charts) {
        ok &= both(tf, {"recurring hours", regular, rows, count});
        ok &= both(tf, {"dated hours", dated, rows, count});
    }
    return ok ? 0 : 1;
}

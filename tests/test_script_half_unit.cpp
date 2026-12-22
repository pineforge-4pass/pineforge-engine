// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_current_fixture.hpp"

#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double unit = 0.00000001;
constexpr double half = 0.000000005;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

struct Cut {
    int taken;
    int left;
    bool filled = true;
};

struct Row {
    double quantity;
    double percent;
    int entry;
    Cut close;
    Cut exit;
};

// Cut to whole steps first. Report each size, including the part left,
// to the nearest unit, rounding a half up. A close below one step takes
// the whole lot when no share is given. A share takes at least one step.
// Both reductions start with two units, so 25% asks for half a unit.
// Recorded on TradingView: a share of 0% stops the script. The last row of
// each table asks for 1%, which is below one step as well.
constexpr Row whole_steps[] = {
    {half,    25,   0, {2, 0}, {1, 1}},
    {unit,    50,   1, {1, 1}, {1, 1}},
    {1.5e-8,  75,   1, {1, 1}, {1, 1}},
    {4.9e-9,  24.5, 0, {2, 0}, {1, 1}},
    {0,        1,   0, {2, 0}, {1, 1}},
};
constexpr Row half_steps[] = {
    {half,    25,   1, {1, 2}, {1, 2}},
    {unit,    50,   1, {1, 1}, {1, 1}},
    {1.5e-8,  75,   2, {2, 1}, {2, 1}},
    {4.9e-9,  24.5, 0, {2, 0}, {1, 2}},
    {0,        1,   0, {2, 0}, {1, 2}},
};
// Four tenths count as a supplied size but round to zero, so no close
// is placed. A share spends its steps even when it reports zero units.
constexpr Cut no_close{0, 2, false};
constexpr Row tenth_steps[] = {
    {half,    25,   1, {1, 2},   {1, 2}},
    {unit,    50,   1, {1, 1},   {1, 1}},
    {1.5e-8,  75,   2, {2, 1},   {2, 1}},
    {4.9e-9,  24.5, 0, no_close, {0, 2}},
    {0,        1,   0, {2, 0},   {0, 2}},
};

enum class Call { Entry, Close, PercentExit };

struct Script final : source::PineStrategyHost {
    Script(double step, const Row& row, Call call) : row(row), call(call) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_entry("lot", true, absent, absent, call == Call::Entry ? row.quantity : 2 * unit);
        if (pine_bar_index() != 1) return;
        opened = signed_position_size();
        if (call == Call::Close) strategy_close("lot", "", row.quantity);
        if (call == Call::PercentExit)
            strategy_exit("share", "lot", 11, absent, absent, absent, absent, row.percent);
    }

    const Row& row;
    Call call;
    double opened = absent;
};

bool check_script(double step, const Row& row, Call call) {
    const Bar bars[] = {
        {10, 10, 10, 10, 1,  60000},
        {10, 10, 10, 10, 1, 120000},
        {10, 11, 10, 11, 1, 180000},
    };
    Script host(step, row, call);
    host.run(bars, 3, "1", "1");
    const bool entry = call == Call::Entry;
    const bool share = call == Call::PercentExit;
    const auto label = [&]() -> std::ostream& {
        return std::cerr << (entry ? "entry" : share ? "percent exit" : "close")
                         << " step=" << step << " size=" << row.quantity;
    };
    if (host.last_run_status() || !host.last_error().empty() || host.script_bars_processed() != 3
        || (!entry && host.opened != 2 * unit)) {
        label() << " NOT COMPARED: status " << host.last_run_status() << "/0 error '"
                << host.last_error() << "'/'' bars " << host.script_bars_processed() << "/3"
                << " opened " << host.opened << '/' << (entry ? row.entry : 2) * unit << '\n';
        return false;
    }
    const Cut expected = entry ? Cut{0, row.entry, false} : share ? row.exit : row.close;
    if (host.trade_count() != int(expected.filled)) {
        label() << " NOT COMPARED: closed rows " << host.trade_count() << '/'
                << int(expected.filled) << '\n';
        return false;
    }
    if ((entry && host.opened != row.entry * unit) || host.live_position_size() != expected.left * unit) {
        label() << " FAIL: opened " << host.opened << '/' << (entry ? row.entry : 2) * unit
                << " left " << host.live_position_size() << '/' << expected.left * unit << '\n';
        return false;
    }
    if (!expected.filled) return true;
    const auto trade = host.get_trade(0);
    const char* id = share ? "share" : "Close entry(s) order lot";
    if (trade.exit_id != id || trade.qty != expected.taken * unit) {
        label() << " FAIL: exit " << trade.exit_id << '/' << id
                << " taken " << trade.qty << '/' << expected.taken * unit << '\n';
        return false;
    }
    return true;
}

bool check_grid(double step, const Row (&rows)[5]) {
    bool ok = true;
    for (const auto& row : rows)
        for (const auto call : {Call::Entry, Call::Close, Call::PercentExit})
            ok &= check_script(step, row, call);
    return ok;
}

void native_control() {
    using namespace r4_test;
    auto setup = spec("native-half-unit");
    setup.quantity_grid = half;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            const auto result = h.submit(tx(half));
            CHECK(result.status == no::SubmitStatus::Rejected);
            CHECK(result.reason == no::RequestRejectReason::OffGrid);
            CHECK(!result.handle);
        }
        if (h.calculations == 2) put(h, tx(unit));
    };
    run(host, setup, {10, 10, 10});
    completed(host);
    CHECK(host.calculations == 3);
    CHECK(host.physical_position().signed_units == unit);
}
} // namespace

int main() {
    bool ok = check_grid(0, whole_steps);
    ok &= check_grid(unit, whole_steps);
    ok &= check_grid(half, half_steps);
    ok &= check_grid(1e-9, tenth_steps);
    r4_test::test("native half unit", native_control);
    return ok && !r4_test::failures ? 0 : 1;
}

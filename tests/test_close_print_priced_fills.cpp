#include "native_current_fixture.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <optional>

namespace {
using namespace r4_test;

// Orders run on the close: after the closing calculation a second round
// fills the market orders at the closing price. An order at a price has its
// first turn at the next opening. The first bar supplies a best price for a
// trail. The second calculation places the order under test at a close of 50.
// The third bar stands at 49.75.
template<class Place>
bool check(const char* name, Place place, bool at_close) {
    Host host;
    auto config = spec(name);
    config.price_tick = 0.25;
    config.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    config.grid_rounding = NativeGridRounding::HalfUp;
    config.slippage_ticks = 0;
    config.close_execution = NativeCloseExecution::AfterCalculation;
    const auto setup = host.configure_native(config);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << name << " NOT COMPARED: setup " << static_cast<int>(setup.status)
                  << " expected " << static_cast<int>(NativeSetupStatus::Applied) << '\n';
        return false;
    }
    std::optional<no::RequestHandle> order;
    host.calculation = [&](Host& h) { place(h, order); };
    constexpr std::int64_t minute = 60'000;
    const std::array<Bar, 3> bars{{
        {51, 51, 51, 51, 1, T},
        {51, 51, 50, 50, 1, T + minute},
        {49.75, 49.75, 49.75, 49.75, 1, T + 2 * minute},
    }};
    host.run(bars.data(), static_cast<int>(bars.size()));
    // The count covers queued orders. A synchronous entry supplies the
    // lot for the sell trail before either closing round.
    std::vector<no::ExecutionAppliedEvent> fills;
    for (const auto& event : events<no::ExecutionAppliedEvent>(host))
        if (event.cursor.point.provenance != NativePriceProvenance::CurrentExecution)
            fills.push_back(event);
    if (!host.last_error().empty() || host.native_state().kind != NativeLifecycleKind::Completed
        || host.calculations != 3 || !order || fills.size() != 1) {
        std::cerr << name << " NOT COMPARED: error '" << host.last_error() << "' expected ''; state "
                  << static_cast<int>(host.native_state().kind) << " expected "
                  << static_cast<int>(NativeLifecycleKind::Completed) << "; calculations "
                  << host.calculations << " expected 3; accepted " << order.has_value()
                  << " expected 1; fills " << fills.size() << " expected 1\n";
        return false;
    }
    const auto& fill = fills.front();
    const int bar = at_close ? 1 : 2;
    const double price = at_close ? 50 : 49.75;
    const bool ok = fill.handle() == *order && fill.terminal && fill.interval_index() == bar
        && fill.resolved_price == price && fill.filled_working == 1;
    if (!ok) {
        std::cerr << name << " FAIL: order " << fill.handle().incarnation << " expected "
                  << order->incarnation << "; terminal " << fill.terminal << " expected 1; bar "
                  << fill.interval_index() << " expected " << bar << "; price "
                  << fill.resolved_price << " expected " << price << "; size "
                  << fill.filled_working << " expected 1\n";
    }
    return ok;
}

auto buy(no::Trigger trigger) {
    return [trigger](Host& host, std::optional<no::RequestHandle>& order) {
        if (host.calculations != 2) return;
        auto request = tx(1);
        request.trigger = trigger;
        order = host.submit(request).handle;
    };
}

void tighten(Host& host, std::optional<no::RequestHandle>& order) {
    auto request = reduce(1, "ride");
    if (host.calculations == 1) {
        apply(host, put(host, tx(1, "entry")));
        request.trigger = no::Trail{2, std::nullopt};
        order = host.submit(request).handle;
    } else if (host.calculations == 2 && order) {
        // The old stop at 49 survived the path. Retain the high of 51.
        request.trigger = no::Trail{1, std::nullopt};
        no::ReplaceOptions options;
        options.retain_trigger_state = true;
        order = host.replace(*order, request, options).successor;
    }
}

bool observed_depth(int send_at, double units, int depth, bool expect_fill) {
    Host host;
    auto config = spec("observed limit depth");
    config.price_tick = 1;
    config.limit_fill_penetration_ticks = 2;
    std::optional<no::RequestHandle> order;
    host.calculation = [&](Host& h) {
        if (h.calculations != send_at) return;
        auto request = tx(units);
        request.trigger = no::Limit{100};
        order = h.submit(request).handle;
    };
    const Bar warm{100, 100, 100, 100, 1, T};
    const auto price = 100 - depth * units;
    if (host.configure_native(config).status != NativeSetupStatus::Applied
        || !host.stream_begin(&warm, 1, "1", "1")
        || !host.stream_push_tick({T + 60001, 1, price, 1})
        || !host.stream_advance_time(T + 120000) || !host.stream_end(false)) {
        std::cerr << "NOT COMPARED: expected a completed stream, got " << host.last_error() << '\n';
        return false;
    }
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (!expect_fill) {
        const bool working = order && host.native_working_request(*order);
        if (fills.empty() && working) return true;
        std::cerr << "FAIL: submission " << send_at << " at " << price
                  << " expected no fill and the order still working, got " << fills.size()
                  << " fills; working " << working << '\n';
        return false;
    }
    if (order && fills.size() == 1 && fills.front().handle() == *order
        && fills.front().resolved_price == price) return true;
    std::cerr << "FAIL: submission " << send_at << " expected one fill at " << price
              << ", got " << fills.size() << " fills";
    if (!fills.empty()) std::cerr << " at " << fills.front().resolved_price;
    std::cerr << '\n';
    return false;
}
} // namespace

int main() {
    int errors = 0;
    for (double units : {1., -1.}) {
        // The run asks for two ticks "at every price but a bar's opening: on its way, and at
        // every print, the first of a bar too" (native_run_spec.hpp). The last print is a
        // price for what the calculation behind it sends as well. expectation corrected:
        // one tick past the limit, a fill -> none, as in version 1.16.0.
        for (int send_at : {1, 2}) {
            errors += !observed_depth(send_at, units, 1, false);
            errors += !observed_depth(send_at, units, 2, true);
        }
    }
    // Derived, not measured: the print after the calculation takes the market order.
    errors += !check("market", buy(no::Market{}), true);
    // The closing price of 50 reaches each of these four priced orders, and so does
    // the next opening. expectation corrected: bar 1 at 50 -> bar 2 at 49.75, because
    // "Behind a bar's closing calculation only market orders trade: an order at a price
    // has its first turn at the next opening" (docs/pages/native-engine.md), as in
    // version 1.16.0.
    errors += !check("buy stop", buy(no::Stop{49.5}), false);
    errors += !check("buy limit", buy(no::Limit{51}), false);
    errors += !check("buy stop-limit", buy(no::StopLimit{49.5, 50.5}), false);
    errors += !check("sell trail", tighten, false);
    return errors != 0;
}

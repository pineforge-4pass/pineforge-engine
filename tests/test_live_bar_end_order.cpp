#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "native_current_fixture.hpp"

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {
using namespace r4_test;

// A market order sent at a live bar's end waits for the next bar's first
// trade. Empty minutes do nothing. The first calculation sees the fill.
constexpr std::int64_t minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Row {
    const char* name;
    double before, after;
};

constexpr Row rows[] = {
    {"open",     0, 3}, // 0 + 3 = 3;  0 - 3 = -3
    {"close",   -2, 0}, // -2 + 2 = 0; 2 - 2 = 0
    {"reverse", -2, 3}, // -2 + 5 = 3; 2 - 5 = -3
};

struct Read {
    int bar;
    bool end;
    double price, position;
    std::size_t lots;
    double size, entry;
};

template<class T, class U>
void expect(const char* field, T expected, U actual) {
    if (expected != actual)
        throw std::runtime_error(std::string(field) + " expected " + std::to_string(expected)
                                 + ", got " + std::to_string(actual));
}

struct Script final : source::PineStrategyHost {
    Row order;
    bool every;
    std::vector<Read> reads;

    Script(Row row, bool ticks) : order(row), every(ticks) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        if (index == 0 && order.before)
            strategy_entry("held", order.before > 0, none, none, 2);
        if (index < 2) return;
        const auto lots = physical_position().lot_count;
        reads.push_back({index, is_last_tick(), bar.close, signed_position_size(), lots,
                         lots ? open_trade_size(0) : 0, lots ? open_trade_entry_price(0) : 0});
        if (index != 2 || !is_last_tick()) return;
        if (order.after) strategy_entry("new", order.after > 0, none, none, 3);
        else strategy_close("held");
    }
};

struct Native final : Host {
    Row order;
    std::vector<Read> reads;

    Native(Row row, bool every) : order(row) {
        auto setup = spec("bar end market");
        setup.price_tick = 1;
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        setup.quiet_interval_bars = false;
        if (every) setup.calculation = NativeCalculationTrigger::EveryModeledPoint;
        expect("NOT COMPARED: native setup", int(NativeSetupStatus::Applied),
               int(configure_native(setup).status));
    }

    void send(const no::Request& request) {
        expect("NOT COMPARED: submit", int(no::SubmitStatus::Accepted), int(submit(request).status));
    }

    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason, const no::ExecutionAppliedEvent*) override {
        const auto index = ctx.coordinate.interval_index;
        const bool end = reason == NativeCalculationReason::BarClose;
        if (index == 0 && end && order.before) send(tx(order.before, "held"));
        if (index < 2) return;
        const auto lots = native_open_lots(bar.close);
        reads.push_back({index, end, bar.close, physical_position().signed_units, lots.size(),
                         lots.empty() ? 0 : lots.front().signed_units,
                         lots.empty() ? 0 : lots.front().entry_price});
        if (index == 2 && end)
            send(order.after ? tx(order.after - order.before, "new") : flat("exit"));
    }
};
} // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        const auto* script = dynamic_cast<Script*>(static_cast<pineforge::BacktestEngine*>(handle));
        const std::string every = script && script->every ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every +
            ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

namespace {
enum class Feed { Adjacent, Quiet, Clock };

void check_read(const Read& read, int bar, bool end, double price, double units, double entry) {
    expect("NOT COMPARED: calculation bar", bar, read.bar);
    expect("NOT COMPARED: closing calculation", end, read.end);
    expect("calculation price", price, read.price);
    expect("calculation position", units, read.position);
    expect("NOT COMPARED: open lots", units ? 1u : 0u, read.lots);
    if (units) {
        expect("open lot units", units, read.size);
        expect("open lot entry", entry, read.entry);
    }
}

template<class H>
void exercise(Row order, bool every, Feed feed) {
    H host(order, every);
    const auto input = [&](bool ok, const char* step) {
        if (!ok || !host.last_error().empty())
            throw std::runtime_error(std::string("NOT COMPARED: ") + step
                + " expected success, got " + (ok ? "error: " : "failure: ") + host.last_error());
    };
    const auto mark = [&](double price, std::int64_t time) {
        if constexpr (std::is_same_v<H, Script>) {
            if (every) input(host.stream_push_calculation(price, time), "calculation marker");
        }
    };
    // Two warm bars. A held lot from bar 0 fills at bar 1's open, 100 + 0 slippage.
    const Bar warm[] = {{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + minute}};
    input(host.stream_begin(warm, 2, "1", "1"), "warmup");
    const auto waiting = [&] {
        expect("position before first trade", order.before, host.physical_position().signed_units);
        expect("NOT COMPARED: trades closed before first trade", 0u, host.closed_trade_count());
    };
    waiting();
    const auto signal = T + 2 * minute;
    mark(100, signal); // Select marked delivery before the first trade.
    input(host.stream_push_tick({signal + 1000, 1, 90, 1}), "signal open");
    mark(90, signal + 1000);
    input(host.stream_push_tick({signal + 2000, 2, 95, 1}), "signal last trade");
    mark(95, signal + 2000);
    const std::size_t running = every ? 2 : 0; // two trades, then one closing calculation
    expect("NOT COMPARED: reads before bar end", running, host.reads.size());
    if (every) check_read(host.reads.front(), 2, false, 90, order.before, 100);
    waiting();
    // The next real bar is number 2 + 1 = 3, at minute 3 or 3 + 2 = 5.
    const auto open = T + (feed == Feed::Adjacent ? 3 : 5) * minute;
    if (feed == Feed::Clock) {
        for (auto time = signal + minute; time <= open; time += minute) {
            input(host.stream_advance_time(time), "clock");
            expect("NOT COMPARED: reads during silence", running + 1, host.reads.size());
            waiting();
        }
    }

    // Price 110 + 0 slippage, one second into the new minute. Check both
    // legs of a reversal before sending the new bar's first calculation marker.
    const auto first = open + 1000;
    input(host.stream_push_tick({first, 3, 110, 1}), "next open");
    expect("position at open", order.after, host.physical_position().signed_units);
    const auto lots = host.native_open_lots(110);
    expect("NOT COMPARED: lots at open", order.after ? 1u : 0u, lots.size());
    if (order.after) {
        expect("entry bar", 3, lots.front().entry_bar_index);
        expect("entry time", first, lots.front().entry_time_ms);
        expect("entry price", 110, lots.front().entry_price);
    }
    expect("NOT COMPARED: closed lots at open", order.before ? 1u : 0u, host.closed_trade_count());
    if (order.before) {
        const auto held = host.closed_trade(0);
        expect("held entry", 100, held.entry_price);
        expect("exit bar", 3, held.exit_bar_index);
        expect("exit time", first, held.exit_time);
        expect("exit price", 110, held.exit_price);
    }
    // The first read is at 110 on every trade, or 110 + 10 = 120 at bar end.
    // The single new lot still costs 110; a full exit leaves no lot.
    // expectation corrected: a program that calculates on every trade reads once more,
    // because native_run_spec.hpp has EveryModeledPoint calculate behind a fill, too:
    // first behind the fill at the open, then at the trade itself. A script does not.
    const std::size_t behind = every && std::is_same_v<H, Native>;
    mark(110, first);
    expect("NOT COMPARED: reads at open", running + 1 + behind + every, host.reads.size());
    check_read(host.reads[running], 2, true, 95, order.before, 100);
    if (behind) check_read(host.reads[running + 2], 3, false, 110, order.after, 110);
    input(host.stream_push_tick({open + 2000, 4, 120, 1}), "next last trade");
    mark(120, open + 2000);
    expect("NOT COMPARED: reads before second bar end", running + 1 + behind + running, host.reads.size());
    input(host.stream_advance_time(open + minute), "second bar end");
    expect("NOT COMPARED: reads for two bars", 2 * (running + 1) + behind, host.reads.size());
    check_read(host.reads[running + 1], 3, !every, every ? 110 : 120, order.after, 110);
    input(host.stream_end(false), "end");
}

template<class H>
void cases(const char* host) {
    for (const auto& row : rows) {
        for (double side : {1., -1.}) {
            for (bool every : {true, false}) {
                const auto run = [&](Feed feed, const char* path) {
                    const auto name = std::string(host) + (side > 0 ? "/buy/" : "/sell/")
                        + row.name + (every ? "/trade/" : "/end/") + path;
                    test(name.c_str(), [&] {
                        exercise<H>({row.name, side * row.before, side * row.after}, every, feed);
                    });
                };
                run(Feed::Adjacent, "adjacent");
                run(Feed::Quiet, "quiet");
                run(Feed::Clock, "clock");
            }
        }
    }
}
} // namespace

int main() {
    cases<Script>("script");
    cases<Native>("native");
    return r4_test::failures ? 1 : 0;
}

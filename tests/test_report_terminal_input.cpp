#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>

namespace {
using namespace pineforge;

constexpr Bar bars[] = {
    {100, 102, 96, 99, 10, 0}, {104, 106, 98, 103, 10, 60000},
    {110, 112, 101, 108, 10, 120000}, {109, 115, 107, 114, 10, 180000}
};
enum class Mode { batch, history, suppressed, stream, before_origin };

struct Host final : source::PineStrategyHost {
    explicit Host(Mode mode) {
        source::PineStrategyConfig config;
        config.calc_on_every_history_tick = mode == Mode::history;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        if (mode == Mode::before_origin) set_syminfo_metadata("series_origin_ms", 240000);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2", input_tf_, false, false);
    }
    void on_source_bar(const Bar&) override {
        if (calls++ == 0) strategy_entry("held", true);
    }
    double entry_price() const { return open_trade_entry_price(0); }
    int calls = 0;
};

bool check_position(const char* name, const Host& host, int calls, double entry) {
    // Derived from rule 16 (machine play); no TradingView reading
    // Only the first calculation sends an order. No order closes the lot.
    const int units = calls ? 1 : 0;
    if (!host.last_error().empty() || host.calls != calls) {
        std::cerr << "NOT COMPARED: " << name << " error '" << host.last_error()
                  << "'/'', calls " << host.calls << '/' << calls << '\n';
        return false;
    }
    if (host.live_position_size() != units || host.closed_trade_count() != 0) {
        std::cerr << "FAIL: " << name << " units " << host.live_position_size() << '/'
                  << units << ", closed trades " << host.closed_trade_count() << "/0\n";
        return false;
    }
    if (units && host.entry_price() != entry) {
        std::cerr << "FAIL: " << name << " entry " << host.entry_price()
                  << ", expected " << entry << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    Host batch(Mode::batch), history(Mode::history), suppressed(Mode::suppressed);
    if (!suppressed.set_probe_suppress_tail_logic(true)) {
        std::cerr << "NOT COMPARED: tail suppression refused, expected accepted\n";
        return 1;
    }
    batch.run(bars, 4, "1", "1");
    history.run(bars, 4, "1", "1");
    suppressed.run(bars, 4, "1", "1");
    // Derived from rule 3 (machine play); no TradingView reading
    // PROBE: On four one-minute bars from 0 ms UTC (opens 100, 104, 110, 109; closes 99, 103, 108, 114), buy one on the first calculation with no close fills or exits and request two-minute closes. At batch end, how many report rows exist, is any row open and what is its last exit time in ms? How many requests completed and what was the last completed close, if any?
    // A call at the first close waits for the second bar's open.
    bool ok = check_position("batch", batch, 4, bars[1].open);
    // Kept at the earlier value: no TradingView reading yet.
    // PROBE: On the same four bars with the two-minute request, suppress the final close calculation while the first entry stays open. After that close, how many report rows exist, is any row open and what is its last exit time in ms? How many requests completed and what was the last completed close, if any?
    ok &= check_position("suppressed", suppressed, 3, bars[1].open);
    // Derived from rule 24 (machine play); no TradingView reading
    // PROBE: On the same four bars with the two-minute request, calculate at each historical open, extreme and close and buy one on the first calculation. After the final close, how many report rows exist, is any row open and what is its last exit time in ms? How many requests completed and what was the last completed close, if any?
    // Four calculations per bar. The first call fills at the same open.
    ok &= check_position("history", history, 16, bars[0].open);
    Host stream(Mode::stream);
    if (!stream.stream_begin(bars, 2, "1", "1")) {
        std::cerr << "NOT COMPARED: expected warm-up, got '" << stream.last_error() << "'\n";
        return 1;
    }
    // Derived from rule 3 (machine play); no TradingView reading
    // PROBE: Start the stream with the first two one-minute bars and the two-minute request. Buy one on the first calculation for execution at the next open. Before any more input, how many report rows exist, is any row open and what is its last exit time in ms? How many requests completed and what was the last completed close, if any?
    // The entry fills during warm-up and remains open on continuation.
    ok &= check_position("warm-up", stream, 2, bars[1].open);
    if (!stream.stream_push_bar(bars[2]) || !stream.stream_push_bar(bars[3])
        || !stream.stream_end()) {
        std::cerr << "NOT COMPARED: expected two more bars and end, got '"
                  << stream.last_error() << "'\n";
        return 1;
    }
    // Kept at the earlier value: no TradingView reading yet.
    // PROBE: Continue the same warm-up with the remaining two confirmed bars and no further orders. At stream end, how many report rows exist, is any row open and what is its last exit time in ms? How many two-minute requests completed and what was the last completed close, if any?
    ok &= check_position("continued", stream, 4, bars[1].open);
    Host prefix(Mode::before_origin);
    prefix.run(bars, 4, "1", "1");
    // Kept at the earlier value: no TradingView reading yet.
    // PROBE: Use all four one-minute bars and the two-minute request with chart origin at 240000 ms and the last bar opening at 180000 ms. With no chart calculation, how many report rows exist, is any row open and what is its last exit time in ms? How many requests completed and what was the last completed close, if any?
    ok &= check_position("before origin", prefix, 0, na<double>());
    return ok ? 0 : 1;
}

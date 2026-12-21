#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

struct LongHost final : source::PineStrategyHost {
    Bar first_read{};
    double position_at_read = 0;
    int reads = 0;

    LongHost() {
        source::PineStrategyConfig config;
        config.initial_capital = 1025;
        config.margin_long = 50;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    double position() const { return physical_position().signed_units; }

    void on_source_bar(const Bar& bar) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("held", true, none, none, 20);
        if (!stream_is_realtime()) return;
        if (++reads == 1) {
            first_read = bar;
            position_at_read = position();
        }
    }

    bool stream_ok(bool ok, const char* operation) const {
        if (!ok)
            std::fprintf(stderr, "NOT COMPARED %s: expected success, got failure: %s\n",
                         operation, last_error().c_str());
        return ok;
    }

    bool waiting_at_90() {
        const Bar warmup[] = {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000}};
        if (!stream_ok(stream_begin(warmup, 2, "1", "1"), "stream_begin")
            || !stream_ok(stream_push_tick({120000, 1, 90, 1}), "print at 90")) return false;

        // Rule 21: 20 at 100 need 900 at 90 against 1025 - 200 = 825.
        // The waiting sale is 4 * floor((900 - 825) / (90 * 0.5) / 1) = 4 units.
        double waiting = 0;
        link_.pending_orders([&](const source::OrderLink::StandingOrder& row) {
            if (row.id == "Margin call 0") waiting = row.units;
            return true;
        });
        if (trade_count() == 0 && position() == 20 && waiting == 4 && reads == 0) return true;
        std::fprintf(stderr, "NOT COMPARED at 90: trades %d/0 position %g/20 waiting %g/4 reads %d/0\n",
                     trade_count(), position(), waiting, reads);
        return false;
    }

    bool trades(int expected) const {
        if (trade_count() == expected) return true;
        std::fprintf(stderr, "NOT COMPARED: expected %d closed trades, got %d\n",
                     expected, trade_count());
        return false;
    }

    bool forced(int index, double units, double price) const {
        const auto row = get_trade(index);
        if (row.is_long && row.entry_price == 100 && row.exit_comment == "Margin call"
            && row.qty == units && row.exit_price == price) return true;
        std::fprintf(stderr, "trade %d: expected long 100, Margin call %g at %g; "
                     "got long=%d entry=%g %s %g at %g\n", index, units, price,
                     row.is_long, row.entry_price, row.exit_comment.c_str(), row.qty, row.exit_price);
        return false;
    }
};

// Derived from rule 21 d (a calculation at the print gives it a second round)
bool calculation_after_forced_fill() {
    LongHost host;
    const TradeTick print{120001, 2, 74, 1};
    if (!host.waiting_at_90()
        || !host.stream_ok(host.stream_push_tick(print), "print at 74")) return false;
    if (!host.trades(1) || !host.forced(0, 4, 74)) return false;
    if (host.reads != 0 || host.position() != 16) {
        std::fprintf(stderr, "NOT COMPARED before read at 74: reads %d/0 position %g/16\n",
                     host.reads, host.position());
        return false;
    }

    // Selling 4 at 74 leaves 16 needing 592 against 1025 - 20 * 26 = 505.
    // Rule 21: 4 * floor((592 - 505) / (74 * 0.5) / 1) = 8 more units.
    if (!host.stream_ok(host.stream_push_calculation(print.price, print.timestamp),
                        "read after fill at 74")) return false;
    if (!host.trades(2) || !host.forced(1, 8, 74)) return false;
    if (host.reads != 1) {
        std::fprintf(stderr, "NOT COMPARED after fill at 74: reads %d/1\n", host.reads);
        return false;
    }
    if (host.first_read.close != 74 || host.position_at_read != 16 || host.position() != 8) {
        std::fprintf(stderr, "first fill calculation: price %g/74 position %g/16; final %g/8\n",
                     host.first_read.close, host.position_at_read, host.position());
        return false;
    }
    return host.stream_ok(host.stream_end(false), "stream_end");
}

// Derived from rule 2 (the farther new extreme first)
bool waiting_call_at_new_low() {
    LongHost host;
    const TradeTick update[] = {{120001, 2, 84, 1}, {120002, 3, 94, 1}};
    if (!host.waiting_at_90()
        || !host.stream_ok(host.stream_push_ticks(update, 2), "two-price update")
        || !host.stream_ok(host.stream_push_calculation(94, 120002), "read at 94")) return false;

    // Rule 21: the 4 units counted at 90 sell at 84. The remaining 16
    // need 16 * 84 * 0.5 = 672 against 1025 - 20 * 16 = 705.
    if (!host.trades(1) || !host.forced(0, 4, 84)) return false;
    if (host.reads != 1 || host.first_read.low != 84 || host.first_read.close != 94) {
        std::fprintf(stderr, "NOT COMPARED two-price update: reads %d/1 low %g/84 close %g/94\n",
                     host.reads, host.first_read.low, host.first_read.close);
        return false;
    }
    if (host.position_at_read != 16 || host.position() != 16) {
        std::fprintf(stderr, "position at 94: %g/16; final %g/16\n",
                     host.position_at_read, host.position());
        return false;
    }
    return host.stream_ok(host.stream_end(false), "stream_end");
}
}

extern "C" std::uint32_t strategy_capabilities_api_version() {
    return PF_CAPABILITIES_API_VERSION;
}

extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, size_t capacity,
                                             size_t* required, char* error, size_t error_size) {
    return pineforge::checked_settings::boundary(error, error_size, [&] {
        pineforge::checked_settings::receipt(
            R"({"version":1,"declarations":{"calc_on_every_tick":true,"currency":"currency.NONE"},"unresolved":[]})",
            json, capacity, required);
    });
}

int main() {
    const bool after_fill = calculation_after_forced_fill();
    if (!after_fill) std::fprintf(stderr, "FAIL calculation after forced fill\n");
    const bool two_prices = waiting_call_at_new_low();
    if (!two_prices) std::fprintf(stderr, "FAIL waiting call at new low\n");
    return after_fill && two_prices ? 0 : 1;
}

#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

struct LongHost final : source::PineStrategyHost {
    Bar first_read{};
    double position_at_read = 0; // the last calculation's
    int reads = 0;
    std::uint64_t sequence = 0;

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
    int queued() const { return link_.pending_orders({}); }

    void on_source_bar(const Bar& bar) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("held", true, none, none, 20);
        if (!stream_is_realtime()) return;
        if (++reads == 1) first_read = bar;
        position_at_read = position();
    }

    bool stream_ok(bool ok, const char* operation) const {
        if (!ok)
            std::fprintf(stderr, "NOT COMPARED %s: expected success, got failure: %s\n",
                         operation, last_error().c_str());
        return ok;
    }

    bool begin() {
        const Bar warmup[] = {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000}};
        return stream_ok(stream_begin(warmup, 2, "1", "1"), "stream_begin");
    }

    std::int64_t stamp() const { return 120000 + static_cast<std::int64_t>(sequence); }

    bool print(double price) {
        ++sequence;
        return stream_ok(stream_push_tick({stamp(), sequence, price, 1}), "print");
    }

    // A trade at which the chart has a state, so the script calculates there.
    bool state(double price) {
        return print(price) && stream_ok(stream_push_calculation(price, stamp()), "read");
    }

    bool waiting_at_90() {
        if (!begin() || !stream_ok(stream_push_tick({120000, 1, 90, 1}), "print at 90")) return false;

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

// Recorded on TradingView: each of the 57 forced sales of two scripts that calculate at every tick
// stands at a state of the chart that a calculation saw, with the units counted there. In one of
// these bars the money was short at the two trades before that state, and neither sold anything.
// expectation corrected: 4 units at the trade between two states -> none there, because the
// account looks only where the orders are matched.
bool one_sale_at_the_state() {
    LongHost host;
    if (!host.begin() || !host.state(100) || !host.print(97) || !host.print(95)) return false;
    // The 20 from 100 need 970 at 97 against 1025 - 60 = 965, and 950 at 95 against 925.
    if (host.trade_count() != 0 || host.queued() != 0) {
        std::fprintf(stderr, "between two states: %d trades and %d waiting orders, expected none\n",
                     host.trade_count(), host.queued());
        return false;
    }
    // At 90 they need 900 against 825: 4 * floor(75 / 45) = 4 units, behind the calculation there.
    if (!host.state(90) || !host.trades(1) || !host.forced(0, 4, 90)) return false;
    const double seen = host.position_at_read;
    // The next one sees the 16 that are left. At 91 they need 728 against 1025 - 40 - 144 = 841.
    if (!host.state(91) || !host.trades(1)) return false;
    if (host.reads != 3 || seen != 20 || host.position_at_read != 16) {
        std::fprintf(stderr, "reads %d/3, position at 90 %g/20 and at 91 %g/16\n",
                     host.reads, seen, host.position_at_read);
        return false;
    }
    return host.stream_ok(host.stream_end(false), "stream_end");
}

// Recorded on TradingView: what the account has counted at a new extreme on the way to a state is
// sold at the next point of that way.
bool counted_at_new_low() {
    LongHost host;
    if (!host.begin() || !host.state(100) || !host.print(88) || !host.print(91) || !host.state(95))
        return false;
    // The way is 88, 95. At 88 the 20 need 880 against 1025 - 240 = 785: 4 * floor(95 / 44) = 8
    // units. At 95 they would need 950 against 925, and one unit would do.
    if (!host.trades(1) || !host.forced(0, 8, 95)) return false;
    if (host.reads != 2 || host.position_at_read != 12 || host.position() != 12) {
        std::fprintf(stderr, "reads %d/2, position at 95 %g/12, final %g/12\n",
                     host.reads, host.position_at_read, host.position());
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
    const bool at_state = one_sale_at_the_state();
    if (!at_state) std::fprintf(stderr, "FAIL one sale at the state\n");
    const bool at_low = counted_at_new_low();
    if (!at_low) std::fprintf(stderr, "FAIL counted at the new low\n");
    const bool two_prices = waiting_call_at_new_low();
    if (!two_prices) std::fprintf(stderr, "FAIL waiting call at new low\n");
    return at_state && at_low && two_prices ? 0 : 1;
}

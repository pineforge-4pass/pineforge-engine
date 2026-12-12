#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t step = 900'000;

enum class Sequence { ReopenThenTurn, DirectTurn, CloseOnly };

struct Row {
    const char* name;
    Sequence sequence;
    double qty;
    int pyramiding;
    bool second_lot;  // a plain order adds a second lot before the calls
};

class Script final : public source::PineStrategyHost {
public:
    Script(const Row& row, bool held_long) : row_(row), held_long_(held_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.pyramiding = row.pyramiding;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("held", held_long_, missing, missing, row_.qty);
            break;
        case 1:
            strategy_exit("protect", "held", held_long_ ? 120.0 : 80.0,
                          held_long_ ? 80.0 : 120.0);
            if (row_.second_lot)
                strategy_order("extra", held_long_, row_.qty);
            break;
        case 2:
            before = live_position_size();
            strategy_close_all();
            strategy_cancel("protect");
            if (row_.sequence == Sequence::ReopenThenTurn)
                strategy_entry("reopen", held_long_, missing, missing, row_.qty);
            if (row_.sequence != Sequence::CloseOnly)
                strategy_entry("turn", !held_long_, missing, missing, row_.qty);
            break;
        case 3:
            after = live_position_size();
            break;
        }
    }

    double before = missing, after = missing;
    int reopen_fills = 0, turn_fills = 0;
    std::uint64_t reopen_event = 0, turn_event = 0;
    double reopen_units = 0, turn_closed = 0, turn_opened = 0;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "reopen") {
            ++reopen_fills;
            reopen_event = event.ordinal;
            reopen_units = event.opened_units;
        } else if (event.request().label == "turn") {
            ++turn_fills;
            turn_event = event.ordinal;
            turn_closed = event.closed_units;
            turn_opened = event.opened_units;
        }
    }

    const Row& row_;
    bool held_long_;
};

bool run(const Row& row, bool held_long) {
    std::array<Bar, 5> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto time = step * (1 + static_cast<std::int64_t>(i));
        bars[i] = Bar{100.0, 101.0, 99.0, 100.0, 1000.0, time};
    }
    Script script(row, held_long);
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    const double dir = held_long ? 1.0 : -1.0;
    const double held = row.second_lot ? 2.0 * row.qty : row.qty;
    // Cancelling the exit brings everything held back into the projected
    // position, so the turn leaves its own units plus the units held at its
    // call. Recorded on TradingView for both sides, 2026-11-30 (two lots
    // held) and 2026-12-05 (one lot held, of one and of two units).
    const double left = -dir * (held + row.qty);
    bool ok = script.last_error().empty() && script.before == dir * held;
    switch (row.sequence) {
    case Sequence::ReopenThenTurn:
        if (row.pyramiding < 2) {
            // The projected position is at the cap, so the reopen is refused
            // at its call: no fill in any of the recordings.
            ok = ok && script.reopen_fills == 0 && script.turn_fills == 1
                && script.turn_closed == 0.0 && script.turn_opened == left;
        } else if (held_long) {
            // A cap of two accepts the reopen, and the buys fill before the
            // sells: the reopen, the close, then the turn.
            ok = ok && script.reopen_fills == 1 && script.turn_fills == 1
                && script.reopen_event < script.turn_event && script.reopen_units == row.qty
                && script.turn_closed == row.qty && script.turn_opened == left;
        } else {
            // From a short the close and the turn are the buys. The reopen
            // sells last and takes its units out of the turn's lot.
            ok = ok && script.reopen_fills == 1 && script.turn_fills == 1
                && script.turn_event < script.reopen_event && script.reopen_units == 0.0
                && script.turn_closed == 0.0 && script.turn_opened == left + row.qty;
        }
        ok = ok && script.after == left;
        break;
    case Sequence::DirectTurn:
        ok = ok && script.reopen_fills == 0 && script.turn_fills == 1
            && script.turn_closed == 0.0 && script.after == left;
        break;
    case Sequence::CloseOnly:
        ok = ok && script.reopen_fills == 0 && script.turn_fills == 0 && script.after == 0.0;
        break;
    }
    if (!ok) {
        std::printf("FAIL %s %s: before=%g after=%g reopen=%d closed=%g opened=%g error=%s\n",
                    row.name, held_long ? "sell" : "buy", script.before, script.after,
                    script.reopen_fills, script.turn_closed, script.turn_opened,
                    script.last_error().c_str());
    }
    return ok;
}
} // namespace

int main() {
    const Row rows[] = {
        {"reopen-then-turn", Sequence::ReopenThenTurn, 1.0, 1, false},
        {"direct-turn", Sequence::DirectTurn, 1.0, 1, false},
        {"close-only", Sequence::CloseOnly, 1.0, 1, false},
        {"two-unit-lot", Sequence::ReopenThenTurn, 2.0, 1, false},
        {"higher-cap", Sequence::ReopenThenTurn, 1.0, 2, false},
        {"two-lots-held", Sequence::ReopenThenTurn, 1.0, 0, true},
    };
    bool ok = true;
    for (const auto& row : rows) {
        ok &= run(row, true);
        ok &= run(row, false);
    }
    return ok ? 0 : 1;
}

// SPDX-License-Identifier: Apache-2.0
#include "entry_amount_fixture.hpp"

#include <cmath>
#include <iostream>
#include <string>

namespace {
using namespace entry_amount;

// recorded (probe psh P6: X filled twice for 0.25, both rows against A; open trades A 0.5, B 1)
// The short case reflects the prices and the signed open sizes.
constexpr int cycles = 8;
constexpr double tick = 0.25;

struct Probe final : Host {
    explicit Probe(bool buy) : Host(Amount::Fixed, false, 2, 100), buy(buy), sign(buy ? 1 : -1) {}

    void on_source_bar(const Bar& bar) override {
        last_bar = pine_bar_index();
        const int k = last_bar % 5;
        const auto tag = " n=" + std::to_string(last_bar / 5);
        if (k == 0) {
            active = signed_position_size() == 0 && current_equity() > initial_capital() / 10;
            if (active) strategy_entry("A", buy, missing, missing, missing, "A" + tag);
        }
        if (!active) return;
        if (k == 1) strategy_entry("B", buy, missing, missing, missing, "B" + tag);
        if (k == 2) {
            check_open(1, 1);
            strategy_exit("X", "", bar.close + sign * 10 * tick, missing,
                          missing, missing, missing, 100, "X" + tag, 0.25);
        }
        if (k == 3) {
            check_closed("X", 0.25, "A", 0.25);
            check_open(0.5, 1);
            strategy_cancel_all();
            const double held = signed_position_size();
            if (held != sign * 1.5) {
                std::cerr << "FAIL " << side() << " bar " << last_bar << ": position after X "
                          << held << '/' << sign * 1.5 << '\n';
                ok = false;
            }
            if (sign * held > 0) {
                strategy_order("C", !buy, std::abs(held), missing, missing, "", 0, "C" + tag);
            } else {
                strategy_order("z", buy, 1);
                strategy_order("Z", !buy, 1);
            }
        }
        if (k == 4) {
            check_closed("C", 0.5, "B", 1);
            if (signed_position_size() != 0 || physical_position().lot_count != 0) {
                std::cerr << "FAIL " << side() << " bar " << last_bar << ": cleanup position "
                          << signed_position_size() << "/0, lots " << physical_position().lot_count << "/0\n";
                ok = false;
            }
            ++finished;
        }
    }

    bool play() {
        Bar bars[5 * cycles];
        for (int i = 0; i < 5 * cycles; ++i) {
            // Distinct fills for A and B. Only bar 3 reaches X, on a move.
            const double p = i % 5 < 2 ? 100 : 100 + sign;
            const double reach = i % 5 == 3 ? 12 * tick : 0;
            bars[i] = {p, p + (buy ? reach : 0), p - (buy ? 0 : reach), p, 1000,
                       1'765'375'200'000LL + i * 900'000LL};
        }
        run(bars, 5 * cycles, "15", "15");
        if (!last_error().empty() || last_run_status() != 0 || finished != cycles) {
            std::cerr << "NOT COMPARED " << side() << ": cycles " << finished << '/' << cycles
                      << ", status " << last_run_status() << "/0, error '" << last_error() << "'/''\n";
            return false;
        }
        return ok;
    }

private:
    const char* side() const { return buy ? "long" : "short"; }

    void check_open(double a, double b) {
        const auto count = physical_position().lot_count;
        if (count != 2) {
            std::cerr << "NOT COMPARED " << side() << " bar " << last_bar << ": open lots "
                      << count << "/2\n";
            ok = false;
            return;
        }
        if (open_trade_entry_id(0) != "A" || open_trade_size(0) != sign * a
            || open_trade_entry_id(1) != "B" || open_trade_size(1) != sign * b) {
            std::cerr << "FAIL " << side() << " bar " << last_bar << ": open "
                      << open_trade_entry_id(0) << ':' << open_trade_size(0) << ','
                      << open_trade_entry_id(1) << ':' << open_trade_size(1)
                      << " expected A:" << sign * a << ",B:" << sign * b << '\n';
            ok = false;
        }
    }

    void check_closed(const char* exit, double first, const char* second_id, double second) {
        const int start = 4 * finished + (last_bar % 5 == 4 ? 2 : 0);
        if (trade_count() != start + 2) {
            std::cerr << "NOT COMPARED " << side() << " bar " << last_bar << ": closed rows "
                      << trade_count() << '/' << start + 2 << " after " << exit << '\n';
            ok = false;
            return;
        }
        for (int i = 0; i < 2; ++i) {
            const auto row = get_trade(start + i);
            const auto id = i ? second_id : "A";
            const double units = i ? second : first;
            if (row.entry_id != id || row.exit_id != exit || row.qty != units
                || row.is_long != buy || row.exit_bar_index != last_bar) {
                std::cerr << "FAIL " << side() << " row " << start + i << ": "
                          << row.entry_id << " -> " << row.exit_id << " qty " << row.qty
                          << " bar " << row.exit_bar_index << " expected " << id << " -> "
                          << exit << " qty " << units << " bar " << last_bar << '\n';
                ok = false;
            }
        }
    }

    const bool buy;
    const int sign;
    bool active = false, ok = true;
    int finished = 0;
};
} // namespace

int main() {
    const bool long_ok = Probe(true).play();
    const bool short_ok = Probe(false).play();
    return long_ok && short_ok ? 0 : 1;
}

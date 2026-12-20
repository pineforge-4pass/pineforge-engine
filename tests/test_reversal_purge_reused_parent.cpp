#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
constexpr double na_price = std::numeric_limits<double>::quiet_NaN();
constexpr int bar_count = 6;

class ReusedParentHost final : public source::PineStrategyHost {
public:
    ReusedParentHost() {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
    }

    void on_source_bar(const Bar&) override {
        ++callbacks;
        last_position = live_position_size();
        const int index = pine_bar_index();
        saw_last = index == bar_count - 1;
        switch (index) {
        case 0: strategy_entry("P", true, na_price, na_price, 2.0); break;
        case 1: strategy_close_all(); break;
        case 2: strategy_entry("A", true, na_price, na_price, 1.0); break;
        case 3:
            // All bars span 99..101: neither the short limit nor its exits can fill.
            strategy_entry("P", false, 110.0, na_price, 1.0);
            strategy_exit("PB", "P", 90.0, 120.0);
            break;
        case 4:
            before_x = pending();
            strategy_entry("X", false, na_price, na_price, 1.0);
            break;
        }
    }

    static int compare(const ReusedParentHost* host) {
        bool setup_ok = true;
        const auto observed = [&](const char* missing, const char* label,
                                  const auto& expected, auto read) {
            if (missing) {
                std::cerr << "NOT COMPARED " << label << ": " << missing << '\n';
            } else {
                try {
                    const auto actual = read();
                    const bool match = actual == expected;
                    (match ? std::cout : std::cerr) << (match ? "PASS " : "NOT COMPARED ")
                        << label << ": expected " << expected << ", got " << actual << '\n';
                    if (match) return true;
                } catch (const std::exception& error) {
                    std::cerr << "NOT COMPARED " << label << ": " << error.what() << '\n';
                }
            }
            setup_ok = false;
            return false;
        };

        const char* missing_run = host ? nullptr : "run did not return";
        const bool clean = observed(missing_run, "run error", "\"\"",
                                    [&] { return '"' + host->last_error() + '"'; });
        const bool success = observed(missing_run, "run status", 0,
                                      [&] { return host->last_run_status(); });
        const char* run_error = clean && success ? nullptr : "run did not complete successfully";
        observed(run_error, "bar callbacks", bar_count, [&] { return host->callbacks; });
        const auto lots = run_error ? 0u : host->closed_trade_count();
        observed(run_error, "closed lots", 2u, [&] { return lots; });

        Trade old{}, reversed{};
        const bool first_p = observed(lots > 0 ? nullptr : "first closed lot unavailable",
                                      "first closed entry", "P", [&] {
            old = host->get_trade(0);
            return old.entry_id;
        });
        const char* p = first_p ? nullptr : "first closed entry P unavailable";
        observed(p, "historical P was long", true, [&] { return old.is_long; });
        observed(p, "historical P units", 2.0, [&] { return old.qty; });
        observed(p, "historical P entry bar", 0, [&] { return old.entry_bar_index; });
        observed(p, "historical P exit bar", 1, [&] { return old.exit_bar_index; });

        const bool pair = observed(run_error, "pending rows before X", 2,
                                   [&] { return host->before_x.rows; });
        const bool copied = observed(pair ? nullptr : "expected P and PB before X",
                                     "pending copy errors before X", 0,
                                     [&] { return host->before_x.copy_errors; });
        const char* before = copied ? nullptr : "pending projection unavailable";
        observed(before, "working short P limits at 110 before X", 1,
                 [&] { return host->before_x.parents; });
        observed(before, "waiting PB brackets from P at 90/120 before X", 1,
                 [&] { return host->before_x.brackets; });

        const bool second_a = observed(lots > 1 ? nullptr : "second closed lot unavailable",
                                       "lot closed by the reversal", "A", [&] {
            reversed = host->get_trade(1);
            return reversed.entry_id;
        });
        const char* a = second_a ? nullptr : "second closed entry A unavailable";
        observed(a, "side of A was long", true, [&] { return reversed.is_long; });
        observed(a, "A entry bar", 2, [&] { return reversed.entry_bar_index; });
        observed(a, "A exit bar", 4, [&] { return reversed.exit_bar_index; });
        observed(a, "reversing entry", "X", [&] { return reversed.exit_id; });
        const bool filled = observed(run_error, "X fills", 1, [&] { return host->x_fills; });
        const char* x = filled ? nullptr : "one X fill required";
        observed(x, "units X closed", 1.0, [&] { return host->x_closed; });
        observed(x, "signed units X opened", -1.0, [&] { return host->x_opened; });
        observed(!run_error && host->saw_last ? nullptr : "final bar callback unavailable",
                 "last position", -1.0, [&] { return host->last_position; });
        observed(x, "pending copy errors after X", 0, [&] { return host->after_x.copy_errors; });

        if (!setup_ok) {
            std::cerr << "NOT COMPARED P and waiting PB after X: fixture prerequisites failed\n";
            return 2;
        }
        const auto& after = host->after_x;
        const bool survived = after.rows == 2 && after.parents == 1 && after.brackets == 1;
        (survived ? std::cout : std::cerr) << (survived ? "PASS" : "FAIL")
            << " after X (rows, short P at 110, waiting PB from P at 90/120): expected 2, 1, 1; got "
            << after.rows << ", " << after.parents << ", " << after.brackets << '\n';
        return survived ? 0 : 1;
    }

private:
    struct Pending {
        int rows = -1, copy_errors = 0, parents = 0, brackets = 0;
    };

    Pending pending() const {
        Pending result;
        const auto& view = pending_intent_view();
        result.rows = view.size();
        for (int i = 0; i < result.rows; ++i) {
            pf_pending_order_v1_t row{};
            if (view.copy_v1(i, &row) != 0) {
                ++result.copy_errors;
                continue;
            }
            // Rule 4, derived, not measured: P sells one plus A's one at the call.
            if (row.type == 1 && std::string(row.id) == "P" && !row.is_long && row.qty == 2.0
                && row.limit_price == 110.0 && std::isnan(row.stop_price))
                ++result.parents;
            // Rules 9 and 15: without an open P, both prices belong to one
            // waiting call. It has no lot quantity and survives the turn.
            if (row.type == 2 && std::string(row.id) == "PB" && std::string(row.from_entry) == "P"
                && std::isnan(row.qty) && row.limit_price == 90.0 && row.stop_price == 120.0)
                ++result.brackets;
        }
        return result;
    }

    // The host delivers this callback after the adapter processes X's fill.
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label != "X") return;
        ++x_fills;
        x_closed = event.closed_units;
        x_opened = event.opened_units;
        after_x = pending();
    }

    Pending before_x, after_x;
    int callbacks = 0, x_fills = 0;
    double x_closed = na_price, x_opened = na_price, last_position = na_price;
    bool saw_last = false;
};
} // namespace

int main() {
    try {
        std::array<Bar, bar_count> bars{};
        for (int i = 0; i < bar_count; ++i)
            bars[i] = {100.0, 101.0, 99.0, 100.0, 1000.0, 1704067200000LL + i * 60000LL};
        ReusedParentHost host;
        host.run(bars.data(), bar_count);
        return ReusedParentHost::compare(&host);
    } catch (const std::exception& error) {
        std::cerr << "NOT COMPARED run: expected completed run, got exception: " << error.what() << '\n';
        return ReusedParentHost::compare(nullptr);
    }
}

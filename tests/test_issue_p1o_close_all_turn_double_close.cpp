#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = 1'766'361'600'000;
using Fills = std::vector<std::pair<std::string, double>>;

class Probe final : public source::PineStrategyHost {
public:
    Probe(bool base_long, bool extra_closes) : base_long_(base_long), extra_closes_(extra_closes) {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.close_entries_rule_any = false;
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp == start)
            strategy_entry("base", base_long_, omitted, omitted, omitted, "base");
        if (bar.timestamp != start + 60 * minute) return;

        // Generated close_all is an unsized close with an empty id.
        strategy_close("", "all", omitted, omitted, false);
        strategy_entry("turn", !base_long_, omitted, omitted, omitted, "turn");
        if (extra_closes_) {
            strategy_close("base", "c1", omitted, omitted, false, 1);
            strategy_close("base", "c2", omitted, omitted, false, 2);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.emplace_back(fill.request().comment, fill.filled_working);
    }

    Fills fills;

private:
    bool base_long_;
    bool extra_closes_;
};

double turn_size(const std::vector<Bar>& bars, const std::string& tf, bool base_long, bool extra) {
    Probe host(base_long, extra);
    host.run(bars.data(), static_cast<int>(bars.size()), tf, tf, false);
    const auto side = base_long ? "long" : "short";
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.trade_count() != 1 || host.report_trade_count() != 2) {
        std::cerr << tf << "m " << side << " extra closes=" << extra
                  << ": expected one closed and one open trade, got closed=" << host.trade_count()
                  << " total=" << host.report_trade_count() << " status=" << host.last_run_status()
                  << " error=" << host.last_error() << '\n';
        return omitted;
    }

    const auto base = host.get_trade(0);
    const auto turn = host.get_report_trade(1);
    // The batch closes the base exactly once. The entire turn transaction opens its own lot.
    if (host.fills != Fills{{"base", 1}, {"all", 1}, {"turn", turn.qty}}
        || base.entry_id != "base" || base.is_long != base_long || base.exit_comment != "all"
        || turn.entry_id != "turn" || turn.is_long == base_long || !turn.open_at_end) {
        std::cerr << tf << "m " << side << " extra closes=" << extra << ": "
                  << base.entry_id << " -> " << base.exit_comment << ", open=" << turn.entry_id
                  << " qty=" << turn.qty << "; fills:";
        for (const auto& [name, qty] : host.fills) std::cerr << ' ' << name << '=' << qty;
        std::cerr << '\n';
        return omitted;
    }
    return turn.qty;
}
} // namespace

int main() {
    bool ok = true;
    for (int minutes : {15, 1}) {
        const auto tf = std::to_string(minutes);
        std::vector<Bar> bars;
        // Stop after the next open, before the separate cleanup calculation.
        for (int i = 0; i <= 60 + minutes; i += minutes)
            bars.push_back({1, 1, 1, 1, 1, start + i * minute});
        for (bool base_long : {true, false}) {
            const double with_closes = turn_size(bars, tf, base_long, true);
            const double reference = turn_size(bars, tf, base_long, false);
            // Turn size equals the reference: recorded on TradingView 2025-12-22, 15m and 1m
            // (captures cap-p1ok0..cap-p1ok3, as-served sha256 272cce4a / 0a2d2058 / a808b17f / 6b498609).
            // One unit: derived from recorded rules 6, 4, 7 with the fixed default of one.
            if (with_closes != reference || reference != 1) {
                std::cerr << tf << "m " << (base_long ? "long" : "short")
                          << ": expected both turns to be 1; two closes=" << with_closes
                          << " reference=" << reference << '\n';
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
}

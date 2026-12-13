#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
// The low is nearer the open than the high, so the path visits it first.
constexpr Bar path{100, 105, 98, 101, 1, 120'000};

struct Fill {
    std::string label;
    bool liquidation;
    int bar;
    double price;
    double units;
};

class Book final : public source::PineStrategyHost {
public:
    Book(double capital, bool at_close) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.process_orders_on_close = at_close;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 10;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("seed", false, market, market, 10);
        } else if (sent == 0 && signed_position_size() < 0) {
            sent = -signed_position_size();
            fills_at_send = fills.size();
            strategy_order("follow", true, sent);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label,
                         fill.definition->origin == native_order::RequestOrigin::KernelLiquidation,
                         fill.interval_index(), fill.resolved_price, fill.filled_working});
    }

    std::vector<Fill> fills;
    std::size_t fills_at_send = 0;
    double sent = 0;
};

bool check(const char* name, double seed, double capital, bool at_close,
           std::size_t fills_at_send, double follow_price, double units) {
    const Bar bars[] = {{seed, seed, seed, seed, 1, 60'000}, path};
    Book book(capital, at_close);
    book.run(bars, 2, "1", "1");
    if (book.last_run_status() || !book.last_error().empty()
        || book.script_bars_processed() != 2 || book.fills.size() != 3) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/2, fills %zu/3\n",
                     name, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), book.fills.size());
        return false;
    }
    const auto& first = book.fills[0];
    const int entry_bar = at_close ? 0 : 1;
    const double entry_price = at_close ? seed : path.open;
    if (first.label != "seed" || first.bar != entry_bar || first.price != entry_price || first.units != 10) {
        std::fprintf(stderr, "%s NOT COMPARED: entry %s/seed, bar %d/%d, price %g/%g, units %g/10\n",
                     name, first.label.c_str(), first.bar, entry_bar, first.price, entry_price, first.units);
        return false;
    }
    const auto& call = book.fills[1];
    const auto& follow = book.fills[2];
    if (!call.liquidation || call.bar != 1 || call.price != path.open || call.units != 1
        || book.fills_at_send != fills_at_send || book.sent != units
        || follow.label != "follow" || follow.bar != 1 || follow.price != follow_price
        || follow.units != units) {
        std::fprintf(stderr, "%s FAIL: call second %d/1 bar %d/1 price %g/%g units %g/1; "
                     "sent after %zu/%zu fills, units %g/%g; third %s/follow bar %d/1 "
                     "price %g/%g units %g/%g\n", name, int(call.liquidation), call.bar,
                     call.price, path.open, call.units, book.fills_at_send, fills_at_send,
                     book.sent, units, follow.label.c_str(), follow.bar, follow.price,
                     follow_price, follow.units, units);
        return false;
    }
    return true;
}
} // namespace

int main() {
    // The fee leaves 1015 against 1020 at the close. The gap alone would cure the shortage.
    // Recorded on TradingView: a waiting call fills at the open and the order sent on its fill fills at that open.
    bool ok = check("before open", 102, 1025, true, 2, path.open, 9);
    // The close has 995 against 980. The gap leaves 975 against 1000.
    // Recorded on TradingView: a call found at the open fills there and its follow-on fills at the first extreme.
    ok &= check("open look", 98, 1005, true, 2, path.low, 9);
    // The sale fits at the open before its fee. The buy covers nine and opens one.
    // Recorded on TradingView: after an opening fill causes a call, both buys fill at the open, call first, with the script's pre-call size.
    ok &= check("opening fee", 100, 1005, false, 1, path.open, 10);
    return ok ? 0 : 1;
}

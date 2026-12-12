#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double start = 1100;
constexpr double tick = 0.01;

enum class Kind { Stop, Limit };

struct Case {
    const char* name;
    bool buy;
    Kind kind;
    double level;
    double capital;
    double units;
    int slippage;
    bool opens;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Case& c) : c_(c) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = c.capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = c.slippage;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 0.0001);
        set_margin_call_enabled(true);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 1) return;
        strategy_entry("entry", c_.buy, c_.kind == Kind::Limit ? c_.level : none,
                       c_.kind == Kind::Stop ? c_.level : none, c_.units);
        waiting = pending_order_count();
    }

    int waiting = -1;

private:
    const Case c_;
};

std::vector<Bar> bars(const Case& c) {
    const bool above = c.level > start;
    // Reach the level from one side. A limit's bar turns back there.
    const double past = c.kind == Kind::Limit ? c.level : c.level + (above ? 1 : -1);
    const double back = above ? start - 2 : start + 2;
    const double end = c.kind == Kind::Limit ? back : past;
    const double next = end + (c.buy ? 4 : -4);
    std::vector<Bar> out;
    const auto add = [&](double open, double high, double low, double close) {
        out.push_back({open, high, low, close, 1,
                       static_cast<std::int64_t>(out.size() + 1) * 900'000});
    };
    for (int i = 0; i < 3; ++i) add(start, start, start, start);
    add(start, above ? past : back, above ? back : past, end);
    add(end, std::fmax(end, next), std::fmin(end, next), next);
    // Last, a long fall. A full long stays covered, a short gains.
    add(next, next, start - 20, start - 20);
    return out;
}

bool check(const Case& c) {
    Book book(c);
    const auto feed = bars(c);
    const int count = static_cast<int>(feed.size());
    book.run(feed.data(), count, "15", "15", false);
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != count || book.waiting < 0) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d, "
                     "orders after the call %d\n", c.name, book.last_run_status(),
                     book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), count, book.waiting);
        return false;
    }
    const int want = c.opens;
    if (book.waiting != want || book.report_trade_count() != want || book.trade_count() != 0) {
        std::fprintf(stderr, "%s FAIL: orders after the call %d/%d, trades %d/%d, closed %d/0; "
                     "trade details NOT COMPARED\n", c.name, book.waiting, want,
                     book.report_trade_count(), want, book.trade_count());
        return false;
    }
    if (!c.opens) return true;
    const Trade trade = book.get_report_trade(0);
    if (trade.is_long == c.buy && trade.qty == c.units && trade.entry_bar_index == 3
        && std::fabs(trade.entry_price - c.level) < tick / 1000 && trade.open_at_end) return true;
    std::fprintf(stderr, "%s FAIL: side %d/%d, units %.17g/%.17g, bar %d/3, price %.17g/%.17g, "
                 "open at the end %d/1\n", c.name, int(trade.is_long), int(c.buy), trade.qty,
                 c.units, trade.entry_bar_index, trade.entry_price, c.level,
                 int(trade.open_at_end));
    return false;
}
} // namespace

int main() {
    // TradingView has recorded an all-in buy stop that fills at its level with
    // no margin call after it. These prices and sizes are invented, so every
    // row is derived, not measured.
    // The level is the script's own number. For 1103.36 ticks times the tick
    // size is one binary step higher, and for 1104 it isn't. The capital pays
    // the units at that level, plus less than its tenth digit.
    static_assert(110336 * tick > 1103.36 && 110400 * tick == 1104);
    const Case cases[] = {
        {"buy stop", true, Kind::Stop, 1103.36, 5516.8000002, 5, 0, true},
        {"buy stop, other size", true, Kind::Stop, 1103.36, 7723.5200002, 7, 0, true},
        {"sell limit", false, Kind::Limit, 1103.36, 5516.8000002, 5, 0, true},
        {"buy stop, equal product", true, Kind::Stop, 1104, 5520.0000002, 5, 0, true},
        // Below the close the same size already costs too much at the call.
        {"sell stop", false, Kind::Stop, 1096.36, 5481.8000002, 5, 0, false},
        {"buy limit", true, Kind::Limit, 1096.36, 5481.8000002, 5, 0, false},
        // The tie must stay a limit: one more lot, or a slipped price, is too much.
        {"buy stop, one lot more", true, Kind::Stop, 1103.36, 5516.8000002, 5.0001, 0, false},
        {"buy stop, one tick worse", true, Kind::Stop, 1103.36, 5516.8000002, 5, 1, false},
    };
    bool ok = true;
    for (const auto& c : cases) ok &= check(c);
    return ok ? 0 : 1;
}

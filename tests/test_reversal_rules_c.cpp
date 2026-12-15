#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::string_view off{};
constexpr char margin_call[] = "Margin call";

class Book final : public source::PineStrategyHost {
public:
    using Orders = void (*)(Book&, int);

    Book(const source::PineStrategyConfig& config, Orders orders, double tick, double point)
        : orders_(orders) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(point);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        orders_(*this, pine_bar_index());
    }

    const auto& order_run() const { return source::OrderLinkTest::active(link_); }

    struct Liquidation {
        double mark, units, position_before, position_after;
    };
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        // Each notification sees the position after this fill, before the next one.
        const double after = live_position_size();
        if (fill.definition && fill.definition->origin == native_order::RequestOrigin::KernelLiquidation)
            liquidations.push_back({fill.resolved_price, fill.filled_working, last_position_, after});
        last_position_ = after;
    }

    void market(const char* id, bool buy, double units = omitted) {
        strategy_entry(id, buy, omitted, omitted, units);
    }
    void buy_stop(const char* id, double level, double units) {
        strategy_entry(id, true, omitted, level, units);
    }
    void at_signal() {
        before = live_position_size();
        ++signals;
    }
    std::size_t lots() const { return pyramid_entries_.size(); }
    std::int64_t sub_bars() const { return diag_magnifier_sub_bars_processed_; }
    using BacktestEngine::open_trade_entry_id;
    using BacktestEngine::open_trade_entry_price;
    using BacktestEngine::open_trade_size;
    using source::PineStrategyHost::closed_trade_exit_id;
    using source::PineStrategyHost::open_trade_entry_bar_index;

    double before = omitted;
    int signals = 0;
    double initial_at_submit = omitted;
    double maintenance_at_submit = omitted;
    double working_at_submit = omitted;
    std::vector<Liquidation> liquidations;

private:
    Orders orders_;
    double last_position_ = 0;
};

source::PineStrategyConfig fixed(double capital, double fee_per_unit = 0.0) {
    source::PineStrategyConfig config;
    config.initial_capital = capital;
    config.margin_long = config.margin_short = 100.0;
    config.process_orders_on_close = false;
    config.calc_on_order_fills = false;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 1.0;
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
    config.commission_value = fee_per_unit;
    return config;
}

source::PineStrategyConfig equity_size(double capital) {
    auto config = fixed(capital);
    config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    config.default_qty_value = 100.0;
    return config;
}

struct Candle {
    double open, high, low, close;
};
constexpr Candle level(double price) { return {price, price, price, price}; }

struct Closed {
    const char* entry;
    const char* exit;
    double units;  // Signed in the direction of the entry.
    int entry_bar, exit_bar;
    double entry_price, exit_price;
    const char* exit_comment = nullptr;
};
struct Open {
    const char* id = "";
    double units = 0.0;
    int bar = -1;
    double price = 0.0;
};

enum class Result { Match, Difference, NotCompared };

Result compare(std::string_view name, const source::PineStrategyConfig& config,
               Book::Orders orders, std::initializer_list<Candle> chart,
               double held, std::initializer_list<Closed> closed, Open open = {},
               double tick = 1.0, double point = 1.0, bool magnify = false,
               bool daily = false) {
    const std::int64_t period = daily ? 86'400'000 : 900'000;
    const char* chart_tf = daily ? "D" : "15";
    std::vector<Bar> bars;
    const auto append = [&](Candle c, std::int64_t time, double volume) {
        bars.push_back({c.open, c.high, c.low, c.close, volume, time});
    };
    std::int64_t time = 4 * period;
    for (const Candle c : chart) {
        if (magnify) {
            // These three bars aggregate to the same candle at chart resolution.
            append(level(c.open), time, 1.0);
            append(c, time + period / 3, 1.0);
            append(level(c.close), time + 2 * period / 3, 1.0);
        } else {
            append(c, time, 3.0);
        }
        time += period;
    }
    Book book(config, orders, tick, point);
    book.run(bars.data(), static_cast<int>(bars.size()),
             magnify ? (daily ? "480" : "5") : chart_tf, chart_tf, magnify);
    const std::string context = std::string(name) + (magnify ? " (magnifier on)" : "");
    const char* row = context.c_str();
    const auto expected_sub_bars = magnify ? 3 * static_cast<std::int64_t>(chart.size()) : 0;
    if (book.sub_bars() != expected_sub_bars) {
        std::fprintf(stderr, "%s: NOT COMPARED: magnifier sub-bars %lld expected %lld\n",
                     row, static_cast<long long>(book.sub_bars()),
                     static_cast<long long>(expected_sub_bars));
        return Result::NotCompared;
    }
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != static_cast<std::int64_t>(chart.size())
        || book.signals != 1 || book.before != held) {
        std::fprintf(stderr, "%s: NOT COMPARED: status %d expected 0; error '%s' expected ''; "
                     "chart bars %lld expected %zu; signals %d expected 1; held %g expected %g\n",
                     row, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), chart.size(),
                     book.signals, book.before, held);
        return Result::NotCompared;
    }

    const int count = book.trade_count();
    if (count != static_cast<int>(closed.size())) {
        std::fprintf(stderr, "%s: closed trade count differs: got %d, expected %zu\n",
                     row, count, closed.size());
        return Result::Difference;
    }
    int i = 0;
    for (const Closed& want : closed) {
        const Trade trade = book.get_trade(i);
        const std::string exit = !want.exit_comment && trade.exit_comment == margin_call
            ? margin_call : book.closed_trade_exit_id(i);
        const double units = trade.is_long ? trade.qty : -trade.qty;
        if (trade.entry_id != want.entry || exit != want.exit || units != want.units
            || (want.exit_comment && trade.exit_comment != want.exit_comment)
            || trade.entry_bar_index != want.entry_bar || trade.exit_bar_index != want.exit_bar
            || trade.entry_price != want.entry_price || trade.exit_price != want.exit_price
            || (want.entry_bar == want.exit_bar && want.entry_price == want.exit_price
                && trade.entry_time != trade.exit_time)) {
            std::fprintf(stderr, "%s: trade %d: %s -> %s (%s), %g units, bars %d/%d, prices %.17g/%.17g, "
                         "times %lld/%lld; expected %s -> %s, %g units, bars %d/%d, prices %.17g/%.17g\n",
                         row, i, trade.entry_id.c_str(), exit.c_str(), trade.exit_comment.c_str(), units,
                         trade.entry_bar_index, trade.exit_bar_index, trade.entry_price, trade.exit_price,
                         static_cast<long long>(trade.entry_time), static_cast<long long>(trade.exit_time),
                         want.entry, want.exit, want.units, want.entry_bar, want.exit_bar,
                         want.entry_price, want.exit_price);
            return Result::Difference;
        }
        ++i;
    }
    const std::size_t lots = open.units == 0.0 ? 0 : 1;
    if (book.live_position_size() != open.units || book.lots() != lots) {
        std::fprintf(stderr, "%s: end position %g expected %g; open lots %zu expected %zu\n",
                     row, book.live_position_size(), open.units, book.lots(), lots);
        return Result::Difference;
    }
    if (lots && (book.open_trade_entry_id(0) != open.id || book.open_trade_size(0) != open.units
                 || book.open_trade_entry_bar_index(0) != open.bar
                 || book.open_trade_entry_price(0) != open.price)) {
        std::fprintf(stderr, "%s: remaining lot %s, %g units from bar %d at %.17g; "
                     "expected %s, %g units from bar %d at %.17g\n",
                     row, book.open_trade_entry_id(0).c_str(), book.open_trade_size(0),
                     book.open_trade_entry_bar_index(0), book.open_trade_entry_price(0),
                     open.id, open.units, open.bar, open.price);
        return Result::Difference;
    }
    return Result::Match;
}

// #1525 2026-12-09: the stop costs 648, or 651 with the new units' fee.
// Starting capital covers both. The funds check uses sending equity (638,
// after the short's entry fee and loss) and excludes the new units' fee.
// partial: checks only that no trade closes and the original short stays open.
Result unfunded_stop_keeps_short(std::string_view row) {
    constexpr double entry = 48, send = 50, stop = 54, held = 8, asked = 12;
    constexpr double capital = 656, fee = 0.25;
    constexpr double send_equity = capital - held * fee - held * (send - entry);
    static_assert(send_equity < asked * stop && capital > asked * (stop + fee));
    return compare(row, fixed(capital, fee), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.buy_stop("turn", stop, asked); }
        if (i == 2) b.strategy_cancel("turn");
    }, {level(entry), {entry, send, entry, send}, {send, stop + 1, send, stop}},
    -held, {}, {"held", -held, 1, entry});
}

// #1525 2026-12-09: sending equity is 4692. The funds check excludes the
// new units' fee: 4680 fits, though 4702.5 would not. After the fill the
// short's loss and the fees leave more than a unit of margin missing.
Result funded_stop_opens_before_call(std::string_view row) {
    constexpr double send = 48, stop = 52, high = 54, held = 75, asked = 90, fee = 0.25;
    constexpr double capital = asked * stop + held * fee + 12;
    constexpr double missing_cash = held * (stop - send) + (2 * held + asked) * fee
                                  + asked * stop - capital;
    constexpr int called = 4 * static_cast<int>(missing_cash / high);
    static_assert(called > 1 && called < asked);
    return compare(row, fixed(capital, fee), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.buy_stop("turn", stop, asked); }
    }, {level(send), level(send), {send, high, send, high}}, -held,
    {{"held", "turn", -held, 1, 2, send, stop}, {"turn", margin_call, called, 2, 2, stop, high}},
    {"turn", asked - called, 2, stop});
}

Result default_turn_exceeds_paid_equity(std::string_view row) {
    constexpr double send = 25, next = 21, held = 3, asked = 11, fee = 1;
    constexpr double capital = asked * send, equity = capital - held * fee;
    auto config = fixed(capital, fee);
    config.default_qty_value = asked;
    // Derived, not measured: the paid fee leaves room only to close, even if the next open is cheaper.
    static_assert(asked * send > equity && asked * next < equity);
    return compare(row, config, [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.market("turn", true); }
    }, {level(send), level(send), level(next)}, -held,
    {{"held", "turn", -held, 1, 2, send, next}});
}

Result explicit_turn_exceeds_marked_equity(std::string_view row) {
    constexpr double entry = 36, send = 32, next = 26, held = 4, asked = 9, capital = 300;
    constexpr double equity = capital + held * (send - entry);
    // Derived, not measured: the held loss leaves only the close at submit; a gap cannot restore the sale.
    static_assert(asked * send <= capital && asked * send > equity && asked * next < equity);
    return compare(row, fixed(capital), [](Book& b, int i) {
        if (i == 0) b.market("held", true, held);
        if (i == 1) { b.at_signal(); b.market("turn", false, asked); }
    }, {level(entry), {entry, entry, send, send}, level(next)}, held,
    {{"held", "turn", held, 1, 2, entry, next}});
}

// #1234 2026-12-03: an explicit market reversal is too large at submission. Even a
// cheaper next open that could fund the order fills only its closing leg.
Result unfunded_market_turn_only_closes(std::string_view row) {
    constexpr double send = 45, next = 37, held = 3, asked = 18, point = 2;
    return compare(row, fixed(1460), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.market("turn", true, asked); }
    }, {level(send), level(send), level(next)}, -held,
    {{"held", "turn", -held, 1, 2, send, next}}, {}, 1, point);
}

// #1528 2026-12-09: fixed whole units pass at the sending close. The gap and the
// commission leave less than a unit missing after the market turn fills.
Result funded_market_turn_is_cut_at_open(std::string_view row) {
    constexpr double send = 48, next = 50, held = 8, asked = 20;
    return compare(row, fixed(1010, 0.25), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.market("turn", true, asked); }
    }, {level(send), level(send), level(next)}, -held,
    {{"held", "turn", -held, 1, 2, send, next}, {"turn", margin_call, 1, 2, 2, next, next}},
    {"turn", asked - 1, 2, next});
}

// #139 2026-07-25: the gap takes the order over budget by less than a lot.
// partial: checks only that no trade closes and the original long stays open.
Result gap_short_by_less_than_one_lot(std::string_view row) {
    constexpr double send = 48, next = 49, held = 12;
    return compare(row, equity_size(held * send + 3), [](Book& b, int i) {
        if (i == 0) b.market("held", true);
        if (i == 1) { b.at_signal(); b.market("turn", false); }
    }, {level(send), level(send), level(next)}, held, {}, {"held", held, 1, send});
}

// #1489 2026-12-08: the named close and whole close follow the entry on the same bar.
// The unaffordable gap keeps the old lot; a later, funded turn takes it.
Result gap_refuses_entry_and_both_closes(std::string_view row) {
    constexpr double send = 48, gap = 54, held = 12;
    return compare(row, equity_size(held * send + 3), [](Book& b, int i) {
        if (i == 0) b.market("held", true);
        if (i == 1) {
            b.at_signal();
            b.market("turn", false);
            b.strategy_close("held");
            b.strategy_close_all();
        }
        if (i == 3) b.market("later", false);
    }, {level(send), level(send), level(gap), level(send), level(send)}, held,
    {{"held", "later", held, 1, 4, send, send}}, {"later", -held, 4, send});
}

// #1234 2026-12-03: a percent-sized reversal fits at the sending close but not at the fill.
// partial: checks only that no trade closes and the original short stays open.
Result gapped_percent_turn_keeps_short(std::string_view row) {
    constexpr double first = 52, send = 48, next = 50, held = 3;
    return compare(row, equity_size(756), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 2) { b.at_signal(); b.market("turn", true); }
    }, {level(first), level(first), level(send), level(next)}, -held,
    {}, {"held", -held, 1, first});
}

// #132 2026-07-22: the default all-in turn fits the equity at the last close.
// The old short's loss at the new open puts the new long just under margin.
Result percent_turn_loses_one_new_unit(std::string_view row) {
    constexpr double send = 64, tick = 1.0 / 1024, next = send + tick, held = 16;
    constexpr double capital = held * (2 * next - send) - tick;
    return compare(row, equity_size(capital), [](Book& b, int i) {
        if (i == 0) b.market("held", false);
        if (i == 1) { b.at_signal(); b.market("turn", true); }
    }, {level(send), level(send), level(next)}, -held,
    {{"held", "turn", -held, 1, 2, send, next}, {"turn", margin_call, 1, 2, 2, next, next}},
    {"turn", held - 1, 2, next}, tick);
}

// #1529 2026-12-09: the buy stop is sent twice, each time above budget.
// partial: checks only that both reaches leave no closed trade or open lot.
Result repeated_unfunded_stop_stays_flat(std::string_view row) {
    constexpr double send = 34, stop = 38, asked = 17;
    return compare(row, fixed(asked * stop - 11, 0.5), [](Book& b, int i) {
        if (i == 0) b.at_signal();
        if (i <= 1) b.buy_stop("buy", stop, asked);
    }, {level(send), {send, stop + 1, send, send}, {send, stop + 1, send, send}}, 0, {});
}

// #345 2026-10-05: rounding the per-unit budget puts it below the slipped tick.
// partial: checks only that no trade closes or opens.
Result slipped_tick_above_rounded_budget(std::string_view row) {
    constexpr double tick = 1e-9, send = 32, next = send, units = 8;
    auto config = fixed((send + 2 * tick) * units);
    config.slippage = 1;
    return compare(row, config, [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.market("buy", true, units); }
    }, {level(send - 2 * tick), level(next)}, 0, {}, {}, tick);
}

// TradingView, 2026-12-11: the reversal books one order fee. The margin
// check does not add back the share paid by the new long.
Result reversal_books_short_before_call(std::string_view row) {
    constexpr double price = 38, held = 8, asked = 24;
    auto config = fixed(935);
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = 16;
    return compare(row, config, [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.market("turn", true, asked); }
    }, {level(price), level(price), level(price)}, -held,
    {{"held", "turn", -held, 1, 2, price, price},
     // TradingView, 2026-12-11: a shortfall below one unit's price calls one unit.
     {"turn", margin_call, 1, 2, 2, price, price}},
    // TradingView, 2026-12-11: the new long keeps all but the called unit.
    {"turn", asked - 1, 2, price});
}

// TradingView, 2026-12-11: the buy stop fills at its level and is called at the high.
// The entry fee is already paid when the remaining whole shortfall is measured.
Result call_takes_four_times_whole_shortfall(std::string_view row) {
    constexpr double send = 39, stop = 42, high = 44, asked = 30, fee = 4;
    constexpr double capital = asked * stop + 8;
    constexpr int called = 4 * static_cast<int>((asked * (stop + fee) - capital) / high);
    static_assert(called == 8);
    return compare(row, fixed(capital, fee), [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.buy_stop("buy", stop, asked); }
    }, {level(send), {send, high, send, high}}, 0,
    {{"buy", "__margin_call__", called, 1, 1, stop, high, margin_call}}, {"buy", asked - called, 1, stop});
}

// TradingView, 2026-12-11: a deficit below one unit's price still calls one at the high.
Result buy_stop_called_at_fill_bar_high(std::string_view row) {
    constexpr double send = 33, stop = 36, high = 41, asked = 18;
    return compare(row, fixed(asked * stop + 3, 1), [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.buy_stop("buy", stop, asked); }
    }, {level(send), {send, high, send, stop + 1}}, 0,
    {{"buy", "__margin_call__", 1, 1, 1, stop, high, margin_call}}, {"buy", asked - 1, 1, stop});
}

// #1053 2026-11-26: the named close sells the first long. The turn sells the
// second and opens one short, with the magnifier off and with all 15 sub-bars.
Result close_then_turn_with_magnifier(std::string_view row) {
    constexpr double price = 46;
    auto config = fixed(4000);
    config.pyramiding = 3;
    auto orders = [](Book& b, int i) {
        if (i == 0) b.market("first", true);
        if (i == 1) b.market("second", true);
        if (i == 3) {
            b.at_signal();
            b.strategy_close("first");
            b.market("turn", false);
        }
    };
    Result both = Result::Match;
    for (bool magnify : {false, true}) {
        const Result result = compare(row, config, orders,
            {level(price), level(price + 1), level(price + 2), level(price + 3), level(price + 4)},
            2, {{"first", "Close entry(s) order first", 1, 1, 4, price + 1, price + 4},
                {"second", "turn", 1, 2, 4, price + 2, price + 4}},
            {"turn", -1, 4, price + 4}, 1, 1, magnify);
        if (result == Result::NotCompared) return result;
        if (result == Result::Difference) both = result;
    }
    return both;
}

// #1372 2026-12-06: a short opened by reversal, with no previous call, goes into
// the trade list as one full lot when its named close fills.
Result whole_close_books_one_short_trade(std::string_view row) {
    constexpr double price = 43, asked = 17;
    return compare(row, fixed(2500), [](Book& b, int i) {
        if (i == 0) b.market("first", true, 2);
        if (i == 1) b.market("held", false, asked);
        if (i == 2) { b.at_signal(); b.strategy_close("held"); }
    }, {level(price), level(price), level(price + 1), level(price + 2)}, -asked,
    {{"first", "held", 2, 1, 2, price, price + 1},
     {"held", "Close entry(s) order held", -asked, 2, 3, price + 1, price + 2}});
}

// TradingView, 2026-12-08: at one price the buy stop opens the lot and the
// sell limit then closes it.
Result lot_opens_and_ends_at_one_print(std::string_view row) {
    constexpr double send = 37, touch = 40;
    return compare(row, fixed(1800), [](Book& b, int i) {
        if (i == 0) {
            b.at_signal();
            b.strategy_entry("limit", false, touch, omitted, 1);
            b.buy_stop("stop", touch, 1);
        }
    }, {level(send), {send, touch + 1, send, touch}}, 0,
    {{"stop", "limit", 1, 1, 1, touch, touch}}, {}, 1, 1, true, true);
}

constexpr auto unfunded_stop_mark = off;
constexpr auto funded_stop_mark = off;
constexpr auto unfunded_market_mark = off;
constexpr auto funded_market_mark = off;
constexpr auto small_gap_mark = off;
constexpr auto both_closes_mark = off;
constexpr auto gapped_percent_mark = off;
constexpr auto one_unit_mark = off;
constexpr auto repeated_stop_mark = off;
constexpr auto slipped_tick_mark = off;
constexpr auto short_first_mark = off;
constexpr auto four_times_mark = off;
constexpr auto bar_high_mark = off;
constexpr auto magnifier_mark = off;
constexpr auto whole_close_mark = off;
constexpr auto one_print_mark = off;

struct Row {
    const char* name;
    Result (*check)(std::string_view);
    std::string_view mark;
};

Result covered_short_at_first_extreme(std::string_view row) {
    // A single whole-share lot, carried through an opening gap. The margin
    // missing at the open is worth less than one share, so one share is
    // bought, with slippage. The check after it, at that booked price, again
    // misses less than one share: a second call waits and trades at the next
    // point, the low.
    // expectation corrected: one call of 4 -> two calls of 1. Derived, not
    // measured: TradingView shows these checks and sizes for calls with
    // slippage; this case adds a commission. The old value had no reading.
    constexpr double capital = 3392, held = 50, send = 61, open = 64;
    constexpr double tick = 0.25, slip = 4 * tick, rate = 0.00025;
    constexpr double low = open - tick, high = open + 2 * tick;
    constexpr double entry = send - slip, first = open + slip, second = low + slip;
    constexpr double cash = capital - held * entry * rate;
    constexpr double at_open = cash + held * (entry - open);
    // The check after a bought lot leaves out that lot's own loss and fee.
    constexpr double after_first = cash + (held - 1) * (entry - first);
    constexpr double cash_after_first = cash + (entry - first) - first * rate;
    constexpr double cash_after_second = cash_after_first + (entry - second) - second * rate;
    static_assert(held * open > at_open && held * open - at_open < open);
    static_assert((held - 1) * first > after_first && (held - 1) * first - after_first < first);
    static_assert(cash_after_first + (held - 1) * (entry - low) > (held - 1) * low);
    static_assert(cash_after_second + (held - 2) * (entry - high) > (held - 2) * high);
    auto config = fixed(capital);
    config.process_orders_on_close = true;
    config.commission_type = static_cast<int>(CommissionType::PERCENT);
    config.commission_value = 100 * rate;
    config.slippage = 4;
    return compare(row, config, [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) b.at_signal();
    }, {level(send), level(send), {open, high, open - tick, open}}, -held,
    {{"held", margin_call, -1, 0, 2, entry, first}, {"held", margin_call, -1, 0, 2, entry, second}},
    {"held", 2 - held, 0, entry}, tick);
}

Result market_call_keeps_only_funded_flow(std::string_view row) {
    constexpr double capital = 600, send = 40, next = 25, held = 3, opening = 20;
    static_assert(opening * send > capital && opening * next < capital);
    const auto config = fixed(capital);
    Book book(config, [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i != 1) return;
        b.at_signal();
        b.strategy_order("cross", true, held + opening);
        b.working_at_submit = b.native_working_requests().size();
    }, 1, 1);
    const Bar bars[] = {{send, send, send, send, 1, 3600000},
                        {send, send, send, send, 1, 4500000},
                        {next, next, next, next, 1, 5400000}};
    book.run(bars, 3, "15", "15");
    // Derived from the recorded money test at the call.
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != 3 || book.signals != 1 || book.before != -held
        || config.margin_long != 100 || config.margin_short != 100) {
        std::fprintf(stderr, "%.*s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/3, "
                     "signals %d/1, position %g/%g, long margin %g/100, short margin %g/100\n",
                     static_cast<int>(row.size()), row.data(), book.last_run_status(),
                     book.last_error().c_str(), static_cast<long long>(book.script_bars_processed()),
                     book.signals, book.before, -held, config.margin_long, config.margin_short);
        return Result::NotCompared;
    }
    // Buying 23 against 3 short would leave 20 long at 40, costing 800 against 600.
    // Derived from the recorded money test at the call.
    if (book.working_at_submit != 0 || book.trade_count() != 0 || book.live_position_size() != -held) {
        std::fprintf(stderr, "at submit %g/0 orders; after the next open %d/0 trades and %g/%g units\n",
                     book.working_at_submit, book.trade_count(), book.live_position_size(), -held);
        return Result::Difference;
    }
    const auto lots = book.native_open_lots(next);
    // Derived from the recorded money test at the call.
    return lots.size() == 1 && lots[0].side == native_order::Side::Short
        && lots[0].entry_label == "held" && lots[0].signed_units == -held
        && lots[0].entry_bar_index == 1 && lots[0].entry_price == send
        ? Result::Match : Result::Difference;
}

Result short_stop_kernel_slice(std::string_view row) {
    // Sold at 40; the following low of 39 earns 20 on the short.
    // 900 minus the 240 entry fee plus 20 leaves 680 against 780:
    // eight units, not the liquidation of the whole lot or the sale at 40.
    constexpr double stop = 40, low = 39, units = 20, fee = 12, capital = 900;
    constexpr double equity = capital - units * fee + units * (stop - low);
    constexpr int called = 4 * static_cast<int>((units * low - equity) / low);
    static_assert(called == 8 && units * low < capital);
    Book b(fixed(capital, fee), [](Book& book, int i) {
        if (i == 0) {
            book.at_signal();
            book.strategy_entry("sell", false, omitted, stop, units);
        }
    }, 1, 1);
    const Bar bars[] = {{42, 42, 42, 42, 1, 3600000},
                        {42, 42, low, low, 1, 4500000}};
    b.run(bars, 2, "15", "15");
    if (b.last_run_status() != 0 || !b.last_error().empty() || b.script_bars_processed() != 2
        || b.signals != 1 || b.before != 0) {
        std::fprintf(stderr, "%.*s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/2, "
                     "signals %d/1, held %g/0\n", static_cast<int>(row.size()), row.data(),
                     b.last_run_status(), b.last_error().c_str(),
                     static_cast<long long>(b.script_bars_processed()), b.signals, b.before);
        return Result::NotCompared;
    }
    const auto calls = b.order_run().machine.state().margin_calls;
    if (calls != 1 || b.liquidations.size() != 1 || b.trade_count() != 1
        || b.live_position_size() != called - units) {
        std::fprintf(stderr, "calls %llu/1, liquidations %zu/1, closed trades %d/1, remaining %g/%g\n",
                     static_cast<unsigned long long>(calls), b.liquidations.size(), b.trade_count(),
                     b.live_position_size(), called - units);
        return Result::Difference;
    }
    const auto& call = b.liquidations.front();
    const auto trade = b.get_trade(0);
    return call.mark == low && call.units == called && call.position_before == -units
        && call.position_after == called - units && !trade.is_long
        && trade.entry_price == stop && trade.exit_price == low && trade.qty == called
        ? Result::Match : Result::Difference;
}

Result named_close_after_later_short_call(std::string_view row) {
    // TradingView, 2026-12-11: a short pays its entry fee and later loses
    // one unit to a margin call. The bars and amounts here are invented.
    constexpr double entry = 20, high = 21, point = 2, fee = 1, capital = 444;
    constexpr double held = 10;
    constexpr int entry_bar = 1;
    constexpr int call_bar = entry_bar + 3;
    constexpr double required = held * high * point;
    constexpr double before_fee = capital - held * (high - entry) * point;
    constexpr double deficit = required - (before_fee - held * fee);
    static_assert(capital - held * fee > held * entry * point && before_fee >= required);
    static_assert(deficit > 0 && deficit < high * point);
    constexpr double called = 1;
    constexpr double rest = held - called;
    constexpr int close_bar = call_bar + 2;
    return compare(row, fixed(capital, fee), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == entry_bar) b.at_signal();
        if (i == close_bar - 1) b.strategy_close("held");
    }, {level(entry), level(entry), level(entry), level(entry), {entry, high, entry, entry},
        level(entry), level(entry)}, -held, {
        // TradingView, 2026-12-11: the short buys back one contract at the
        // first high where its entry fee leaves the position short of margin.
        {"held", margin_call, -called, entry_bar, call_bar, entry, high},
        // TradingView, 2026-12-11: a later named close books all remaining
        // units of the short as one trade.
        {"held", "Close entry(s) order held", -rest, entry_bar, close_bar, entry, entry}
    }, {}, 1, point);
}

namespace slipped_turn {
constexpr double tick = 0.25, slip = 10 * tick, fee = 100;
constexpr double send = 146, stop = 150, entry = send - slip, fill = stop + slip;
constexpr double held = 3, asked = 35, capital = 5485, profit = 155.75;
// The original short paid its own ticket. At the slipped turn the long fits
// before the new ticket but not after it. At the trigger alone it would fit.
constexpr double deficit = asked * fill - (capital - 2 * fee + held * (entry - fill));
static_assert(deficit == 79.5 && deficit < fee && deficit < (held + asked) * slip);

source::PineStrategyConfig config() {
    auto c = fixed(capital);
    c.slippage = 10;
    c.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    c.commission_value = fee;
    return c;
}

void turn(Book& book, int bar) {
    if (bar == 0) book.market("held", false, held);
    if (bar == 2) { book.at_signal(); book.buy_stop("turn", stop, asked); }
}

void turn_with_profit(Book& book, int bar) {
    turn(book, bar);
    if (bar == 2) book.strategy_exit("profit", "turn", profit, omitted);
}
} // namespace slipped_turn

Result slipped_call_then_close_print(std::string_view row) {
    // TradingView, 2026-12-11: margin sales at the high and close each pay slippage.
    // Invented bars with the measured shape: low first, then the stop and
    // the high. The first sale's fee leaves a deficit until the close.
    using namespace slipped_turn;
    constexpr double high = 151.5, close = 149.5;
    constexpr double after_first = deficit + fee - (high - slip);
    static_assert(stop < high && high < fill && after_first > 0 && after_first < close);
    static_assert(after_first + fee < close - slip);
    return compare(row, config(), turn, {level(send), level(send), level(send),
        {send, high, 145.75, close}}, -held,
        {{"held", "turn", -held, 1, 3, entry, fill},
         {"turn", margin_call, 1, 3, 3, fill, high - slip},
         {"turn", margin_call, 1, 3, 3, fill, close - slip}},
        {"turn", asked - 2, 3, fill}, tick);
}

Result slipped_stop_at_high_then_low(std::string_view row) {
    // TradingView, 2026-12-11: a stop at the high is called at the next two slipped prints.
    // Invented bars with the measured shape: the stop is the high, below the
    // booked entry and the profit limit. The high then the low each call one.
    using namespace slipped_turn;
    constexpr double high = stop, low = 140;
    constexpr double after_first = deficit + fee - (high - slip);
    static_assert(high < fill && fill < profit && after_first > 0 && after_first < low);
    static_assert(after_first + fee < low - slip);
    return compare(row, config(), turn_with_profit, {level(send), level(send), level(send),
        {send, high, low, send + tick}}, -held,
        {{"held", "turn", -held, 1, 3, entry, fill},
         {"turn", margin_call, 1, 3, 3, fill, high - slip},
         {"turn", margin_call, 1, 3, 3, fill, low - slip}},
        {"turn", asked - 2, 3, fill}, tick);
}

Result take_profit_precedes_margin_call(std::string_view row) {
    // TradingView, 2026-12-11: a take-profit closes the long before the high can call it.
    // Invented bars with the measured shape. The slipped turn is underfunded
    // after its ticket, but its limit closes the whole long before the high.
    using namespace slipped_turn;
    constexpr double high = 164;
    static_assert(deficit > 0 && fill < profit && profit < high);
    return compare(row, config(), turn_with_profit, {level(send), level(send), level(send),
        {send, high, 145.75, send + tick}}, -held,
        {{"held", "turn", -held, 1, 3, entry, fill},
         {"turn", "profit", asked, 3, 3, fill, profit}}, {}, tick);
}

source::PineStrategyConfig half_margin(double capital) {
    auto config = fixed(capital);
    config.margin_long = config.margin_short = 50;
    return config;
}

Result stop_limit_above_send_budget(std::string_view row) {
    // TradingView, 2026-12-11: a touched stop-limit stays flat when no fill fits.
    // Invented bars with the measured shape. Both the stop and limit trade;
    // no print after activation is cheap enough for the opening.
    constexpr double send = 71, stop = 75, limit = 77, units = 28, capital = 1010;
    static_assert(units * send / 2 <= capital && units * stop / 2 > capital);
    return compare(row, half_margin(capital), [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.strategy_order("buy", true, units, limit, stop); }
    }, {level(send), {send, 80, send, limit}, level(limit)}, 0, {});
}

Result stop_turn_gaps_over_send_budget(std::string_view row) {
    // TradingView, 2026-12-11: a stop reversal that gaps over budget keeps the short.
    // Invented bars with the measured shape. The long fits at the stop but
    // not at the gapped open. No part of the buy may cover the held short.
    constexpr double send = 85, stop = 88, gap = 96, held = 3, units = 18, capital = 810;
    static_assert(units * stop / 2 <= capital && units * gap / 2 > capital);
    return compare(row, half_margin(capital), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.strategy_order("turn", true, held + units, omitted, stop); }
    }, {level(send), level(send), level(gap)}, -held, {}, {"held", -held, 1, send});
}

Result stop_turn_keeps_send_close_budget(std::string_view row) {
    // TradingView, 2026-12-11: later gains cannot fund a turn above the send-close budget.
    // Invented bars with the measured shape. The short profits before the
    // reach, but that later close cannot fund a turn the send close did not.
    constexpr double send = 80, later = 72, stop = 83, held = 6, units = 25, capital = 1010;
    static_assert(units * send / 2 <= capital && capital < units * stop / 2);
    static_assert(capital + held * (send - later) >= units * stop / 2);
    return compare(row, half_margin(capital), [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.strategy_order("turn", true, held + units, omitted, stop); }
    }, {level(send), level(send), level(later), {later, stop + 1, later, stop}},
        -held, {}, {"held", -held, 1, send});
}

Result limit_opening_uses_booked_price(std::string_view row) {
    // TradingView, 2026-12-11: the limit's margin check uses its unslipped fill.
    // Invented bars with the measured shape. The entry fee leaves exactly
    // enough equity at the limit. Adding ten ticks would call a unit.
    // The bar's low is the limit itself, so every later point of the bar
    // ties exactly. A lower low lies one binary step short and has a unit
    // called there, as TradingView recorded on 2026-12-13; that case is
    // limit_tie_calls_slipped_unit.
    constexpr double tick = 0.01, limit = 13755 * tick;
    constexpr double units = 9, fee = 100, capital = units * limit + fee;
    static_assert(units * limit == capital - fee && units * (limit + 10 * tick) > capital - fee);
    auto config = fixed(capital);
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = fee;
    config.slippage = 10;
    return compare(row, config, [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.strategy_entry("bid", true, limit, omitted, units); }
    }, {level(138), {138, 138, limit, limit}}, 0, {}, {"bid", units, 1, limit}, tick);
}

Result limit_tie_calls_slipped_unit(std::string_view row) {
    // TradingView, 2026-12-13: a book one binary step short at a point after
    // its limit fill has one whole unit called at that point. A long's unit
    // is sold at the point's price less the slippage. Recorded with a fee per
    // order and 2 and 25 ticks of slippage, long and short. Invented bars
    // with that shape: the book of limit_opening_uses_booked_price, whose
    // low lies one binary step short of the requirement.
    constexpr double tick = 0.01, limit = 13755 * tick, low = 13738 * tick;
    constexpr double units = 9, fee = 100, capital = units * limit + fee;
    constexpr double called = (13738 - 10) * tick;
    auto config = fixed(capital);
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = fee;
    config.slippage = 10;
    return compare(row, config, [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.strategy_entry("bid", true, limit, omitted, units); }
    }, {level(138), {138, 138, low, limit}}, 0,
    {{"bid", "__margin_call__", 1, 1, 1, limit, called, margin_call}}, {"bid", units - 1, 1, limit}, tick);
}

source::PineStrategyConfig cash_ticket_with_slippage(double capital) {
    auto config = fixed(capital);
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = 1000;
    config.slippage = 10;
    return config;
}

Result limit_fits_only_at_its_fill(std::string_view row) {
    // TradingView, 2026-12-11: a limit fits at its fill but not at the send close.
    // Invented bars with the measured shape; the later bar trades through the bid.
    constexpr double close = 86.5, limit = 82, units = 27, capital = 2275;
    static_assert(units * limit <= capital && units * close > capital);
    const auto check = [&](Book::Orders orders) {
        return compare(row, cash_ticket_with_slippage(capital), orders,
            {level(close), {close, close, limit - 1, limit}}, 0, {}, {}, 0.25);
    };
    const auto entry = check([](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.strategy_entry("bid", true, limit, omitted, units); }
    });
    if (entry != Result::Match) return entry;
    // A raw order opening the same position goes through the same admission.
    return check([](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.strategy_order("bid", true, units, limit); }
    });
}

Result market_slippage_exceeds_send_funds(std::string_view row) {
    // TradingView, 2026-12-11: slippage alone puts a market buy over the send budget.
    // Invented bars with the measured shape; even the slipped next open fits.
    constexpr double close = 74, next = 69, units = 32, capital = 2390, tick = 0.25;
    static_assert(units * close <= capital && units * (close + 10 * tick) > capital);
    static_assert(units * (next + 10 * tick) <= capital);
    return compare(row, cash_ticket_with_slippage(capital), [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.market("buy", true, units); }
    }, {level(close), level(next)}, 0, {}, {}, tick);
}

// The surviving short alone cannot distinguish refusal at the call from refusal at the gap.
constexpr double gap_capital = 241.75;
Result gap_keeps_lot(std::string_view row, Book::Orders orders, double expected_at_submit,
                     double capital = gap_capital) {
    constexpr double entry = 30, close = 30.25, gap = 33, held = 3;
    Book b(fixed(capital), orders, 1, 1);
    const Bar bars[] = {{entry, entry, entry, entry, 1, 900000},
                        {entry, close, entry, close, 1, 1800000},
                        {gap, gap, gap, gap, 1, 2700000}};
    b.run(bars, 3, "15", "15");
    if (b.last_run_status() != 0 || !b.last_error().empty() || b.script_bars_processed() != 3
        || b.signals != 1 || b.before != -held) {
        std::fprintf(stderr, "%.*s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/3, "
                     "signals %d/1, held %g/%g\n", static_cast<int>(row.size()), row.data(),
                     b.last_run_status(), b.last_error().c_str(),
                     static_cast<long long>(b.script_bars_processed()), b.signals, b.before, -held);
        return Result::NotCompared;
    }
    if (b.working_at_submit != expected_at_submit || b.trade_count() != 0 || b.lots() != 1
        || b.live_position_size() != -held) {
        std::fprintf(stderr, "%.*s: units at submit %g/%g, closed %d/0, lots %zu/1, position %g/%g\n",
                     static_cast<int>(row.size()), row.data(), b.working_at_submit,
                     expected_at_submit, b.trade_count(), b.lots(), b.live_position_size(), -held);
        return Result::Difference;
    }
    if (b.open_trade_entry_id(0) != "held" || b.open_trade_size(0) != -held
        || b.open_trade_entry_price(0) != entry || b.open_trade_entry_bar_index(0) != 1) {
        std::fprintf(stderr, "%.*s: surviving lot %s %g from bar %d at %.17g; expected held %g from bar 1 at %g\n",
                     static_cast<int>(row.size()), row.data(), b.open_trade_entry_id(0).c_str(),
                     b.open_trade_size(0), b.open_trade_entry_bar_index(0), b.open_trade_entry_price(0),
                     -held, entry);
        return Result::Difference;
    }
    return Result::Match;
}

double working_units(const Book& b, const char* id) {
    const auto& run = b.order_run();
    for (const auto& order : run.machine.orders())
        if (order.terms.key == id) return order.steps * run.market.step;
    return 0.0;
}

Result market_turn_fails_only_at_fill(std::string_view row) {
    // TradingView, 2026-12-11: the market reversal fits at send; the gap leaves the short whole.
    // On a one-unit tick the sending close rounds to 30. The old comparison
    // at the raw close would cut the order to three before the gap.
    constexpr double funds = gap_capital - 3 * (30.25 - 30);
    static_assert(8 * 30 <= funds && 8 * 30.25 > funds && 8 * 33 > funds);
    return gap_keeps_lot(row, [](Book& b, int i) {
        if (i == 0) b.market("held", false, 3);
        if (i == 1) {
            b.at_signal();
            b.strategy_order("turn", true, 11);
            b.working_at_submit = working_units(b, "turn");
        }
    }, 11);
}

Result explicit_stop_turn_fails_only_at_fill(std::string_view row) {
    // Derived, not measured: 250 covers 8 at the stop but not at the open.
    // expectation corrected: 241.75 -> 250, because the stop itself has to fit first.
    constexpr double capital = 250;
    static_assert(gap_capital < 8 * 31 && 8 * 31 <= capital && capital < 8 * 33);
    const auto submit = [](Book& b, int i) {
        if (i == 0) b.market("held", false, 3);
        if (i == 1) {
            b.at_signal();
            b.buy_stop("turn", 31, 8);
            // The stop is staged until this callback returns. Its pending
            // projection reports the opening part while it is still staged.
            double opening = omitted;
            int close_only = 0, partition = -1;
            const int count = b.pending_order_count();
            if (count == 0) b.working_at_submit = 0;
            else if (count == 1 && b.probe_fill_qty(0, 31, &opening, &close_only, &partition) == 0
                     && !close_only && opening > 0)
                b.working_at_submit = opening;
        }
    };
    const auto gap = gap_keeps_lot(row, submit, 8, capital);
    if (gap != Result::Match) return gap;
    // Derived, not measured: the old capital cannot fund the stop even at its level.
    // expectation corrected: 8 -> 0 waiting units, because the call refuses the whole turn.
    return gap_keeps_lot("explicit stop turn too dear at its level", submit, 0);
}

Result percent_add_works_at_call(std::string_view row) {
    constexpr double capital = 300, entry = 20, send = 25, next = 32, held = 4;
    constexpr double equity = capital + held * (send - entry), margin = 25;
    // Derived, not measured: size at the call; the margin rate lets the held and added lots fit together.
    constexpr int added = static_cast<int>(equity / send);
    static_assert((held + added) * send * margin / 100 < equity);
    static_assert(added * next > equity + held * (next - send));
    auto config = equity_size(capital);
    config.pyramiding = 2;
    config.margin_long = config.margin_short = margin;
    Book b(config, [](Book& book, int i) {
        if (i == 0) book.market("held", true, held);
        if (i == 1) {
            book.at_signal();
            book.market("add", true);
            book.working_at_submit = working_units(book, "add");
        }
    }, 1, 1);
    const Bar bars[] = {{entry, entry, entry, entry, 1, 900000},
                        {entry, send, entry, send, 1, 1800000},
                        {next, next, next, next, 1, 2700000}};
    b.run(bars, 3, "15", "15");
    if (b.last_run_status() != 0 || !b.last_error().empty() || b.script_bars_processed() != 3
        || b.signals != 1 || b.before != held) {
        std::fprintf(stderr, "%.*s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/3, "
                     "signals %d/1, held %g/%g\n", static_cast<int>(row.size()), row.data(),
                     b.last_run_status(), b.last_error().c_str(),
                     static_cast<long long>(b.script_bars_processed()), b.signals, b.before, held);
        return Result::NotCompared;
    }
    if (b.working_at_submit != added || b.trade_count() != 0 || b.lots() != 2
        || b.live_position_size() != held + added) {
        std::fprintf(stderr, "%.*s: working %g/%d, closed %d/0, lots %zu/2, position %g/%g\n",
                     static_cast<int>(row.size()), row.data(), b.working_at_submit, added,
                     b.trade_count(), b.lots(), b.live_position_size(), held + added);
        return Result::Difference;
    }
    return b.open_trade_entry_id(1) == "add" && b.open_trade_size(1) == added
        && b.open_trade_entry_bar_index(1) == 2 && b.open_trade_entry_price(1) == next
        ? Result::Match : Result::Difference;
}

Result add_needs_held_margin(std::string_view row) {
    // expectation corrected: 4 -> 0, because the five held units and the
    // four requested units need 180 against 170. Inspect before cancellation.
    constexpr double price = 20, capital = 170, held = 5, added = 4;
    static_assert(added * price <= capital && (held + added) * price > capital);
    Book b(fixed(capital), [](Book& book, int i) {
        if (i == 0) book.market("held", true, held);
        if (i == 1) {
            book.at_signal();
            book.strategy_order("add", true, added);
            book.working_at_submit = working_units(book, "add");
            book.strategy_cancel("add");
        }
    }, 1, 1);
    const Bar bars[] = {{price, price, price, price, 1, 900000},
                        {price, price, price, price, 1, 1800000},
                        {price, price, price, price, 1, 2700000}};
    b.run(bars, 3, "15", "15");
    if (b.last_run_status() != 0 || !b.last_error().empty() || b.script_bars_processed() != 3
        || b.signals != 1 || b.before != held) {
        std::fprintf(stderr, "%.*s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/3, "
                     "signals %d/1, held %g/%g\n", static_cast<int>(row.size()), row.data(),
                     b.last_run_status(), b.last_error().c_str(),
                     static_cast<long long>(b.script_bars_processed()), b.signals, b.before, held);
        return Result::NotCompared;
    }
    if (b.working_at_submit == 0 && b.live_position_size() == held && b.trade_count() == 0)
        return Result::Match;
    std::fprintf(stderr, "%.*s: working %g/0 at send; after cancellation held %g/%g, closed %d/0\n",
                 static_cast<int>(row.size()), row.data(), b.working_at_submit,
                 b.live_position_size(), held, b.trade_count());
    return Result::Difference;
}

namespace stop_money_boundary {
constexpr double units = 740, stop = 125, below = 121.75, high = 127.93, tick = 0.01;
constexpr double small_deficit_capital = 92499.9999999, larger_deficit_capital = 92499.9999;
static_assert(units * stop == 92500 && units * below < larger_deficit_capital);
static_assert(larger_deficit_capital < small_deficit_capital && small_deficit_capital < units * stop);

template<int waiting>
Result check(std::string_view row, double capital, std::initializer_list<Closed> closed, Open open) {
    return compare(row, fixed(capital), [](Book& b, int i) {
        if (i == 0) b.buy_stop("buy", stop, units);
        if (i == 1) {
            // Still below the stop: distinguish refusal at the call from a later refusal.
            const double working = working_units(b, "buy");
            if (working != waiting) {
                std::fprintf(stderr, "NOT COMPARED: stop before touch has %g working units, expected %d\n",
                             working, waiting);
                return;
            }
            b.at_signal();  // compare also requires the book to be flat before the touch.
        }
    }, {level(below), level(below), {below, high, below, below}}, 0, closed, open, tick);
}

Result tiny_deficit_calls_one_at_high(std::string_view row) {
    // TradingView, 2026-12-11: the explicit buy stop fills whole, then one unit closes at the bar's high.
    return check<static_cast<int>(units)>(row, small_deficit_capital,
                 {{"buy", "__margin_call__", 1, 2, 2, stop, high, margin_call}},
                 {"buy", 739, 2, stop});
}

Result larger_deficit_refuses_fill(std::string_view row) {
    // TradingView, 2026-12-11: the same buy stop is reached, but the larger shortfall leaves the book flat.
    // Derived, not measured: the rounded price budget is already below the stop.
    // expectation corrected: 740 -> 0 waiting units, because the order is refused at the call.
    return check<0>(row, larger_deficit_capital, {}, {});
}
} // namespace stop_money_boundary

constexpr Row rows[] = {
    {"reversal_rules_c_market_turn_fails_only_at_fill", market_turn_fails_only_at_fill, off},
    {"reversal_rules_c_explicit_stop_turn_fails_only_at_fill", explicit_stop_turn_fails_only_at_fill, off},
    {"reversal_rules_c_percent_add_works_at_call", percent_add_works_at_call, off},
    {"reversal_rules_c_add_needs_only_opening_funds", add_needs_held_margin, off},
    {"reversal_rules_c_limit_fits_only_at_its_fill", limit_fits_only_at_its_fill, off},
    {"reversal_rules_c_market_slippage_exceeds_send_funds", market_slippage_exceeds_send_funds, off},
    {"reversal_rules_c_limit_opening_uses_booked_price", limit_opening_uses_booked_price, off},
    {"reversal_rules_c_limit_tie_calls_slipped_unit", limit_tie_calls_slipped_unit, off},
    {"reversal_rules_c_stop_limit_above_send_budget", stop_limit_above_send_budget, off},
    {"reversal_rules_c_stop_turn_gaps_over_send_budget", stop_turn_gaps_over_send_budget, off},
    {"reversal_rules_c_stop_turn_keeps_send_close_budget", stop_turn_keeps_send_close_budget, off},
    {"reversal_rules_c_take_profit_precedes_margin_call", take_profit_precedes_margin_call, off},
    {"reversal_rules_c_slipped_call_then_close_print", slipped_call_then_close_print, off},
    {"reversal_rules_c_slipped_stop_at_high_then_low", slipped_stop_at_high_then_low, off},
    {"reversal_rules_c_named_close_after_later_short_call", named_close_after_later_short_call, off},
    {"reversal_rules_c_short_stop_kernel_slice", short_stop_kernel_slice, off},
    {"reversal_rules_c_market_call_keeps_only_funded_flow", market_call_keeps_only_funded_flow, off},
    {"reversal_rules_c_covered_short_at_first_extreme", covered_short_at_first_extreme, off},
    {"reversal_rules_c_unfunded_stop_keeps_short", unfunded_stop_keeps_short, unfunded_stop_mark},
    {"reversal_rules_c_funded_stop_opens_before_call", funded_stop_opens_before_call, funded_stop_mark},
    {"reversal_rules_c_default_turn_exceeds_paid_equity", default_turn_exceeds_paid_equity, off},
    {"reversal_rules_c_explicit_turn_exceeds_marked_equity", explicit_turn_exceeds_marked_equity, off},
    {"reversal_rules_c_unfunded_market_turn_only_closes", unfunded_market_turn_only_closes, unfunded_market_mark},
    {"reversal_rules_c_funded_market_turn_is_cut_at_open", funded_market_turn_is_cut_at_open, funded_market_mark},
    {"reversal_rules_c_gap_short_by_less_than_one_lot", gap_short_by_less_than_one_lot, small_gap_mark},
    {"reversal_rules_c_gap_refuses_entry_and_both_closes", gap_refuses_entry_and_both_closes, both_closes_mark},
    {"reversal_rules_c_gapped_percent_turn_keeps_short", gapped_percent_turn_keeps_short, gapped_percent_mark},
    {"reversal_rules_c_percent_turn_loses_one_new_unit", percent_turn_loses_one_new_unit, one_unit_mark},
    {"reversal_rules_c_repeated_unfunded_stop_stays_flat", repeated_unfunded_stop_stays_flat, repeated_stop_mark},
    {"reversal_rules_c_slipped_tick_above_rounded_budget", slipped_tick_above_rounded_budget, slipped_tick_mark},
    {"reversal_rules_c_reversal_books_short_before_call", reversal_books_short_before_call, short_first_mark},
    {"reversal_rules_c_call_takes_four_times_whole_shortfall", call_takes_four_times_whole_shortfall, four_times_mark},
    {"reversal_rules_c_buy_stop_called_at_fill_bar_high", buy_stop_called_at_fill_bar_high, bar_high_mark},
    {"reversal_rules_c_close_then_turn_with_magnifier", close_then_turn_with_magnifier, magnifier_mark},
    {"reversal_rules_c_whole_close_books_one_short_trade", whole_close_books_one_short_trade, whole_close_mark},
    {"reversal_rules_c_lot_opens_and_ends_at_one_print", lot_opens_and_ends_at_one_print, one_print_mark},
    {"reversal_rules_c_stop_tiny_deficit_calls_one_at_high", stop_money_boundary::tiny_deficit_calls_one_at_high, off},
    {"reversal_rules_c_stop_larger_deficit_refuses_fill", stop_money_boundary::larger_deficit_refuses_fill, off},
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        for (const Row& row : rows) {
            if (std::string_view(argv[1]) != row.name) continue;
            const Result result = row.check(row.name);
            if (result == Result::NotCompared) return 1;
            std::printf("%s %s", result == Result::Match ? "PASS" : "FAIL", row.name);
            if (!row.mark.empty())
                std::printf("; engine only: %.*s", static_cast<int>(row.mark.size()), row.mark.data());
            std::printf("\n");
            return result == Result::Match ? 0 : 1;
        }
    }
    std::fprintf(stderr, "NOT COMPARED: expected one registered row; got %d arguments, row '%s'\n",
                 argc - 1, argc > 1 ? argv[1] : "");
    return 1;
}

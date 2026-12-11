#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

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

private:
    Orders orders_;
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

// #1234 2026-12-03: the reading charges the new long's fee at the margin
// check. The engine adds its share of the order fee back and keeps the whole long.
Result reversal_books_short_before_call(std::string_view row) {
    constexpr double price = 38, held = 8, asked = 24;
    auto config = fixed(935);
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = 16;
    return compare(row, config, [](Book& b, int i) {
        if (i == 0) b.market("held", false, held);
        if (i == 1) { b.at_signal(); b.market("turn", true, asked); }
    }, {level(price), level(price), level(price)}, -held,
    {{"held", "turn", -held, 1, 2, price, price}}, {"turn", asked, 2, price});
}

// #1529 2026-12-09: after the fee, the engine checks the flat buy stop at
// its fill price. It floors the missing units before multiplying by four.
Result call_takes_four_times_whole_shortfall(std::string_view row) {
    constexpr double send = 39, stop = 42, high = 44, asked = 30, fee = 4;
    constexpr double capital = asked * stop + 8;
    constexpr int called = 4 * static_cast<int>((asked * (stop + fee) - capital) / stop);
    static_assert(called == 8);
    return compare(row, fixed(capital, fee), [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.buy_stop("buy", stop, asked); }
    }, {level(send), {send, high, send, high}}, 0,
    {{"buy", "__margin_call__", called, 1, 1, stop, stop, margin_call}}, {"buy", asked - called, 1, stop});
}

// #1529 2026-12-09: the fee leaves less than one unit of margin missing.
// The engine calls one unit at the stop price before the bar reaches its high.
Result buy_stop_called_at_fill_bar_high(std::string_view row) {
    constexpr double send = 33, stop = 36, high = 41, asked = 18;
    return compare(row, fixed(asked * stop + 3, 1), [](Book& b, int i) {
        if (i == 0) { b.at_signal(); b.buy_stop("buy", stop, asked); }
    }, {level(send), {send, high, send, stop + 1}}, 0,
    {{"buy", "__margin_call__", 1, 1, 1, stop, stop, margin_call}}, {"buy", asked - 1, 1, stop});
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

// #1512 2026-12-08: the reading has the buy stop open the lot. With the
// magnifier walking all six sub-bars, the engine sells at the limit first.
Result lot_opens_and_ends_at_one_print(std::string_view row) {
    constexpr double send = 37, touch = 40;
    return compare(row, fixed(1800), [](Book& b, int i) {
        if (i == 0) {
            b.at_signal();
            b.strategy_entry("limit", false, touch, omitted, 1);
            b.buy_stop("stop", touch, 1);
        }
    }, {level(send), {send, touch + 1, send, touch}}, 0,
    {{"limit", "stop", -1, 1, 1, touch, touch}}, {}, 1, 1, true, true);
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
// Engine only. TradingView: #1234 2026-12-03.
constexpr auto short_first_mark = "funds checked at submit, shortfall to the margin call";
// Engine only. TradingView: #1529 2026-12-09.
constexpr auto four_times_mark = "funds checked at submit, shortfall to the margin call";
// Engine only. TradingView: #1529 2026-12-09.
constexpr auto bar_high_mark = "funds checked at submit, shortfall to the margin call";
constexpr auto magnifier_mark = off;
constexpr auto whole_close_mark = off;
// Engine only. TradingView: #1512 2026-12-08.
constexpr auto one_print_mark = "booking of a reversal";

struct Row {
    const char* name;
    Result (*check)(std::string_view);
    std::string_view mark;
};
constexpr Row rows[] = {
    {"reversal_rules_c_unfunded_stop_keeps_short", unfunded_stop_keeps_short, unfunded_stop_mark},
    {"reversal_rules_c_funded_stop_opens_before_call", funded_stop_opens_before_call, funded_stop_mark},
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

#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Case {
    const char* name;
    int cap;
    bool buy_first;
    bool final_sell;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(Case c) : c_(c) {
        source::PineStrategyConfig config;
        config.pyramiding = c.cap;
        config.default_qty_value = 2;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar& bar) override {
        ++calls;
        switch (pine_bar_index()) {
        case 0: strategy_entry("a", true); break;
        case 1: strategy_entry("b", true, omitted, omitted, 3); break;
        case 2:
            before = native_open_lots(bar.close);
            if (c_.buy_first) strategy_entry("buy", true);
            strategy_entry("sell", false);
            if (!c_.buy_first) strategy_entry("buy", true);
            if (c_.final_sell) strategy_entry("last", false);
            break;
        case 3:
            after = physical_position().signed_units;
            strategy_close_all();
            break;
        }
    }

    int calls = 0;
    std::vector<NativeOpenLot> before;
    double after = omitted;

private:
    Case c_;
};

struct Slice {
    const char* entry;
    int entry_bar;
    const char* exit;
    int exit_bar;
    double units;
    bool is_long;
};

int run(Case c) {
    std::array<Bar, 6> bars{};
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        const double p = 64.0 + i;
        bars[i] = {p, p + 1, p - 1, p, 200, 86400000LL + i * 60000LL};
    }
    Book book(c);
    book.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (!book.last_error().empty() || book.calls != static_cast<int>(bars.size()) ||
        book.before.size() != 2 || book.before[0].entry_label != "a" ||
        book.before[0].signed_units != 2 || book.before[1].entry_label != "b" ||
        book.before[1].signed_units != 3) {
        std::cerr << "NOT COMPARED " << c.name << ": expected two seed lots (+2, +3); "
                  << book.calls << " bar calls, " << book.before.size() << " lots, error '"
                  << book.last_error() << "'\n";
        return 2;
    }

    // In call order the sell transacts 5+2, the reversing buy 2+2,
    // and the optional final sell 2+2. At the open the buy fills first.
    // If the buy was called first instead, it was an ordinary add at the cap.
    const double expected = c.buy_first || c.final_sell ? -2.0 : 2.0;
    if (book.after != expected) {
        std::cerr << "FAIL " << c.name << ": position after opening fills expected " << expected
                  << ", got " << book.after << '\n';
        return 1;
    }

    std::vector<Slice> want{{"a", 1, "sell", 3, 2, true},
                            {"b", 2, "sell", 3, 3, true}};
    if (c.buy_first) {
        // strategy.close_all closed the final sell.
        want.push_back({"sell", 3, "Close position order", 4, 2, false});
    } else {
        want.push_back({"buy", 3, "sell", 3, 2, true});
        if (c.final_sell) {
            want.push_back({"buy", 3, "last", 3, 2, true});
            // strategy.close_all closed the final sell.
            want.push_back({"last", 3, "Close position order", 4, 2, false});
        } else {
            // strategy.close_all closed the final buy.
            want.push_back({"buy", 3, "Close position order", 4, 2, true});
        }
    }
    if (book.closed_trade_count() != want.size() || book.physical_position().signed_units != 0) {
        std::cerr << "FAIL " << c.name << ": expected " << want.size()
                  << " closed rows and a flat book\n";
        return 1;
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto t = book.get_trade(static_cast<int>(i));
        const auto& w = want[i];
        if (t.entry_id != w.entry || t.exit_id != w.exit || t.qty != w.units ||
            t.is_long != w.is_long || t.entry_time != bars[w.entry_bar].timestamp ||
            t.exit_time != bars[w.exit_bar].timestamp) {
            std::cerr << "FAIL " << c.name << ": FIFO row " << i + 1
                      << ": expected " << w.entry << " -> "
                      << w.exit << " for " << w.units << ", got " << t.entry_id << " -> "
                      << t.exit_id << " for " << t.qty << '\n';
            return 1;
        }
    }
    std::cout << "PASS " << c.name << ": position " << expected << ", "
              << want.size() << " FIFO rows\n";
    return 0;
}

// S1 sells two: one closes L1 and one opens S1. The next call already
// sees that short lot, so S2 is an add, not another reversal.
struct ShortCase {
    const char* name;
    int cap;
    bool second;
    int shorts;
};

class ShortPair final : public source::PineStrategyHost {
public:
    explicit ShortPair(ShortCase c) : second_(c.second) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = c.cap;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L1", true);
        if (pine_bar_index() == 1) {
            before = live_position_size();
            strategy_entry("S1", false);
            if (second_) strategy_entry("S2", false);
            pending = pending_order_count();
            for (int i = 0; i < pending; ++i) {
                pf_pending_order_v1_t order{};
                if (pending_intent_view().copy_v1(i, &order)) return;
                if (std::string(order.id) == "S1") s1 = order.qty;
                if (std::string(order.id) == "S2") s2 = order.qty;
                ++read;
            }
        }
    }

    double before = omitted, s1 = 0, s2 = 0;
    int pending = -1, read = 0;

private:
    bool second_;
};

int check_short_pair(ShortCase c) {
    const Bar bars[] = {{100, 101, 99, 100, 200, 60000},
                        {101, 103, 100, 102, 200, 120000},
                        {107, 110, 105, 108, 200, 180000}};
    ShortPair book(c);
    book.run(bars, 3, "1", "1");
    if (book.last_run_status() || !book.last_error().empty() ||
        book.script_bars_processed() != 3 || book.before != 1 || book.read != book.pending) {
        std::cerr << "NOT COMPARED " << c.name << ": status " << book.last_run_status()
                  << "/0, error '" << book.last_error() << "'/'', bars "
                  << book.script_bars_processed() << "/3, seed " << book.before << "/1, orders read "
                  << book.read << '/' << book.pending << '\n';
        return 2;
    }
    const auto lots = book.native_open_lots(bars[2].close);
    if (book.pending != c.shorts || book.s1 != 2 || book.s2 != c.shorts - 1 ||
        book.closed_trade_count() != 1 || book.live_position_size() != -c.shorts ||
        lots.size() != static_cast<std::size_t>(c.shorts)) {
        std::cerr << "FAIL " << c.name << ": pending at call " << book.pending << '/' << c.shorts
                  << ", S1 " << book.s1 << "/2, S2 " << book.s2 << '/' << c.shorts - 1
                  << ", closed " << book.closed_trade_count() << "/1, position "
                  << book.live_position_size() << '/' << -c.shorts << ", open lots "
                  << lots.size() << '/' << c.shorts << '\n';
        return 1;
    }
    const auto trade = book.get_trade(0);
    if (trade.entry_id != "L1" || !trade.is_long || trade.qty != 1 ||
        trade.exit_id != "S1" || trade.exit_comment != "S1" ||
        trade.exit_time != bars[2].timestamp || trade.exit_price != bars[2].open) {
        std::cerr << "FAIL " << c.name << ": expected S1 to close L1 at the next open\n";
        return 1;
    }
    for (std::size_t i = 0; i < lots.size(); ++i) {
        const auto& lot = lots[i];
        const char* id = i == 0 ? "S1" : "S2";
        if (lot.entry_label != id || lot.signed_units != -1 ||
            lot.entry_time_ms != bars[2].timestamp || lot.entry_price != bars[2].open) {
            std::cerr << "FAIL " << c.name << ": expected " << id << " short 1 at the next open, got "
                      << lot.entry_label << " " << lot.signed_units << " at " << lot.entry_price << '\n';
            return 1;
        }
    }
    std::cout << "PASS " << c.name << ": S1 " << book.s1 << ", S2 " << book.s2
              << ", position " << book.live_position_size() << '\n';
    return 0;
}

// Issue #1657: the first reversal uses the only slot on the new side.
// Giving a second entry a different id must not change either trade.
class TurnPair final : public source::PineStrategyHost {
public:
    TurnPair(bool start_long, bool on_close, bool second)
        : start_long_(start_long), second_(second) {
        source::PineStrategyConfig config;
        config.pyramiding = 1;
        config.process_orders_on_close = on_close;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("held", start_long_, omitted, omitted, 1);
            break;
        case 2: {
            before = live_position_size();
            strategy_entry("turn", !start_long_, omitted, omitted, 1);
            if (second_) strategy_entry("second", !start_long_, omitted, omitted, 1);
            pending = pending_order_count();
            pf_pending_order_v1_t order{};
            if (pending == 1 && !pending_intent_view().copy_v1(0, &order)) pending_id = order.id;
            break;
        }
        case 4:
            after = live_position_size();
            strategy_close_all();
            break;
        }
    }

    double before = omitted, after = omitted;
    int pending = -1;
    std::string pending_id;

private:
    bool start_long_, second_;
};

bool same_trade(const Trade& a, const Trade& b) {
    // An excursion with no separate samples is reported as NaN.
    const auto same_sample = [](double x, double y) {
        return x == y || (std::isnan(x) && std::isnan(y));
    };
    return a.entry_id == b.entry_id && a.exit_id == b.exit_id
        && a.entry_comment == b.entry_comment && a.exit_comment == b.exit_comment
        && a.is_long == b.is_long && a.qty == b.qty
        && a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index
        && a.entry_time == b.entry_time && a.exit_time == b.exit_time
        && a.entry_price == b.entry_price && a.exit_price == b.exit_price
        && a.pnl == b.pnl && a.pnl_pct == b.pnl_pct && a.cumulative_pnl == b.cumulative_pnl
        && a.commission == b.commission && a.entry_commission == b.entry_commission
        && a.exit_commission == b.exit_commission && a.max_runup == b.max_runup
        && a.max_drawdown == b.max_drawdown
        && same_sample(a.sampled_max_runup_pct, b.sampled_max_runup_pct)
        && same_sample(a.sampled_max_drawdown_pct, b.sampled_max_drawdown_pct)
        && a.entry_incarnation == b.entry_incarnation && a.closes_before_entry == b.closes_before_entry
        && a.exit_from_bracket == b.exit_from_bracket && a.open_at_end == b.open_at_end
        && a.close_cause == b.close_cause && a.exit_intent == b.exit_intent;
}

int check_second_turn(bool start_long, bool on_close) {
    const Bar bars[] = {{ 98, 101,  97, 100, 200,  60000},
                        {102, 105, 101, 104, 200, 120000},
                        {106, 111, 105, 110, 200, 180000},
                        {113, 114, 108, 109, 200, 240000},
                        {108, 109, 105, 106, 200, 300000},
                        {107, 109, 106, 108, 200, 360000}};
    const std::string name = std::string(start_long ? "long" : "short")
        + (on_close ? " at close" : " at next open");
    const double seed = start_long ? 1 : -1;
    std::array<Trade, 2> control{};
    for (bool second : {false, true}) {
        TurnPair book(start_long, on_close, second);
        book.run(bars, 6, "1", "1");
        const auto run = name + (second ? " with second entry" : " with one entry");
        if (book.last_run_status() || !book.last_error().empty() ||
            book.script_bars_processed() != 6 || book.before != seed) {
            std::cerr << "NOT COMPARED " << run << ": status " << book.last_run_status()
                      << "/0, error '" << book.last_error() << "'/'', bars "
                      << book.script_bars_processed() << "/6, seed " << book.before << '/' << seed << '\n';
            return 2;
        }
        if (book.trade_count() != 2 || book.closed_trade_count() != 2) {
            std::cerr << "FAIL " << run << ": trades " << book.trade_count() << "/2, closed "
                      << book.closed_trade_count() << "/2; trade fields NOT COMPARED\n";
            return 1;
        }
        if (book.pending != 1 || book.pending_id != "turn" || book.after != -seed ||
            book.live_position_size() != 0) {
            std::cerr << "FAIL " << run << ": pending " << book.pending << "/1, id '"
                      << book.pending_id << "'/'turn', position after turn " << book.after << '/' << -seed
                      << ", final position " << book.live_position_size() << "/0\n";
            return 1;
        }

        // Calls on bars 0, 2 and 4 fill at those closes or the following opens.
        // With one unit and no fees, profit is the signed change in price.
        for (int i = 0; i < 2; ++i) {
            const int entry = 2 * i + (on_close ? 0 : 1);
            const int exit = entry + 2;
            const double from = on_close ? bars[entry].close : bars[entry].open;
            const double to = on_close ? bars[exit].close : bars[exit].open;
            const bool is_long = i == 0 ? start_long : !start_long;
            const Trade t = book.get_trade(i);
            if (t.entry_id != (i == 0 ? "held" : "turn") ||
                t.exit_id != (i == 0 ? "turn" : "Close position order") ||
                t.is_long != is_long || t.qty != 1 || t.open_at_end ||
                t.entry_bar_index != entry || t.exit_bar_index != exit ||
                t.entry_price != from || t.exit_price != to || t.pnl != (is_long ? to - from : from - to)) {
                std::cerr << "FAIL " << run << ": trade " << i + 1 << " got " << t.entry_id
                          << " -> " << t.exit_id << ", qty " << t.qty << ", bars "
                          << t.entry_bar_index << " -> " << t.exit_bar_index << ", prices "
                          << t.entry_price << " -> " << t.exit_price << ", profit " << t.pnl << '\n';
                return 1;
            }
            if (!second) control[i] = t;
            else if (!same_trade(control[i], t)) {
                std::cerr << "FAIL " << run << ": trade " << i + 1 << " differs from the single entry\n";
                return 1;
            }
        }
    }
    std::cout << "PASS " << name << ": both runs closed the same two trades\n";
    return 0;
}
} // namespace

int main() {
    for (const Case c : {Case{"spare slot", 3, false, false},
                         Case{"add before sell", 2, true, false},
                         Case{"sell then buy at cap", 2, false, false},
                         Case{"sell, buy, sell at cap", 2, false, true}}) {
        if (const int result = run(c)) return result;
    }
    int result = 0;
    // Source: derived: rules :52, :251, :253, :275.
    for (const ShortCase c : {ShortCase{"S1 then S2 at cap 1", 1, true, 1},
                              ShortCase{"S1 alone at cap 1", 1, false, 1},
                              ShortCase{"S1 then S2 at cap 2", 2, true, 2}}) {
        const int rc = check_short_pair(c);
        if (rc == 2) return rc;
        result |= rc;
    }
    for (bool start_long : {true, false}) {
        for (bool on_close : {false, true}) {
            const int rc = check_second_turn(start_long, on_close);
            if (rc == 2) return rc;
            result |= rc;
        }
    }
    return result;
}

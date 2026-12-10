#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
using Config = source::PineStrategyConfig;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double mid = 64.0;
constexpr double below = mid - 4;
constexpr double above = mid + 4;
constexpr double held = 1.0;

Bar flat(double price = mid) { return {price, price, price, price, 1, 0}; }
Bar sweep(double high, double low, double close = mid) {
    return {mid, high, low, close, 1, 0};
}

Config fixed(int pyramiding = 1) {
    Config c;
    c.initial_capital = mid * 160;
    c.pyramiding = pyramiding;
    c.default_qty_type = static_cast<int>(QtyType::FIXED);
    c.default_qty_value = held;
    c.margin_long = c.margin_short = 100;
    c.commission_value = 0;
    c.slippage = 0;
    return c;
}

Config percent(double fraction, double capital, int pyramiding) {
    auto c = fixed(pyramiding);
    c.initial_capital = capital;
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = fraction;
    return c;
}

// The same source host as the per-issue tests. The script sees positions at
// evaluation; the report also exposes individual lots still open at the end.
class Book final : public source::PineStrategyHost {
public:
    using Calls = void (*)(Book&, int);
    Book(const Config& config, Calls calls, double tick = 1, double lot = 1)
        : calls_(calls) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", lot);
    }

    void play(std::vector<Bar> bars) {
        position.assign(bars.size(), na);
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i].timestamp = (static_cast<std::int64_t>(i) + 1) * 900'000;
        run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        position.at(static_cast<std::size_t>(i)) = live_position_size();
        calls_(*this, i);
    }

    void enter(const char* id, bool buy, double units = na) {
        strategy_entry(id, buy, na, na, units);
    }

    void relative_exit(const char* id, const char* from, double distance) {
        strategy_exit(id, from, na, na, na, na, na, 100, "", na, "", distance, distance);
    }

    // The plain bracket comment differs from its loss comment. When the
    // latter is absent the general comment supplies the signal instead.
    void sell_stops(bool loss_comment) {
        if (loss_comment) {
            strategy_exit_with_leg_comments("guard", "held", above, below,
                na, na, na, 100, "bracket", na, "", na, na, std::nullopt, "loss");
        } else {
            strategy_exit("guard", "held", above, below, na, na, na, 100, "bracket");
        }
        strategy_entry("turn", false, na, below);
    }

    std::vector<double> position;
private:
    Calls calls_;
};

enum class Match { same, different, not_compared };

// Read the first position before the orders under test, so a missing setup
// can never be turned into an expected difference.
bool starts(const Book& b, int bar, double expected) {
    const auto& error = b.last_error();
    for (std::size_t i = 0; i < b.position.size(); ++i) {
        if (!error.empty() || !std::isfinite(b.position[i])) {
            std::fprintf(stderr, "NOT COMPARED: expected a completed bar %zu and no error; "
                         "position=%g error='%s'\n", i, b.position[i], error.c_str());
            return false;
        }
    }
    const double actual = b.position.at(static_cast<std::size_t>(bar));
    if (actual == expected) return true;
    std::fprintf(stderr, "NOT COMPARED: starting position on bar %d expected %g, got %g\n",
                 bar, expected, actual);
    return false;
}

// Signed units describe the trade's opening side. A null exit denotes a lot
// left open, except for a flatten, whose public result is its fill on that
// bar, independent of the host's spelling for an unnamed close.
struct Lot {
    const char* from;
    const char* to;
    double units;
    int entry_bar;
    int exit_bar = -1;
    double exit_price = na;
    const char* entry_signal = nullptr;
    double entry_price = na;
};

std::string_view signal(const Trade& t) {
    return t.entry_comment.empty() ? t.entry_id : t.entry_comment;
}

bool matches(const Trade& t, const Lot& w) {
    return t.entry_id == w.from && (!w.to || t.exit_id == w.to)
        && t.is_long == (w.units > 0) && t.qty == std::abs(w.units)
        && t.entry_bar_index == w.entry_bar && t.open_at_end == (w.exit_bar < 0)
        && (w.exit_bar < 0 || t.exit_bar_index == w.exit_bar)
        && (w.exit_bar < 0 || w.to || !t.exit_from_bracket)
        && (std::isnan(w.exit_price) || t.exit_price == w.exit_price)
        && (!w.entry_signal || signal(t) == w.entry_signal)
        && (std::isnan(w.entry_price) || t.entry_price == w.entry_price);
}

Match trades(const Book& b, double end, std::initializer_list<Lot> lots) {
    const int count = b.report_trade_count();
    bool ok = count == static_cast<int>(lots.size()) && b.position.back() == end;
    int i = 0;
    for (const auto& w : lots) {
        if (i < count && !matches(b.get_report_trade(i), w)) ok = false;
        ++i;
    }
    if (ok) return Match::same;
    std::fprintf(stderr, "position expected %g, got %g; report rows expected %zu, got %d\n",
                 end, b.position.back(), lots.size(), count);
    for (const auto& w : lots)
        std::fprintf(stderr, "  expected %s -> %s, units %g, bars %d/%d\n",
                     w.from, w.to ? w.to : (w.exit_bar < 0 ? "open" : "close all"),
                     w.units, w.entry_bar, w.exit_bar);
    for (int j = 0; j < count; ++j) {
        const Trade t = b.get_report_trade(j);
        std::fprintf(stderr, "  got %s (%s) -> %s, units %g, bars %d/%d, prices %g/%g%s\n",
                     t.entry_id.c_str(), t.entry_comment.c_str(), t.exit_id.c_str(),
                     t.is_long ? t.qty : -t.qty, t.entry_bar_index, t.exit_bar_index,
                     t.entry_price, t.exit_price, t.open_at_end ? ", open" : "");
    }
    return Match::different;
}

// Issue #1495, open: two stops reached at one point. The fixed-size,
// unmagnified case books the exit first. The separating condition is unknown.
Match exit_before_funded_stop() {
    Book b(fixed(0), [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) {
            s.strategy_entry("turn", false, na, below);
            s.strategy_exit("guard", "held", na, below);
        }
    });
    b.play({flat(), flat(), sweep(mid + 1, below - 1), flat()});
    if (!starts(b, 1, held)) return Match::not_compared;
    const double sale = held + held;
    return trades(b, -sale, {{"held", "guard", held, 1, 2, below},
                             {"turn", nullptr, -sale, 2, -1, na, nullptr, below}});
}

Config close_only_stop() { return percent(150, mid * 16, 1); }
void stop_bars(Book& b) {
    b.play({flat(), flat(), flat(), sweep(mid + 1, below - 1), flat()});
}

// Issue #1523, open: two stops reached at one point. Here the reversing
// stop only closes; the exit opens the short. The separating condition is unknown.
Match closing_stop_before_exit() {
    Book b(close_only_stop(), [](Book& s, int i) {
        if (i == 0) s.enter("held", true, held);
        if (i == 1) s.sell_stops(true);
    });
    stop_bars(b);
    if (!starts(b, 2, held)) return Match::not_compared;
    return trades(b, -held, {{"held", "turn", held, 1, 3, below},
                             {"guard", nullptr, -held, 3, -1, na, "loss", below}});
}

// Issue #1225: the short's stop is called after the two market entries.
// At the gapped open it buys a second long piece between the two entries.
Match exit_buys_between_entries() {
    constexpr double share = 10, capital = mid * 160;
    constexpr double units = capital * share / 100 / mid;
    Book b(percent(share, capital, 2), [](Book& s, int i) {
        if (i == 0) s.enter("short", false);
        if (i == 1) s.strategy_exit("guard", "short", na, mid + 8);
        if (i == 2) {
            s.enter("buy", true);
            s.enter("short", false);
            s.strategy_exit("guard", "short", na, above);
        }
    });
    b.play({flat(), flat(), flat(), flat(above + 1), flat(above + 1)});
    if (!starts(b, 2, -units)) return Match::not_compared;
    return trades(b, 0, {{"short", "buy", -units, 1, 3, above + 1},
                         {"buy", "short", units, 3, 3, above + 1},
                         {"guard", "short", units, 3, 3, above + 1, "guard"}});
}

// Issue #1225: held long, stop called after both entries. The stop trades
// after the entries and books a short with its own signal. The recorded
// total was about twice the held size; here all sizing closes are equal.
Match exit_opens_short_after_entries() {
    constexpr double share = 10, capital = mid * 160;
    constexpr double units = capital * share / 100 / mid;
    Book b(percent(share, capital, 2), [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) s.strategy_exit("guard", "held", na, mid - 8);
        if (i == 2) {
            s.enter("sell", false);
            s.enter("held", true);
            s.strategy_exit("guard", "held", na, below);
        }
    });
    b.play({flat(), flat(), flat(), flat(below - 1), flat(below - 1)});
    if (!starts(b, 2, units)) return Match::not_compared;
    const int n = b.report_trade_count();
    bool found_guard = false, bought_again = false;
    double open_short = 0, sold_held = 0;
    for (int i = 0; i < n; ++i) {
        const auto t = b.get_report_trade(i);
        if (!t.open_at_end && t.is_long && t.entry_id == "held" && t.exit_id == "sell"
            && t.entry_bar_index == 1 && t.exit_bar_index == 3) sold_held += t.qty;
        if (!t.open_at_end && t.is_long && t.entry_id == "held"
            && t.entry_bar_index == 3 && t.exit_bar_index == 3) bought_again = true;
        if (t.open_at_end && !t.is_long && t.entry_bar_index == 3) {
            open_short += t.qty;
            if (signal(t) == "guard" && t.entry_price == below - 1 && t.qty > 0)
                found_guard = true;
        }
    }
    if (sold_held == units && bought_again && found_guard && open_short == -b.position.back()
        && open_short == 2 * units) return Match::same;
    std::fprintf(stderr, "expected held long sold and guard short at the open, total %g; "
                 "held sold=%g bought again=%d guard short=%d short units=%g end=%g\n",
                 2 * units, sold_held, bought_again, found_guard, open_short, b.position.back());
    return Match::different;
}

// PR #1434: a single market turn, then the outgoing long's bracket.
// The open is through the stop, yet only the turn trades.
Match single_turn_past_stop() {
    Book b(fixed(), [](Book& s, int i) {
        if (i == 0) s.enter("held", true, held);
        if (i == 1) {
            s.enter("turn", false, held);
            s.strategy_exit("guard", "held", above, below);
        }
    });
    b.play({flat(), flat(), flat(below - 1), flat(below - 1)});
    if (!starts(b, 1, held)) return Match::not_compared;
    return trades(b, -held, {{"held", "turn", held, 1, 2, below - 1},
                             {"turn", nullptr, -held, 2, -1, na, nullptr, below - 1}});
}

// Issue #1305: the held long's bracket is called BEFORE the two entries
// processed at the closing print. Its marketable stop never fills. The
// capture names no final position or lot quantities for this ordering.
Match bracket_before_entries_at_close() {
    auto c = fixed();
    c.process_orders_on_close = true;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 2) {
            s.strategy_exit("guard", "held", above, mid + 1);
            s.enter("sell", false);
            s.enter("held", true);
        }
    });
    b.play({flat(), flat(), sweep(above + 1, below), flat()});
    if (!starts(b, 2, held)) return Match::not_compared;
    bool sell_filled = false;
    bool guard_filled = false;
    for (int i = 0; i < b.report_trade_count(); ++i) {
        const auto t = b.get_report_trade(i);
        if (t.entry_id == "guard" || t.exit_id == "guard" || signal(t) == "guard")
            guard_filled = true;
        if ((!t.open_at_end && t.exit_id == "sell" && t.exit_bar_index == 2)
            || (t.entry_id == "sell" && t.entry_bar_index == 2)) sell_filled = true;
    }
    if (!sell_filled) {
        std::fprintf(stderr, "NOT COMPARED: expected the sell at the closing print, observed none\n");
        return Match::not_compared;
    }
    if (guard_filled) {
        std::fprintf(stderr, "expected no guard fill, observed a guard trade\n");
        return Match::different;
    }
    return Match::same;
}

// Issue #803: a half-size limit and a stop for the rest use the incoming
// short's size. Its fill bar reaches the limit; a later bar reaches the stop.
Match bracket_uses_new_size() {
    constexpr double new_size = 2, old_size = 2 * new_size;
    Book b(fixed(0), [](Book& s, int i) {
        if (i == 0) s.enter("held", true, old_size);
        if (i == 1) {
            s.enter("turn", false, new_size);
            s.strategy_exit("half", "turn", below, above, na, na, na, 50);
            s.strategy_exit("rest", "turn", na, above);
        }
    });
    b.play({flat(), flat(), sweep(mid + 1, below - 1), sweep(above + 1, mid - 1), flat()});
    if (!starts(b, 1, old_size)) return Match::not_compared;
    return trades(b, 0, {{"held", "turn", old_size, 1, 2, mid},
                         {"turn", "half", -new_size / 2, 2, 2, below},
                         {"turn", "rest", -new_size / 2, 2, 3, above}});
}

// Issue #1045: the entry name is reused for the short. The long's
// untouched bracket ends; only the later explicit flatten takes the short.
Match reused_name_ends_old_bracket() {
    auto c = fixed();
    c.process_orders_on_close = true;
    c.close_entries_rule_any = true;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.enter("same", true);
        if (i == 1) s.strategy_exit("guard", "same", mid * 1.05, mid * .95);
        if (i == 2) s.enter("same", false);
        if (i == 5) s.strategy_close_all();
    }, .01);
    b.play({flat(), flat(), flat(), flat(), flat(), flat(), flat()});
    if (!starts(b, 2, held)) return Match::not_compared;
    return trades(b, 0, {{"same", "same", held, 0, 2, mid},
                         {"same", nullptr, -held, 2, 5, mid}});
}

// Issue #1048: the distant stop entry has no filled lot when another
// position reverses. Its relative bracket still applies to its later fill.
Match resting_entry_keeps_exit() {
    constexpr double tick = .25, ticks = 20, distance = tick * ticks;
    Book b(fixed(2), [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) {
            s.strategy_entry("waiting", true, na, mid * 2);
            s.relative_exit("attached", "waiting", ticks);
        }
        if (i == 2) s.enter("turn", false);
        if (i == 3 || i == 6) s.strategy_close_all();
        if (i == 4) s.enter("waiting", true);
    }, tick);
    b.play({flat(), flat(), flat(), flat(), flat(), sweep(mid + distance + tick, mid),
            flat(), flat()});
    if (!starts(b, 2, held) || !starts(b, 3, -held) || !starts(b, 4, 0))
        return Match::not_compared;
    return trades(b, 0, {{"held", "turn", held, 1, 3, mid},
                         {"turn", nullptr, -held, 3, 4, mid},
                         {"waiting", "attached", held, 5, 5, mid + distance}});
}

// PR #215: at the signal, the affordable price rounds below the print.
// The next open is identical, so no opening gap can cause the refusal.
// Reach just one of the already standing legs on each of two paths.
Match dropped_turn_keeps_bracket() {
    // Buying one lot step less than one unit fits the money exactly. At
    // ten significant digits its affordable price is still a tick short.
    constexpr double funds = 16, lot = 0x1p-32;
    constexpr double tick = funds * lot, quote = funds + tick;
    bool both = true;
    for (bool reaches_stop : {true, false}) {
        Book b(percent(100, funds, 0), [](Book& s, int i) {
            if (i == 0) {
                s.enter("held", false, .25);
                s.strategy_exit("standing", "held", quote - .25, quote + .25);
            }
            if (i == 2) s.enter("attempt", true);
        }, tick, lot);
        const double level = quote + (reaches_stop ? .25 : -.25);
        b.play({flat(quote), flat(quote), flat(quote), flat(quote),
                {quote, reaches_stop ? level + tick : quote,
                 reaches_stop ? quote : level - tick, quote, 1, 0}, flat(quote)});
        if (!starts(b, 2, -.25) || !starts(b, 3, -.25)) return Match::not_compared;
        if (trades(b, 0, {{"held", "standing", -.25, 1, 4, level}}) != Match::same)
            both = false;
    }
    return both ? Match::same : Match::different;
}

// Issue #1150: the entry precedes the flatten. The exit of the old lot
// names the entry, and that entry's own lot stays open.
Match turn_names_held_lots_exit() {
    Book b(fixed(), [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) {
            s.enter("turn", false);
            s.strategy_close_all();
        }
    });
    b.play({flat(), flat(), flat(), flat()});
    if (!starts(b, 1, held)) return Match::not_compared;
    return trades(b, -held, {{"held", "turn", held, 1, 2, mid},
                             {"turn", nullptr, -held, 2}});
}

// Issue #1523: without a separate loss comment the exit's new lot
// carries the ordinary bracket comment as its entry signal.
Match exit_comment_names_new_lot() {
    Book b(close_only_stop(), [](Book& s, int i) {
        if (i == 0) s.enter("held", true, held);
        if (i == 1) s.sell_stops(false);
    });
    stop_bars(b);
    if (!starts(b, 2, held)) return Match::not_compared;
    return trades(b, -held, {{"held", "turn", held, 1, 3, below},
                             {"guard", nullptr, -held, 3, -1, na, "bracket", below}});
}

// Issue #694: same entry id, distinct entry prices, tick exits called on
// every bar. The higher second entry's stop is reached first. FIFO charges
// that stop to the older lot, then the lower stop to the newer one.
Match older_lot_takes_first_stop() {
    constexpr double higher = mid + 4, distance = 8;
    Book b(percent(10, mid * 11, 2), [](Book& s, int i) {
        if (i == 0 || i == 2) s.enter("add", true);
        s.relative_exit("guard", "add", distance);
    });
    b.play({flat(), flat(), flat(higher), flat(higher),
            {higher, higher + 1, mid - distance - 1, higher, 1, 0}, flat(higher)});
    // Both entries must have equal quantities for the first exit to take
    // the entire oldest lot. Read them before the two stops are reached.
    if (!starts(b, 1, held) || !starts(b, 3, held * 2)) return Match::not_compared;
    return trades(b, 0, {{"add", "guard", held, 1, 4, higher - distance, nullptr, mid},
                         {"add", "guard", held, 3, 4, mid - distance, nullptr, higher}});
}

// Each observed difference has one switch. An empty mark means an ordinary
// test; a nonempty mark must be removed as soon as its row matches.
constexpr const char* mark_exit_before_funded_stop = nullptr;
constexpr const char* mark_closing_stop_before_exit = "open: two stops reached at one point";
constexpr const char* mark_exit_buys_between_entries = nullptr;
constexpr const char* mark_exit_opens_short_after_entries = "each order fills as one signed transaction";
constexpr const char* mark_single_turn_past_stop = "an exit ends when its trade's lots are gone";
constexpr const char* mark_bracket_before_entries_at_close = nullptr;
constexpr const char* mark_bracket_uses_new_size = nullptr;
constexpr const char* mark_reused_name_ends_old_bracket = nullptr;
constexpr const char* mark_resting_entry_keeps_exit = nullptr;
constexpr const char* mark_dropped_turn_keeps_bracket = nullptr;
constexpr const char* mark_turn_names_held_lots_exit = "each order fills as one signed transaction";
constexpr const char* mark_exit_comment_names_new_lot = "each order fills as one signed transaction";
constexpr const char* mark_older_lot_takes_first_stop = nullptr;

struct Row {
    std::string_view name;
    Match (*check)();
    const char* mark;
};

constexpr Row rows[] = {
    {"reversal_rules_b_exit_before_funded_stop", exit_before_funded_stop, mark_exit_before_funded_stop},
    {"reversal_rules_b_closing_stop_before_exit", closing_stop_before_exit, mark_closing_stop_before_exit},
    {"reversal_rules_b_exit_buys_between_entries", exit_buys_between_entries, mark_exit_buys_between_entries},
    {"reversal_rules_b_exit_opens_short_after_entries", exit_opens_short_after_entries, mark_exit_opens_short_after_entries},
    {"reversal_rules_b_single_turn_past_stop", single_turn_past_stop, mark_single_turn_past_stop},
    {"reversal_rules_b_bracket_before_entries_at_close", bracket_before_entries_at_close, mark_bracket_before_entries_at_close},
    {"reversal_rules_b_bracket_uses_new_size", bracket_uses_new_size, mark_bracket_uses_new_size},
    {"reversal_rules_b_reused_name_ends_old_bracket", reused_name_ends_old_bracket, mark_reused_name_ends_old_bracket},
    {"reversal_rules_b_resting_entry_keeps_exit", resting_entry_keeps_exit, mark_resting_entry_keeps_exit},
    {"reversal_rules_b_dropped_turn_keeps_bracket", dropped_turn_keeps_bracket, mark_dropped_turn_keeps_bracket},
    {"reversal_rules_b_turn_names_held_lots_exit", turn_names_held_lots_exit, mark_turn_names_held_lots_exit},
    {"reversal_rules_b_exit_comment_names_new_lot", exit_comment_names_new_lot, mark_exit_comment_names_new_lot},
    {"reversal_rules_b_older_lot_takes_first_stop", older_lot_takes_first_stop, mark_older_lot_takes_first_stop},
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        for (const auto& row : rows) {
            if (row.name != argv[1]) continue;
            const Match result = row.check();
            if (result == Match::not_compared) {
                std::fprintf(stderr, "NOT COMPARED %s: see setup values above\n", argv[1]);
                return 2;
            }
            if (row.mark) {
                if (result == Match::different) {
                    std::printf("%s: expected difference: %s\n", argv[1], row.mark);
                    return 0;
                }
                std::fprintf(stderr, "FAIL %s: unexpected pass: remove the mark %s\n", argv[1], row.mark);
                return 1;
            }
            std::printf("%s %s\n", result == Match::same ? "PASS" : "FAIL", argv[1]);
            return result == Match::same ? 0 : 1;
        }
    }
    std::fprintf(stderr, "NOT COMPARED: expected one registered row name, got %s\n",
                 argc == 2 ? argv[1] : "a different argument count");
    return 2;
}

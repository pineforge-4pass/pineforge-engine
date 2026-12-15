#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cassert>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::array<Bar, 6> bars{{
    {100, 101,  99, 100, 1, 1704067200000LL},
    {101, 103, 100, 102, 1, 1704067260000LL},
    {102, 104,  98, 101, 1, 1704067320000LL},
    {103, 104,  96, 102, 1, 1704067380000LL},
    {104, 107,  93, 100, 1, 1704067440000LL},
    {102, 104, 100, 101, 1, 1704067500000LL},
}};

struct Script final : source::PineStrategyHost {
    using Body = std::function<void(Script&, int)>;
    using source::PineStrategyHost::closed_trade_entry_bar_index;
    using source::PineStrategyHost::closed_trade_exit_bar_index;
    using source::PineStrategyHost::closed_trade_exit_comment;
    using source::PineStrategyHost::closed_trade_exit_id;
    using source::PineStrategyHost::closed_trade_exit_price;
    using source::PineStrategyHost::closed_trade_size;

    explicit Script(Body body, const source::PineStrategyConfig& config = {})
        : body(std::move(body)) {
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(signed_position_size());
        averages.push_back(position_avg_price());
        closed.push_back(trade_count());
        const bool flat = signed_position_size() == 0;
        runups.push_back(flat ? 0 : open_trade_max_runup(0));
        drawdowns.push_back(flat ? 0 : open_trade_max_drawdown(0));
        body(*this, pine_bar_index());
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.closed_trade_count)
            ranges.emplace_back(fill.first_trade_index, fill.closed_trade_count);
    }

    void play() {
        run(bars.data(), static_cast<int>(bars.size()));
        assert(last_error().empty());
        assert(positions.size() == bars.size());
        assert(live_position_size() == positions.back());
        assert(trade_count() == closed.back());
    }

    Body body;
    std::vector<double> positions, averages, runups, drawdowns;
    std::vector<int> closed;
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
};

bool exit_ranges_follow_scope() {
    // Both stops have the same note and hit together.
    for (bool named : {false, true}) {
        Script script([named](Script& host, int bar) {
            if (bar != 0) return;
            host.strategy_order("A", true, 1);
            host.strategy_order("B", true, 1);
            if (named) host.strategy_exit("guard", "B", none, 97);
            host.strategy_exit("guard", "", none, 97);
        });
        script.play();
        if (script.ranges.size() != 2 || script.trade_count() != 2) {
            std::cerr << "NOT COMPARED: closing fills " << script.ranges.size()
                      << "/2, trades " << script.trade_count() << "/2\n";
            return false;
        }
        const auto& first = script.ranges.front();
        const auto& last = script.ranges.back();
        // Derived from rule 11 and rule 15 (machine play): each exit order lists the rows it closed; no TradingView reading.
        if (first.first != 0 || first.second != 1 || last.first != 1 || last.second != 1) {
            std::cerr << "FAIL: exit ranges (" << first.first << ',' << first.second << ") ("
                      << last.first << ',' << last.second << "), expected (0,1) (1,1)\n";
            return false;
        }
    }
    return true;
}

void finish_partly_open_in_window(bool buy) {
    Script script([buy](Script& host, int bar) {
        if (bar == 1) host.strategy_order("earlier", !buy, 1);
        if (bar == 2) host.strategy_entry("held", buy, none, none, 3);
        if (bar == 4) host.strategy_close("held", "trim", 1);
    });
    const pf_selected_window_config_v1 window{
        sizeof(pf_selected_window_config_v1), 1, bars[2].timestamp, bars.back().timestamp + 60'000};
    const int status = strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&script), &window);
    assert(status == 0);
    script.play();
    assert(script.native_state().kind == NativeLifecycleKind::Completed);
    const double side = buy ? 1 : -1;
    // expectation corrected: first fill bar 2 -> 3, because the first live
    // entry is called on bar 2 and fills at the next open (derived, not measured).
    assert((script.positions == std::vector<double>{0, 0, 0, 3 * side, 3 * side, 2 * side}));

    // The last open fills the close. Only the remaining units get a final mark.
    assert(script.trade_count() == 1 && script.report_trade_count() == 2);
    const auto closed = script.get_trade(0);
    const auto open = script.get_report_trade(1);
    assert(closed.entry_id == "held" && closed.entry_time == bars[3].timestamp);
    assert(closed.entry_price == bars[3].open && closed.exit_price == bars.back().open);
    assert(!closed.open_at_end && closed.qty == 1 && closed.exit_time == bars.back().timestamp);
    assert(open.entry_incarnation == closed.entry_incarnation && open.open_at_end);
    assert(open.qty == 2 && open.exit_price == bars.back().close);
    assert(script.live_position_size() == 2 * side);

    // expectation corrected: 5 up and 9 down -> 4 up and 10 down, because
    // the extremes of 107 and 93 are measured from 103 (derived, not measured).
    const double best = buy ? 4 : 10;
    const double worst = buy ? 10 : 4;
    assert(closed.max_runup == best && closed.max_drawdown == worst);
    assert(open.max_runup == 2 * best && open.max_drawdown == 2 * worst);
}

void close_all_comment_in_window() {
    Script script([](Script& host, int bar) {
        if (bar == 1) host.strategy_close_all("prior");
        if (bar == 2) host.strategy_entry("held", true, none, none, 1);
        if (bar == 4) host.strategy_close_all("live");
    });
    const pf_selected_window_config_v1 window{
        sizeof(pf_selected_window_config_v1), 1, bars[2].timestamp, bars.back().timestamp + 60'000};
    const int status = strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&script), &window);
    assert(status == 0);
    script.play();
    assert(script.trade_count() == 1 && script.get_trade(0).exit_comment == "live");
}

void hold_then_close(bool buy) {
    Script script([buy](Script& host, int bar) {
        if (bar == 0) host.strategy_entry("held", buy, none, none, 2, "in");
        if (bar == 3) host.strategy_close("held", "out");
    });
    script.play();
    const double size = buy ? 2 : -2;
    assert((script.positions == std::vector<double>{0, size, size, size, 0, 0}));
    assert((script.closed == std::vector<int>{0, 0, 0, 0, 1, 1}));
    assert(script.trade_count() == 1 && script.report_trade_count() == 1);
    const auto trade = script.get_trade(0);
    assert(trade.is_long == buy && trade.qty == 2 && !trade.open_at_end);
    assert(trade.entry_id == "held" && trade.entry_comment == "in" && trade.exit_comment == "out");
    assert(trade.entry_time == bars[1].timestamp && trade.entry_price == 101);
    assert(trade.exit_time == bars[4].timestamp && trade.exit_price == 104);
    assert(trade.pnl == size * 3);
}

void limit_waits_three_bars(bool buy) {
    const double limit = buy ? 95 : 105;
    Script script([=](Script& host, int bar) {
        if (bar == 0) host.strategy_entry("resting", buy, limit);
        if (bar == 4) host.strategy_close("resting", "done", none, 100, false, 7);
    });
    script.play();
    assert((script.positions == std::vector<double>{0, 0, 0, 0, buy ? 1.0 : -1.0, 0}));
    assert(script.averages[4] == limit);
    assert(script.trade_count() == 1);
    const auto trade = script.get_trade(0);
    assert(trade.is_long == buy && trade.entry_id == "resting");
    assert(trade.entry_bar_index == 4 && trade.entry_time == bars[4].timestamp);
    assert(trade.entry_price == limit && trade.exit_price == bars[5].open);
    assert(trade.exit_bar_index == 5 && trade.exit_comment == "done");
}

void turn_and_stay_open(bool buy) {
    Script script([buy](Script& host, int bar) {
        if (bar == 0) host.strategy_entry("first", buy, none, none, 2);
        if (bar == 2) host.strategy_entry("second", !buy, none, none, 3);
    });
    script.play();
    const double first = buy ? 2 : -2;
    const double second = buy ? -3 : 3;
    assert((script.positions == std::vector<double>{0, first, first, second, second, second}));
    assert(script.averages[2] == 101 && script.averages[3] == 103);
    assert((script.closed == std::vector<int>{0, 0, 0, 1, 1, 1}));
    assert(script.trade_count() == 1 && script.report_trade_count() == 2);
    const auto closed = script.get_trade(0);
    assert(closed.entry_id == "first" && closed.is_long == buy && closed.qty == 2);
    assert(closed.exit_time == bars[3].timestamp && closed.exit_price == 103);

    // The last mark belongs to the report. The lot is still open.
    const auto open = script.get_report_trade(1);
    assert(open.open_at_end && open.entry_id == "second" && open.is_long != buy);
    assert(open.qty == 3 && open.entry_price == 103 && open.entry_time == bars[3].timestamp);
    assert(open.exit_price == bars.back().close && open.exit_time == bars.back().timestamp);
    assert(open.pnl == second * (bars.back().close - 103));
    assert(script.live_position_size() == second);

    // Its three units turned at 103, before a bar up to 107 and down to 93.
    // The script read the same figures at each close, first those of the two
    // units from 101.
    const double best = buy ? 30 : 12;
    const double worst = buy ? 12 : 30;
    assert(open.max_runup == best && open.max_drawdown == worst);
    assert((script.runups ==
            std::vector<double>{0, buy ? 4.0 : 2.0, 6, buy ? 21.0 : 3.0, best, best}));
    assert((script.drawdowns ==
            std::vector<double>{0, buy ? 2.0 : 4.0, 6, buy ? 3.0 : 21.0, worst, worst}));
}

void open_in_the_last_bar(bool buy) {
    source::PineStrategyConfig config;
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = 0.5;
    Script script([buy](Script& host, int bar) {
        if (bar == 4) host.strategy_entry("late", buy, none, none, 1);
    }, config);
    script.play();
    assert(script.trade_count() == 0 && script.report_trade_count() == 1);
    const auto open = script.get_report_trade(0);
    assert(open.open_at_end && open.entry_price == 102);

    assert(open.max_runup == 1.5 && open.max_drawdown == 2.5);
    // The opening fee reduces run-up and increases drawdown once each (TradingView t2of and t2os).
    // TradingView reading: t2of showed 53.22 run-up on the three units left open, 17.74 each after a fee of 3. Here 2 less 0.5 gives 1.5.
    assert(script.runups.back() == 1.5);
    // TradingView reading: t2os showed 25.59 drawdown on the three units left open, 8.53 each including a fee of 3. Here 2 plus 0.5 gives 2.5.
    assert(script.drawdowns.back() == 2.5);
}

// TradingView charges the opening fee once, clips a small gain at zero,
// and leaves three quarters of both extremes after a one-unit cut.
void fee_and_cut(bool recalculate, bool cut) {
    source::PineStrategyConfig config;
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
    config.commission_value = 3;
    config.calc_on_order_fills = recalculate;
    config.initial_capital = 100000;
    bool placed = false, sent = false;
    double before_up = none, before_down = none;
    Script host([&](Script& s, int bar) {
        if (bar == 0 && !placed) {
            placed = true;
            s.strategy_entry("entry", true, none, none, 4);
        }
        if (bar == 2 && !sent) {
            sent = true;
            before_up = s.runups.back();
            before_down = s.drawdowns.back();
            s.strategy_close("entry", "", cut ? 1 : 4);
        }
    }, config);
    host.set_syminfo_mintick(0.01);
    auto feed = bars;
    for (auto& bar : feed) bar.open = bar.high = bar.low = bar.close = 100;
    feed[2].high = cut ? 120.74 : 102.24;
    feed[2].low = cut ? 94.47 : 98.57;
    host.run(feed.data(), static_cast<int>(feed.size()));
    assert(host.last_error().empty() && host.trade_count() == 1);
    const auto close = host.get_trade(0);
    const auto near = [](double a, double b) { return std::abs(a - b) < 1e-9; };
    assert(near(close.max_runup, cut ? 17.74 : 0));
    assert(near(close.max_drawdown, cut ? 8.53 : 17.72));
    if (!cut) return;
    assert(near(before_up, 70.96) && near(before_down, 34.12));
    assert(near(host.runups.back(), 53.22) && near(host.drawdowns.back(), 25.59));
    assert(host.report_trade_count() == 2);
    const auto rest = host.get_report_trade(1);
    assert(rest.open_at_end && rest.qty == 3);
    assert(near(rest.max_runup, 53.22) && near(rest.max_drawdown, 25.59));
}

bool close_places() {
    constexpr auto label = R"(Rule 5: "k = the number of that call in the script's text, from 0")";
    constexpr auto first = "Close entry(s) order strategy.close_0";
    constexpr auto second = "Close entry(s) order strategy.close_1";
    source::PineStrategyConfig config;
    config.pyramiding = 2;
    bool ok = true;
    const auto check = [&](const char* name, bool have_a, int sale_bar, const Script::Body& calls) {
        Script s([&](Script& host, int bar) {
            if (bar == 0) {
                if (have_a) host.strategy_entry("A", true, none, none, 1);
                host.strategy_entry("B", true, none, none, 1);
            }
            calls(host, bar);
        }, config);
        s.run(bars.data(), static_cast<int>(bars.size()));
        const int lots = have_a ? 2 : 1;
        if (s.last_run_status() || !s.last_error().empty() || s.positions.size() != bars.size()
            || s.positions[2] != lots) {
            std::cerr << "NOT COMPARED " << label << " " << name << ": status "
                      << s.last_run_status() << "/0, error '" << s.last_error() << "'/'', bars "
                      << s.positions.size() << "/" << bars.size() << ", held "
                      << (s.positions.size() > 2 ? s.positions[2] : none) << "/" << lots << '\n';
            ok = false;
            return;
        }
        const int sold = sale_bar >= 0 ? 1 : 0;
        if (s.trade_count() != sold || s.report_trade_count() != lots
            || s.live_position_size() != lots - sold) {
            std::cerr << "FAIL " << label << " " << name << ": closed " << s.trade_count()
                      << "/" << sold << ", total " << s.report_trade_count() << "/" << lots
                      << ", held " << s.live_position_size() << "/" << lots - sold
                      << "; NOT COMPARED: trade fields\n";
            ok = false;
            return;
        }
        // The close names B. FIFO takes A first when both lots are held.
        for (int i = 0; i < lots; ++i) {
            const auto trade = s.get_report_trade(i);
            const auto entry = have_a && i == 0 ? "A" : "B";
            const bool open = i >= sold;
            if (trade.entry_id != entry || trade.qty != 1 || trade.open_at_end != open) {
                std::cerr << "FAIL " << label << " " << name << ": lot " << trade.entry_id
                          << "/" << entry << ", units " << trade.qty << "/1, open "
                          << trade.open_at_end << "/" << open << '\n';
                ok = false;
            }
        }
        if (sold) {
            const auto trade = s.get_trade(0);
            if (trade.exit_bar_index != sale_bar || trade.exit_comment != "cB"
                || s.closed_trade_exit_id(0) != "Close entry(s) order B") {
                std::cerr << "FAIL " << label << " " << name << ": exit " << s.closed_trade_exit_id(0)
                          << "/Close entry(s) order B, comment " << trade.exit_comment
                          << "/cB, bar " << trade.exit_bar_index << "/" << sale_bar << '\n';
                ok = false;
            }
        }
    };

    check("one written close without a place", true, -1, [=](Script& s, int bar) {
        if (bar != 2) return;
        for (const auto* id : {"A", "B"}) s.strategy_close(id);
        s.strategy_cancel(first);
    });
    for (bool reverse : {false, true}) {
        check(reverse ? "loop B,A" : "loop A,B", true, -1, [=](Script& s, int bar) {
            if (bar != 2) return;
            for (bool a : {!reverse, reverse})
                s.strategy_close(a ? "A" : "B", a ? "cA" : "cB", none, none, false, 1);
            s.strategy_cancel(first);
        });
    }
    const auto pair = [](bool skip_a, const char* cancel) {
        return [=](Script& s, int bar) {
            if (bar != 2) return;
            if (!skip_a) s.strategy_close("A", "cA", none, none, false, 1);
            s.strategy_close("B", "cB", none, none, false, 2);
            s.strategy_cancel(cancel);
        };
    };
    check("both calls", true, 3, pair(false, first));
    check("skip A, cancel first", true, 3, pair(true, first));
    check("skip A, cancel second", true, -1, pair(true, second));

    const auto absent = [](bool repeat, const char* cancel) {
        return [=](Script& s, int bar) {
            if (bar == 2 || (repeat && bar == 3))
                s.strategy_close("A", "cA", none, none, false, 1);
            if (bar == 4) {
                s.strategy_close("B", "cB", none, none, false, 2);
                s.strategy_cancel(cancel);
            }
        };
    };
    check("absent A", false, -1, absent(false, second));
    check("absent A twice", false, 5, absent(true, first));
    check("B before cancel all", true, 4, [=](Script& s, int bar) {
        if (bar == 3) s.strategy_close("A", "cA", none, none, false, 1);
        if (bar == 2 || bar == 3) s.strategy_close("B", "cB", none, none, false, 2);
        if (bar == 2) s.strategy_cancel_all();
        if (bar == 3) s.strategy_cancel(first);
    });
    return ok;
}
struct Sale {
    const char* id;
    const char* comment;
    double price;
    int entry_bar = 1;
    int exit_bar = 4;
    double units = 1;
};

bool close_names_and_lots() {
    constexpr auto first = "Close entry(s) order strategy.close_0";
    constexpr auto second = "Close entry(s) order strategy.close_1";
    constexpr auto third = "Close entry(s) order strategy.close_2";
    constexpr auto position = "Close position order";
    auto feed = bars;
    for (auto& bar : feed) bar.open = bar.high = bar.low = bar.close = 100;
    feed[4].high = 120;
    source::PineStrategyConfig config;
    config.pyramiding = 2;
    config.close_entries_rule_any = true;
    bool ok = true;
    const auto check = [&](int line, const Script::Body& send, std::initializer_list<Sale> sales,
                           double left) {
        Script s(send, config);
        s.run(feed.data(), static_cast<int>(feed.size()));
        if (s.last_run_status() || !s.last_error().empty() || s.positions.size() != feed.size()
            || s.trade_count() != static_cast<int>(sales.size())) {
            std::cerr << "FAIL line " << line << ": status " << s.last_run_status() << "/0, error '"
                      << s.last_error() << "'/'', bars " << s.positions.size() << "/" << feed.size()
                      << ", trades " << s.trade_count() << "/" << sales.size()
                      << "; NOT COMPARED: sale fields\n";
            ok = false;
            return;
        }
        if (s.positions.back() != left) {
            std::cerr << "FAIL line " << line << ": position " << s.positions.back() << "/" << left << '\n';
            ok = false;
        }
        int i = 0;
        for (const auto& sale : sales) {
            if (s.closed_trade_exit_id(i) != sale.id || s.closed_trade_exit_comment(i) != sale.comment
                || s.closed_trade_exit_price(i) != sale.price || s.closed_trade_size(i) != sale.units
                || s.closed_trade_entry_bar_index(i) != sale.entry_bar
                || s.closed_trade_exit_bar_index(i) != sale.exit_bar) {
                std::cerr << "FAIL line " << line << ": trade " << i << ", id "
                          << s.closed_trade_exit_id(i) << "/" << sale.id << ", comment "
                          << s.closed_trade_exit_comment(i) << "/" << sale.comment << ", price "
                          << s.closed_trade_exit_price(i) << "/" << sale.price << ", units "
                          << s.closed_trade_size(i) << "/" << sale.units << ", entry "
                          << s.closed_trade_entry_bar_index(i) << "/" << sale.entry_bar << ", exit "
                          << s.closed_trade_exit_bar_index(i) << "/" << sale.exit_bar << '\n';
                ok = false;
            }
            ++i;
        }
    };
    const auto hold = [](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("B", true, none, none, 2);
    };
    const auto close = [](Script& s) { s.strategy_close("B", "cut", 1, none, false, 2); };
    const auto sell = [=](Script& s, const char* text) {
        s.strategy_order(second, false, 1, 110, none, "", 0, text);
    };
    const Sale cut{"Close entry(s) order B", "cut", 100};
    const Sale plain{second, "first", 110};
    // Recorded on TradingView (2026-12-15): A close by entry id leaves its plain namesake working.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 3) { sell(s, "first"); close(s); }
    }, {cut, plain}, 0);
    // Recorded on TradingView (2026-12-15): Placing the plain order second leaves the close working.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 3) { close(s); sell(s, "first"); }
    }, {cut, plain}, 0);
    // Recorded on TradingView (2026-12-15): The repeat replaces only the plain order's comment.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 3) { sell(s, "first"); close(s); sell(s, "second"); }
    }, {cut, {second, "second", 110}}, 0);
    const auto member = [=](Script& s) { s.strategy_order(second, false, 1, 115, none, "G", 1, "far"); };
    const auto other = [](Script& s) { s.strategy_order("U", false, 1, 110, none, "G", 1, "near"); };
    const Sale near{"U", "near", 110};
    // Recorded on TradingView (2026-12-15): A group member placed before the close trades after it.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 3) { member(s); other(s); close(s); }
    }, {cut, near}, 0);
    // Recorded on TradingView (2026-12-15): A member placed after the close still cancels its peer.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 3) { member(s); close(s); other(s); }
    }, {cut, near}, 0);
    // Recorded on TradingView (2026-12-15): The plain order from the previous bar still trades.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 2) sell(s, "first");
        if (bar == 3) close(s);
    }, {cut, plain}, 0);

    const auto turn = [=](Script& s) { s.strategy_entry(second, false, 110, none, 1, "turn"); };
    const Sale entry{second, "turn", 110};
    // Rule 4 sizes the turn from two units before the close and one after it.
    // Recorded on TradingView (2026-12-15): An entry sent first trades alongside the close of its name.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 3) { turn(s); close(s); }
    }, {cut, entry}, -2);
    // Recorded on TradingView (2026-12-15): An entry sent second also leaves the close to trade.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 3) { close(s); turn(s); }
    }, {cut, entry}, -1);

    const auto take = [](Script& s, const char* id) {
        s.strategy_order(id, false, 1, none, none, "", 0, "early");
    };
    const Sale early{second, "early", 100, 1, 3};
    // Recorded on TradingView (2026-12-15): A close cannot take more from the lot its namesake cut.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 2) take(s, second);
        if (bar == 3) close(s);
    }, {early}, 1);
    // Recorded on TradingView (2026-12-15): The same name can still close the second lot.
    check(__LINE__, [&](Script& s, int bar) {
        if (bar == 0 || bar == 1) s.strategy_entry("B", true, none, none, 1);
        if (bar == 2) take(s, second);
        if (bar == 3) close(s);
    }, {early, {cut.id, cut.comment, 100, 2}}, 0);
    // Recorded on TradingView (2026-12-15): A sale under another name leaves the rest for the close.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 2) take(s, "other");
        if (bar == 3) close(s);
    }, {{"other", "early", 100, 1, 3}, cut}, 0);

    const auto pair = [&](const char* cancel) {
        return [&, cancel](Script& s, int bar) {
            hold(s, bar);
            if (bar != 3) return;
            sell(s, "first");
            s.strategy_close("B", "cut", 1, none, false, 3);
            s.strategy_cancel(cancel);
        };
    };
    // Recorded on TradingView (2026-12-15): Cancelling number one leaves the close at number two.
    check(__LINE__, pair(second), {cut}, 1);
    // Recorded on TradingView (2026-12-15): Cancelling number two leaves the plain order at number one.
    check(__LINE__, pair(third), {plain}, 1);

    config.close_entries_rule_any = false;
    // Rule 9: the same spent id also bars a later priced exit on that lot under FIFO.
    check(__LINE__, [&](Script& s, int bar) {
        hold(s, bar);
        if (bar == 2) take(s, "reduce");
        if (bar == 3) s.strategy_exit("reduce", "B", 110, none);
    }, {{"reduce", "early", 100, 1, 3}}, 1);

    const auto after_all = [](double units, const char* cancel) {
        return [=](Script& s, int bar) {
            if (bar == 0 || bar == 2) s.strategy_entry("B", true, none, none, 2);
            if (bar == 1) s.strategy_close("");
            if (bar == 3) {
                s.strategy_close("", "", units, none, false, 1);
                s.strategy_cancel(cancel);
            }
        };
    };
    const Sale all{position, position, 100, 1, 2, 2};
    // Recorded on TradingView (2026-12-15): After close_all, cancelling zero stops the unsized close.
    check(__LINE__, after_all(none, first), {all}, 2);
    // Recorded on TradingView (2026-12-15): Cancelling one leaves the whole close with the position name.
    check(__LINE__, after_all(none, second), {all, {position, position, 100, 3, 4, 2}}, 0);
    // Recorded on TradingView (2026-12-15): After close_all, cancelling zero stops the sized close.
    check(__LINE__, after_all(1, first), {all}, 2);
    // Recorded on TradingView (2026-12-15): Cancelling one leaves a unit with the position name in both fields.
    check(__LINE__, after_all(1, second), {all, {position, position, 100, 3}}, 1);
    return ok;
}
} // namespace

int main() {
    for (bool recalculate : {false, true}) {
        fee_and_cut(recalculate, false);
        fee_and_cut(recalculate, true);
    }
    close_all_comment_in_window();
    for (bool buy : {true, false}) {
        finish_partly_open_in_window(buy);
        hold_then_close(buy);
        limit_waits_three_bars(buy);
        turn_and_stay_open(buy);
        open_in_the_last_bar(buy);
    }
    const bool names = close_names_and_lots();
    return exit_ranges_follow_scope() && close_places() && names ? 0 : 1;
}

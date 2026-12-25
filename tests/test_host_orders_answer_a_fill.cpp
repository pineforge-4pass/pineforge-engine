// SPDX-License-Identifier: Apache-2.0
// The script has called several orders for one price. The first of them fills, and the host answers that
// fill at once, while the others still wait for their turns there. They go on as if the host's order had
// come before their calls (docs/order-machine.md, *Into the book*): an exit takes what is left of its lot,
// a close no more than is held, a close of everything all of that, and an entry opens its own units.
// That holds for the host's first order of its own, and where an older one waits far away.
#include "host_order_scenes.hpp"

namespace {
using namespace host_order_scenes;
using no::Transact;

std::function<void(Host&, const std::string&)> answers(no::Request request) {
    return [request = std::move(request)](Host& h, const std::string& filled) {
        if (filled != "s") return;
        h.send("own", request);
        h.at_once("own");
    };
}

// The price has passed the exit's stop as its entry fills.
void stop(Host& h, int bar, double units, double level) {
    if (bar == 1) { h.enter("s", units); h.leave("x", "s", none, level); }
}

// Three units are held as the script buys two more and closes the first ones.
void close_of_a(Host& h, int bar) {
    if (bar == 0) h.enter("a", 3);
    if (bar == 1) { h.enter("s", 2); h.strategy_close("a"); }
}

const std::vector<Scene> scenes{
    {"a stop, and all is sold", fifo, steps, [](Host& h, int bar) { stop(h, bar, 2, 130); },
     "2 s 0/2@120, 2 own 2/0@120, holds 0, 2 s 120>120 own 2=0", answers(Host::flatten())},
    {"a stop, and all is sold at the close", on_close, steps, [](Host& h, int bar) { stop(h, bar, 2, 130); },
     "1 s 0/2@110, 1 own 2/0@110, holds 0, 2 s 110>110 own 1=0", answers(Host::flatten())},
    {"a stop of a short, and all is bought back", fifo, steps, [](Host& h, int bar) { stop(h, bar, -2, 110); },
     "2 s 0/-2@120, 2 own 2/0@120, holds 0, -2 s 120>120 own 2=0", answers(Host::flatten())},
    {"a stop, and a part is sold", fifo, steps, [](Host& h, int bar) { stop(h, bar, 4, 130); },
     "2 s 0/4@120, 2 own 3/0@120, 2 x 1/0@120, holds 0, 3 s 120>120 own 2=0, 1 s 120>120 x 2=0",
     answers(Host::reduce(3))},
    {"a stop, and one more is bought", fifo, steps, [](Host& h, int bar) { stop(h, bar, 2, 130); },
     "2 s 0/2@120, 2 own 0/1@120, 2 x 2/0@120, holds 1, 2 s 120>120 x 2=0", answers(Host::order(Transact{1}))},
    {"a stop for half of the units, and all is sold", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 2); h.strategy_exit("x", "s", none, 130, none, none, none, 50); }
    }, "2 s 0/2@120, 2 own 2/0@120, holds 0, 2 s 120>120 own 2=0", answers(Host::flatten())},
    {"a stop and one more entry, and all is sold", fifo, steps, [](Host& h, int bar) {
        stop(h, bar, 2, 130);
        if (bar == 1) h.enter("t", 1);
    }, "2 s 0/2@120, 2 own 2/0@120, 2 t 0/1@120, holds 1, 2 s 120>120 own 2=0", answers(Host::flatten())},
    // The exit was called behind the sale, but it belongs to `s` and trades with that, also behind the answer.
    {"a stop called behind an order of the host, and one more is bought", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 2); h.send("sale", Host::order(Transact{-1})); h.leave("x", "s", none, 130); }
    }, "2 s 0/2@120, 2 own 0/1@120, 2 x 2/0@120, 2 sale 1/0@120, holds 0, 2 s 120>120 x 2=0, "
       "1 own 120>120 sale 2=0", answers(Host::order(Transact{1}))},

    // The host sells the oldest units first. Under FIFO a close by name keeps its three units and goes on into
    // the next lot, under the rule "any" it belongs to the lots of its entry.
    {"a close by name, and a part of its lot is sold", fifo, steps, close_of_a,
     "1 a 0/3@110, 2 s 0/2@120, 2 own 1/0@120, 2 close 3/0@120, holds 1, 1 a 110>120 own 2=10, "
     "2 a 110>120 close 2=20, 1 s 120>120 close 2=0", answers(Host::reduce(1))},
    {"the same, any", any, steps, close_of_a,
     "1 a 0/3@110, 2 s 0/2@120, 2 own 1/0@120, 2 close 2/0@120, holds 2, 1 a 110>120 own 2=10, "
     "2 a 110>120 close 2=20", answers(Host::reduce(1))},
    {"a close by name, and its lot is sold", fifo, steps, close_of_a,
     "1 a 0/3@110, 2 s 0/2@120, 2 own 3/0@120, 2 close 2/0@120, holds 0, 3 a 110>120 own 2=30, "
     "2 s 120>120 close 2=0", answers(Host::reduce(3))},
    // `t` has yet to trade, so its unit isn't held.
    {"an entry, then a close by name, and all is sold", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("s", 2); h.enter("t", 1); h.strategy_close("a"); }
    }, "1 a 0/3@110, 2 s 0/2@120, 2 own 5/0@120, 2 t 0/1@120, holds 1, 3 a 110>120 own 2=30, 2 s 120>120 own 2=0",
     answers(Host::flatten())},

    {"a close of everything, and one more is bought", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("s", 2); h.strategy_close_all(); }
    }, "1 a 0/3@110, 2 s 0/2@120, 2 own 0/1@120, 2 close 6/0@120, holds 0, 3 a 110>120 close 2=30, "
       "2 s 120>120 close 2=0, 1 own 120>120 close 2=0", answers(Host::order(Transact{1}))},
    {"an entry, then a close of everything, and all is sold", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("s", 2); h.enter("t", 1); h.strategy_close_all(); }
    }, "1 a 0/3@110, 2 s 0/2@120, 2 own 5/0@120, 2 t 0/1@120, holds 1, 3 a 110>120 own 2=30, 2 s 120>120 own 2=0",
     answers(Host::flatten())},
    // The position is short then, so the close buys, and it was called first.
    {"a close of everything, then an entry, and more than all is sold", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("s", 2); h.strategy_close_all(); h.enter("t", 1); }
    }, "1 a 0/3@110, 2 s 0/2@120, 2 own 5/-5@120, 2 close 5/0@120, 2 t 0/1@120, holds 1, 3 a 110>120 own 2=30, "
       "2 s 120>120 own 2=0, -5 own 120>120 close 2=0", answers(Host::order(Transact{-10}))},
    {"the same, and the host turns the position back", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("s", 2); h.strategy_close_all(); h.enter("t", 1); }
    }, "1 a 0/3@110, 2 s 0/2@120, 2 own 5/-5@120, 2 two 5/2@120, 2 t 0/1@120, 2 close 2/0@120, holds 1, "
       "3 a 110>120 own 2=30, 2 s 120>120 own 2=0, -5 own 120>120 two 2=0, 2 two 120>120 close 2=0",
     [](Host& h, const std::string& filled) {
        if (filled != "s") return;
        h.send("own", Host::order(Transact{-10}));
        h.at_once("own");
        h.send("two", Host::order(Transact{7}));
        h.at_once("two");
    }},
};

std::vector<Scene> behind_an_older_order() {
    auto later = scenes;
    for (auto& scene : later)
        scene.at_bar = [at_bar = scene.at_bar](Host& h, int bar) {
            if (bar == 0) h.send("far", Host::order(Transact{1}, no::Limit{1}));
            at_bar(h, bar);
        };
    return later;
}

// `y` claims all of `b`, so the trail behind it has no units. The exit of `a` lowers `y` through their group, and so
// it leaves two of them. The next one to cut that lot is the host's sale: it leaves the trail a unit, which starts
// there at once, so in the list of events the start stands right ahead of the sale. The older orders of the host move
// the two rows on by one each time, over every place in a piece of that list.
bool start_comes_first(const Host& h) {
    bool start = false;
    for (const auto& row : h.native_events(0)) {
        if (!row.command) continue;
        const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command);
        if (fill && fill->request().label == "own") return start;
        start = std::holds_alternative<no::ActivatedEvent>(*row.command);
    }
    return false;
}

std::vector<Scene> as_a_trail_starts() {
    std::vector<Scene> rows;
    for (int older = 0; older < 32; ++older)
        rows.push_back({"a part is sold, and a trail starts with that", fifo, steps, [older](Host& h, int bar) {
            if (bar == 0) {
                h.enter("a", 2);
                h.enter("b", 4);
                for (int i = 0; i < older; ++i) h.send("far", Host::order(Transact{1}, no::Limit{1}));
            }
            if (bar == 1) {
                for (const char* id : {"x", "y", "z"}) h.names.insert(id);
                h.strategy_exit("z", "a", 115, none, none, none, none, none, "", none, "g");
                h.strategy_exit("y", "b", 115, none, none, none, none, none, "", none, "g");
                h.strategy_exit("x", "b", none, none, none, 1, 115);
                h.send("own", Host::reduce(1));
            }
            if (bar == 5) h.note(start_comes_first(h) ? "the start first" : "no start");
        }, "1 a 0/2@110, 1 b 0/4@110, 2 z 2/0@120, 2 y 2/0@120, 2 own 1/0@120, the start first, holds 1, "
           "2 a 110>120 z 2=20, 2 b 110>120 y 2=20, 1 b 110>120 own 2=10"});
    return rows;
}

// This one hears of the account's sales alone. The script is short with all its money, and the price it pays
// leaves too little. So at the next opening the account buys 276 units back (the same call as in
// tests/test_host_orders_own_ways.cpp), and the price there has come to the exit's limit as well.
struct Called final : source::PineStrategyHost {
    Called() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.process_orders_on_close = true;
        config.slippage = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 2) return;
        strategy_entry("a", false, none, none, 8333);
        strategy_exit("x", "a", 117, none);
    }
    void on_native_margin_call(const no::MarginCallEvent&) override {
        const auto own = submit_market({no::Flatten{}, "own", ""});
        if (own.handle) execute_current({*own.handle, NativeCurrentPriceRule::AsPresented});
    }
    // Zero if the host has closed all that the account has left.
    int play() {
        std::vector<Bar> bars;
        for (const auto& p : falls)
            bars.push_back({p[0], p[1], p[2], p[3], 1, minute * static_cast<std::int64_t>(bars.size() + 1)});
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        const auto trades = closed_trade_count();
        if (trades == 2 && closed_trade(0).qty == 276 && closed_trade(1).qty == 8057
            && closed_trade(1).exit_id == "own" && signed_position_size() == 0) return 0;
        std::cerr << "FAIL a margin call that the host answers\n  want: 276, then 8057 by own; got:";
        for (std::size_t i = 0; i < trades; ++i)
            std::cerr << ' ' << closed_trade(i).qty << " by " << closed_trade(i).exit_id << ';';
        std::cerr << " holds " << signed_position_size() << ' ' << last_error() << '\n';
        return 1;
    }
};

// This one is asked ahead of the trade whether its order may fill. It says yes, and cancels an entry of the script
// while it is asked. So in the list of events the end of that entry stands right ahead of the fill, and older orders
// move the two rows as above.
struct Asked final : source::PineStrategyHost {
    const int older;

    explicit Asked(int older) : older(older) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.pyramiding = 5;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("a", true, none, none, 3);
            strategy_entry("b", true, 50, none, 1);
            for (int i = 0; i < older; ++i) submit(Host::order(Transact{1}, no::Limit{1}));
        }
        if (pine_bar_index() != 1) return;
        auto own = Host::reduce(1);
        own.label = "own";
        submit(own);
    }
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        if (view.definition->request.label == "own") const_cast<Asked*>(this)->strategy_cancel("b");
        return NativePrecommitVerdict::Admit;
    }
    bool play() {
        std::vector<Bar> bars;
        for (const auto& p : steps)
            bars.push_back({p[0], p[1], p[2], p[3], 1, minute * static_cast<std::int64_t>(bars.size() + 1)});
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        bool ended = false, beside = false;
        for (const auto& row : native_events(0)) {
            if (!row.command) continue;
            const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command);
            beside |= ended && fill && fill->request().label == "own";
            const auto* end = std::get_if<no::CancelledEvent>(&*row.command);
            ended = end && end->request().label == "b";
        }
        if (beside && closed_trade_count() == 1 && signed_position_size() == 2 && last_error().empty()) return true;
        std::cerr << "FAIL an entry cancelled while the host is asked, behind " << older << " older orders: "
                  << (beside ? "" : "the two rows don't stand side by side, ") << closed_trade_count()
                  << " trades, holds " << signed_position_size() << ' ' << last_error() << '\n';
        return false;
    }
};
} // namespace

int main() {
    int failed = play(scenes);
    std::cout << "with an older order of the host:\n";
    failed |= play(behind_an_older_order());
    std::cout << "as a trail starts:\n";
    failed |= play(as_a_trail_starts());
    for (int older = 0; older < 32; ++older) failed |= !Asked(older).play();
    return failed | Called().play();
}

#include <pineforge/source/pine_strategy_host.hpp>
// The live tests supply the per-host cadence receipt below.
#define strategy_capabilities_receipt fixture_capabilities_receipt
#include "fixtures/cr559_cli_pair/generated.cpp"
#undef strategy_capabilities_receipt
#include "../src/strategy_module_symbol.hpp"
#include "native_calc_timing_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// Replay the same trades on a runtime predating the optional marker.
// The assertions below require its effects, even when it is absent.
extern "C" int strategy_stream_push_calculation(pf_strategy_t, double, int64_t)
    PF_WEAK_STRATEGY_EXPORT;

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute(int index) { return 86'400'000LL + index * 60'000LL; }

void expect(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

struct Strategy : source::PineStrategyHost {
    struct Calculation {
        Bar bar;
        double position;
    };
    std::vector<Calculation> calls;
    using Orders = void (*)(Strategy&, int);
    Orders orders;
    std::uint64_t sequence = 0;
    // docs/pages/streaming.md: "a fill of a Pine strategy has the time of a trade: the one at which
    // it happens or, behind a calculation, the last one before it."
    // expectation corrected: the end of the bar, or the time of the marker -> this trade's, because
    // a fill has the time of a trade, not that of a calculation.
    std::int64_t last_trade = 0;

    explicit Strategy(Orders script = nullptr) : orders(script) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "XEX:ABC1!");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }

    using PineStrategyHost::strategy_entry;
    using PineStrategyHost::strategy_exit;
    using PineStrategyHost::strategy_order;
    using PineStrategyHost::open_trade_max_drawdown;
    using PineStrategyHost::get_syminfo_metadata;
    using PineStrategyHost::get_syminfo_text;

    auto limits() const { return adapter_.capture_replay_risk_config(); }
    auto declaration() const { return config_; }
    double step() const { return qty_step_; }
    const std::string& session() const { return syminfo_.session; }

    void on_source_bar(const Bar& bar) override {
        calls.push_back({bar, signed_position_size()});
        if (orders) orders(*this, static_cast<int>(calls.size()) - 1);
    }

    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }

    void check(int result, const char* operation) {
        if (result != 0) throw std::runtime_error(std::string(operation) + ": " + last_error());
    }

    void begin() {
        const pf_bar_t warm[] = {{51, 53, 50, 52, 4, minute(0)},
                                 {52, 54, 51, 53, 4, minute(1)}};
        check(strategy_stream_begin(handle(), warm, 2, "1", "1"), "begin");
        expect(calls.size() == 2, "expected two warm-up calculations");
    }

    std::int64_t trade(int index, double price) {
        ++sequence;
        const pf_trade_tick_t tick{minute(index) + static_cast<std::int64_t>(sequence),
                                   sequence, price, 1};
        check(strategy_stream_push_tick(handle(), &tick), "trade");
        return last_trade = tick.timestamp;
    }

    void seal(int index) {
        check(strategy_stream_advance_time(handle(), minute(index + 1)), "advance");
    }

    void read(double price, std::int64_t stamp) {
        if (strategy_stream_push_calculation)
            check(strategy_stream_push_calculation(handle(), price, stamp), "read");
    }

    void finish(bool finalize = false) {
        check(strategy_stream_end(handle(), finalize), "end");
    }

    int actions() { return strategy_stream_order_actions_len(handle()); }

    void push(int i, double price) {
        const pf_bar_t bar{price, price, price, price, 1, minute(i)};
        check(strategy_stream_push_bar(handle(), &bar), "push");
    }

    void only_fill(int index, double price, double units) {
        expect(actions() == 1, "expected one fill");
        action(0, index, minute(index), true, true, "entry", price, units);
    }

    pf_stream_order_action_t fill_at(int offset) {
        pf_stream_order_action_t fill{};
        check(strategy_stream_order_action_get(handle(), offset, &fill), "read fill");
        return fill;
    }

    void named(const char* id, bool buy, double price, std::int64_t time) {
        for (int i = 0; i < actions(); ++i) {
            const auto fill = fill_at(i);
            if (fill.order_id && std::string_view(fill.order_id) == std::string_view(id)) {
                action(i, 3, time, true, buy, id, price);
                return;
            }
        }
        throw std::runtime_error(std::string("missing fill: ") + id);
    }

    void action(int offset, int index, std::int64_t time, bool entry, bool is_long,
                const char* id, double price, double quantity = 1) {
        pf_stream_order_action_t fill{};
        check(strategy_stream_order_action_get(handle(), offset, &fill), "read fill");
        expect(fill.sequence == static_cast<std::uint64_t>(offset + 1), "wrong fill sequence");
        expect(fill.bar_index == index && fill.timestamp_ms == time, "wrong fill stamp");
        expect(fill.is_entry == entry && fill.is_long == is_long, "wrong fill side");
        expect(fill.order_id && std::string_view(fill.order_id) == std::string_view(id), "wrong order name");
        expect(fill.quantity == quantity && fill.price == price, "wrong units or price");
    }
};

struct EveryTick : Strategy {
    using Strategy::Strategy;
};

template<bool Buy>
void four_orders(Strategy& host, int i) {
    if (i != 2) return;
    const auto send = [&](const char* id, double stop, double limit) {
        host.strategy_entry(id, Buy, Buy ? 200 - limit : limit, Buy ? 200 - stop : stop, 1);
    };
    send("A", 100, 101);
    send("B", 100, 125);
    send("C", 95, 96);
    send("D", 40, 65);
}

void send_four(Strategy& s, double close) {
    source::PineStrategyConfig config;
    config.pyramiding = 4;
    s.configure_pine_strategy(config);
    s.begin();
    s.trade(2, close);
    s.seal(2);
}

void check_sales(Strategy& s, std::int64_t time) {
    s.named("A", false, 101, time);
    s.named("B", false, 125, time);
    s.named("C", false, 96, time);
    s.named("D", false, 65, time);
}

// 100 arms A/B and 39 arms C/D. The state at 126 passes all four resting limits.
void four_sells() {
    Strategy s(four_orders<false>);
    send_four(s, 101);
    s.trade(3, 100);
    s.trade(3, 39);
    expect(s.actions() == 0, "arming traded a sale");
    const auto time = s.trade(3, 126);
    expect(s.actions() == 4 && s.calls.size() == 3, "expected four sales without a read");
    check_sales(s, time);
    s.seal(3);
    expect(s.actions() == 4 && s.calls.back().position == -4, "seal changed the sales");
    s.finish();
}

// 102 reaches only 101, 96 and 65. The 125 sale waits for 126.
void split_sells() {
    Strategy s(four_orders<false>);
    send_four(s, 101);
    s.trade(3, 100);
    s.trade(3, 39);
    const auto first = s.trade(3, 102);
    expect(s.actions() == 3, "wrong sales at 102");
    s.named("A", false, 101, first);
    s.named("C", false, 96, first);
    s.named("D", false, 65, first);
    const auto last = s.trade(3, 126);
    expect(s.actions() == 4, "missing sale at 126");
    s.named("B", false, 125, last);
    s.finish();
}

// Reflect about 100: 100 and 161 arm the buys; 74 reaches 75, 99, 104, 135.
void four_buys() {
    Strategy s(four_orders<true>);
    send_four(s, 99);
    s.trade(3, 100);
    s.trade(3, 161);
    expect(s.actions() == 0, "arming traded a buy");
    const auto time = s.trade(3, 74);
    expect(s.actions() == 4, "expected four buys at 74");
    s.named("A", true, 99, time);
    s.named("B", true, 75, time);
    s.named("C", true, 104, time);
    s.named("D", true, 135, time);
    s.finish();
}

// At 60 the buy stop pays 60 + 2 before the resting exit sells at its own 56.
void stop_and_limit_at_print() {
    Strategy s([](Strategy& host, int i) {
        if (i != 1) return;
        host.strategy_entry("held", true, none, none, 1);
        host.strategy_exit("offer", "held", 56, none);
        host.strategy_entry("rise", true, none, 55, 1);
    });
    source::PineStrategyConfig config;
    config.pyramiding = 2;
    config.slippage = 2;
    s.configure_pine_strategy(config);
    s.begin();
    s.trade(2, 52);
    const auto time = s.trade(2, 60);
    expect(s.actions() == 3, "missing stop or resting exit");
    s.action(1, 2, time, true, true, "rise", 62);
    s.action(2, 2, time, false, true, "offer", 56);
    s.finish();
}

void guarded_entry(Strategy& host, int i) {
    if (i != 1) return;
    host.strategy_entry("in", true, none, 55, 1);
    host.strategy_exit("out", "in", none, 49);
}

// 57 reaches 55 and creates the stop at 49; 46 sells the lot before the close.
void guarded_round_trip() {
    Strategy s(guarded_entry);
    s.begin();
    s.trade(2, 53);
    const auto entry = s.trade(2, 57);
    expect(s.actions() == 1 && s.physical_position().signed_units == 1, "missing lot at 57");
    const auto exit = s.trade(2, 46);
    expect(s.actions() == 2 && s.closed_trade_count() == 1 && s.calls.size() == 2,
           "missing exit or extra calculation");
    s.action(0, 2, entry, true, true, "in", 57);
    s.action(1, 2, exit, false, true, "out", 46);
    s.seal(2);
    expect(s.calls.size() == 3 && s.calls.back().position == 0 && s.actions() == 2,
           "seal replayed the round trip");
    s.finish();
}

// 46 precedes the 57 entry, so ending without a close cannot hit its 49 stop.
void unfinished_entry() {
    Strategy s(guarded_entry);
    s.begin();
    s.trade(2, 53);
    s.trade(2, 46);
    const auto time = s.trade(2, 57);
    expect(s.actions() == 1, "entry deferred until end");
    s.finish();
    expect(s.actions() == 1 && s.calls.size() == 2 && s.physical_position().signed_units == 1,
           "end lost the entry or replayed the low");
    s.action(0, 2, time, true, true, "in", 57);
}

// Running reads walk 39 to 126 through the same four resting limits.
void four_sells_with_reads() {
    EveryTick s(four_orders<false>);
    send_four(s, 101);
    s.read(100, s.trade(3, 100));
    s.read(39, s.trade(3, 39));
    const auto time = s.trade(3, 126);
    expect(s.actions() == 0, "sale before the running read");
    s.read(126, time);
    expect(s.actions() == 4 && s.calls.size() == 6, "missing sales at the running read");
    check_sales(s, time);
    s.finish();
}

template<class Check>
void same_states(Strategy::Orders orders, double close, const std::vector<double>& tape, Check check,
                 void (*at_state)(Strategy&, double) = nullptr) {
    Strategy plain(orders);
    EveryTick running(orders);
    const pf_bar_t warm[] = {{51, 53, 50, 52, 4, minute(0)}, {52, 54, 51, 53, 4, minute(1)},
                             {close, close, close, close, 1, minute(2)}};
    for (Strategy* s : std::vector<Strategy*>{&plain, &running}) {
        source::PineStrategyConfig config;
        config.pyramiding = 4;
        s->configure_pine_strategy(config);
        s->check(strategy_stream_begin(s->handle(), warm, 3, "1", "1"), "three warm bars");
    }
    const auto compare = [&] {
        expect(plain.actions() == running.actions(), "state fill counts differ");
        for (int i = 0; i < plain.actions(); ++i) {
            const auto a = plain.fill_at(i), b = running.fill_at(i);
            expect(a.order_id && b.order_id && std::string_view(a.order_id) == std::string_view(b.order_id)
                   && a.is_entry == b.is_entry && a.is_long == b.is_long && a.price == b.price
                   && a.timestamp_ms == b.timestamp_ms && a.quantity == b.quantity
                   && a.sequence == b.sequence, "different fills at the same state");
        }
    };
    for (double price : tape) {
        plain.trade(3, price);
        running.read(price, running.trade(3, price));
        compare();
        if (at_state) at_state(plain, price);
    }
    expect(plain.calls.size() == 3 && running.calls.size() == 3 + tape.size(), "wrong read counts");
    check(plain);
    plain.seal(3);
    running.seal(3);
    compare();
    check(plain);
    plain.finish();
    running.finish();
}

void same_limit_states() {
    // The return from 39 or 161 passes all four limits in either schedule.
    const auto four = [](Strategy& s) { expect(s.actions() == 4, "missing armed limits"); };
    same_states(four_orders<false>, 101, {100, 39, 126}, four);
    same_states(four_orders<true>, 99, {100, 161, 74}, four);
}

void same_activation_state() {
    // derived from rule 13: 100 -> 105 arms the 102 stop above the 103 bid.
    // expectation corrected: 102 -> 103, because the return to 102 crosses the waiting bid.
    same_states([](Strategy& s, int i) {
        if (i == 2) s.strategy_order("arm", true, 1, 103, 102);
    }, 100, {100, 105, 102}, [](Strategy& s) {
        expect(s.actions() == 1, "missing return fill");
        s.named("arm", true, 103, minute(3) + 3);
    }, [](Strategy& s, double price) {
        if (price == 105) expect(s.actions() == 0, "105 is above the 103 bid");
    });
}

void same_guarded_states() {
    // The move to 57 opens the lot; only the next state at 46 reaches its stop.
    same_states([](Strategy& s, int i) {
        if (i == 2) guarded_entry(s, 1);
    }, 53, {53, 57, 46}, [](Strategy& s) {
        expect(s.actions() == 2 && s.closed_trade_count() == 1, "missing protected round trip");
    });
}

void same_trail_states() {
    const auto trail = [](Strategy& s, int i) {
        if (i != 2) return;
        s.strategy_entry("lot", true, none, none, 1);
        s.strategy_exit("trail", "lot", none, none, none, 2, 105);
    };
    // 106 starts the trail and sets 104; 103 crosses it and pays 103.
    same_states(trail, 100, {100, 106, 103}, [](Strategy& s) {
        expect(s.actions() == 2, "missing trail on return");
        s.action(0, 3, minute(3) + 1, true, true, "lot", 100);
        s.action(1, 3, minute(3) + 3, false, true, "trail", 103);
    });
    // 97 preceded activation. After 106 the return to 105 stays above 104.
    same_states(trail, 100, {100, 97, 106, 105}, [](Strategy& s) {
        expect(s.actions() == 1 && s.closed_trade_count() == 0, "replayed an earlier low");
    });
}

// docs/order-machine.md: "A price at the stop meets it, also the one that has just made the best: a
// script's trail without a distance trades where it starts." Here the first trade of a live bar has
// jumped over the start. One tick behind that trade the stop waits for the next one.
template<bool Buy, int Distance>
void trail_jumped_at_open() {
    same_states([](Strategy& s, int i) {
        if (i == 1) s.strategy_entry("lot", Buy, none, none, 2);
        if (i == 2) s.strategy_exit("trail", "lot", none, none, none, Distance, Buy ? 102 : 98);
    }, 100, {Buy ? 105. : 95., Buy ? 104. : 96.}, [](Strategy& s) {
        expect(s.actions() == 1, "the trail did not trade once");
        s.action(0, 3, minute(3) + 1 + Distance, false, Buy, "trail",
                 Buy ? 105 - Distance : 95 + Distance, 2);
    });
}

// The same inside a live bar: the calculation at 103 sends the exit beyond its start, and the next
// trade is a better price.
template<bool Buy>
void trail_sent_beyond_start() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("lot", Buy, none, none, 1);
        if (i == 2) host.strategy_exit("trail", "lot", none, none, none, 0, Buy ? 102 : 104);
    });
    const double better = Buy ? 104 : 102;
    s.begin();
    s.read(103, s.trade(2, 103));
    const auto time = s.trade(2, better);
    s.read(better, time);
    expect(s.actions() == 2, "the trail waited for one more trade");
    s.action(1, 2, time, false, Buy, "trail", better);
    s.finish();
}

void send_stop(Strategy& s, int i) {
    if (i == 1) s.strategy_entry("stop", true, none, 55, 1);
}

void marked_high() {
    // The mark at 56 sees the new high 57; the unmarked trades cannot take 55 alone.
    Strategy plain(send_stop);
    EveryTick running(send_stop);
    for (Strategy* s : std::vector<Strategy*>{&plain, &running}) {
        s->begin();
        const auto count = s->native_recalculation_count();
        s->read(53, s->trade(2, 53));
        s->trade(2, 57);
        const auto mark = s->trade(2, 56) + 1;
        expect(s->actions() == 0, "unmarked high matched the stop");
        s->read(56, mark);
        s->action(0, 2, s->last_trade, true, true, "stop", 57);
        const unsigned reads = s == &plain ? 0 : 2;
        expect(s->actions() == 1 && s->calls.size() == 2 + reads
               && s->native_recalculation_count() == count + reads, "mark changed cadence");
        s->seal(2);
        expect(s->actions() == 1 && s->calls.back().position == 1, "seal repeated the high");
        s->finish();
    }
}

void mark_before_open() {
    // No matching price yet: the 57 high waits for the close, which takes the 55 stop.
    Strategy s(send_stop);
    s.begin();
    const auto unmarked = s.stream_state_hash();
    s.read(53, minute(2));
    expect(unmarked != s.stream_state_hash(), "mark missing from continuation");
    s.trade(2, 53);
    s.trade(2, 57);
    s.trade(2, 56);
    expect(s.actions() == 0 && s.calls.size() == 2, "early mark failed to select the feed");
    s.seal(2);
    s.action(0, 2, s.last_trade, true, true, "stop", 57);
    s.finish();
    s.calls.clear();
    s.begin();
    s.trade(2, 53);
    const auto high = s.trade(2, 57);
    s.action(0, 2, high, true, true, "stop", 57);
    s.finish();
}

void waiting_at_seal() {
    // At 90 the shortage is 900 - 815 = 85. The call is for 4 * floor(85 / 45) = 4.
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("held", true, none, none, 20);
    });
    source::PineStrategyConfig config;
    config.initial_capital = 1015;
    config.margin_long = 50;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 1);
    s.begin();
    s.trade(2, 100);
    s.trade(2, 90);
    expect(s.actions() == 1, "the state traded its own call");
    s.seal(2);
    const auto cut = s.fill_at(1);
    // A call that waits when the bar closes trades at the closing price, at the close.
    expect(s.actions() == 2 && !cut.is_entry && cut.quantity == 4 && cut.price == 90
           && cut.timestamp_ms == s.last_trade && s.physical_position().signed_units == 16,
           "the seal lost or repeated the waiting call");
    s.finish();
}

// The first trade of bar 3 jumps over the trail's start. There two units need 2 * 105 * 200% = 420
// and the account has 405 + 10, so it calls for one unit. Under ANY the trail keeps the other and
// sells it at that trade. Under FIFO it sleeps until the call has traded. The call itself waits for
// the next trade under both.
void trail_beside_call_at_open(bool any) {
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("lot", true, none, none, 2);
        if (i == 2) host.strategy_exit("trail", "lot", none, none, none, 0, 102);
    });
    source::PineStrategyConfig config;
    config.initial_capital = 405;
    config.margin_long = 200;
    config.close_entries_rule_any = any;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 1);
    s.begin();
    s.trade(2, 100);
    s.seal(2);
    const auto open = s.trade(3, 105);
    expect(s.actions() == (any ? 2 : 1), "wrong sales at the open");
    if (any) s.action(1, 3, open, false, true, "trail", 105);
    const auto next = s.trade(3, 104);
    expect(s.actions() == 3 && s.physical_position().signed_units == 0, "wrong sales behind the open");
    const auto call = s.fill_at(any ? 2 : 1);
    expect(!call.is_entry && call.quantity == 1 && call.price == 104 && call.timestamp_ms == next,
           "the call did not trade at the next trade");
    if (!any) s.action(2, 3, next, false, true, "trail", 104);
    s.finish();
}

// "Reset the book to the open lots at the start of each calculation", and "What an older order played
// stays in the book when that order goes." (docs/order-machine.md) The sale of two units at market
// leaves the exit none. The second call makes it a stop for one unit, which trades at 97. No
// calculation comes before 95, so nothing trades there, over the whole bar and trade by trade.
void book_until_calculation(bool by_trades) {
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("in", true, none, none, 2);
        if (i == 2) host.strategy_exit("out", "in", none, 95, none, none, none, 100, {}, 1);
        if (i != 3) return;
        host.strategy_order("sale", false, 2);
        host.strategy_order("sale", false, 1, none, 97);
    });
    s.begin();
    auto time = minute(4);
    if (by_trades) {
        for (int bar : {2, 3}) {
            s.trade(bar, 100);
            s.seal(bar);
        }
        s.trade(4, 100);
        time = s.trade(4, 97);
        for (double price : {96., 95., 94.}) s.trade(4, price);
        s.seal(4);
    } else {
        for (int bar : {2, 3}) s.push(bar, 100);
        const pf_bar_t bar{100, 100, 94, 94, 1, minute(4)};
        s.check(strategy_stream_push_bar(s.handle(), &bar), "push");
    }
    expect(s.actions() == 2, "the exit has traded without a calculation");
    s.action(1, 4, time, false, true, "sale", 97);
    expect(s.physical_position().signed_units == 1, "wrong position behind the sale");
    s.finish();
}

// Only an order that the host sends by itself asks the host for its price. The driver has worked
// that out: the slippage is in it, and a price between two ticks stays there.
// expectation corrected: 96 -> 98, 96 -> 98 and 103 -> 103.25, because the rules "limits have no
// slippage" and "everything counts in ticks" are those of the script's own calls, which never ask
// here. 1.16.0 gave an order that no call of the script had sent the driver's price
// (PineExecutionAdapter::resolve_source_terms, src/source/pine_adapter.cpp:19595 there).
void candidate_prices() {
    Strategy s;
    source::PineStrategyConfig config;
    config.slippage = 2;
    s.configure_pine_strategy(config);
    NativeExecutionTermsFacts facts{};
    facts.is_buy = true;
    facts.trigger_state = native_order::LimitReady{};
    facts.raw_price = 96;
    facts.default_resolved_price = 98;
    expect(s.resolve_execution_terms(facts).resolved_price == 98, "another price for an opening limit");
    facts.trigger_state = native_order::StopLimitLive{};
    expect(s.resolve_execution_terms(facts).resolved_price == 98, "another price for an armed limit");
    facts.raw_price = 101.25;
    facts.default_resolved_price = 103.25;
    facts.trigger_state = native_order::StopActive{};
    expect(s.resolve_execution_terms(facts).resolved_price == 103.25, "another price for a slipped stop");
}

// Use the generated entry points and receipt with a single unsized entry.
struct SettingsScript : GeneratedStrategy {
    using BacktestEngine::get_input_int;
    char error[128]{};
    std::string before;
    int seen = 0;

    SettingsScript() {
        expect(strategy_set_input_checked(this, "Pairs", "2", error, sizeof error)
               == PF_SETTINGS_OK, "input before begin");
        expect(strategy_set_override_checked(this, "default_qty_type", "fixed", error, sizeof error)
               == PF_SETTINGS_OK, "size type before begin");
        expect(strategy_set_override_checked(this, "default_qty_value", "2", error, sizeof error)
               == PF_SETTINGS_OK, "size before begin");
        before = receipt();
    }

    std::string receipt() {
        std::size_t n = 0;
        expect(strategy_get_effective_settings(this, nullptr, 0, &n, error, sizeof error)
               == PF_SETTINGS_BUFFER_TOO_SMALL && n > 1, "receipt length");
        std::vector<char> bytes(n);
        expect(strategy_get_effective_settings(this, bytes.data(), n, &n, error, sizeof error)
               == PF_SETTINGS_OK, "receipt");
        return bytes.data();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        seen = get_input_int("Pairs", 0);
        strategy_entry("entry", true);
    }
};

struct FirstCalculation final : SettingsScript {
    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) {
            BacktestEngine& base = *this;
            base.clear_inputs();
            base.set_input("Pairs", "5");
            strategy_set_override(this, "default_qty_value", "5");
            const std::int64_t start = minute(0);
            const double rate = 3;
            expect(base.set_account_currency_fx_series(&start, &rate, 1)
                   && !base.has_account_currency_fx_at(start), "late curve visible");
        }
        SettingsScript::on_source_bar(bar);
    }
};

// Derived from the general path (no special case); no TradingView reading
// "During a run, including between stream pushes, host inputs, overrides and
// instrument metadata wait for the next run while checked setters refuse the write."
void first_calculation() {
    const Bar bars[] = {{51, 53, 50, 52, 4, minute(0)}, {52, 54, 51, 53, 4, minute(1)}};
    FirstCalculation batch;
    batch.run(bars, 2);
    expect(batch.last_error().empty() && batch.script_bars_processed() == 2, "batch failed");
    expect(batch.seen == 2 && batch.live_position_size() == 2, "first input or size changed");
    expect(batch.get_input_int("Pairs", 0) == 5 && batch.default_entry_qty(52) == 5,
           "batch lost later writes");
    expect(batch.has_account_currency_fx_at(minute(0)), "batch lost currency curve");
}

struct CheckedScript final : SettingsScript {
    int input_status = -1;
    int override_status = -1;
    std::string input_error, override_error;
    std::string during;

    void try_checked() {
        input_status = strategy_set_input_checked(this, "Pairs", "5", error, sizeof error);
        input_error = error;
        override_status = strategy_set_override_checked(this, "default_qty_value", "5", error, sizeof error);
        override_error = error;
        during = receipt();
    }

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) try_checked();
        SettingsScript::on_source_bar(bar);
    }

    void refused() {
        expect(input_status == PF_SETTINGS_UNSUPPORTED && override_status == PF_SETTINGS_UNSUPPORTED,
               "checked write accepted after begin");
        expect(input_error == "settings are frozen after execution begins"
               && override_error == input_error, "wrong checked error");
        expect(during == before && receipt() == before && default_entry_qty(52) == 2,
               "checked write changed settings");
        expect(seen == 2 && live_position_size() == 2, "checked write changed entry");
    }
};

// Derived from the general path (no special case); no TradingView reading
// The first callback already owns its settings, even with no completed bars.
void checked_during_first_bar() {
    const Bar bars[] = {{51, 53, 50, 52, 4, minute(0)}, {52, 54, 51, 53, 4, minute(1)}};
    CheckedScript batch;
    batch.run(bars, 2);
    expect(batch.last_error().empty() && batch.script_bars_processed() == 2, "batch failed");
    batch.refused();
    batch.try_checked();
    expect(batch.input_status == PF_SETTINGS_OK && batch.override_status == PF_SETTINGS_OK,
           "checked settings refused between batches");
    CheckedScript live;
    expect(live.stream_begin(bars, 2, "1", "1"), "warmup failed");
    live.refused();
    live.try_checked();
    live.refused();
    expect(live.stream_end(), "stream end failed");
    live.refused();
    // "During a run, including between stream pushes, host inputs, overrides
    // and instrument metadata wait for the next run while checked setters
    // refuse the write." A finished run no longer owns the settings.
    live.try_checked();
    expect(live.input_status == PF_SETTINGS_OK && live.override_status == PF_SETTINGS_OK
           && live.get_input_int("Pairs", 0) == 5 && live.default_entry_qty(52) == 5,
           "checked settings refused after end");
}

// Derived from the general path (no special case); no TradingView reading
// "During a run, including between stream pushes, host inputs, overrides and
// instrument metadata wait for the next run while checked setters refuse the write."
void legacy_receipt() {
    SettingsScript live;
    const Bar bars[] = {{51, 53, 50, 52, 4, minute(0)}, {52, 54, 51, 53, 4, minute(1)}};
    expect(live.stream_begin(bars, 2, "1", "1"), "warmup failed");
    strategy_set_input(&live, "Salt", "3");
    BacktestEngine& base = live;
    base.clear_inputs();
    base.set_input("Pairs", "3");
    strategy_set_input(&live, "Pairs", "4");
    strategy_set_override(&live, "default_qty_value", "3");
    strategy_set_override(&live, "default_qty_value", "4");
    expect(live.receipt() == live.before && live.default_entry_qty(52) == 2
           && live.live_position_size() == 2, "receipt includes next run");
    expect(live.stream_end(), "stream end failed");
    SettingsScript next;
    strategy_set_input(&next, "Pairs", "4");
    strategy_set_override(&next, "default_qty_value", "4");
    expect(live.receipt() == next.receipt() && live.receipt() != live.before, "lost settings");
    live.run(bars, 2);
    expect(live.last_error().empty() && live.script_bars_processed() == 2
           && live.seen == 4 && live.live_position_size() == 4, "next input and size");
}

// A fresh declaration supplies defaults. Earlier host writes still win, even
// when the last write touched a different field.
void declaration_defaults() {
    Strategy s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("entry", true);
    });
    source::StrategyOverrides size, slip;
    size.default_qty_value = 2;
    slip.slippage = 1;
    s.set_strategy_override(size);
    s.set_strategy_override(slip);
    s.set_syminfo_metadata("backtest_fill_limits_assumption", 2);
    source::PineStrategyConfig declaration;
    declaration.default_qty_value = 3;
    declaration.pyramiding = 4;
    s.configure_pine_strategy(declaration);
    s.begin();
    expect(s.declaration().pyramiding == 4 && s.default_entry_qty(51) == 2
           && s.declaration().backtest_fill_limits_assumption == 2,
           "declaration replaced host settings");
    s.push(2, 51);
    s.push(3, 52);
    s.finish();
    s.only_fill(3, 53, 2);
}

void refused_override(bool running) {
    Strategy s;
    if (running) s.begin();
    source::StrategyOverrides slip, invalid;
    slip.slippage = 2;
    s.set_strategy_override(slip);
    invalid.default_qty_value = std::numeric_limits<double>::infinity();
    bool refused = false;
    try {
        s.set_strategy_override(invalid);
    } catch (const std::invalid_argument& error) {
        refused = classify_run_failure(error).code == RunFailureCode::setting_rejected;
    }
    expect(refused, "expected refusal of infinite default quantity");
    source::PineStrategyConfig declaration;
    declaration.slippage = 1;
    declaration.default_qty_value = 3;
    s.configure_pine_strategy(declaration);
    if (running) {
        // Both accepted writes wait: this run began with zero slippage and one unit.
        expect(s.declaration().slippage == 0 && s.declaration().default_qty_value == 1,
               "next settings reached the running strategy");
        s.finish();
        s.calls.clear();
    }
    s.begin();
    // The accepted two ticks override the declared one. The refused quantity
    // supplies no override, so the declaration supplies all three units.
    expect(s.declaration().slippage == 2, "refusal lost the earlier slippage override");
    expect(s.declaration().default_qty_value == 3, "refusal displaced the declared quantity");
    s.finish();
}

// Derived from the general path (no special case); no TradingView reading
void next_size() {
    Strategy s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("entry", true);
    });
    source::StrategyOverrides size;
    size.default_qty_value = 2;
    s.set_strategy_override(size);
    s.begin();
    s.push(2, 51);
    auto config = s.declaration();
    config.default_qty_value = 3;
    config.slippage = 1;
    s.configure_pine_strategy(config);
    expect(s.default_entry_qty(51) == 2, "late declaration visible");
    size.default_qty_value = 4;
    s.set_strategy_override(size);
    expect(s.default_entry_qty(51) == 2 && s.declaration().slippage == 0, "late override visible");
    s.push(3, 52);
    s.finish();
    s.only_fill(3, 52, 2);
    expect(s.default_entry_qty(51) == 4 && s.declaration().slippage == 1, "lost size or slippage");
    s.calls.clear();
    s.begin();
    s.push(2, 51);
    s.push(3, 52);
    s.finish();
    // "Market orders and stops are booked at the point's price plus the
    // slippage, against the order."
    s.only_fill(3, 53, 4);
}

// Derived from the general path (no special case); no TradingView reading
// "During a run, including between stream pushes, host inputs, overrides and
// instrument metadata wait for the next run while checked setters refuse the write."
void next_limits() {
    // "an entry gets at most the room the cap leaves at the call, counting
    // what earlier market calls have played; at the cap an add gets nothing,
    // and a turn trades up to the cap."
    Strategy s([](Strategy& host, int i) {
        if (i == 3) host.strategy_entry("entry", true, none, none, 5);
    });
    const auto limits = [&](int n) {
        s.set_pine_risk_direction(n == 4 ? 0 : 1);
        s.set_pine_risk_max_cons_loss_days(n);
        s.set_pine_risk_max_drawdown(n * 10, true);
        s.set_pine_risk_max_intraday_loss(n * 100, false);
        s.set_pine_risk_max_intraday_filled_orders(n + 1);
        s.set_pine_risk_max_position_size(n);
    };
    const auto read = [&](int n) {
        const auto r = s.limits();
        expect(r.direction == (n == 4 ? 0 : 1) && r.max_cons_loss_days == n
               && r.drawdown.amounts[1] == n * 10 && r.intraday_loss.amounts[0] == n * 100
               && r.max_intraday_filled_orders == n + 1 && r.max_position_size == n, "wrong limits");
    };
    limits(4);
    read(4);
    s.begin();
    s.push(2, 51);
    limits(2);
    read(4);
    s.push(3, 52);
    s.push(4, 53);
    s.finish();
    s.only_fill(4, 53, 4);
    // All six are still those of the finished run until the next begin.
    read(4);
    s.calls.clear();
    s.begin();
    read(2);
    s.push(2, 51);
    s.push(3, 52);
    s.push(4, 53);
    s.finish();
    s.only_fill(4, 53, 2);
}

// The host's two percent limits seed each fresh book. A script can tighten
// both now; a write from the fill observer or between pushes waits.
template<bool Stream, bool LaterWrite>
void loss_limits_across_runs() {
    struct LossHost final : Strategy {
        int writes = 0;
        void losses(double percent) {
            set_pine_risk_max_drawdown(percent, true);
            set_pine_risk_max_intraday_loss(percent, true);
        }
        void check_losses(double percent) const {
            const auto r = limits();
            expect(r.drawdown.amounts[1] == percent, "wrong drawdown percent");
            expect(r.intraday_loss.amounts[1] == percent, "wrong daily loss percent");
        }
        void later() {
            ++writes;
            losses(15);
            check_losses(20);
        }
        void on_native_applied_event(const native_order::ExecutionAppliedEvent&,
                                     const NativeDecisionContext&) override {
            if constexpr (!Stream && LaterWrite) later();
        }
    } s;
    s.losses(20);
    s.orders = [](Strategy& host, int i) {
        auto& self = static_cast<LossHost&>(host);
        if (i == 0) {
            self.check_losses(20);
            if constexpr (!Stream && LaterWrite) self.strategy_entry("entry", true);
        }
        if (i == (Stream ? 2 : 1)) {
            self.losses(10);
            self.check_losses(10);
        }
    };
    const Bar bars[] = {{51, 53, 50, 52, 4, minute(0)}, {52, 54, 51, 53, 4, minute(1)}};
    const auto batch = [&] {
        s.run(bars, 2, "1", "1");
        expect(s.last_error().empty() && s.calls.size() == 2, "loss batch failed");
    };
    if constexpr (Stream) {
        s.begin();
        if constexpr (LaterWrite) s.later();
        s.push(2, 51);
        s.check_losses(10);
        s.finish();
    } else {
        batch();
    }
    expect(s.writes == (LaterWrite ? 1 : 0), "missing or duplicate host write");
    s.check_losses(10);
    s.orders = nullptr;
    s.calls.clear();
    if constexpr (Stream) {
        s.begin();
        s.check_losses(LaterWrite ? 15 : 20);
        s.finish();
    } else {
        batch();
        s.check_losses(LaterWrite ? 15 : 20);
    }
}

// Derived from the general path (no special case); no TradingView reading
// "During a run, including between stream pushes, host inputs, overrides and
// instrument metadata wait for the next run while checked setters refuse the write."
void observer_and_script() {
    struct Observer final : Strategy {
        using Strategy::Strategy;
        int fills = 0;
        double observed = 0;
        void on_native_applied_event(const native_order::ExecutionAppliedEvent&,
                                     const NativeDecisionContext&) override {
            ++fills;
            set_pine_risk_max_position_size(1);
            observed = limits().max_position_size;
        }
    };
    Observer s([](Strategy& host, int i) {
        if (i == 0) {
            host.set_pine_risk_max_position_size(3);
            host.strategy_entry("entry", true, none, none, 5);
        }
        if (i == 1) host.set_pine_risk_max_position_size(2);
    });
    s.begin();
    expect(s.fills == 1 && s.observed == 3 && s.calls.back().position == 3,
           "observer changed the running limit");
    expect(s.limits().max_position_size == 2, "script declaration delayed");
    s.finish();
    // expectation corrected: 1 -> 2 until the next run begins, then 1 as read below, because the
    // limits of the finished run stay readable, all six as the two losses did. "The next run
    // starts with the host's settings alone" (docs/order-machine.md).
    expect(s.limits().max_position_size == 2, "observer write reached the finished run");
    // "At each start the script's declaration supplies the defaults, then
    // the host's settings apply in call order, then the script's own calls
    // take effect immediately in order for that run alone."
    s.orders = [](Strategy& host, int i) {
        if (i == 0) {
            expect(host.limits().max_position_size == 1, "wrong starting limit");
            host.set_pine_risk_max_position_size(4);
            // expectation corrected: 4 -> 1, because min(host 1, script 4) = 1.
            expect(host.limits().max_position_size == 1, "script raised the host limit");
        }
    };
    s.calls.clear();
    s.begin();
    s.finish();
    s.calls.clear();
    s.begin();
    s.finish();
}

// Derived from the general path (no special case); no TradingView reading
// "During a run, including between stream pushes, host inputs, overrides and
// instrument metadata wait for the next run while checked setters refuse the write."
void unknown_chart_string() {
    Strategy s;
    // expectation corrected: refused -> kept, because "Any other name, such as
    // "sector", is a text for the script alone" (strategy_set_syminfo_string).
    expect(s.set_syminfo_string("unknown_field", "other"), "text refused while idle");
    s.begin();
    const auto before = s.broker_state_hash();
    expect(s.set_syminfo_string("unknown_field", "another"), "text refused in stream");
    expect(s.broker_state_hash() != before, "waiting text missing from hash");
    expect(s.get_syminfo_text("unknown_field") == "other", "text changed mid-run");
    s.finish();
    expect(s.last_error().empty() && s.get_syminfo_text("unknown_field") == "another", "lost text");
}

void next_chart_name() {
    struct Reader final : Strategy {
        std::vector<double> reads;
        void configure_security_evaluators() override {
            security_eval_states_.clear();
            if (chart_reads_bare_ticker())
                register_security_eval(0, "D", input_tf_, false, false);
            else
                register_security_eval(0, std::string("LISTING"), "1D", input_tf_, false, false, false);
        }
        void evaluate_security(int, const Bar& bar, bool) override { reads.push_back(bar.close); }
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (calls.size() == 1)
                expect(set_syminfo_string("pro_name", "SYN:LISTING"), "chart name refused");
            expect(chart_reads_bare_ticker() == (calls.size() <= 3), "bare ticker switched mid-run");
        }
    } s;
    constexpr std::int64_t day = 86'400'000;
    constexpr std::int64_t start = 1743984000000LL; // Monday, 00:00 UTC
    const Bar chart[] = {{12, 12, 12, 12, 1, start}, {12, 12, 12, 12, 1, start + day},
                         {12, 12, 12, 12, 1, start + 2 * day}};
    const pf_bar_t feed[] = {{50, 50, 50, 50, 1, start}, {50, 50, 50, 50, 1, start + day},
                             {50, 50, 50, 50, 1, start + 2 * day}};
    const std::int64_t ends[] = {start + day, start + 2 * day, start + 3 * day};
    expect(s.set_syminfo_string("ticker", "LISTING") && s.set_syminfo_string("tickerid", "ALT:LISTING"),
           "chart identity refused");
    s.check(strategy_set_symbol_feed(s.handle(), "SYN:LISTING", "1D", feed, ends, 3), "listing feed");
    s.check(strategy_set_symbol_facts(s.handle(), "SYN:LISTING", "pro_name", "SYN:LISTING"), "listing name");
    for (double expected : {12., 50.}) {
        s.reads.clear();
        s.run(chart, 3, "D", "D");
        expect(s.last_error().empty() && !s.reads.empty(), "missing bare ticker request");
        for (double value : s.reads) expect(value == expected, "wrong bare ticker listing");
    }
}

void next_metadata() {
    Strategy s;
    s.set_syminfo_metadata("mincontract", 1);
    s.begin();
    s.set_syminfo_session("0100-0200");
    expect(s.session() == "24x7", "session changed during warmup");
    s.set_syminfo_metadata("account_currency_fx", 3);
    expect(!s.has_account_currency_fx_at(minute(2)), "late rate visible");
    const auto before = s.broker_state_hash();
    s.set_syminfo_metadata("bar_index_offset", 3);
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    expect(s.broker_state_hash() != before, "pending setting missing from hash");
    s.set_syminfo_metadata("mincontract", 4);
    s.set_syminfo_metadata("qty_step", 5);
    s.push(2, 51);
    expect(s.pine_bar_index() == 2 && s.step() == 1
           && std::isnan(s.get_syminfo_metadata("qty_step"))
           && std::isnan(s.get_syminfo_metadata("margin_long")), "late metadata visible");
    s.finish();
    expect(s.has_account_currency_fx_at(minute(2)) && s.session() == "0100-0200",
           "lost rate or session");
    expect(s.pine_bar_index() == 5 && s.step() == 5
           && s.get_syminfo_metadata("mincontract") == 4
           && s.get_syminfo_metadata("qty_step") == 5, "lost metadata");
}

// Derived from the general path (no special case); no TradingView reading
// "During a run, including between stream pushes, host inputs, overrides and
// instrument metadata wait for the next run while checked setters refuse the write."
void next_terms() {
    // "A limit is reached when the price is n ticks beyond it, n =
    // backtest_fill_limits_assumption, at every point and in every round,
    // the open and the round after a calculation too."
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("entry", true, 48, none, 1);
    });
    const auto terms = [&](double buy, double sell, double ticks) {
        strategy_set_syminfo_metadata(s.handle(), "margin_long", buy);
        s.set_syminfo_metadata("margin_short", sell);
        strategy_set_syminfo_metadata(s.handle(), "backtest_fill_limits_assumption", ticks);
    };
    const auto read = [&](double buy, double sell, double distance, int ticks) {
        const auto config = s.order_configuration(s.declaration());
        expect(s.get_syminfo_metadata("margin_long") == buy && config.margin_long == buy
               && s.get_syminfo_metadata("margin_short") == sell && config.margin_short == sell
               && s.get_syminfo_metadata("backtest_fill_limits_assumption") == distance
               && config.backtest_fill_limits_assumption == ticks, "wrong terms");
    };
    terms(100, 100, 0);
    read(100, 100, 0, 0);
    s.begin();
    s.trade(2, 51);
    terms(25, 50, 2.25);
    read(100, 100, 0, 0);
    const auto touch = s.trade(2, 48);
    s.trade(2, 46);
    s.finish();
    expect(s.actions() == 1, "wrong fill count at touch");
    s.action(0, 2, touch, true, true, "entry", 48);
    read(25, 50, 2.25, 2);
    s.calls.clear();
    s.begin();
    // Metadata keeps the caller's fractional distance; matching uses whole ticks.
    read(25, 50, 2.25, 2);
    s.trade(2, 51);
    s.trade(2, 48);
    expect(s.actions() == 0, "distance lost");
    const auto through = s.trade(2, 46);
    s.finish();
    expect(s.actions() == 1, "wrong fill count after crossing");
    s.action(0, 2, through, true, true, "entry", 48);
    read(25, 50, 2.25, 2);
}

void close_only() {
    Strategy s;
    s.begin();
    // "A calculation always comes at the close of the bar."
    for (int i = 2; i < 5; ++i) {
        const double open = 50 + i;
        s.trade(i, open);
        s.trade(i, open + 4);
        s.trade(i, open - 2);
        s.trade(i, open + 1);
        expect(static_cast<int>(s.calls.size()) == i, "calculated before seal");
        s.seal(i);
        expect(static_cast<int>(s.calls.size()) == i + 1, "expected one calculation at seal");
        const auto& b = s.calls.back().bar;
        expect(b.timestamp == minute(i) && b.open == open && b.high == open + 4
               && b.low == open - 2 && b.close == open + 1 && b.volume == 4, "sealed bar");
    }
    s.finish();
    expect(s.calls.size() == 5 && s.actions() == 0, "extra calculation or fill");
}

void resting_limit() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("bid", true, 46, none, 1);
    });
    s.begin();
    s.read(51, s.trade(2, 51));
    expect(s.actions() == 0 && s.calls.size() == 3 && s.calls.back().position == 0,
           "the limit must rest through the read at 51");
    s.trade(2, 44);
    // "So the prints between two calculations do not decide the booking."
    expect(s.actions() == 0 && s.calls.size() == 3, "published before the closing calculation");
    s.seal(2);
    s.action(0, 2, s.last_trade, true, true, "bid", 46);
    expect(s.calls.size() == 4 && s.calls.back().position == 1, "limit missing at seal");
    s.finish();
    expect(s.actions() == 1, "limit replayed at seal");
}

void limit_after_calculation() {
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("ask", false, 102, none, 1);
    });
    s.begin();
    s.trade(2, 100);
    s.seal(2);
    expect(s.calls.size() == 3 && s.calls.back().position == 0,
           "the limit must rest through a calculation");
    s.trade(3, 100);
    s.trade(3, 105);
    s.seal(3);
    // "For a limit that has rested through an earlier calculation every leg is continuous: it is booked at its own level, on the first calculation whose path runs through it."
    expect(s.calls.size() == 4 && s.calls.back().position == -1
           && s.physical_position().average_price == 102,
           "a resting limit crossed from 100 to 105 must sell at 102");
    s.finish();
}

void protect(Strategy& host, int i) {
    if (i == 0) host.strategy_entry("held", true, none, none, 1);
    if (i == 1) host.strategy_exit("guard", "held", none, 48);
}

void resting_exit() {
    Strategy s(protect);
    s.begin();
    // "Otherwise the orders wait for the next open, also a margin call that the account sends only now."
    expect(s.calls.back().position == 1 && s.actions() == 0, "warm-up entry");
    s.trade(2, 51);
    expect(s.actions() == 0, "stop filled at open");
    const auto print = s.trade(2, 45);
    // expectation corrected: 0 -> 1, because a resting order trades at the state of the chart that reaches it
    expect(s.actions() == 1 && s.calls.size() == 2, "stop must trade without a calculation");
    s.finish(true);
    expect(s.actions() == 1 && s.closed_trade_count() == 1, "expected one stopped lot");
    s.action(0, 2, print, false, true, "guard", 45);
    const auto row = s.closed_trade(0);
    expect(row.entry_id == "held" && row.entry_bar_index == 1 && row.entry_price == 52
           && row.exit_id == "guard" && row.exit_bar_index == 2 && row.exit_price == 45,
           "wrong lot or exit");
    expect(s.calls.size() == 3 && s.calls.back().position == 0, "stop missing at final seal");
}

void next_open() {
    Strategy s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("sell", false, none, none, 1);
    });
    s.begin();
    s.trade(2, 54);
    s.seal(2);
    // "Otherwise the orders wait for the next open, also a margin call that the account sends only now."
    expect(s.actions() == 0, "market entry filled on its own close");
    const auto print = s.trade(3, 57);
    expect(s.actions() == 1 && s.calls.size() == 3, "expected entry on first trade");
    s.action(0, 3, print, true, false, "sell", 57);
    s.finish();
    expect(s.calls.size() == 3 && s.actions() == 1, "unrequested seal");
}

void confirmed_bar() {
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("break", false, none, 49, 1);
    });
    s.begin();
    const pf_bar_t bar{53, 55, 47, 52, 6, minute(2)};
    s.check(strategy_stream_push_bar(s.handle(), &bar), "confirmed bar");
    // "The next one is looked up again after each."
    expect(s.calls.size() == 3 && s.calls.back().position == -1, "confirmed stop");
    expect(s.actions() == 1, "expected one fill inside confirmed bar");
    s.action(0, 2, minute(2), true, false, "break", 49);
    s.finish();
}

void refused_match_receipts() {
    namespace no = native_order;
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("break", true, none, 55, 3);
    });
    source::PineStrategyConfig config;
    config.initial_capital = 168;
    config.margin_long = 100;
    config.slippage = 1;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 0.5);
    s.fixture_retain_all_events();
    s.begin();
    // Six half steps fit at 55 plus one tick. A gap to 60 costs 61 per unit.
    const pf_bar_t bar{60, 60, 60, 60, 1, minute(2)};
    s.check(strategy_stream_push_bar(s.handle(), &bar), "gap above funded stop");
    const auto events = s.native_events(0);
    const no::TermsResolvedEvent* terms = nullptr;
    const no::MatchRejectedEvent* rejection = nullptr;
    for (const auto& row : events) {
        if (!row.command) continue;
        expect(!std::holds_alternative<no::ExecutionAppliedEvent>(*row.command),
               "refused match published an execution");
        if (const auto* resolved = std::get_if<no::TermsResolvedEvent>(&*row.command)) {
            expect(!terms && !rejection, "expected one resolution before rejection");
            terms = resolved;
        }
        if (const auto* denied = std::get_if<no::MatchRejectedEvent>(&*row.command)) {
            expect(terms && !rejection, "rejection did not follow the terms");
            rejection = denied;
        }
    }
    expect(terms && rejection, "missing resolved terms or rejection");
    expect(terms->handle() == rejection->handle() && terms->request().label == "break"
           && terms->ordinal + 1 == rejection->ordinal
           && terms->cursor.point.ordinal == rejection->cursor.point.ordinal
           && rejection->reason == no::MatchRejectReason::HostPrecommit,
           "wrong refusal identity, order or reason");
    const auto* left = std::get_if<no::RemainingProjectionUnits>(&rejection->remaining);
    expect(left && left->q == 3 && terms->input.raw_price == 60
           && terms->input.terms.resolved_price == 61 && terms->input.terms.units == 3
           && rejection->attempted_terms && rejection->attempted_terms->units == 3
           && rejection->attempted_terms->resolved_price == 61,
           "refusal lost the attempted size or slipped quote");
    expect(s.actions() == 0 && s.closed_trade_count() == 0 && s.physical_position().lot_count == 0,
           "refusal booked a trade");
    s.finish();
}

void grouped_close_receipts() {
    namespace no = native_order;
    Strategy s([](Strategy& host, int i) {
        if (i != 0) return;
        host.strategy_entry("first", true, none, none, 1);
        host.strategy_entry("second", true, none, none, 1);
        host.strategy_exit("both", "", 56, none);
    });
    s.fixture_retain_all_events();
    s.begin();
    expect(s.physical_position().lot_count == 2, "expected two protected openings");
    const pf_bar_t bar{53, 56, 53, 56, 4, minute(2)};
    s.check(strategy_stream_push_bar(s.handle(), &bar), "grouped exit");
    std::vector<std::uint64_t> owners;
    std::vector<no::DefinitionRef> accepted;
    std::size_t exits = 0;
    for (const auto& row : s.native_events(0)) {
        if (!row.command) continue;
        if (const auto* order = std::get_if<no::AcceptedEvent>(&*row.command))
            accepted.push_back(order->definition);
        if (const auto* arm = std::get_if<no::ArmedEvent>(&*row.command)) {
            expect(arm->definition->request.label == "both" && exits == 0,
                   "unexpected arm during grouped close");
            // Both acceptances can precede either opening. Match by handle.
            expect(std::any_of(accepted.begin(), accepted.end(), [&](const auto& child) {
                return child->handle == arm->definition->handle
                    && child->birth == arm->definition->birth
                    && child->birth.acceptance_ordinal < arm->ordinal;
            }), "child lost its acceptance at the opening");
            owners.push_back(std::get<no::Wait>(arm->before).parent.incarnation);
        }
        const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command);
        if (!fill || fill->request().label != "both") continue;
        const auto* scope = std::get_if<no::SelectedExposure>(&fill->scope);
        expect(owners.size() == 2 && owners[0] != owners[1] && scope && scope->incarnations.size() == 1,
               "grouped close lost a child or its opening");
        const auto owner = scope->incarnations.front();
        expect(owner && (owner == owners[0] || owner == owners[1]), "child repeated an opening");
        owners[owner == owners[0] ? 0 : 1] = 0;
        expect(fill->opened_units == 0 && fill->closed_units == 1 && fill->resolved_price == 56
               && fill->first_trade_index == exits && fill->closed_trade_count == 1
               && std::holds_alternative<no::Independent>(fill->request().owner),
               "grouped child lost its working order or trade row");
        ++exits;
    }
    expect(exits == 2 && s.actions() == 2 && s.closed_trade_count() == 2
           && s.physical_position().lot_count == 0, "incomplete grouped close");
    s.finish();
}

void expect_count(const char* what, int expected, int actual);

struct TrailAtClose : Strategy {
    double start, offset, points;
    bool buy;

    TrailAtClose(bool long_side, double price, double distance, double ticks = none)
        : start(price), offset(distance), points(ticks), buy(long_side) {}

    void on_source_bar(const Bar& bar) override {
        Strategy::on_source_bar(bar);
        if (calls.size() == 1) strategy_entry("held", buy, none, none, 1);
        if (calls.size() == 2) strategy_exit("watch", "held", none, none, points, offset, start);
    }

    void check_open() {
        expect(live_position_size() == (buy ? 1 : -1) && open_trade_entry_bar_index(0) == 1
               && open_trade_entry_price(0) == 52, "wrong opening bar, price or units");
    }

    void check_exit(int index, double price) {
        expect_count("trail exits", 1, static_cast<int>(closed_trade_count()));
        expect(live_position_size() == 0, "trail left units open");
        const auto row = closed_trade(0);
        expect(row.entry_bar_index == 1 && row.entry_price == 52 && row.qty == 1
               && row.is_long == buy && row.exit_id == "watch" && row.exit_bar_index == index
               && row.exit_price == price, "wrong trail trade");
    }
};

void zero_start_receipt(double price) {
    namespace no = native_order;
    TrailAtClose s(false, price, 3);
    s.fixture_retain_all_events();
    s.begin();
    s.check_open();
    double stop = none, limit = none, start = none;
    expect(strategy_pending_order_effective_levels(s.handle(), 0, &stop, &limit, &start) == 0
           && start == 0 && stop == 3, "missing zero start or its stop");
    expect(strategy_trail_best_price(s.handle()) == 0, "missing zero best");
    int arms = 0;
    for (const auto& row : s.native_events(0)) {
        if (!row.command) continue;
        const auto* arm = std::get_if<no::ActivatedEvent>(&*row.command);
        if (!arm || arm->kind != no::ActivationKind::TrailArm) continue;
        const auto* track = std::get_if<no::TrailTrack>(&arm->after);
        expect(arm->cursor.point.interval_index == 1 && arm->reached_price == 0
               && track && track->best == 0, "wrong initial trail observation");
        ++arms;
    }
    expect_count("activations at the call", 1, arms);
    s.push(2, 57);
    s.check_exit(2, 57);
    expect(s.closed_trade(0).max_runup == 52, "the short lot missed the move from 52 to zero");
    s.finish();
}

void waiting_start(double price, double points, double expected) {
    TrailAtClose s(false, price, 3, points);
    s.begin();
    s.check_open();
    double stop = none, limit = none, start = none;
    expect(strategy_pending_order_effective_levels(s.handle(), 0, &stop, &limit, &start) == 0
           && start == expected && std::isnan(stop), "wrong waiting start or premature stop");
    s.push(2, 57);
    s.push(3, 4);
    // Only a trail that has started has a stop.
    stop = 0;
    expect(s.live_position_size() == -1 && s.closed_trade_count() == 0
           && strategy_pending_order_effective_levels(s.handle(), 0, &stop, &limit, &start) == 0
           && std::isnan(stop), "trail started above its level");
    // expectation corrected: nan -> 4, because the best price counts from the fill, whether
    // the trail has started or not (docs/pages/live-surface.md: low since the fill).
    expect(strategy_trail_best_price(s.handle()) == 4, "waiting trail hid the short's lowest price");
    s.finish();
}

void zero_start_wide_stop() {
    TrailAtClose s(false, 0, 60);
    s.begin();
    s.push(2, 42);
    s.push(3, 59);
    expect(strategy_trail_best_price(s.handle()) == 0, "a positive print moved the zero best");
    const pf_bar_t bar{59, 63, 59, 63, 4, minute(4)};
    s.check(strategy_stream_push_bar(s.handle(), &bar), "cross the resting stop");
    s.check_exit(4, 60);
    s.finish();
}

void fractional_long_start() {
    TrailAtClose s(true, 0.4, 3);
    s.begin();
    double stop = none, limit = none, start = none;
    expect(strategy_pending_order_effective_levels(s.handle(), 0, &stop, &limit, &start) == 0
           && stop == 50, "long missed the calling close");
    // expectation corrected: 53 -> 54, because the best price counts from the fill at 52 and
    // that bar rose to 54 before its close at 53 (docs/pages/live-surface.md: high since the
    // fill). The trail's own is still the 53 of its call, as the stop above says.
    expect(strategy_trail_best_price(s.handle()) == 54, "long missed the high of its first bar");
    s.push(2, 58);
    expect(strategy_trail_best_price(s.handle()) == 58, "long missed the higher open");
    const pf_bar_t bar{58, 58, 54, 54, 4, minute(3)};
    s.check(strategy_stream_push_bar(s.handle(), &bar), "cross the raised stop");
    s.check_exit(3, 55);
    s.finish();
}

void activation_receipts(native_order::ActivationKind kind) {
    namespace no = native_order;
    struct Script final : Strategy {
        bool trail, buy;
        double start, limit, offset;
        Script(bool trailing, bool long_side, bool immediate)
            : trail(trailing), buy(long_side), start(buy ? 56 : 50),
              limit(immediate ? (buy ? 58 : 48) : (buy ? 55 : 51)), offset(immediate ? 0 : 2) {}
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (calls.size() != 2) return;
            if (trail) {
                strategy_entry("held", buy, none, none, 2);
                strategy_exit("watch", "held", none, none, none, offset, start);
            } else {
                strategy_order("watch", buy, 2, limit, start);
            }
        }
    };
    const auto exercise = [&](bool buy, bool immediate) {
        Script s(kind == no::ActivationKind::TrailArm, buy, immediate);
        s.fixture_retain_all_events();
        s.begin();
        // Cross the start halfway to the extreme. A trail follows for three more ticks.
        pf_bar_t outward = buy ? pf_bar_t{53, 59, 53, 59, 4, minute(2)}
                               : pf_bar_t{53, 53, 47, 47, 4, minute(2)};
        // A gap can instead start and fill the order at the same open.
        const double reached = immediate ? (buy ? 57 : 49) : s.start;
        if (immediate) outward = {reached, reached, reached, reached, 4, minute(2)};
        s.check(strategy_stream_push_bar(s.handle(), &outward), "cross start");
        const auto check_trigger = [&](const no::Trigger& trigger) {
            if (s.trail) {
                const auto* trail = std::get_if<no::Trail>(&trigger);
                expect(trail && trail->arm_price == s.start && trail->offset == s.offset,
                       "lost the trail start or offset");
            } else {
                const auto* pair = std::get_if<no::StopLimit>(&trigger);
                expect(pair && pair->stop == s.start && pair->limit == s.limit,
                       "lost the stop or limit");
            }
        };
        std::uint64_t accepted = 0, activated = 0;
        for (const auto& row : s.native_events(0)) {
            if (!row.command) continue;
            if (const auto* order = std::get_if<no::AcceptedEvent>(&*row.command)) {
                if (order->definition->request.label != "watch") continue;
                check_trigger(order->definition->request.trigger);
                accepted = order->ordinal;
            }
            if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command))
                expect(fill->request().label != "watch" || (immediate && activated), "premature fill");
            if (const auto* arm = std::get_if<no::ActivatedEvent>(&*row.command)) {
                expect(accepted && accepted < arm->ordinal && !activated && arm->kind == kind
                       && arm->definition->request.label == "watch", "wrong activation or order");
                check_trigger(arm->definition->request.trigger);
                const auto phase = immediate ? NativePathPhase::Open
                                             : (buy ? NativePathPhase::High : NativePathPhase::Low);
                expect(arm->reached_price == reached && arm->cursor.point.interval_index == 2
                       && arm->cursor.point.path_phase == phase && arm->cursor.t == (immediate ? 0 : 0.5),
                       "activation missed the crossing");
                if (s.trail) {
                    const auto* track = std::get_if<no::TrailTrack>(&arm->after);
                    expect(std::holds_alternative<no::TrailWaitArm>(arm->before) && track
                           && track->best == reached && track->activation_ordinal == arm->ordinal,
                           "wrong initial trail state");
                } else {
                    expect(std::holds_alternative<no::StopLimitPending>(arm->before)
                           && std::holds_alternative<no::StopLimitLive>(arm->after), "limit not armed");
                }
                activated = arm->ordinal;
            }
        }
        expect(activated != 0, "missing activation before the return bar");
        const pf_bar_t back = buy ? pf_bar_t{59, 59, 55, 55, 4, minute(3)}
                                  : pf_bar_t{47, 51, 47, 51, 4, minute(3)};
        if (!immediate) s.check(strategy_stream_push_bar(s.handle(), &back), "return to working price");
        bool filled = false;
        for (const auto& row : s.native_events(activated)) {
            if (!row.command) continue;
            expect(!std::holds_alternative<no::ActivatedEvent>(*row.command), "activated twice");
            const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command);
            if (!fill || fill->request().label != "watch") continue;
            check_trigger(fill->request().trigger);
            const double price = immediate ? reached : (s.trail ? (buy ? 57 : 49) : s.limit);
            expect(!filled && activated < fill->ordinal && fill->interval_index() == (immediate ? 2 : 3)
                   && fill->resolved_price == price && fill->filled_working == 2
                   && (s.trail ? fill->closed_units == 2 : fill->opened_units == (buy ? 2 : -2)),
                   "wrong fill, price or size");
            filled = true;
        }
        expect(filled, "missing fill");
        s.finish();
    };
    for (bool buy : {true, false}) {
        exercise(buy, false);
        exercise(buy, true);
    }
}

void quiet_interval() {
    Strategy s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("away", true, 47, none, 1);
    });
    s.begin();
    s.trade(2, 55);
    s.seal(2);
    s.seal(3);
    // Source: derived: rules :224, two warmups + one trade at 55, no calculation in minute 3.
    expect(s.calls.size() == 3, "empty minute calculated");
    const auto& b = s.calls.back().bar;
    expect(b.timestamp == minute(2) && b.open == 55 && b.high == 55 && b.low == 55
           && b.close == 55 && b.volume == 1, "last print lost");
    expect(s.calls.back().position == 0 && s.actions() == 0, "untouched limit filled");
    s.finish();
}

void ordered_actions() {
    Strategy s([](Strategy& host, int i) {
        protect(host, i);
        if (i == 1) host.strategy_entry("bid", true, 46, none, 1);
        if (i == 2) host.strategy_entry("add", true, none, none, 1);
    });
    s.begin();
    expect(s.actions() == 0, "warm-up fill entered the queue");
    const pf_trade_tick_t ticks[] = {{minute(2) + 1, 1, 51, 1},
                                     {minute(2) + 2, 2, 44, 1},
                                     {minute(3) + 1, 3, 56, 1}};
    s.check(strategy_stream_push_ticks(s.handle(), ticks, 3), "trades across a boundary");
    expect(s.actions() == 3, "expected an exit and two entries");
    // expectation corrected: 44, 44 at seal -> 44, 46 at tick 2, because a resting order trades at the state of the chart that reaches it
    s.action(0, 2, ticks[1].timestamp, false, true, "guard", 44);
    s.action(1, 2, ticks[1].timestamp, true, true, "bid", 46);
    s.action(2, 3, ticks[2].timestamp, true, true, "add", 56);
    s.finish(true);
    expect(s.actions() == 3 && s.calls.size() == 4 && s.calls.back().position == 2,
           "extra fill or wrong final position");
}

// Recorded on TradingView (2026-12-15): the live reads and close share one chart index.
void running_calculations() {
    struct Script final : EveryTick {
        std::vector<int> slots;
        std::vector<std::int64_t> times;
        std::vector<bool> first, last;

        Script() {
            source::PineStrategyConfig config;
            config.src_series_active = true;
            configure_pine_strategy(config);
        }

        void on_source_bar(const Bar& bar) override {
            EveryTick::on_source_bar(bar);
            slots.push_back(pine_bar_index());
            times.push_back(native_decision_floor());
            first.push_back(is_first_tick());
            last.push_back(is_last_tick());
            if (pine_bar_index() == 2) {
                expect(source_series("close").size() == 3
                       && source_series("close")[0] == bar.close
                       && prev_chart_close() == 53, "running series must share one slot");
            }
            if (calls.size() == 3) strategy_entry("one", true, 50, none, 1);
        }
    } s;
    s.begin();
    const auto t = s.trade(2, 55);
    s.read(55, t + 1);
    expect(s.calls.size() == 3 && s.calls.back().position == 0 && s.actions() == 0,
           "the first read must precede its order");
    s.trade(2, 48);
    const auto later = s.trade(2, 52);
    s.read(52, later);
    expect(s.calls.size() == 4 && s.calls.back().position == 1 && s.actions() == 1,
           "the next read must see the intervening fill");
    s.seal(2);
    expect(s.calls.size() == 5, "expected one closing calculation");
    expect(s.slots == std::vector<int>({0, 1, 2, 2, 2}), "the running bar used more than one slot");
    expect(s.times[2] == t + 1 && s.times[3] == later, "wrong calculation time");
    // Recorded on TradingView (2026-12-15): only the first read is new and only the close is confirmed.
    expect(s.first[2] && !s.first[3] && !s.first[4] && !s.last[2] && !s.last[3] && s.last[4],
           "first and closing reads");
    // "A marked calculation reads the bar as it stands"
    expect(s.calls[2].bar.close == 55 && s.calls[2].bar.volume == 1, "first running price");
    for (int i : {3, 4}) {
        const auto& bar = s.calls[i].bar;
        expect(bar.timestamp == minute(2) && bar.open == 55 && bar.high == 55
               && bar.low == 48 && bar.close == 52 && bar.volume == 3, "running bar lost trades");
    }
    expect(s.calls.back().position == 1 && s.actions() == 1, "the close replayed a fill");
    s.finish();
}

template<bool Close>
struct MarketAtRead final : EveryTick {
    void on_source_bar(const Bar& bar) override {
        EveryTick::on_source_bar(bar);
        if (Close && calls.size() == 2) strategy_entry("held", true, none, none, 1);
        if (calls.size() != 3) return;
        if (Close) strategy_close_all();
        else strategy_entry("one", true, none, none, 1);
    }
};

template<bool Close>
void market_at_next_state() {
    MarketAtRead<Close> s;
    s.begin();
    // The second warm-up close buys one at the open only in the close case.
    // The read at 100 sends the order; it cannot trade in that read.
    s.read(100, s.trade(2, 100));
    constexpr int before = Close ? 1 : 0;
    expect(s.calls.size() == 3 && s.calls.back().position == before,
           "wrong position at placement");
    expect_count("fills at placement", before, s.actions());
    s.trade(2, 105);
    const auto stamp = s.trade(2, 103);
    expect_count("fills before the next state", before, s.actions());
    // 105 is a new high and 103 the state's price. Before the calculation there
    // the buy takes 0 to 1 or the close takes 1 to 0, both at 105.
    s.read(103, stamp);
    expect_count("fills at the next state", before + 1, s.actions());
    // Recorded on TradingView. expectation corrected: 103 -> 105, because the order
    // trades at the first point of the way, and the way goes to the new high first.
    s.action(before, 2, stamp, !Close, true, Close ? "Close position order" : "one", 105);
    expect(s.calls.size() == 4 && s.calls.back().bar.high == 105 && s.calls.back().bar.close == 103
           && s.calls.back().position == 1 - before, "next calculation missed the fill");
    s.finish();
}

// Recorded on TradingView: a market order sent by a calculation of a live bar trades at the first
// point of the next update's way: at the new high or low that the bar has made since, with both at
// the one farther from the price it was sent at, with neither at the update's own price. One from
// a bar's last calculation trades at the next bar's open.
struct MarketWay {
    enum Update { Read, Seal, NextBar };
    const char* name;
    std::vector<double> prints;
    double price;
    double limit = none; // rests on the way since the calculation before
    Update update = Read;
};

// The order is sent at 100, in a bar that opened at 104 and has seen 97.
const MarketWay market_ways[] = {
    {"new high", {110, 103}, 110},
    {"new low", {90, 97}, 90},
    {"both, the high farther", {110, 95, 103}, 110}, // 110 - 100 = 10, 100 - 95 = 5
    {"both, the low farther", {105, 90, 97}, 90},    // 105 - 100 = 5, 100 - 90 = 10
    {"neither", {104, 97, 101}, 101},
    {"a single trade", {110}, 110},
    {"offer on the way", {110, 103}, 110, 105},
    {"bid on the way", {90, 97}, 90, 95},
    {"new high before the close", {110, 103}, 110, none, MarketWay::Seal},
    {"from the last calculation", {107, 112, 95, 103}, 107, none, MarketWay::NextBar},
};

enum class Sent { Entry, Order, Close, CloseAll };

void market_on_way(const MarketWay& way, Sent sent, bool buy, bool any) {
    struct Script final : EveryTick {
        const MarketWay& way;
        Sent sent;
        bool buy;
        Script(const MarketWay& test, Sent call, bool side) : way(test), sent(call), buy(side) {}
        bool closes() const { return sent == Sent::Close || sent == Sent::CloseAll; }

        void on_source_bar(const Bar& bar) override {
            EveryTick::on_source_bar(bar);
            if (calls.size() == 2 && closes()) strategy_entry("held", buy, none, none, 1);
            if (calls.size() == 3 && way.limit > 0) strategy_order("rest", way.limit < 100, 1, way.limit);
            if (calls.size() != 4) return;
            if (sent == Sent::Entry) strategy_entry("one", buy, none, none, 1);
            if (sent == Sent::Order) strategy_order("one", buy, 1);
            if (sent == Sent::Close) strategy_close("held");
            if (sent == Sent::CloseAll) strategy_close_all();
        }
    } s(way, sent, buy);
    source::PineStrategyConfig config;
    config.pyramiding = 2;
    config.close_entries_rule_any = any;
    s.configure_pine_strategy(config);
    s.begin();
    s.trade(2, 104);
    s.trade(2, 97);
    s.read(100, s.trade(2, 100));
    const bool next_bar = way.update == MarketWay::NextBar;
    if (next_bar) s.seal(2);
    else s.read(100, s.trade(2, 100));
    int offset = s.closes() ? 1 : 0;
    expect(s.calls.size() == 4, "expected four calculations up to the order");
    expect_count("fills at placement", offset, s.actions());

    std::vector<std::int64_t> stamps;
    for (double price : way.prints) stamps.push_back(s.trade(next_bar ? 3 : 2, price));
    if (way.update == MarketWay::Seal) s.seal(2);
    else s.read(way.prints.back(), stamps.back());
    const char* id = sent == Sent::Close ? "Close entry(s) order strategy.close_0"
        : sent == Sent::CloseAll ? "Close position order" : "one";
    const bool rests = way.limit > 0;
    expect_count("fills after the update", offset + 1 + rests, s.actions());
    s.action(offset++, next_bar ? 3 : 2, next_bar ? stamps.front() : stamps.back(),
             !s.closes(), buy, id, way.price);
    int position = s.closes() ? 0 : buy ? 1 : -1;
    if (rests) {
        // The limit takes its turn after the market order and still pays its own level.
        const int side = way.limit < 100 ? 1 : -1;
        const bool opens = position * side >= 0;
        s.action(offset, 2, stamps.back(), opens, opens ? side > 0 : buy, "rest", way.limit);
        position += side;
    }
    expect(s.calls.size() == 5 && s.calls.back().position == position,
           "the next calculation missed a fill");
    s.finish();
}

// A native program sees every trade. Its market order takes the next one, 105, also where the
// bar goes farther to 90 after it.
void native_market_at_next_trade(bool buy) {
    struct Host final : NativeStrategyHost {
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    expect(host.configure_native(l5_fixture::base_spec("native market")).status
           == NativeSetupStatus::Applied, "native setup");
    const Bar warm{100, 100, 100, 100, 1, minute(0)};
    expect(host.stream_begin(&warm, 1, "1", "1"), "native stream");
    std::uint64_t sequence = 0;
    const auto trade = [&](double price) {
        ++sequence;
        const auto time = minute(1) + static_cast<std::int64_t>(sequence);
        expect(host.stream_push_tick({time, sequence, price, 1}), "native trade");
    };
    for (double price : {104., 97., 100.}) trade(price);
    const double units = buy ? 1 : -1;
    expect(host.submit({native_order::Transact{units}, "one", ""}).status
           == native_order::SubmitStatus::Accepted, "native order");
    expect(host.physical_position().signed_units == 0, "native order traded at its call");
    for (double price : {105., 90., 97.}) {
        trade(price);
        const auto held = host.physical_position();
        expect(held.signed_units == units && held.average_price == 105,
               "native order missed the next trade");
    }
    expect(host.stream_end(false), "native end");
}

void historical_close_after_entry() {
    MarketAtRead<true> s;
    source::PineStrategyConfig config;
    config.calc_on_order_fills = true;
    s.configure_pine_strategy(config);
    const Bar bars[] = {{51, 53, 50, 52, 4, minute(0)}, {52, 54, 51, 53, 4, minute(1)},
                        {100, 105, 99, 103, 4, minute(2)}};
    s.run(bars, 3, "1", "1");
    // Rules 2 and 3: the opening buy at 100 earns calculation 3. Its close
    // sells in the same halt's second round at 100, before the low of 99.
    expect(s.last_error().empty() && s.closed_trade_count() == 1, "missing historical close");
    const auto trade = s.closed_trade(0);
    expect(trade.entry_price == 100 && trade.exit_price == 100 && s.calls.size() == 5
           && s.calls[2].position == 1 && s.calls[3].position == 0, "historical reply moved");
}

void margin_at_read() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("held", true, none, none, 20);
        if (i == 3) host.strategy_order("reduce", false, 3);
    });
    source::PineStrategyConfig config;
    config.initial_capital = 1015;
    // Rule 19: at 90 the sale must leave a book that 815 can carry at the
    // higher of both rates. 17 left need 17 * 90 * 0.5 = 765.
    config.margin_long = config.margin_short = 50;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 1);
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 90);
    // Rule 21f: 20 at 100 now need 900 against 1015 - 200 = 815.
    // The read sees 20, then the call sells 4 * floor(85 / 45) = 4 at 90.
    s.read(90, stamp);
    expect_count("entry and call only", 2, s.actions());
    const auto cut = s.fill_at(1);
    expect(s.calls.size() == 4 && s.calls.back().position == 20 && !cut.is_entry
           && cut.price == 90 && cut.timestamp_ms == stamp && cut.quantity == 4
           && s.physical_position().signed_units == 16, "wrong margin turn");
    // Only the next read takes the script's sale: 16 - 3 = 13.
    const auto next = s.trade(2, 91);
    s.read(91, next);
    s.action(2, 2, next, false, true, "reduce", 91, 3);
    expect(s.calls.back().position == 13, "missing script sale after the call");
    s.finish();
}

void market_from_closing_read() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 3) host.strategy_entry("one", true, none, none, 1);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.seal(2);
    // Rule 3a: the fourth call is the seal at 100. Without orders on
    // close the buy waits for the first trade of bar 3, at 103.
    expect(s.calls.size() == 4 && s.actions() == 0, "buy traded on its sending close");
    const auto next = s.trade(3, 103);
    s.action(0, 3, next, true, true, "one", 103);
    s.finish();
}

// Recorded on TradingView: a strategy.close with immediately = true in a calculation on a live
// print trades at that print. Derived from it: strategy.close_all does the same.
void immediate_close_at_read(bool all) {
    struct Script final : EveryTick {
        bool all;
        void on_source_bar(const Bar& bar) override {
            EveryTick::on_source_bar(bar);
            if (calls.size() == 2) strategy_entry("held", true, none, none, 1);
            if (calls.size() != 3) return;
            if (all) strategy_close_all("", true);
            else strategy_close("held", "", none, none, true);
        }
    } s;
    s.all = all;
    s.begin();
    s.trade(2, 100);
    expect_count("fills at the open", 1, s.actions());
    const auto stamp = s.trade(2, 103);
    s.read(103, stamp);
    expect(s.calls.size() == 3 && s.calls.back().position == 1, "the calculation lost the lot");
    if (s.actions() != 2) throw std::runtime_error("the close didn't trade at its own print");
    s.action(1, 2, stamp, false, true,
             all ? "Close position order" : "Close entry(s) order strategy.close_0", 103);
    s.read(105, s.trade(2, 105));
    expect(s.calls.back().position == 0 && s.actions() == 2, "the close traded twice");
    s.finish();
}

// Derived: a calculation on a live print has the round of a bar's closing calculation behind it.
// At 90 the twenty held from 100 need 900 against 1015 - 200 = 815. A call for
// 4 * floor(85 / 45) = 4 waits, and the calculation closes everything. Under FIFO the call is
// older and sells its four. The close still sells the twenty it was sent for, four of them short.
// Under ANY the close gets the sixteen that the call leaves it. That puts the call's own exit to
// sleep, so four stay.
void immediate_close_beside_call(bool any) {
    EveryTick s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("held", true, none, none, 20);
        if (i == 2) host.strategy_close_all("all", true);
    });
    source::PineStrategyConfig config;
    config.initial_capital = 1015;
    config.margin_long = config.margin_short = 50;
    config.close_entries_rule_any = any;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 1);
    s.begin();
    s.trade(2, 100);
    s.read(90, s.trade(2, 90));
    expect(s.calls.size() == 3 && s.calls.back().position == 20, "the calculation must see all twenty");
    const int rows = any ? 1 : 2;
    expect_count("closed trades at the print", rows, static_cast<int>(s.closed_trade_count()));
    const auto close = s.closed_trade(rows - 1);
    expect(close.exit_comment == "all" && close.qty == 16 && close.exit_price == 90, "wrong close");
    if (!any) {
        const auto call = s.closed_trade(0);
        expect(call.exit_comment == "Margin call" && call.qty == 4 && call.exit_price == 90, "wrong call");
    }
    expect(s.live_position_size() == (any ? 4 : -4), "wrong position behind the round");
    s.finish();
}

void reached_at_placement() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("bid", true, 1, 104);
        host.strategy_order("stop", true, 1, none, 100);
    });
    s.begin();
    // 100 already meets both prices, but the sending read is over.
    s.read(100, s.trade(2, 100));
    expect_count("reached orders at placement", 0, s.actions());
    // Rule 13: the next jump ends at 103. The stop pays 103 first;
    // 103 is below 104, so the fresh bid pays the same jump price.
    const auto next = s.trade(2, 103);
    s.read(103, next);
    expect_count("reached orders on the jump", 2, s.actions());
    s.action(0, 2, next, true, true, "stop", 103);
    s.action(1, 2, next, true, true, "bid", 103);
    expect(s.calls.back().position == 2, "read missed the stop or bid");
    s.finish();
}

void reply_at_last_print() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("one", true, none, none, 1);
    });
    s.begin();
    const auto stamp = s.trade(2, 55);
    s.read(55, stamp + 1);
    // expectation corrected: 1 -> 0 fills at stamp + 1, because the buy
    // waits for the next state. With no more trades that is the seal.
    expect(s.calls.size() == 3 && s.actions() == 0 && s.physical_position().signed_units == 0,
           "buy traded on the sending read");
    s.seal(2);
    // The seal still quotes 55. The buy trades before calculation 4.
    expect(s.calls.size() == 4 && s.actions() == 1 && s.calls.back().position == 1
           && s.physical_position().average_price == 55, "seal lost or repeated the buy");
    s.action(0, 2, stamp, true, true, "one", 55);
    s.finish();
}

void stationary_calculation() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("at", true, 54, none, 1);
    });
    s.begin();
    const auto stamp = s.trade(2, 54);
    s.read(54, stamp);
    // expectation corrected: 1 -> 0 fills at stamp, because this read
    // only places the bid. The next read still meets 54 before call 4.
    expect(s.calls.back().position == 0 && s.actions() == 0, "bid traded on the sending read");
    s.read(54, minute(2) + 2);
    s.action(0, 2, stamp, true, true, "at", 54);
    expect(s.calls.size() == 4 && s.calls.back().bar.volume == 1 && s.calls.back().position == 1,
           "a read must not add volume or miss the reply");
    const pf_trade_tick_t again{minute(2) + 2, 2, 54, 0};
    s.check(strategy_stream_push_tick(s.handle(), &again), "stationary observation");
    s.read(54, again.timestamp);
    expect(s.calls.size() == 5 && s.calls.back().position == 1 && s.calls.back().bar.volume == 1,
           "a stationary trade must not change the reply or add volume");
    s.seal(2);
    expect(s.calls.size() == 6 && s.actions() == 1, "the close replayed a fill");
    s.finish();
}

// "A stop is booked at the end of the leg that first reaches it:"
// "the order side's new extreme beyond it;"
void stop_before_first_calculation() {
    EveryTick batch(protect), single(protect);
    batch.begin();
    single.begin();
    const pf_trade_tick_t ticks[] = {{minute(2) + 1, 1, 51, 1}, {minute(2) + 2, 2, 47, 1},
                                     {minute(2) + 3, 3, 44, 1}, {minute(2) + 4, 4, 50, 2}};
    batch.check(strategy_stream_push_ticks(batch.handle(), ticks, 4), "batch");
    for (double price : {51., 44., 50.}) single.trade(2, price);
    for (auto* s : {&batch, &single}) {
        expect(s->calls.size() == 2 && s->actions() == 0, "a print preempted the calculation");
        s->seal(2);
        expect(s->calls.size() == 3 && s->calls.back().position == 0 && s->actions() == 1,
               "expected one stopped lot at the closing read");
        expect(s->closed_trade(0).exit_price == 44, "the first crossing print replaced the low");
        s->action(0, 2, s == &batch ? ticks[3].timestamp : s->last_trade, false, true, "guard", 44);
        s->finish();
    }
    expect(batch.calls.back().bar.volume == 5, "batch volume at the closing read");
}

// "A limit that waits for a new bar fills at its own level at the bar's first state, or at the open if the bar opens beyond it."
// (docs/pages/streaming.md)
void limit_before_first_calculation() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("bid", true, 46, none, 1);
    });
    s.begin();
    s.trade(2, 51);
    s.trade(2, 45);
    s.trade(2, 44);
    const auto stamp = s.trade(2, 50);
    expect(s.actions() == 0, "a print collected the limit before the read");
    s.read(50, stamp);
    expect(s.calls.size() == 3 && s.calls.back().position == 1 && s.actions() == 1,
           "the running read missed the low");
    // expectation corrected: 44 -> 46, because the trade that opens the bar ends the first leg of a limit that waited for it
    s.action(0, 2, stamp, true, true, "bid", 46);
    s.seal(2);
    expect(s.actions() == 1, "the seal repeated the low");
    s.finish();
}

// Recorded on TradingView (2026-12-15): the declared cadence adds running calculations before the close.
void declared_cadence() {
    const auto send = [](Strategy& host, int) {
        if (host.calls.back().bar.close == 55)
            host.strategy_entry("in", true, none, none, 1);
    };
    Strategy plain(send), control(send);
    EveryTick running(send);
    for (Strategy* host : std::vector<Strategy*>{&plain, &control, &running}) {
        host->begin();
        for (const double price : {55., 52.}) {
            const auto stamp = host->trade(2, price);
            if (host != &control) {
                host->read(45, stamp);
                host->read(price, stamp);
            }
        }
        host->seal(2);
    }
    expect(plain.calls.size() == control.calls.size() && plain.calls.size() == 3,
           "an undeclared calculation reached the script");
    for (std::size_t i = 0; i < control.calls.size(); ++i) {
        const auto& a = plain.calls[i];
        const auto& b = control.calls[i];
        expect(a.bar.timestamp == b.bar.timestamp && a.bar.open == b.bar.open
               && a.bar.high == b.bar.high && a.bar.low == b.bar.low
               && a.bar.close == b.bar.close && a.bar.volume == b.bar.volume
               && a.position == b.position, "the two closing reads differ");
    }
    expect(plain.actions() == control.actions() && plain.actions() == 0,
           "an undeclared calculation sent an order");
    expect(running.calls.size() == 5 && running.actions() == 1
           && running.calls.back().position == 1 && running.calls.back().bar.low == 52,
           "wrong calls or position on the observed trades");
    // The first read at 55 sends the buy. The price has not moved until the
    // next trade, at 52, so the buy fills there and not at the 45 of a read.
    expect(running.physical_position().average_price == 52, "order missed its next traded price");
    plain.finish();
    control.finish();
    running.finish();
}

// "Between two of these four prices the way goes past every price of a working order and every start of a trail, in the order in which the price meets them."
void check_unfinished_crossing(Strategy& s) {
    s.begin();
    s.trade(2, 51);
    const auto stamp = s.trade(2, 47);
    expect(s.actions() == 0, "a print preempted the next calculation");
    s.finish();
    expect(s.calls.size() == 2 && s.actions() == 1, "discarded a trade or invented a close");
    s.action(0, 2, stamp, false, true, "guard", 47);
}

void unfinished_interval() {
    EveryTick s(protect);
    check_unfinished_crossing(s);
}

void unfinished_crossing() {
    Strategy s(protect);
    s.begin();
    s.trade(2, 51);
    const auto stamp = s.trade(2, 47);
    // expectation corrected: 0 -> 1, because a resting order trades at the state of the chart that reaches it
    expect(s.actions() == 1, "stop waited for stream end");
    s.finish();
    expect(s.calls.size() == 2 && s.actions() == 1, "discarded a trade or invented a close");
    s.action(0, 2, stamp, false, true, "guard", 47);
}

void resting_and_fresh() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2 || i == 3) host.strategy_order("rest", true, 1, 100);
        if (i == 3) host.strategy_order("fresh", true, 1, 101);
    });
    s.begin();
    s.trade(2, 110);
    s.trade(2, 90);
    s.read(104, s.trade(2, 104));
    s.read(103, s.trade(2, 103));
    const auto stamp = s.trade(2, 97);
    s.read(97, stamp);
    expect(s.actions() == 2, "expected both limits on the same calculation");
    // derived from rule 13: the harder bid rested at 100; fresh 101 takes the jump to 97.
    // expectation corrected: fresh, rest -> rest, fresh, because 100 is below 101.
    s.action(0, 2, stamp, true, true, "rest", 100);
    s.action(1, 2, stamp, true, true, "fresh", 97);
    s.seal(2);
    s.finish();
}

// "A stop is booked at the end of the leg that first reaches it:"
// "cancel: all other members are gone."
void competing_stops() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 1) return;
        host.strategy_order("near", true, 1, none, 101, "pair", 1);
        host.strategy_order("far", true, 1, none, 103, "pair", 1);
    });
    s.begin();
    s.trade(2, 100);
    s.trade(2, 105);
    s.seal(2);
    expect(s.actions() == 1, "expected a single winner");
    // derived from rule 13: 103 is harder than 101; both stops reach the round at 105.
    // expectation corrected: near -> far, because the first fill cancels the other stop.
    s.action(0, 2, s.last_trade, true, true, "far", 105);
    s.finish();
}

// "The next one is looked up again after each."
// "A stop is booked at the end of the leg that first reaches it:"
void farther_stop_first() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 1) return;
        host.strategy_order("below", false, 1, none, 98, "pair", 1);
        host.strategy_order("above", true, 1, none, 102, "pair", 1);
    });
    s.begin();
    s.trade(2, 100);
    s.trade(2, 95);
    s.trade(2, 110);
    s.trade(2, 100);
    s.seal(2);
    expect(s.actions() == 1, "expected the first stop alone");
    s.action(0, 2, s.last_trade, true, true, "above", 110);
    s.finish();
}

// derived from rule 13: 100 -> 105 arms the 102 stop at 105, too high for 103.
// expectation corrected: 102 -> 103, because the bid first trades on the return to 102.
void activation_on_a_move() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_order("arm", true, 1, 103, 102);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 105);
    expect(s.actions() == 0, "the move was published before the calculation");
    s.read(105, stamp);
    expect(s.actions() == 0, "105 is above the 103 bid");
    const auto back = s.trade(2, 102) + 1;
    s.read(102, back);
    expect(s.actions() == 1, "expected one fill on the return");
    s.action(0, 2, s.last_trade, true, true, "arm", 103);
    s.finish();
}

// derived from rule 13: 105 reaches 102 and is below 110; 95 reaches
// 98 and is above 90. Both new limits pay the price where they start.
template<bool Buy>
void marketable_at_activation() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_order("arm", Buy, 1, Buy ? 110 : 90, Buy ? 102 : 98);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    const double end = Buy ? 105 : 95;
    const auto stamp = s.trade(2, end);
    s.read(end, stamp);
    expect(s.actions() == 1, "expected one fill at activation");
    s.action(0, 2, stamp, true, Buy, "arm", end);
    s.finish();
}

// derived from rule 13: 95 arms the 98 stop below the 97 offer.
// The move back to 98 crosses that offer at 97.
void sell_after_activation() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_order("offer", false, 1, 97, 98);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(95, s.trade(2, 95));
    expect(s.actions() == 0, "95 is below the 97 offer");
    const auto back = s.trade(2, 98);
    s.read(98, back);
    expect(s.actions() == 1, "expected one sale on the return");
    s.action(0, 2, back, true, false, "offer", 97);
    s.finish();
}

// derived from rule 13: 94 sells at 90. Rested bids 95 then 97 go
// before the offer that arms at 90, where 90 exceeds its limit of 80.
void activation_beside_bids() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("stop", false, 1, none, 94);
        host.strategy_order("bid95", true, 1, 95);
        host.strategy_order("bid97", true, 1, 97);
        host.strategy_order("offer", false, 1, 80, 96);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 90);
    s.read(90, stamp);
    expect(s.actions() == 4 && s.calls.back().position == 0, "expected two round trips");
    s.action(0, 2, stamp, true, false, "stop", 90);
    s.action(1, 2, stamp, false, false, "bid95", 95);
    s.action(2, 2, stamp, true, true, "bid97", 97);
    s.action(3, 2, stamp, false, true, "offer", 90);
    s.finish();
}

// derived from rule 13: both 102 stops arm at 105. The harder bid
// of 108 goes before 110 and both pay 105.
void two_activations() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("higher", true, 1, 110, 102);
        host.strategy_order("lower", true, 1, 108, 102);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 105);
    s.read(105, stamp);
    expect(s.actions() == 2, "expected two bids at activation");
    s.action(0, 2, stamp, true, true, "lower", 105);
    s.action(1, 2, stamp, true, true, "higher", 105);
    s.finish();
}

// "Of several the harder stop goes first, then the queue: so where their limits are the same, the
// one with the harder stop fills first." (docs/order-machine.md) The stops are at 101, 102 and
// twice at 104 (99, 98 and twice 96), each limit is at 110 (90). One price reaches all the stops:
// 105 (95) as the first trade of a bar, as the opening of a whole bar, or as the trade behind one
// at 100. All four trade there. In a group that cancels, the first one takes the others away.
enum class Reaches { FirstTrade, Opening, NextTrade };

void harder_stop_first(Reaches how, int way, bool harder_sent_first, bool group) {
    struct Script final : Strategy {
        int way = 0;
        bool harder_sent_first = false, group = false;
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (calls.size() != 2) return;
            const struct { const char* id; int stop; } orders[]{
                {"easy", 1}, {"middle", 2}, {"hard", 4}, {"as hard", 4}};
            for (int k = 0; k < 4; ++k) {
                const auto& order = orders[harder_sent_first ? 3 - k : k];
                strategy_order(order.id, way > 0, 1, 100 + 10 * way, 100 + order.stop * way,
                               group ? "group" : "", group ? 1 : 0);
            }
        }
    } s;
    s.way = way;
    s.harder_sent_first = harder_sent_first;
    s.group = group;
    s.begin();
    if (how == Reaches::NextTrade) s.trade(2, 100);
    const double price = 100 + 5 * way;
    auto stamp = minute(2);
    if (how == Reaches::Opening) s.push(2, price);
    else stamp = s.trade(2, price);
    expect_count("fills", group ? 1 : 4, s.actions());
    // The two at 104 (96) in the order in which they were sent.
    const char* const ids[]{harder_sent_first ? "as hard" : "hard", harder_sent_first ? "hard" : "as hard",
                            "middle", "easy"};
    for (int i = 0; i < s.actions(); ++i) s.action(i, 2, stamp, true, way > 0, ids[i], price);
    s.finish();
}

// "When none remain, fill one reached limit with its current units, buys first, then the harder
// level, then the queue." (docs/order-machine.md) Recorded on TradingView, in every group: of the
// stop-limits that one opening sets off and fills, the harder limit goes first, and at one limit the
// harder stop. Stops and limits are in ticks from the last close, 52. The price comes to 300 ticks.
void harder_limit_first(Reaches how, int way) {
    struct Script final : Strategy {
        int way = 0;
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (calls.size() != 2) return;
            const struct { const char* id; int stop, limit; } orders[]{
                {"A", 10, 500}, {"B", 200, 2000}, {"C", 60, 1000}, {"D", 200, 500}};
            for (const auto& order : orders)
                strategy_order(order.id, way > 0, 1, 52 + .01 * order.limit * way, 52 + .01 * order.stop * way);
        }
    } s;
    s.way = way;
    s.set_syminfo_mintick(.01);
    s.begin();
    if (how == Reaches::NextTrade) s.trade(2, 52);
    const double price = 52 + 3 * way;
    auto stamp = minute(2);
    if (how == Reaches::Opening) s.push(2, price);
    else stamp = s.trade(2, price);
    expect_count("fills", 4, s.actions());
    int i = 0;
    for (const char* id : {"D", "A", "C", "B"}) s.action(i++, 2, stamp, true, way > 0, id, price);
    s.finish();
}

// derived from rule 13: the rested bid pays 98, but its exit starts at 95.
// The 94 offer and stops at 99 and 96 sell at 95. Only the 97 offer waits.
template<int Level, bool Stop>
void exit_after_rested_bid() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_entry("bid", true, 98, none, 1);
        host.strategy_exit("exit", "bid", Stop ? none : Level, Stop ? Level : none);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(100, s.trade(2, 100));
    auto stamp = s.trade(2, 95);
    s.read(95, stamp);
    s.action(0, 2, stamp, true, true, "bid", 98);
    if (Level == 97) {
        expect(s.actions() == 1 && s.calls.back().position == 1, "97 offer must wait at 95");
        stamp = s.trade(2, 97);
        s.read(97, stamp);
    }
    expect(s.actions() == 2 && s.calls.back().position == 0, "expected one exit");
    s.action(1, 2, stamp, false, true, "exit", Level == 97 ? 97 : 95);
    s.finish();
}

// "What of them is due at this price joins the round at once."
void offer_at_birth() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_entry("bid", true, 98, none, 1);
        host.strategy_exit("offer", "bid", 97, none);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 95);
    s.read(95, stamp);
    // derived from rule 13: the fresh 98 bid pays 95. Its offer needs 97 after birth.
    // expectation corrected: 2 fills, flat -> 1 fill, long 1, because 95 is below 97.
    expect(s.actions() == 1 && s.calls.back().position == 1, "offer traded before birth");
    s.action(0, 2, stamp, true, true, "bid", 95);
    s.finish();
}

// "A limit reached on the jump is booked at the jump's end"
void jump_to_depth() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("bid", true, 100, none, 1);
    });
    source::PineStrategyConfig config;
    config.backtest_fill_limits_assumption = 2;
    s.configure_pine_strategy(config);
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 98);
    s.read(98, stamp);
    s.action(0, 2, stamp, true, true, "bid", 98);
    s.finish();
}

// derived from rule 13: 100 -> 105 arms the bid exactly at 107 - 2 = 105.
// It pays 107 even when a plain stop at 103 trades first at 105.
template<bool WithStop>
void activation_at_depth() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("bid", true, 1, 107, 105);
        if (WithStop) host.strategy_order("stop", true, 1, none, 103);
    });
    source::PineStrategyConfig config;
    config.backtest_fill_limits_assumption = 2;
    s.configure_pine_strategy(config);
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 105);
    s.read(105, stamp);
    expect(s.actions() == (WithStop ? 2 : 1), "expected one fill per order at 105");
    if (WithStop) s.action(0, 2, stamp, true, true, "stop", 105);
    s.action(WithStop ? 1 : 0, 2, stamp, true, true, "bid", 107);
    s.finish();
}

// derived from rule 13: after a second read at 100 the bid rests.
// The leg to 95 crosses 98, so the bid pays 98 before the return to 97.
void rested_bid_at_new_low() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_order("bid", true, 1, 98);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(100, s.trade(2, 100));
    s.trade(2, 95);
    const auto stamp = s.trade(2, 97);
    s.read(97, stamp);
    expect(s.actions() == 1, "expected one bid on the leg to 95");
    s.action(0, 2, stamp, true, true, "bid", 98);
    s.finish();
}

// derived from rule 13: 106 - 100 > 100 - 96, so the jump ends at 106.
// The continuous leg to 96 crosses the fresh bid at 98 before the return to 99.
void fresh_bid_at_second_extreme() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_order("bid", true, 1, 98);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, 106);
    s.trade(2, 96);
    const auto stamp = s.trade(2, 99);
    s.read(99, stamp);
    expect(s.actions() == 1, "expected one bid on the leg to 96");
    s.action(0, 2, stamp, true, true, "bid", 98);
    s.finish();
}

// "Before that it has no stop."
void trail_on_last_leg() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 0) host.strategy_entry("held", true, none, none, 1);
        if (i == 2) host.strategy_exit("trail", "held", none, none, none, 1, 102);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, 90);
    s.trade(2, 105);
    const auto stamp = s.trade(2, 103);
    s.read(103, stamp);
    s.action(0, 2, stamp, false, true, "trail", 103);
    s.finish();
}

// "A stop-limit whose stop is reached becomes a limit at the back of the queue, each time the round collects."
// "So the prints between two calculations do not decide the booking."
void limit_after_arm() {
    for (double retreat : {95., 98., 100.}) {
        EveryTick s([](Strategy& host, int i) {
            if (i == 2) host.strategy_order("arm", true, 1, 99, 102);
        });
        s.begin();
        s.read(100, s.trade(2, 100));
        s.trade(2, 90);
        s.trade(2, 105);
        s.trade(2, retreat);
        s.read(100, s.trade(2, 100));
        expect(s.actions() == 0, "a low before activation filled the limit");
        const auto stamp = s.trade(2, retreat);
        s.read(retreat, stamp);
        if (retreat < 99) s.action(0, 2, stamp, true, true, "arm", 99);
        else expect(s.actions() == 0, "the return did not reach the bid");
        s.seal(2);
        s.finish();
    }
}

// "Then this price is a halt of its own, whatever follows."
// "A second round, at the same price:"
void start_before_target() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 0) host.strategy_entry("held", true, none, none, 1);
        if (i == 1) host.strategy_exit("exit", "held", 103, none, none, 0, 102);
    });
    s.begin();
    s.trade(2, 100);
    s.trade(2, 105);
    expect(s.actions() == 0, "the start was published before the calculation");
    s.seal(2);
    s.action(0, 2, s.last_trade, false, true, "exit", 105);
    s.finish();
}

// Derived from the general path (no special case); no TradingView reading
void crossing_order() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("bid", true, 1, 98, none, "pair", 1);
        host.strategy_order("offer", false, 1, 102, none, "pair", 1);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, 105);
    s.trade(2, 95);
    s.trade(2, 100);
    s.seal(2);
    expect(s.actions() == 1, "both sides of the group traded");
    s.action(0, 2, s.last_trade, true, false, "offer", 105);
    s.finish();
}

// Derived from the general path (no special case); no TradingView reading
void equal_tick_distances() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("bid", true, 1, .28, none, "pair", 1);
        host.strategy_order("offer", false, 1, .32, none, "pair", 1);
    });
    s.set_syminfo_mintick(.01);
    s.begin();
    s.read(.30, s.trade(2, .30));
    s.trade(2, .50);
    s.trade(2, .10);
    s.trade(2, .30);
    s.seal(2);
    expect(s.actions() == 1, "expected the first crossing alone");
    s.action(0, 2, s.last_trade, true, false, "offer", .50);
    s.finish();
}

// derived from rule 13: sell 125, 111, 105, 101; reflect about 100 to buy
// 75, 89, 95, 99. Without the second read all four pay 130 or 70.
template<bool Buy, bool Rest>
void four_limits() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("A", Buy, 1, Buy ? 89 : 111);
        host.strategy_order("B", Buy, 1, Buy ? 75 : 125);
        host.strategy_order("C", Buy, 1, Buy ? 99 : 101);
        host.strategy_order("D", Buy, 1, Buy ? 95 : 105);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    if (Rest) s.read(100, s.trade(2, 100));
    const double end = Buy ? 70 : 130;
    const auto stamp = s.trade(2, end);
    s.read(end, stamp + 1);
    expect(s.actions() == 4, "expected all four limits");
    s.action(0, 2, stamp, true, Buy, "B", Rest ? (Buy ? 75 : 125) : end);
    s.action(1, 2, stamp, true, Buy, "A", Rest ? (Buy ? 89 : 111) : end);
    s.action(2, 2, stamp, true, Buy, "D", Rest ? (Buy ? 95 : 105) : end);
    s.action(3, 2, stamp, true, Buy, "C", Rest ? (Buy ? 99 : 101) : end);
    s.finish();
}

// derived from rule 13: 109 > 103 > 101, all three stops pay 110.
void three_stops() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("A", true, 1, none, 103);
        host.strategy_order("B", true, 1, none, 109);
        host.strategy_order("C", true, 1, none, 101);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 110);
    s.read(110, stamp);
    expect(s.actions() == 3, "expected all three stops");
    s.action(0, 2, stamp, true, true, "B", 110);
    s.action(1, 2, stamp, true, true, "A", 110);
    s.action(2, 2, stamp, true, true, "C", 110);
    s.finish();
}

// derived from rule 13: 101 is passed first, but the 103 stop cancels it at 105.
void stop_cancels_offer() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("offer", false, 1, 101, none, "pair", 1);
        host.strategy_order("stop", true, 1, none, 103, "pair", 1);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 105);
    s.read(105, stamp);
    expect(s.actions() == 1, "expected only the stop");
    s.action(0, 2, stamp, true, true, "stop", 105);
    s.finish();
}

// derived from rule 13: +6 precedes -5. The 102 offer jumps to 106;
// only the next leg crosses the 98 bid, which covers at its own level.
void separate_legs() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("bid", true, 1, 98);
        host.strategy_order("offer", false, 1, 102);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, 106);
    const auto stamp = s.trade(2, 95);
    s.read(95, stamp);
    expect(s.actions() == 2, "expected two legs");
    s.action(0, 2, stamp, true, false, "offer", 106);
    s.action(1, 2, stamp, false, false, "bid", 98);
    s.finish();
}

// derived from rule 13: 106 is farther than 95. The return through 100
// to 95 is continuous and meets the waiting bid at 99.
void waiting_bid() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_order("bid", true, 1, 99);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, 106);
    const auto stamp = s.trade(2, 95);
    s.read(95, stamp);
    expect(s.actions() == 1, "missing waiting bid");
    s.action(0, 2, stamp, true, true, "bid", 99);
    s.finish();
}

// As on TradingView in a live run: three bids and an offer go out at a bar's first calculation, and
// at the next look the bar has been two ticks above its opening and seven below it. The farther end
// comes first as a jump, so each bid pays that end. The way back is continuous, so the offer at the
// opening pays its own level. The prices are made up.
void bids_and_offer_at_the_opening() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("at", true, 1, 100);
        host.strategy_order("one below", true, 1, 99);
        host.strategy_order("two below", true, 1, 98);
        host.strategy_order("offer", false, 1, 100);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, 102);
    const auto stamp = s.trade(2, 93);
    s.read(93, stamp);
    expect(s.actions() == 4, "expected three bids and the offer at one look");
    // rule 13: of the bids the harder one goes first
    s.action(0, 2, stamp, true, true, "two below", 93);
    s.action(1, 2, stamp, true, true, "one below", 93);
    s.action(2, 2, stamp, true, true, "at", 93);
    s.action(3, 2, stamp, false, true, "offer", 100);
    s.finish();
}

// derived from rule 13: the 97 stop opens at 95. Its new 99 bid
// cannot claim the earlier crossing, so it pays the available 95.
void bid_at_birth() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_entry("short", false, none, 97, 1);
        host.strategy_exit("cover", "short", 99, none);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, 106);
    const auto stamp = s.trade(2, 95);
    s.read(95, stamp);
    expect(s.actions() == 2 && s.calls.back().position == 0, "missing cover at birth");
    s.action(0, 2, stamp, true, false, "short", 95);
    s.action(1, 2, stamp, false, false, "cover", 95);
    s.finish();
}

// Rule 13: the stop opens the lot at the end of the leg. Its exit gets
// a turn there too, before the price can come back in the same update.
struct LiveExit {
    enum Side { Buy, Sell };
    struct Fill {
        const char* id;
        Side side;
        double price;
    };
    struct Update {
        std::vector<double> prints;
        std::vector<Fill> fills;
    };
    const char* name;
    double prior_high, entry_stop, exit_limit, exit_stop;
    std::vector<Update> updates;
};

const LiveExit live_exits[] = {
    // a: 108 is the last price and the high, past both 105 and the new 106 offer.
    {"a", 103, 105, 106, none,
     {{{108}, {{"in", LiveExit::Buy, 108}, {"out", LiveExit::Sell, 108}}}}},
    // b: 112 opens the lot above its 110 stop; only the return to 110 reaches it.
    {"b", 103, 105, none, 110,
     {{{112, 110}, {{"in", LiveExit::Buy, 112}, {"out", LiveExit::Sell, 110}}}}},
    // d: the 106 offer takes the whole lot at 108, leaving nothing for the 101 stop at 100.
    {"d", 103, 105, 106, 101,
     {{{108}, {{"in", LiveExit::Buy, 108}, {"out", LiveExit::Sell, 108}}}, {{100}, {}}}},
    // e: the new offer sells at 108 before the return below both levels to 104.
    {"e last 104", 103, 105, 106, none,
     {{{108, 104}, {{"in", LiveExit::Buy, 108}, {"out", LiveExit::Sell, 108}}}, {{109}, {}}}},
    // e: 107 still beats 106, but the lot was already sold at the high of 108.
    {"e last 107", 103, 105, 106, none,
     {{{108, 107}, {{"in", LiveExit::Buy, 108}, {"out", LiveExit::Sell, 108}}}, {{109}, {}}}},
    // f: 108 predates the stop. 104 misses 105; with no new high both orders trade at 107.
    {"f", 108, 105, 106, none,
     {{{104}, {}}, {{107}, {{"in", LiveExit::Buy, 107}, {"out", LiveExit::Sell, 107}}}}},
};

void exit_on_live_leg(const LiveExit& row, bool long_side) {
    struct Script final : EveryTick {
        const LiveExit& row;
        bool buy;
        Script(const LiveExit& test, bool side) : row(test), buy(side) {}
        double price(double p) const { return buy ? p : 200 - p; }

        void on_source_bar(const Bar& bar) override {
            EveryTick::on_source_bar(bar);
            if (calls.size() != 4) return;
            strategy_entry("in", buy, none, price(row.entry_stop), 1);
            strategy_exit("out", "in", price(row.exit_limit), price(row.exit_stop));
        }
    } s(row, long_side);
    s.begin();
    s.read(100, s.trade(2, 100));
    s.trade(2, s.price(row.prior_high));
    s.read(s.price(102), s.trade(2, s.price(102)));
    expect_count("fills at placement", 0, s.actions());

    int offset = 0;
    for (const auto& update : row.updates) {
        std::int64_t stamp = 0;
        for (double p : update.prints) stamp = s.trade(2, s.price(p));
        expect_count("fills before the read", offset, s.actions());
        s.read(s.price(update.prints.back()), stamp);
        expect_count("fills after the read", offset + static_cast<int>(update.fills.size()), s.actions());
        for (const auto& fill : update.fills) {
            // The table quotes the long side. An action records the lot's
            // direction even when the order sells it or buys it back.
            const bool buy = long_side ? fill.side == LiveExit::Buy : fill.side == LiveExit::Sell;
            s.action(offset++, 2, stamp, buy == long_side, long_side, fill.id, s.price(fill.price));
        }
    }
    s.seal(2);
    expect_count("fills after seal", offset, s.actions());
    expect(s.calls.back().position == 0, "the exit left an open lot");
    s.finish();
}

// derived from rule 13: 97 goes before 99. Rule 14 requeues 3 - 1 = 2
// units at 99; the reduction does not move their crossing to 95.
void reduced_bid() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("near", true, 3, 99, none, "pair", 2);
        host.strategy_order("far", true, 1, 97, none, "pair", 2);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 95);
    s.read(95, stamp);
    expect(s.actions() == 2, "missing reduced bid");
    s.action(0, 2, stamp, true, true, "far", 97);
    s.action(1, 2, stamp, true, true, "near", 99, 2);
    s.finish();
}

// derived from rule 13: sell stops 92, 94, 96 all pay 90. Then the
// rested bids close the three shorts at 97, 98, 99 in that order.
void stops_before_bids() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("s96", false, 1, none, 96);
        host.strategy_order("s92", false, 1, none, 92);
        host.strategy_order("s94", false, 1, none, 94);
        host.strategy_order("b99", true, 1, 99);
        host.strategy_order("b97", true, 1, 97);
        host.strategy_order("b98", true, 1, 98);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(100, s.trade(2, 100));
    const auto stamp = s.trade(2, 90);
    s.read(90, stamp);
    expect(s.actions() == 6 && s.calls.back().position == 0, "expected three round trips");
    s.action(0, 2, stamp, true, false, "s92", 90);
    s.action(1, 2, stamp, true, false, "s94", 90);
    s.action(2, 2, stamp, true, false, "s96", 90);
    s.action(3, 2, stamp, false, false, "b97", 97);
    s.action(4, 2, stamp, false, false, "b98", 98);
    s.action(5, 2, stamp, false, false, "b99", 99);
    s.finish();
}

// "The price goes from the previous calculation's price to the new extreme farther from that price, then to the other new extreme, then to the calculation's price."
void opposite_rankings() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_order("bid", true, 1, 98);
    });
    s.begin();
    s.trade(2, 101);
    s.trade(2, 91);
    s.read(100, s.trade(2, 100));
    s.trade(2, 90);
    s.trade(2, 105);
    const auto stamp = s.trade(2, 97);
    s.read(97, stamp);
    s.action(0, 2, stamp, true, true, "bid", 90);
    s.seal(2);
    s.finish();
}

enum class Limit { None, Loss, Drawdown, Fills };

void expect_count(const char* what, int expected, int actual) {
    if (actual != expected)
        throw std::runtime_error(std::string("NOT COMPARED: ") + what + " expected "
                                 + std::to_string(expected) + ", got " + std::to_string(actual));
}

const char* last_order(Limit limit, bool all) {
    if (all) return "rest";
    if (limit == Limit::Loss) return source::kIntradayLossComment;
    if (limit == Limit::Drawdown) return "Close Position (Max Drawdown)";
    return "Close Position (Max number of filled orders in one day)";
}

// The stop was affordable when placed. After a loss of 400 the account
// has 1250 against 1650 or 1350. The next print takes any call made here.
void live_stop_after_limit(int d, Limit limit) {
    struct Script final : Strategy {
        int side;
        bool control;
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (pine_bar_index() != 2) return;
            strategy_entry("held", side > 0, none, none, 10);
            strategy_order("cut", side < 0, control ? 10 : 1, none, 100 - 40 * side);
            strategy_order("later", side > 0, 30, none, 100 + 10 * side);
        }
        void check_call(int units, int number = 0) const {
            const auto name = "Margin call " + std::to_string(number);
            const int count = link_.pending_orders([&](const source::OrderLink::StandingOrder& row) {
                expect(row.id == name && row.units == units, "wrong margin number or size");
                return true;
            });
            expect(count == (units ? 1 : 0), "wrong queue at opening print");
        }
    } s;
    s.side = d;
    s.control = limit == Limit::None;
    source::PineStrategyConfig config;
    config.initial_capital = 1650;
    config.margin_long = config.margin_short = 50;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 1);
    if (limit == Limit::Loss) s.set_pine_risk_max_intraday_loss(360, false);
    if (limit == Limit::Drawdown) s.set_pine_risk_max_drawdown(400, false);
    if (limit == Limit::Fills) s.set_pine_risk_max_intraday_filled_orders(2);
    s.begin();
    s.trade(2, 100);
    s.seal(2);
    s.trade(3, 100);
    s.seal(3);
    const double cut = 100 - 40 * d, stop = 100 + 10 * d;
    s.trade(4, cut);
    // The seal looks again before collecting the limit's own order.
    expect_count("fills before the balance", 2, s.actions());
    expect(s.live_position_size() == (s.control ? 0 : 9 * d), "wrong position before seal");
    s.seal(4);
    const int exits = s.control ? 1 : 2;
    expect_count("exits before stop", exits, static_cast<int>(s.closed_trade_count()));
    expect(s.live_position_size() == 0 && s.closed_trade(0).qty == (s.control ? 10 : 1),
           "wrong cut before stop");
    if (!s.control) {
        const auto balance = s.closed_trade(1);
        expect(balance.exit_comment == last_order(limit, false) && balance.qty == 9
               && balance.exit_price == cut, "missing balance before stop");
    }
    const auto open = [&](int minute_index, double price, int units, int number) {
        s.trade(minute_index, price);
        expect_count("fills before next print", exits + 2, s.actions());
        expect(s.live_position_size() == 30 * d, "stop did not open the full lot");
        s.check_call(units, number);
        s.trade(minute_index, price);
        expect(s.live_position_size() == (30 - units) * d, "wrong position after next print");
        if (units) {
            expect_count("trades after call", exits + 1, static_cast<int>(s.closed_trade_count()));
            const auto trade = s.closed_trade(exits);
            expect(trade.entry_id == "later" && trade.exit_comment == "Margin call"
                   && trade.qty == units && trade.exit_price == price, "wrong margin trade");
        }
        s.seal(minute_index);
        s.check_call(0);
        expect(s.actions() == exits + 2 + (units != 0), "unexpected fill at seal");
    };
    open(5, stop, s.control ? (d > 0 ? 28 : 8) : 0, 0);
    // At midnight the new price gives a different shortage on either side.
    // expectation corrected: Margin call 0 -> 4, because "every look at which money is missing ...
    // takes the next number, made or not" (docs/order-machine.md, rule 21; recorded on TradingView).
    // The bar before has four, while the limit holds: its two trades, its end and the look behind
    // the calculation.
    if (!s.control) open(1440, stop - 4 * d, limit == Limit::Drawdown ? 0 : (d > 0 ? 30 : 20), 4);
    s.finish();
}

// At 90 or 110 the ten held from 100 have 410 against 450 or 550.
// The trade alone sends no call for them.
// The calculation sees the stops at 80 or 120. The first leaves eight
// losing 160 before posting. Drawdown is 2*20 + 8*10 or 10*20 after.
void limit_at_print(int d, Limit limit, bool all) {
    struct Script final : EveryTick {
        int side;
        bool flatten;
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (pine_bar_index() != 2) return;
            strategy_entry("held", side > 0, 100, none, 10);
            const double stop = 100 - side * 5;
            strategy_order("cut", side < 0, 2, none, stop);
            if (flatten) strategy_order("rest", side < 0, 8, none, stop);
        }
        int waiting() const {
            int units = 0;
            link_.pending_orders([&](const source::OrderLink::StandingOrder& row) {
                if (row.id == "Margin call 0") units = static_cast<int>(row.units);
                return true;
            });
            return units;
        }
    } s;
    s.side = d;
    s.flatten = all;
    source::PineStrategyConfig config;
    config.initial_capital = 510;
    config.margin_long = config.margin_short = 50;
    config.slippage = 10;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 1);
    if (limit == Limit::Loss) s.set_pine_risk_max_intraday_loss(160, false);
    if (limit == Limit::Drawdown) s.set_pine_risk_max_drawdown(all ? 200 : 120, false);
    if (limit == Limit::Fills) s.set_pine_risk_max_intraday_filled_orders(all ? 3 : 2);
    s.begin();
    s.trade(2, 100 + d);
    s.seal(2);
    s.read(100, s.trade(3, 100));
    const double mark = 100 - 10 * d;
    const auto stamp = s.trade(3, mark);
    expect_count("fills before calculation", 1, s.actions());
    // Recorded on TradingView: each of the 57 forced sales of two scripts that calculate at every
    // tick stands at a state that a calculation saw.
    // expectation corrected: 1 or 8 units -> none, because the account sees no trade between two states.
    expect_count("issued units", 0, s.waiting());
    s.read(mark, stamp);
    expect_count("closed trades", 2, static_cast<int>(s.closed_trade_count()));
    const auto cut = s.closed_trade(0), last = s.closed_trade(1);
    expect(cut.qty == 2 && cut.exit_price == 100 - 20 * d && cut.exit_id == "cut",
           "wrong stop fill");
    expect(last.qty == 8 && last.exit_price == 100 - 20 * d, "wrong balance");
    expect(last.exit_comment == last_order(limit, all), "wrong final order");
    expect(s.actions() == 3 && s.live_position_size() == 0, "margin call reopened the position");
    s.finish();
}

// The closing sale slips twenty points. Before it posts the nine
// remaining units lose 180: 510 - 180 = 330 against 360 or 540.
// At the seal 490 covers 450. The loss is 20 or, after both cuts,
// 200; counting the entry, that is two or three fills.
void limit_at_seal(int d, Limit limit, bool all) {
    struct Script final : Strategy {
        int side;
        bool flatten;
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (pine_bar_index() == 2) strategy_entry("held", side > 0, 100, none, 10);
            if (pine_bar_index() == 3) {
                strategy_close("held", "cut", 1, none, true);
                if (flatten) strategy_close_all("rest", true);
            }
        }
        int waiting() const { return link_.pending_orders({}); }
    } s;
    s.side = d;
    s.flatten = all;
    source::PineStrategyConfig config;
    config.initial_capital = 510;
    config.margin_long = config.margin_short = 50;
    config.slippage = 20;
    s.configure_pine_strategy(config);
    s.set_syminfo_metadata("qty_step", 1);
    if (limit == Limit::Loss) s.set_pine_risk_max_intraday_loss(180, false);
    if (limit == Limit::Drawdown) s.set_pine_risk_max_drawdown(all ? 200 : 20, false);
    if (limit == Limit::Fills) s.set_pine_risk_max_intraday_filled_orders(all ? 3 : 2);
    s.begin();
    s.trade(2, 100 + d);
    s.seal(2);
    s.trade(3, 100);
    s.seal(3);
    expect_count("fills at seal", all ? 3 : 2, s.actions());
    expect_count("cuts at seal", all ? 2 : 1, static_cast<int>(s.closed_trade_count()));
    expect(s.closed_trade(0).exit_price == 100 - 20 * d && s.closed_trade(0).qty == 1,
           "wrong cut at seal");
    // expectation corrected: a waiting close for the count of filled orders only -> for each of the
    // three limits, because the look after the cut makes the limit's close. It trades at the next open,
    // as before.
    expect(s.waiting() == (all ? 0 : 1), "wrong queue at seal");
    s.trade(4, 102);
    // The drawdown order left by the closing fills trades at the first print
    // of the next open. The second print finds nothing left to do.
    if (limit == Limit::Drawdown && !all) s.trade(4, 102);
    expect_count("fills at open", 3, s.actions());
    expect_count("trades at open", 2, static_cast<int>(s.closed_trade_count()));
    const auto trade = s.closed_trade(1);
    expect(trade.exit_bar_index == (all ? 3 : 4) && trade.exit_price == (all ? 100 : 102) - 20 * d
           && trade.qty == 9, "wrong last trade");
    expect(trade.exit_comment == last_order(limit, all), "wrong last order");
    s.finish();
}

struct MarginStrategy final : Strategy {
    MarginStrategy() : Strategy([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("held", true, none, none, 20);
    }) {
        source::PineStrategyConfig config;
        config.initial_capital = 1015;
        config.margin_long = 50;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1);
    }

    void sold(int offset, double units, double price, std::int64_t time) {
        const auto cut = fill_at(offset);
        expect(!cut.is_entry && cut.quantity == units && cut.price == price && cut.timestamp_ms == time,
               "wrong forced sale");
    }
};

// Recorded on TradingView (2026-12-15): a script that calculates only at the close sells at the
// next state of the chart the units counted at the state before.
// expectation corrected: 4 units at the next trade and 1 behind a calculation at every tick -> 4 at
// the next state and 1 at the end of the bar, because the account sees no trade between two states.
// expectation corrected: the closing calculation sees 16 units -> 15, because the end of the bar is
// a state too. Recorded on TradingView where the price stood still up to the end of the bar: every
// waiting call traded before the closing calculation.
void first_shortage() {
    MarginStrategy s;
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(90, s.trade(2, 90));
    expect(s.actions() == 1, "the look traded its own order");
    s.trade(2, 85);
    expect(s.actions() == 1, "the call traded between two states");
    const auto stamp = s.trade(2, 80);
    s.read(80, stamp);
    // "If something is missing, the call is for `4 × floor(missing / (price × rate) / step)` steps; if that is zero, for one whole unit."
    // At 90 the shortage is 900 - 815 = 85. Four units trade at 80.
    expect_count("fills at the next state", 2, s.actions());
    s.sold(1, 4, 80, stamp);
    // There the 16 left need 640 against 1015 - 80 - 320 = 615. The one unit waits for the bar's end.
    s.seal(2);
    expect(s.calls.back().position == 15 && s.actions() == 3, "no sale before the closing calculation");
    s.sold(2, 1, 80, s.last_trade);
    s.finish();
}

// A bar of one trade has an end of its own too. The call found at that trade waits for it.
void call_after_one_trade(bool marks) {
    MarginStrategy s;
    s.begin();
    if (marks) s.read(53, minute(2)); // from now on the states are marked
    s.trade(2, 100);
    s.seal(2);
    // At 90 the 20 need 900 against 1015 - 200 = 815: 4 * floor(85 / 45) = 4 units.
    s.trade(3, 90);
    expect_count("fills at the opening", 1, s.actions());
    s.seal(3);
    expect(s.calls.back().position == 16 && s.actions() == 2, "no sale before the closing calculation");
    s.sold(1, 4, 90, s.last_trade);
    s.finish();
}

// With a mark at every trade each trade is a state, as in a feed without marks. A waiting call
// trades at the next one also where the price stands still. The trade that opens a bar and its own
// mark are one state.
void calls_at_every_state(bool marks) {
    MarginStrategy s;
    s.begin();
    if (marks) s.read(53, minute(2)); // from now on the states are marked
    const auto state = [&](int index, double price, int fills) {
        const auto stamp = s.trade(index, price);
        if (marks) s.read(price, stamp);
        expect_count("fills at a state", fills, s.actions());
        return stamp;
    };
    state(2, 100, 1);
    // At 90 the 20 need 900 against 1015 - 200 = 815: 4 * floor(85 / 45) = 4 units.
    state(2, 90, 1);
    s.sold(1, 4, 90, state(2, 90, 2));
    // At 78 the 16 left need 624 against 975 - 352 = 623: one whole unit.
    state(2, 78, 2);
    s.sold(2, 1, 82, state(2, 82, 3));
    s.seal(2);
    // At 70 the 15 left need 525 against 957 - 450 = 507: one whole unit.
    state(3, 70, 3);
    s.sold(3, 1, 70, state(3, 70, 4));
    s.seal(3);
    expect_count("fills at the end", 4, s.actions());
    s.finish();
}

// "The price goes from the previous calculation's price to the new extreme farther from that price, then to the other new extreme, then to the calculation's price."
void farthest_opening_leg() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("out", false, 103, none, 1);
    });
    s.begin();
    const auto first = s.trade(2, 100);
    s.read(100, first);
    s.trade(2, 99);
    s.trade(2, 105);
    s.trade(2, 155);
    const auto next = s.trade(2, 154);
    s.read(154, next);
    pf_stream_order_action_t fill{};
    s.check(strategy_stream_order_action_get(s.handle(), 0, &fill), "read entry");
    expect(s.actions() == 1 && fill.price == 155, "the jump must end at the farther high");
    s.seal(2);
    s.finish();
}

// "A stop is booked at the end of the leg that first reaches it:"
// "the order side's new extreme beyond it;"
void buy_stop(double next, double last, int crossing) {
    EveryTick s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("B", true, none, 103, 1);
    });
    s.begin();
    s.trade(2, 100);
    const auto stamp = s.trade(2, next);
    if (crossing == 2) s.read(next, stamp);
    s.trade(2, last);
    s.seal(2);
    expect(s.actions() == 1, "expected one buy stop");
    s.action(0, 2, crossing == 2 ? stamp : s.last_trade, true, true, "B", 105);
    s.finish();
}

// "Before that it has no stop."
// "or, when there is no such extreme, the calculation's price."
// "Market orders and stops are booked at the point's price plus the slippage, against the order."
void retreat(double next, double last, int crossing) {
    struct Script final : EveryTick {
        void on_source_bar(const Bar& bar) override {
            EveryTick::on_source_bar(bar);
            if (calls.size() != 2) return;
            strategy_entry("E", true, none, none, 8);
            strategy_exit("X", "E", none, none, none, 2, 103);
        }
    } s;
    source::PineStrategyConfig config;
    config.slippage = 2;
    s.configure_pine_strategy(config);
    s.begin();
    s.read(100, s.trade(2, 100));
    s.read(110, s.trade(2, 110));
    const pf_trade_tick_t prints[] = {{minute(2) + 3, 3, next, 1},
                                      {minute(2) + 4, 4, last, 1}};
    const int count = crossing - 2;
    s.check(strategy_stream_push_ticks(s.handle(), prints, count), "retracement quotes");
    s.read(prints[count - 1].price, prints[count - 1].timestamp);
    if (count < 2) s.check(strategy_stream_push_tick(s.handle(), prints + count), "later low");
    s.seal(2);
    expect(s.actions() == 2 && s.closed_trade_count() == 1, "expected one trailed lot");
    const auto row = s.closed_trade(0);
    expect(row.entry_id == "E" && row.entry_price == 102 && row.qty == 8,
           "wrong opening for the trail");
    expect(row.exit_id == "X" && row.exit_time == minute(2) + crossing
           && row.exit_price == 103,
           "trail must slip from the observed retracement");
    s.finish();
}

// "Before that it has no stop."
// "An extreme is new when it moved since the previous calculation."
// "or, when there is no such extreme, the calculation's price."
void moved_price_on_return() {
    EveryTick s([](Strategy& host, int i) {
        if (i == 0) host.strategy_entry("held", true, none, none, 1);
        if (i == 2) host.strategy_exit("exit", "held", none, none, none, 1, 102);
    });
    s.begin();
    s.trade(2, 110);
    s.trade(2, 80);
    s.read(100, s.trade(2, 100));
    s.trade(2, 105);
    s.trade(2, 95);
    s.trade(2, 100);
    s.seal(2);
    expect(s.actions() == 0 && s.calls.back().position == 1,
           "an interior print started a trail on a flat path");
    s.finish();
}

// derived from rule 13: 103 then 101, both at 105 with their collected 2 + 1 units.
// The loss stop starts at 105 - 1 = 104, reached on the return.
void observed_crossings() {
    EveryTick s([](Strategy& host, int i) {
        if (i != 1) return;
        host.strategy_order("near", true, 1, none, 101, "reduce", 2);
        host.strategy_order("far", true, 2, none, 103, "reduce", 2);
        host.strategy_exit("loss", "near", none, none, none, none, none, 100, {}, none, {}, none, 1);
    });
    s.begin();
    s.read(100, s.trade(2, 100));
    const auto up = s.trade(2, 105);
    s.read(105, up);
    // expectation corrected: near, loss, far -> far, near, loss, because near opens at the end.
    expect(s.actions() == 2 && s.calls.back().position == 3, "wrong collected stops at 105");
    s.action(0, 2, up, true, true, "far", 105, 2);
    s.action(1, 2, up, true, true, "near", 105);
    const auto down = s.trade(2, 104);
    s.read(104, down);
    expect(s.actions() == 3 && s.calls.back().position == 2, "expected one unit off at 104");
    s.action(2, 2, down, false, true, "loss", 104);
    s.finish();
}

void interval_endpoints() {
    Strategy single(protect), batch(protect);
    single.begin();
    batch.begin();
    for (double price : {51., 47., 44., 50.}) single.trade(2, price);
    const pf_trade_tick_t tape[] = {{minute(2) + 1, 1, 51, 1}, {minute(2) + 2, 2, 46, 1},
                                    {minute(2) + 3, 3, 44, 1}, {minute(2) + 4, 4, 50, 1}};
    batch.check(strategy_stream_push_ticks(batch.handle(), tape, 4), "return");
    for (auto* s : {&single, &batch}) {
        // expectation corrected: 0 -> 1, because a resting order trades at the state of the chart that reaches it
        expect(s->actions() == 1, "stop waited for seal");
        // expectation corrected: 44 at seal -> 47 or 46 at tick 2, because a resting order trades at the state of the chart that reaches it
        s->action(0, 2, minute(2) + 2, false, true, "guard", s == &single ? 47 : 46);
        s->seal(2);
        expect(s->calls.back().position == 0 && s->actions() == 1, "missed the return");
        s->finish();
    }
    for (double last : {102., 105.}) {
        Strategy s([](Strategy& host, int i) {
            if (i == 1) host.strategy_entry("rise", true, none, 100, 1);
        });
        s.begin();
        s.trade(2, 97);
        const auto time = s.trade(2, 103);
        s.trade(2, 101);
        s.trade(2, 105);
        s.trade(2, last);
        s.seal(2);
        // expectation corrected: 105 at seal -> 103 at tick 2, because a resting order trades at the state of the chart that reaches it
        s.action(0, 2, time, true, true, "rise", 103);
        s.finish();
    }
}

void intervening_turns() {
    Strategy start([](Strategy& host, int i) {
        if (i == 0) host.strategy_entry("A", true, none, none, 1);
        if (i != 1) return;
        host.strategy_exit("trail", "A", none, none, none, 10, 103);
        host.strategy_order("B", true, 1, none, 101);
    });
    start.begin();
    start.trade(2, 100);
    const auto up = start.trade(2, 105);
    // expectation corrected: 0 until seal -> 1 at tick 2, because a resting order trades at the state of the chart that reaches it
    expect(start.actions() == 1, "missing entry at 105");
    start.action(0, 2, up, true, true, "B", 105);
    start.seal(2);
    // derived from rule 13: B opens at 105, after the trail starts at 103.
    // expectation corrected: 2 -> 0, because 105 - 105 = 0 at the end of the leg.
    // Recorded on TradingView: a lot whose fill is booked on the print that crosses its level counts
    // only prices after that fill in its drawdown, not the start of another lot's trail.
    expect(start.calls.back().position == 2 && start.open_trade_max_drawdown(1) == 0,
           "B inherited a mark before its entry");
    start.finish();

    Strategy sale([](Strategy& host, int i) {
        if (i != 1) return;
        host.strategy_order("B", true, 1, none, 101);
        host.strategy_order("sale", false, 1, 103);
    });
    sale.begin();
    sale.trade(2, 100);
    const auto sold = sale.trade(2, 105);
    // expectation corrected: 105, 105 at seal -> 105, 103 at tick 2, because a resting order trades at the state of the chart that reaches it
    sale.action(0, 2, sold, true, true, "B", 105);
    sale.action(1, 2, sold, false, true, "sale", 103);
    sale.seal(2);
    // expectation corrected: 0 -> -2, because a resting order trades at the state of the chart that reaches it
    expect(sale.closed_trade_count() == 1 && sale.closed_trade(0).pnl == -2,
           "the stop buys at 105 before the limit sells at 103");
    sale.finish();

    // "A limit reached on the jump is booked at the jump's end; a limit that a continuous leg runs through is booked at its own level."
    EveryTick bid([](Strategy& host, int i) {
        if (i != 2) return;
        host.strategy_order("bid", true, 1, 101);
        host.strategy_order("stop", false, 1, none, 100);
    });
    bid.begin();
    bid.read(103, bid.trade(2, 103));
    const auto stamp = bid.trade(2, 97);
    bid.read(97, stamp);
    // derived from rule 13: the 100 stop and fresh 101 bid both pay the jump end, 97.
    // expectation corrected: bid, stop -> stop, bid, because the stop precedes the limit.
    expect(bid.actions() == 2 && bid.calls.back().position == 0, "expected a short round trip");
    bid.action(0, 2, stamp, true, false, "stop", 97);
    bid.action(1, 2, stamp, false, false, "bid", 97);
    bid.seal(2);
    bid.finish();
}

// "The new lot gets its exits one after the other: the calls that name its id first, then the others, in both groups the closes first."
// "a member on the same side loses n units on each of its prices, down to zero;"
void birth_membership() {
    Strategy group([](Strategy& host, int i) {
        if (i == 0) host.strategy_entry("A", true, none, none, 1);
        if (i != 1) return;
        host.strategy_order("B", true, 1, none, 101);
        host.strategy_exit("a", "A", 103, none, none, none, none, 100, {}, 1, "pair");
        host.strategy_exit("b", "B", 107, none, none, none, none, 100, {}, 1, "pair");
    });
    group.begin();
    group.trade(2, 100);
    group.trade(2, 105);
    // expectation corrected: 0 -> 2, because a resting order trades at the state of the chart that reaches it
    expect(group.actions() == 2, "the entry and reducing exit must trade at 105");
    group.trade(2, 107);
    group.seal(2);
    expect(group.actions() == 2 && group.calls.back().position == 1,
           "the younger lot missed the group reduction");
    group.finish();

    // "A call that names an entry ends as soon as ANY order has closed a lot of that id whole; its exits on other lots stay."
    Strategy named([](Strategy& host, int i) {
        if (i == 0) host.strategy_entry("A", true, none, none, 1);
        if (i != 1) return;
        host.strategy_entry("A", true, none, 101, 1);
        host.strategy_exit("X", "A", none, 90);
        host.strategy_order("sale", false, 1, 103);
    });
    named.begin();
    named.trade(2, 100);
    named.trade(2, 105);
    const auto down = named.trade(2, 90);
    named.seal(2);
    expect(named.actions() == 3 && named.calls.back().position == 0, "lost the named cover");
    // expectation corrected: seal -> tick 3, because a resting order trades at the state of the chart that reaches it
    named.action(2, 2, down, false, true, "X", 90);
    named.finish();
}

// derived from rule 13: 100 +/- 3 beats 100 +/- 1 at the jump end 105 or 95.
// Rule 14 leaves the collected stop its 1; a waiting limit has max(1 - 2, 0) = 0.
void reduced_crossing() {
    struct Pair final : EveryTick {
        bool buy, stop;
        int direction;
        Pair(bool long_side, bool stops)
            : buy(long_side), stop(stops), direction(buy == stop ? 1 : -1) {}
        void on_source_bar(const Bar& bar) override {
            Strategy::on_source_bar(bar);
            if (calls.size() != 3) return;
            const double near = 100 + direction, far = 100 + 3 * direction;
            strategy_order("near", buy, 1, stop ? none : near, stop ? near : none, "pair", 2);
            strategy_order("far", buy, 2, stop ? none : far, stop ? far : none, "pair", 2);
        }
    };
    for (bool buy : {true, false}) {
        for (bool stop : {true, false}) {
            Pair s(buy, stop);
            s.begin();
            s.read(100, s.trade(2, 100));
            const double end = 100 + 5 * s.direction;
            const auto stamp = s.trade(2, end);
            s.read(end, stamp);
            // expectation corrected: near 1, far 1 -> far 2, then near 1 only for stops,
            // because limits are collected one at a time.
            expect(s.actions() == (stop ? 2 : 1), "wrong number of reduced fills");
            s.action(0, 2, stamp, true, buy, "far", end, 2);
            if (stop) s.action(1, 2, stamp, true, buy, "near", end);
            s.finish();
        }
    }
}

// Only a limit already reached can block the later stop.
void native_stop_after_limit(native_order::RiskLimitKind limit) {
    namespace no = native_order;
    using Kind = no::RiskLimitKind;
    struct Host final : NativeStrategyHost {
        void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
            if (context.coordinate.interval_index != 0) return;
            expect(submit({no::Transact{10}, "held", ""}).status == no::SubmitStatus::Accepted,
                   "entry not accepted");
            expect(submit({no::Transact{30}, "later", "", no::Stop{110}}).status
                   == no::SubmitStatus::Accepted, "stop not accepted");
        }
    } host;
    auto spec = l5_fixture::base_spec("stop after flatten");
    spec.initial_capital = 1200;
    spec.quantity_grid = 1;
    spec.margin = NativeMarginModel{0, 0, 0.5, 0.5, 4};
    spec.event_retention = NativeEventRetention::Full;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    auto& risk = spec.risk.emplace();
    risk.action = NativeRiskAction::FlattenAndBlock;
    if (limit == Kind::MaxIntradayLoss) risk.max_intraday_loss = NativeLossLimit{400};
    if (limit == Kind::MaxDrawdown) risk.max_drawdown = NativeLossLimit{400};
    if (limit == Kind::MaxFillsPerDay) risk.max_fills_per_day = 1;
    expect(host.configure_native(spec).status == NativeSetupStatus::Applied, "native risk setup");
    const Bar bars[] = {{100, 100, 100, 100, 1, minute(0)}, {60, 60, 60, 60, 1, minute(1)},
                        {110, 110, 110, 110, 1, minute(2)}};
    host.run(bars, 3);
    expect(host.native_state().kind == NativeLifecycleKind::Completed, "native run did not finish");
    const auto ledger = host.native_risk_state();
    expect(ledger.reason == limit, "wrong native limit");
    int fills = 0, refusals = 0, calls = 0, breaches = 0;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* event = std::get_if<no::NativeRiskEvent>(&*row.command)) {
            ++breaches;
            const bool cap = limit == Kind::MaxFillsPerDay;
            // expectation corrected: reason alone -> breach at the last fill or the next open, because the two limits reach their thresholds at different looks.
            expect(event->kind == limit && event->limit == (cap ? 1 : 400)
                   && event->observed == event->limit, "wrong breach reading");
            expect(event->cursor.point.interval_index == (cap ? 0 : 1)
                   && event->cursor.point.path_phase == (cap ? NativePathPhase::Close : NativePathPhase::Open),
                   "wrong breach point");
        }
        if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
            const bool cap = limit == Kind::MaxFillsPerDay;
            ++fills;
            // expectation corrected: the cap's close at the next open's 60 -> at the entry's own 100, because
            // a limit's close trades where the breach is seen (docs/pages/native-engine.md, "Risk limits").
            if (fills == 1) expect(fill->opened_units == 10, "wrong native opening");
            else expect(fill->definition->origin == no::RequestOrigin::KernelRisk
                        && fill->closed_units == 10 && fill->resolved_price == (cap ? 100 : 60)
                        && fill->interval_index() == (cap ? 0 : 1)
                        && fill->cursor.point.path_phase == (cap ? NativePathPhase::Close : NativePathPhase::Open),
                        "wrong native flatten");
        }
        if (const auto* reject = std::get_if<no::MatchRejectedEvent>(&*row.command)) {
            expect_count("fills before refused stop", 2, fills);
            expect(reject->request().label == "later" && reject->cursor.point.interval_index == 2
                   && reject->reason == no::MatchRejectReason::RiskLimit, "wrong stop refusal");
            ++refusals;
        }
        if (std::holds_alternative<no::MarginCallEvent>(*row.command)) ++calls;
    }
    expect_count("native fills", 2, fills);
    expect_count("native stop refusals", 1, refusals);
    expect_count("native margin calls", 0, calls);
    expect_count("native breaches", 1, breaches);
    expect(ledger.peak_equity == 1200, "wrong peak");
    expect(host.physical_position().signed_units == 0, "native stop reopened the position");
}

// "reason Tick: one recalculation at a modeled path point or an observed print, with a null cause."
void native_cadence() {
    struct Host final : NativeStrategyHost {
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto spec = l5_fixture::base_spec("native cadence");
    spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
    expect(host.configure_native(spec).status == NativeSetupStatus::Applied, "native setup");
    const Bar warm{10, 10, 10, 10, 1, minute(0)};
    expect(host.stream_begin(&warm, 1, "1", "1"), "native stream");
    expect(host.stream_push_tick({minute(1), 1, 11, 1}), "native trade");
    const auto count = host.native_recalculation_count();
    expect(strategy_stream_push_calculation &&
           strategy_stream_push_calculation(static_cast<BacktestEngine*>(&host), 11, minute(1)) == 0,
           "native host rejected the marker");
    expect(host.native_recalculation_count() == count, "marker changed native cadence");
    expect(host.stream_end(false), "native end");
}
} // namespace

extern "C" int strategy_capabilities_receipt(pf_strategy_t s, char* json, size_t capacity,
                                             size_t* required, char* error, size_t error_size) {
    return pineforge::checked_settings::boundary(error, error_size, [&] {
        const auto* declaration = dynamic_cast<EveryTick*>(static_cast<pineforge::BacktestEngine*>(s));
        const std::string value = declaration ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + value +
            ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

int main() {
    int failures = 0;
    const auto run = [&](const char* name, auto test) {
        try {
            test();
        } catch (const std::exception& e) {
            std::cerr << "FAIL " << name << ": " << e.what() << '\n';
            ++failures;
        }
    };
    run("close only", close_only);
    run("four sells at one print", four_sells);
    run("sales split across prints", split_sells);
    run("four buys at one print", four_buys);
    run("stop and resting limit at one print", stop_and_limit_at_print);
    run("guarded round trip", guarded_round_trip);
    run("unfinished entry", unfinished_entry);
    run("four sells with reads", four_sells_with_reads);
    run("same limit states", same_limit_states);
    run("same activation state", same_activation_state);
    run("same guarded states", same_guarded_states);
    run("same trail states", same_trail_states);
    run("long trail jumped at the open", trail_jumped_at_open<true, 0>);
    run("short trail jumped at the open", trail_jumped_at_open<false, 0>);
    run("long trail a tick behind the open", trail_jumped_at_open<true, 1>);
    run("short trail a tick behind the open", trail_jumped_at_open<false, 1>);
    run("long trail sent beyond its start", trail_sent_beyond_start<true>);
    run("short trail sent beyond its start", trail_sent_beyond_start<false>);
    run("marked high", marked_high);
    run("mark before open", mark_before_open);
    run("waiting at seal", waiting_at_seal);
    run("trail beside a call at the open, FIFO", [] { trail_beside_call_at_open(false); });
    run("trail beside a call at the open, ANY", [] { trail_beside_call_at_open(true); });
    run("book until a calculation, whole bar", [] { book_until_calculation(false); });
    run("book until a calculation, by trades", [] { book_until_calculation(true); });
    run("candidate prices", candidate_prices);
    run("resting limit", resting_limit);
    run("limit after a calculation", limit_after_calculation);
    run("resting exit", resting_exit);
    run("next open", next_open);
    run("confirmed bar", confirmed_bar);
    run("refused match receipts", refused_match_receipts);
    run("grouped close receipts", grouped_close_receipts);
    run("trail receipts", [] { activation_receipts(native_order::ActivationKind::TrailArm); });
    run("zero start receipt", [] { zero_start_receipt(0); });
    run("0.4 tick short start", [] { zero_start_receipt(0.4); });
    run("0.6 tick short start", [] { zero_start_receipt(0.6); });
    run("-0.4 tick short start", [] { zero_start_receipt(-0.4); });
    run("one tick short start", [] { waiting_start(1, none, 1); });
    run("nearer points start", [] { waiting_start(0, 50, 2); });
    run("zero start wide stop", zero_start_wide_stop);
    run("fractional long start", fractional_long_start);
    run("stop-limit receipts", [] { activation_receipts(native_order::ActivationKind::StopLimit); });
    run("quiet interval", quiet_interval);
    run("ordered actions", ordered_actions);
    run("first calculation", first_calculation);
    run("checked during first bar", checked_during_first_bar);
    run("legacy receipt", legacy_receipt);
    run("declaration defaults", declaration_defaults);
    run("refused override before run", [] { refused_override(false); });
    run("refused override during run", [] { refused_override(true); });
    run("next size", next_size);
    run("next limits", next_limits);
    run("batch restores host losses", loss_limits_across_runs<false, false>);
    run("batch installs later losses", loss_limits_across_runs<false, true>);
    run("stream restores host losses", loss_limits_across_runs<true, false>);
    run("stream installs later losses", loss_limits_across_runs<true, true>);
    run("observer and script", observer_and_script);
    run("unknown chart string", unknown_chart_string);
    run("next chart name", next_chart_name);
    run("next metadata", next_metadata);
    run("next terms", next_terms);
    run("running calculations", running_calculations);
    run("market buy at next state", market_at_next_state<false>);
    run("market close at next state", market_at_next_state<true>);
    const char* const sent_names[] = {"entry, ", "order, ", "close, ", "close all, "};
    for (const auto& way : market_ways) {
        for (Sent sent : {Sent::Entry, Sent::Order, Sent::Close, Sent::CloseAll}) {
            for (bool buy : {true, false}) {
                for (bool any : {false, true}) {
                    const auto name = std::string(buy ? "long " : "short ")
                        + sent_names[static_cast<int>(sent)] + (any ? "ANY, " : "FIFO, ") + way.name;
                    run(name.c_str(), [&] { market_on_way(way, sent, buy, any); });
                }
            }
        }
    }
    run("native buy at next trade", [] { native_market_at_next_trade(true); });
    run("native sale at next trade", [] { native_market_at_next_trade(false); });
    run("historical close after entry", historical_close_after_entry);
    run("margin at read", margin_at_read);
    run("market from closing read", market_from_closing_read);
    run("immediate close at its print", [] { immediate_close_at_read(false); });
    run("immediate close of all at its print", [] { immediate_close_at_read(true); });
    run("immediate close beside a call, FIFO", [] { immediate_close_beside_call(false); });
    run("immediate close beside a call, ANY", [] { immediate_close_beside_call(true); });
    run("reached at placement", reached_at_placement);
    run("reply at last print", reply_at_last_print);
    run("stationary calculation", stationary_calculation);
    run("stop before first calculation", stop_before_first_calculation);
    run("limit before first calculation", limit_before_first_calculation);
    run("declared cadence", declared_cadence);
    run("unfinished interval", unfinished_interval);
    run("resting and fresh", resting_and_fresh);
    run("competing stops", competing_stops);
    run("farther stop first", farther_stop_first);
    run("activation on a move", activation_on_a_move);
    run("bid good at activation", marketable_at_activation<true>);
    run("offer good at activation", marketable_at_activation<false>);
    run("sell after activation", sell_after_activation);
    run("activation beside bids", activation_beside_bids);
    run("two activations", two_activations);
    const char* const reaches_names[] = {"a first trade", "an opening", "a later trade"};
    for (Reaches how : {Reaches::FirstTrade, Reaches::Opening, Reaches::NextTrade}) {
        for (int way : {1, -1}) {
            for (bool harder_sent_first : {false, true}) {
                for (bool group : {false, true}) {
                    const auto name = std::string("harder stop first at ") + reaches_names[static_cast<int>(how)]
                        + (way > 0 ? ", buys" : ", sales") + (harder_sent_first ? ", sent first" : ", sent last")
                        + (group ? ", in a group" : "");
                    run(name.c_str(), [&] { harder_stop_first(how, way, harder_sent_first, group); });
                }
            }
            const auto name = std::string("harder limit first at ") + reaches_names[static_cast<int>(how)]
                + (way > 0 ? ", buys" : ", sales");
            run(name.c_str(), [=] { harder_limit_first(how, way); });
        }
    }
    run("rested bid with 97 offer", exit_after_rested_bid<97, false>);
    run("rested bid with 94 offer", exit_after_rested_bid<94, false>);
    run("rested bid with 99 stop", exit_after_rested_bid<99, true>);
    run("rested bid with 96 stop", exit_after_rested_bid<96, true>);
    run("offer at birth", offer_at_birth);
    run("jump to depth", jump_to_depth);
    run("activation at depth alone", activation_at_depth<false>);
    run("activation at depth after a stop", activation_at_depth<true>);
    run("rested bid at new low", rested_bid_at_new_low);
    run("fresh bid at second extreme", fresh_bid_at_second_extreme);
    run("trail on last leg", trail_on_last_leg);
    run("limit after arm", limit_after_arm);
    run("start before target", start_before_target);
    run("crossing order", crossing_order);
    run("equal tick distances", equal_tick_distances);
    run("rested offers", four_limits<false, true>);
    run("fresh offers", four_limits<false, false>);
    run("rested bids", four_limits<true, true>);
    run("fresh bids", four_limits<true, false>);
    run("three stops", three_stops);
    run("stop cancels offer", stop_cancels_offer);
    run("separate legs", separate_legs);
    run("waiting bid", waiting_bid);
    run("bids and offer at the opening", bids_and_offer_at_the_opening);
    run("bid at birth", bid_at_birth);
    for (const auto& row : live_exits) {
        for (bool long_side : {true, false}) {
            const auto name = std::string(long_side ? "long live exit " : "short live exit ") + row.name;
            run(name.c_str(), [&] { exit_on_live_leg(row, long_side); });
        }
    }
    run("reduced bid", reduced_bid);
    run("stops before bids", stops_before_bids);
    run("opposite rankings", opposite_rankings);
    run("first shortage", first_shortage);
    run("call after one trade, marks", [] { call_after_one_trade(true); });
    run("call after one trade, no marks", [] { call_after_one_trade(false); });
    run("calls at every state, marks", [] { calls_at_every_state(true); });
    run("calls at every state, no marks", [] { calls_at_every_state(false); });
    for (int d : {1, -1}) {
        const std::string side = d > 0 ? "long " : "short ";
        run((side + "stop without a limit").c_str(), [=] { live_stop_after_limit(d, Limit::None); });
        for (auto limit : {Limit::Loss, Limit::Drawdown, Limit::Fills}) {
            const auto name = side + (limit == Limit::Loss ? "daily loss" :
                limit == Limit::Drawdown ? "drawdown" : "fill cap");
            run((name + " before stop").c_str(), [=] { live_stop_after_limit(d, limit); });
            for (bool all : {false, true}) {
                const auto row = name + (all ? " flat" : " held");
                run((row + " at print").c_str(), [=] { limit_at_print(d, limit, all); });
                run((row + " at seal").c_str(), [=] { limit_at_seal(d, limit, all); });
            }
        }
    }
    run("farthest opening leg", farthest_opening_leg);
    run("buy stop at read", [] { buy_stop(105, 106, 2); });
    run("buy stop at seal", [] { buy_stop(102, 105, 3); });
    run("trail before later low", [] { retreat(105, 99, 3); });
    run("trail after shallow retreat", [] { retreat(109, 105, 4); });
    run("moved price on return", moved_price_on_return);
    run("observed crossings", observed_crossings);
    run("interval endpoints", interval_endpoints);
    run("unfinished crossing", unfinished_crossing);
    run("intervening turns", intervening_turns);
    run("birth membership", birth_membership);
    run("reduced crossing", reduced_crossing);
    using Kind = native_order::RiskLimitKind;
    run("native stop after daily loss", [] { native_stop_after_limit(Kind::MaxIntradayLoss); });
    run("native stop after drawdown", [] { native_stop_after_limit(Kind::MaxDrawdown); });
    run("native stop after fill cap", [] { native_stop_after_limit(Kind::MaxFillsPerDay); });
    run("native cadence", native_cadence);
    return failures ? 1 : 0;
}

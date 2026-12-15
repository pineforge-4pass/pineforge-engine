#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute(int index) { return 86'400'000LL + index * 60'000LL; }

void expect(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

struct Strategy final : source::PineStrategyHost {
    struct Calculation {
        Bar bar;
        double position;
    };
    std::vector<Calculation> calls;
    using Orders = void (*)(Strategy&, int);
    Orders orders;
    std::uint64_t sequence = 0;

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
        return tick.timestamp;
    }

    void seal(int index) {
        check(strategy_stream_advance_time(handle(), minute(index + 1)), "advance");
    }

    void finish(bool finalize = false) {
        check(strategy_stream_end(handle(), finalize), "end");
    }

    int actions() { return strategy_stream_order_actions_len(handle()); }

    void action(int offset, int index, std::int64_t time, bool entry, bool is_long,
                const char* id, double price) {
        pf_stream_order_action_t fill{};
        check(strategy_stream_order_action_get(handle(), offset, &fill), "read fill");
        expect(fill.sequence == static_cast<std::uint64_t>(offset + 1), "wrong fill sequence");
        // Derived from the rule; the old value had no TradingView reading.
        expect(fill.bar_index == index && fill.timestamp_ms == time, "wrong fill stamp");
        expect(fill.is_entry == entry && fill.is_long == is_long, "wrong fill side");
        expect(fill.order_id && std::string_view(fill.order_id) == id, "wrong order name");
        expect(fill.quantity == 1 && fill.price == price, "wrong units or price");
    }
};

void close_only() {
    Strategy s;
    s.begin();
    // Derived from the rule; the old value had no TradingView reading.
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
    Strategy s([](Strategy& host, int i) {
        if (i == 1) host.strategy_entry("bid", true, 46, none, 1);
    });
    s.begin();
    s.trade(2, 51);
    // Derived from the rule; the old value had no TradingView reading.
    expect(s.actions() == 0, "limit filled at open");
    const auto print = s.trade(2, 44);
    expect(s.actions() == 1 && s.calls.size() == 2, "expected fill before calculation");
    s.action(0, 2, print, true, true, "bid", 46);
    s.seal(2);
    expect(s.calls.size() == 3 && s.calls.back().position == 1, "limit missing at seal");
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
    // Derived from rule 13 (machine play); no TradingView reading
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
    // Derived from the rule; the old value had no TradingView reading.
    expect(s.calls.back().position == 1 && s.actions() == 0, "warm-up entry");
    s.trade(2, 51);
    expect(s.actions() == 0, "stop filled at open");
    const auto print = s.trade(2, 45);
    expect(s.actions() == 1 && s.closed_trade_count() == 1, "expected one stopped lot");
    s.action(0, 2, print, false, true, "guard", 48);
    const auto row = s.closed_trade(0);
    expect(row.entry_id == "held" && row.entry_bar_index == 1 && row.entry_price == 52
           && row.exit_id == "guard" && row.exit_bar_index == 2 && row.exit_price == 48,
           "wrong lot or exit");
    s.finish(true);
    expect(s.calls.size() == 3 && s.calls.back().position == 0, "stop missing at final seal");
}

void next_open() {
    Strategy s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("sell", false, none, none, 1);
    });
    s.begin();
    s.trade(2, 54);
    s.seal(2);
    // The recorded rule for history fills at the next bar's open. Here that
    // open is the next bar's first trade: derived, not measured.
    // Derived from the rule; the old value had no TradingView reading.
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
    // Derived from the rule; the old value had no TradingView reading.
    expect(s.calls.size() == 3 && s.calls.back().position == -1, "confirmed stop");
    expect(s.actions() == 1, "expected one fill inside confirmed bar");
    s.action(0, 2, minute(2), true, false, "break", 49);
    s.finish();
}

void quiet_interval() {
    Strategy s([](Strategy& host, int i) {
        if (i == 2) host.strategy_entry("away", true, 47, none, 1);
    });
    s.begin();
    s.trade(2, 55);
    s.seal(2);
    s.seal(3);
    // Derived from the rule; the old value had no TradingView reading.
    expect(s.calls.size() == 4, "expected one quiet calculation");
    const auto& b = s.calls.back().bar;
    expect(b.timestamp == minute(3) && b.open == 55 && b.high == 55 && b.low == 55
           && b.close == 55 && b.volume == 0, "carry bar");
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
    // Derived from the rule; the old value had no TradingView reading.
    expect(s.actions() == 0, "warm-up fill entered the queue");
    const pf_trade_tick_t ticks[] = {{minute(2) + 1, 1, 51, 1},
                                     {minute(2) + 2, 2, 44, 1},
                                     {minute(3) + 1, 3, 56, 1}};
    s.check(strategy_stream_push_ticks(s.handle(), ticks, 3), "trades across a boundary");
    expect(s.actions() == 3, "expected an exit and two entries");
    s.action(0, 2, ticks[1].timestamp, false, true, "guard", 48);
    s.action(1, 2, ticks[1].timestamp, true, true, "bid", 46);
    s.action(2, 3, ticks[2].timestamp, true, true, "add", 56);
    s.finish(true);
    expect(s.actions() == 3 && s.calls.size() == 4 && s.calls.back().position == 2,
           "extra fill or wrong final position");
}
} // namespace

int main() {
    int failures = 0;
    const auto run = [&](const char* name, void (*test)()) {
        try {
            test();
        } catch (const std::exception& e) {
            std::cerr << "FAIL " << name << ": " << e.what() << '\n';
            ++failures;
        }
    };
    run("close only", close_only);
    run("resting limit", resting_limit);
    run("limit after a calculation", limit_after_calculation);
    run("resting exit", resting_exit);
    run("next open", next_open);
    run("confirmed bar", confirmed_bar);
    run("quiet interval", quiet_interval);
    run("ordered actions", ordered_actions);
    return failures ? 1 : 0;
}

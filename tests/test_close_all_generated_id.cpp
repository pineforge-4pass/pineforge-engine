// A close of every lot shows "Close position order" in the trade list, whether the
// script writes strategy.close_all() or strategy.close(""). While it waits, each has
// the id of its own call: "Close position order" for the first, "Close entry(s) order
// strategy.close_<k>" for the second (docs/order-machine.md, "The Pine mapping").
#include <pineforge/source/pine_native_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(expr) do {                                                        \
    ++checks;                                                                   \
    if (!(expr)) {                                                              \
        ++failures;                                                             \
        std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #expr);              \
    }                                                                           \
} while (false)

bool near(double actual, double expected) {
    return std::isfinite(actual) && std::abs(actual - expected) <= 1e-9;
}

Bar bar(std::int64_t timestamp, double price) {
    return {price, price, price, price, 1.0, timestamp};
}

SymInfo symbol() {
    SymInfo out;
    out.mintick = 0.01;
    out.pointvalue = 1.0;
    out.qty_step = 1.0;
    out.timezone = "UTC";
    out.session = "24x7";
    return out;
}

enum class Close { Empty, Named, All, Placed, EmptyAtPlace };

struct Cancel {
    const char* id = nullptr;
    int delay = 0;
    bool any = false;
};

class CloseAllProbe final : public source::PineNativeHost {
public:
    CloseAllProbe(Close how, int lots, Cancel cancel = {})
        : how_(how), lots_(lots), cancel_(cancel) {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = lots;
        config.close_entries_rule_any = cancel.any;
        config.commission_value = 0.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index < lots_) {
            strategy_entry("L" + std::to_string(index + 1), true, kNaN, kNaN, 2.0);
        } else if (index == lots_ + 1) {
            CHECK(near(live_position_size(), 2.0 * lots_));
            if (how_ == Close::Empty) strategy_close("");
            if (how_ == Close::Named) strategy_close("L1");
            if (how_ == Close::All) strategy_close_all();
            if (how_ == Close::Placed) strategy_close("L1", {}, kNaN, kNaN, false, 3);
            if (how_ == Close::EmptyAtPlace) strategy_close("", {}, kNaN, kNaN, false, 1);
        }
        if (cancel_.id && index == lots_ + 1 + cancel_.delay)
            strategy_cancel(cancel_.id);
    }

private:
    Close how_;
    int lots_;
    Cancel cancel_;
};

void run(CloseAllProbe& host) {
    // Flat 50.00, then 50.25 from bar 3 on: every fill is at a known open.
    const std::vector<Bar> bars = {bar(60'000, 50.0), bar(120'000, 50.0), bar(180'000, 50.0),
                                   bar(240'000, 50.25), bar(300'000, 50.25), bar(360'000, 50.25)};
    InputsMap inputs;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", inputs, symbol());
    CHECK(host.last_error().empty());
}

// One long of 2, then a close with an empty id on bar 2: one trade at bar 3's
// open, shown with the name of a close of every lot, flat after.
void empty_close_shows_the_position_order() {
    std::printf("empty_close_shows_the_position_order\n");
    CloseAllProbe host(Close::Empty, 1);
    run(host);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        const Trade& t = host.get_trade(0);
        CHECK(t.entry_id == "L1");
        // strategy.close("") closed the lot.
        CHECK(t.exit_id == "Close position order");
        CHECK(near(t.qty, 2.0));
        CHECK(near(t.exit_price, 50.25));
    }
    CHECK(near(host.live_position_size(), 0.0));
}

// Two lots of 2 under pyramiding 2: the close with an empty id closes both, and
// both trades carry that name.
void empty_close_closes_every_lot() {
    std::printf("empty_close_closes_every_lot\n");
    CloseAllProbe host(Close::Empty, 2);
    run(host);
    CHECK(host.trade_count() == 2);
    for (int index = 0; index < host.trade_count(); ++index) {
        // strategy.close("") closed both lots.
        CHECK(host.get_trade(index).exit_id == "Close position order");
    }
    CHECK(near(host.live_position_size(), 0.0));
}

// Control: a close of a named id keeps its own name.
void named_close_keeps_its_id() {
    std::printf("named_close_keeps_its_id\n");
    CloseAllProbe host(Close::Named, 1);
    run(host);
    CHECK(host.trade_count() == 1);
    // strategy.close("L1") closed the named lot.
    if (host.trade_count() == 1) CHECK(host.get_trade(0).exit_id == "Close entry(s) order L1");
}

// Control: strategy_close_all() names the position close.
void close_all_shows_the_position_order() {
    std::printf("close_all_shows_the_position_order\n");
    CloseAllProbe host(Close::All, 1);
    run(host);
    CHECK(host.trade_count() == 1);
    // strategy.close_all closed the lot.
    if (host.trade_count() == 1) CHECK(host.get_trade(0).exit_id == "Close position order");
}

// Rules 5 and 8: cancel finds the working order by its id until it fills.
void cancel_close_by_id() {
    constexpr auto position = "Close position order";
    constexpr auto first = "Close entry(s) order strategy.close_0";
    constexpr auto placed = "Close entry(s) order strategy.close_2";
    const auto check = [](Close how, Cancel cancel, const char* exit_id) {
        CloseAllProbe host(how, 1, cancel);
        run(host);
        CHECK(host.trade_count() == (exit_id ? 1 : 0));
        CHECK(near(host.live_position_size(), exit_id ? 0.0 : 2.0));
        if (exit_id && host.trade_count() == 1) {
            CHECK(host.get_trade(0).exit_id == exit_id);
            CHECK(host.get_trade(0).exit_bar_index == 3);
        }
    };
    check(Close::All, {position}, nullptr);
    // expectation corrected: cancelled -> closes, because strategy.close("") waits as
    // strategy.close_0 (docs/order-machine.md, "The Pine mapping").
    check(Close::Empty, {position}, "Close position order"); // strategy.close("")
    check(Close::Empty, {first}, nullptr);
    check(Close::All, {position, 0, true}, nullptr);
    check(Close::All, {position, 1}, "Close position order"); // strategy.close_all
    check(Close::All, {"__pine_close_all"}, "Close position order"); // strategy.close_all
    check(Close::Empty, {"__pine_close_all"}, "Close position order"); // strategy.close("")
    check(Close::Placed, {position}, "Close entry(s) order L1"); // strategy.close("L1")
    check(Close::Placed, {placed}, nullptr);
    check(Close::EmptyAtPlace, {first}, nullptr);
}

}  // namespace

int main() {
    cancel_close_by_id();
    empty_close_shows_the_position_order();
    empty_close_closes_every_lot();
    named_close_keeps_its_id();
    close_all_shows_the_position_order();
    std::printf("ids of a close of every lot: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

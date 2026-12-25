// strategy.close_all() reaches the engine as a call of its own, strategy_close_all().
// docs/order-machine.md, "The Pine mapping": "A close for every lot, always named
// `Close position order`." A close with an empty entry name closes every lot too, and
// its order keeps the id of its place.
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

enum class Close { All, Named, Placed, Empty, EmptySized, EmptyAtPlace };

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
            if (how_ == Close::All) strategy_close_all();
            if (how_ == Close::Named) strategy_close("L1");
            if (how_ == Close::Placed) strategy_close("L1", {}, kNaN, kNaN, false, 3);
            if (how_ == Close::Empty) strategy_close("");
            if (how_ == Close::EmptySized) strategy_close("", {}, 1.0);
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

// One long of 2, then close_all on bar 2: one trade, exit id the close-all id, at
// bar 3's open, flat after.
void close_all_names_its_fill_the_close_all_id() {
    std::printf("close_all_names_its_fill_the_close_all_id\n");
    CloseAllProbe host(Close::All, 1);
    run(host);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        const Trade& t = host.get_trade(0);
        CHECK(t.entry_id == "L1");
        // strategy.close_all closed the lot.
        CHECK(t.exit_id == "Close position order");
        CHECK(near(t.qty, 2.0));
        CHECK(near(t.exit_price, 50.25));
    }
    CHECK(near(host.live_position_size(), 0.0));
}

// Two lots of 2 under pyramiding 2: close_all closes both, and both trades carry
// the close-all id.
void close_all_names_every_lot_it_closes() {
    std::printf("close_all_names_every_lot_it_closes\n");
    CloseAllProbe host(Close::All, 2);
    run(host);
    CHECK(host.trade_count() == 2);
    for (int index = 0; index < host.trade_count(); ++index) {
        // strategy.close_all closed both lots.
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

// Rules 5 and 8: cancel finds the working order by its id until it fills.
void cancel_close_by_id() {
    constexpr auto position = "Close position order";
    constexpr auto placed = "Close entry(s) order strategy.close_2";
    constexpr auto first = "Close entry(s) order strategy.close_0";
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
    check(Close::All, {position, 0, true}, nullptr);
    check(Close::All, {position, 1}, "Close position order"); // strategy.close_all
    check(Close::All, {"__pine_close_all"}, "Close position order"); // strategy.close_all
    check(Close::Placed, {position}, "Close entry(s) order L1"); // strategy.close("L1")
    check(Close::Placed, {placed}, nullptr);
    // expectation corrected: cancelled -> filled, because an empty name is no longer
    // taken for strategy.close_all. pine_strategy_host.hpp: "the short form selects
    // number zero even when the entry id changes."
    check(Close::Empty, {position}, "Close position order"); // strategy.close("")
    check(Close::Empty, {first}, nullptr);
    check(Close::EmptyAtPlace, {first}, nullptr);
}

// Recorded on TradingView, 16 December 2026: a script holds two units and has one
// strategy.close("", qty = 1), with strategy.cancel("Close position order") behind it
// on the same bar. One unit closes at the next open and one stays. So an empty name
// takes the size that it is given, and its order isn't the one of strategy.close_all.
void an_empty_name_closes_the_size_it_is_given() {
    std::printf("an_empty_name_closes_the_size_it_is_given\n");
    CloseAllProbe host(Close::EmptySized, 1, {"Close position order"});
    run(host);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        CHECK(near(host.get_trade(0).qty, 1.0));
        CHECK(host.get_trade(0).exit_bar_index == 3);
    }
    CHECK(near(host.live_position_size(), 1.0));
}

}  // namespace

int main() {
    cancel_close_by_id();
    close_all_names_its_fill_the_close_all_id();
    close_all_names_every_lot_it_closes();
    named_close_keeps_its_id();
    an_empty_name_closes_the_size_it_is_given();
    std::printf("close_all generated id: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

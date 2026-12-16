// strategy.close_all() reaches the engine the way the code generator writes it:
// strategy_close("") -- a close with an empty id (pineforge_codegen visit_call.py,
// the close_all branch). TradingView lists the fill of a close_all as
// "Close position order", the close-all id; the engine's id for that fill is
// "__pine_close_all" (what main books, and what the report turns into
// "Close position order"). A close of a named id keeps "__close__<id>", and the
// direct strategy_close_all() call keeps "__close__", as on main.
//
// Red on the order-machine head: the empty-id close is booked as a close of id
// "", so its fill is named "__close__" and reads "Close entry(s) order ".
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

enum class Close { Generated, Named, Direct, Placed, EmptyAtPlace };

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
            if (how_ == Close::Generated) strategy_close("");
            if (how_ == Close::Named) strategy_close("L1");
            if (how_ == Close::Direct) strategy_close_all();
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

// One long of 2, then close_all in the generator's form on bar 2: one trade,
// exit id the close-all id, at bar 3's open, flat after.
void generated_close_all_names_its_fill_the_close_all_id() {
    std::printf("generated_close_all_names_its_fill_the_close_all_id\n");
    CloseAllProbe host(Close::Generated, 1);
    run(host);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        const Trade& t = host.get_trade(0);
        CHECK(t.entry_id == "L1");
        CHECK(t.exit_id == "__pine_close_all");
        CHECK(near(t.qty, 2.0));
        CHECK(near(t.exit_price, 50.25));
    }
    CHECK(near(host.live_position_size(), 0.0));
}

// Two lots of 2 under pyramiding 2: the generated close_all closes both, and
// both trades carry the close-all id.
void generated_close_all_names_every_lot_it_closes() {
    std::printf("generated_close_all_names_every_lot_it_closes\n");
    CloseAllProbe host(Close::Generated, 2);
    run(host);
    CHECK(host.trade_count() == 2);
    for (int index = 0; index < host.trade_count(); ++index) {
        CHECK(host.get_trade(index).exit_id == "__pine_close_all");
    }
    CHECK(near(host.live_position_size(), 0.0));
}

// Control: a close of a named id keeps its own name.
void named_close_keeps_its_id() {
    std::printf("named_close_keeps_its_id\n");
    CloseAllProbe host(Close::Named, 1);
    run(host);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) CHECK(host.get_trade(0).exit_id == "__close__L1");
}

// Control: the direct strategy_close_all() call keeps main's "__close__".
void direct_close_all_keeps_its_id() {
    std::printf("direct_close_all_keeps_its_id\n");
    CloseAllProbe host(Close::Direct, 1);
    run(host);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) CHECK(host.get_trade(0).exit_id == "__close__");
}

// Rules 5 and 8: cancel finds the working order by its id until it fills.
void cancel_close_by_id() {
    constexpr auto position = "Close position order";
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
    check(Close::Direct, {position}, nullptr);
    check(Close::Generated, {position}, nullptr);
    check(Close::Direct, {position, 0, true}, nullptr);
    check(Close::Direct, {position, 1}, "__close__");
    check(Close::Direct, {"__pine_close_all"}, "__close__");
    check(Close::Generated, {"__pine_close_all"}, "__pine_close_all");
    check(Close::Placed, {position}, "__close__L1");
    check(Close::Placed, {placed}, nullptr);
    check(Close::EmptyAtPlace, {"Close entry(s) order strategy.close_0"}, nullptr);
}

}  // namespace

int main() {
    cancel_close_by_id();
    generated_close_all_names_its_fill_the_close_all_id();
    generated_close_all_names_every_lot_it_closes();
    named_close_keeps_its_id();
    direct_close_all_keeps_its_id();
    std::printf("close_all generated id: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

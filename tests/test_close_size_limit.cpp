// SPDX-License-Identifier: Apache-2.0
// A size above 1,000,000,000,000 units stops the script in the calls that end
// a position, as it does in an entry. Recorded on TradingView: a script that
// holds 1,600,000,000,000 units by plain orders stops at the call that closes
// them. The sentences quoted below are from docs/order-machine.md.
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double infinite = std::numeric_limits<double>::infinity();
constexpr double price = 100;
constexpr double bound = 1'000'000'000'000;
constexpr double lot = 800'000'000'000; // two of them hold 1,600,000,000,000
constexpr double small_lot = 500'000'000'000;
// On steps of 0.01 these units are 3384 steps more and 1616 steps less than 2^64: their shortest
// decimals are 184467440737095550 and 184467440737095500.
constexpr double over = 184'467'440'737'095'552;
constexpr double under = 184'467'440'737'095'488;
// What a script reads of a position on steps of 0.00001: the units that the money takes. "k
// whole steps are `N × 1e-8` units, N the whole number nearest to `(k × step) / 1e-8`", "each
// result on the way as a double", "From `2^51` on N is that quotient as it is".
// expectation corrected, the positions read: 500000000000 -> 500000000000.00012, 1000000000000
// -> 1000000000000.0002 and 1600000000000 -> 1600000000000.0002, because a script reads these
// units and no longer the count of steps in decimals.
constexpr double small_lot_reads = 500'000'000'000.00012;
constexpr double bound_reads = 1'000'000'000'000.0002;
constexpr double two_lots_read = 1'600'000'000'000.0002;
constexpr int bars = 5;

// The price stays flat, so it never reaches a distance from the opening.
void send_exit(Host& host, const char* id, double qty, double ticks) {
    host.strategy_exit(id, "a", omitted, omitted, omitted, omitted, omitted, omitted, "",
                       qty, "", ticks, ticks);
}

struct Row {
    const char* name;
    int lots; // plain orders of one id, each filled before the next is sent
    double units;
    void (*send)(Host&);
    const char* stops = nullptr; // the call that stops the script
    double closes = 0;           // the units that trade when it goes on
    bool any = false;            // close_entries_rule = "ANY"
    double step = 1;
    double reads = 0;            // the position at the call, where it isn't lots * units
};

const Row rows[] = {
    // Recorded on TradingView: 1,600,000,000,000 units stop at the call that closes them.
    {"close of all lots", 2, lot, [](Host& host) { host.strategy_close_all(); }, "strategy.close_all"},
    {"close without a size", 2, lot, [](Host& host) { host.strategy_close("a"); }, "strategy.close"},
    // Half of 1,600,000,000,000 units is 800,000,000,000.
    {"close of a half", 2, lot, [](Host& host) { host.strategy_close("a", "", omitted, 50); }, nullptr, lot},
    // "Above `1e12` units it stops with `RE10024`. Equality passes."
    {"close at the bound", 2, lot, [](Host& host) { host.strategy_close("a", "", bound); }, nullptr, bound},
    {"close of one unit more", 2, lot, [](Host& host) { host.strategy_close("a", "", bound + 1); },
     "strategy.close"},
    // "Hold against the bounds what the count of steps times the step gives in doubles."
    // 10^17 steps of 0.00001 give 1,000,000,000,000.0001.
    {"close at the bound on steps of 0.00001", 2, small_lot,
     [](Host& host) { host.strategy_close_all(); }, "strategy.close_all", 0, false, 0.00001, bound_reads},
    // "Under FIFO a large request can be cut to a smaller holding before the size check."
    {"close of more than is held", 1, small_lot, [](Host& host) { host.strategy_close("a", "", 2 * bound); },
     nullptr, small_lot},
    // "For an exit, including a close under ANY, an oversized quantity stops the
    // script when an order is made for a held lot."
    {"close for each lot", 2, lot, [](Host& host) { host.strategy_close("a", "", bound + 1); },
     "strategy.close", 0, true},
    {"exit", 2, lot, [](Host& host) { send_exit(host, "x", bound + 1, 1000); }, "strategy.exit"},
    // Recorded on TradingView: a size below 0 stops a close under ANY. Under FIFO it
    // loses its sign, and in an exit under either rule.
    {"close below 0 for each lot", 2, lot, [](Host& host) { host.strategy_close("a", "", -1); },
     "strategy.close", 0, true},
    {"close of five below 0 for a lot of two", 1, 2,
     [](Host& host) { host.strategy_close("a", "", -5); }, "strategy.close", 0, true},
    // Recorded on TradingView: ANY asks for the sign after the cut to whole steps. Then
    // nothing is left of -0.000001, and a size of nothing closes everything.
    {"close of less than a step below 0 for each lot", 2, lot,
     [](Host& host) { host.strategy_close("a", "", -0.000001); }, nullptr, 2 * lot, true},
    {"close below 0", 2, lot, [](Host& host) { host.strategy_close("a", "", -bound); }, nullptr, bound},
    {"exit below 0", 2, lot, [](Host& host) { send_exit(host, "x", -1, 1000); }},
    {"exit below 0 for each lot", 2, lot, [](Host& host) { send_exit(host, "x", -1, 1000); },
     nullptr, 0, true},
    // Recorded on TradingView: an infinite size counts as none given, so everything
    // closes. Each lot trades its own 800,000,000,000 units, 1,600,000,000,000 in all.
    {"close of an infinite size for each lot", 2, lot,
     [](Host& host) { host.strategy_close("a", "", infinite); }, nullptr, 2 * lot, true},
    {"close of a size of minus infinity for each lot", 2, lot,
     [](Host& host) { host.strategy_close("a", "", -infinite); }, nullptr, 2 * lot, true},
    // Recorded on TradingView: an exit's infinite size counts as none given, too. The
    // second exit finds both lots taken by the first.
    {"exit of an infinite size", 2, lot, [](Host& host) {
         send_exit(host, "first", infinite, 1000);
         send_exit(host, "x", bound + 1, 1000);
     }},
    // Derived: "Use the share if given, otherwise the whole lot."
    {"close of an infinite size and a half", 2, lot,
     [](Host& host) { host.strategy_close("a", "", infinite, 50); }, nullptr, lot},
    // "A count of 0 is a size of nothing, however large the size is as written. For a close or
    // an exit it is none given." That rule was recorded on TradingView. On steps of 0.00001 1e90
    // units count as 0. The second exit finds both lots taken by the first.
    {"close of a size of nothing", 1, small_lot,
     [](Host& host) { host.strategy_close("a", "", 1e90); }, nullptr, small_lot, false, 0.00001,
     small_lot_reads},
    {"close of a size of nothing for each lot", 2, lot,
     [](Host& host) { host.strategy_close("a", "", 1e90); }, nullptr, 2 * lot, true, 0.00001,
     two_lots_read},
    {"exit of a size of nothing", 2, lot, [](Host& host) {
         send_exit(host, "first", 1e90, 1000);
         send_exit(host, "x", bound + 1, 1000);
     }, nullptr, 0, false, 0.00001, two_lots_read},
    // "On steps of 1 a count that doesn't fit [...] stops the script: `2^64` units do, and
    // `1e100` too." Under FIFO the close is cut to what is held before the size check.
    {"close of 1e100 whole units", 1, small_lot,
     [](Host& host) { host.strategy_close("a", "", 1e100); }, nullptr, small_lot},
    {"close of 1e100 whole units for each lot", 1, small_lot,
     [](Host& host) { host.strategy_close("a", "", 1e100); }, "strategy.close", 0, true},
    {"exit of 1e100 whole units", 1, small_lot,
     [](Host& host) { send_exit(host, "x", 1e100, 1000); }, "strategy.exit"},
    // "The count of steps is a whole number of 64 bits with a sign and comes back at the
    // other end [...]. What comes back is the order."
    {"close of 3384 steps more than 2^64", 1, 100,
     [](Host& host) { host.strategy_close("a", "", over); }, nullptr, 33.84, false, 0.01},
    {"close of 3384 steps more than 2^64 for each lot", 1, 100,
     [](Host& host) { host.strategy_close("a", "", over); }, nullptr, 33.84, true, 0.01},
    // "A count that comes back below zero stops the script too."
    {"close of 1616 steps less than 2^64", 1, 50,
     [](Host& host) { host.strategy_close("a", "", under); }, "strategy.close", 0, false, 0.01},
    {"close of 1616 steps less than 2^64 for each lot", 1, 50,
     [](Host& host) { host.strategy_close("a", "", under); }, "strategy.close", 0, true, 0.01},
    {"exit of 1616 steps less than 2^64", 1, 50,
     [](Host& host) { send_exit(host, "x", under, 1000); }, "strategy.exit", 0, false, 0.01},
    // Neither of these exits makes an order. One has no price. The other finds
    // both lots taken by the exit before it.
    {"exit without a price", 2, lot, [](Host& host) { send_exit(host, "x", bound + 1, omitted); }},
    {"exit without units", 2, lot, [](Host& host) {
         send_exit(host, "first", omitted, 1000);
         send_exit(host, "x", bound + 1, 1000);
     }},
};

class Book final : public Host {
public:
    Book(const Row& row, bool is_long) : row_(row), is_long_(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.margin_long = config.margin_short = 0;
        config.close_entries_rule_any = row.any;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", row.step);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar < row_.lots) strategy_order("a", is_long_, row_.units);
        if (bar != row_.lots) return;
        held = live_position_size();
        row_.send(*this);
        returned = true;
    }

    double held = 0;
    bool returned = false;

private:
    const Row& row_;
    bool is_long_;
};

bool check(const Row& row, bool is_long) {
    const char* side = is_long ? "long" : "short";
    const double sign = is_long ? 1 : -1;
    const double units = row.lots * row.units;
    const double held = row.reads ? row.reads : units;
    std::vector<Bar> feed;
    for (int i = 1; i <= bars; ++i) feed.push_back({price, price, price, price, 1, 60'000LL * i});
    Book book(row, is_long);
    book.run(feed.data(), bars, "1", "1");
    if (book.held != sign * held) {
        std::printf("NOT COMPARED %s, %s: expected %.17g units held at the call, got %.17g, error '%s'\n",
                    row.name, side, sign * held, book.held, book.last_error().c_str());
        return false;
    }

    const std::string code = run_failure_code_of(book);
    const std::string args = run_failure_args_of(book);
    double closed = 0;
    for (int i = 0; i < book.trade_count(); ++i) closed += book.get_trade(i).qty;
    // The code and the text are those of an entry. The name is that of the call.
    const std::string expected = row.stops
        ? std::string(R"({"argument":"RE10024","function":")") + row.stops + R"(","rule":"must_be_positive"})"
        : std::string();
    const bool outcome = row.stops
        ? !book.returned && book.last_run_status() == 1 && code == "pine_invalid_argument"
            && book.last_error().find("RE10024: quantity must be between 0 and 1,000,000,000,000 units "
                                      "after the cut to whole steps.") != std::string::npos
        : book.returned && book.last_run_status() == 0 && code.empty() && book.last_error().empty()
            && book.script_bars_processed() == bars;
    const double left = sign * (row.closes ? units - row.closes : held);
    if (outcome && args == expected && closed == row.closes && book.live_position_size() == left) {
        std::printf("PASS %s, %s\n", row.name, side);
        return true;
    }
    std::printf("FAIL %s, %s: expected %s, %.17g units closed and %.17g left, got status %d, code '%s', "
                "args '%s', %.17g closed and %.17g left, error '%s'\n",
                row.name, side, row.stops ? expected.c_str() : "a complete run", row.closes, left,
                book.last_run_status(), code.c_str(), args.c_str(), closed, book.live_position_size(),
                book.last_error().c_str());
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows)
        for (const bool is_long : {true, false}) ok = check(row, is_long) && ok;
    return ok ? 0 : 1;
}

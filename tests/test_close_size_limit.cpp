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
        set_syminfo_metadata("qty_step", 1);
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
    const double held = row.lots * row.units;
    std::vector<Bar> feed;
    for (int i = 1; i <= bars; ++i) feed.push_back({price, price, price, price, 1, 60'000LL * i});
    Book book(row, is_long);
    book.run(feed.data(), bars, "1", "1");
    if (book.held != sign * held) {
        std::printf("NOT COMPARED %s, %s: expected %.0f units held at the call, got %.0f, error '%s'\n",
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
    const double left = sign * (held - row.closes);
    if (outcome && args == expected && closed == row.closes && book.live_position_size() == left) {
        std::printf("PASS %s, %s\n", row.name, side);
        return true;
    }
    std::printf("FAIL %s, %s: expected %s, %.0f units closed and %.0f left, got status %d, code '%s', "
                "args '%s', %.0f closed and %.0f left, error '%s'\n",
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

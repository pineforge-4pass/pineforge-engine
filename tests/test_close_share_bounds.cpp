// SPDX-License-Identifier: Apache-2.0
// The share of a lot that a close or an exit asks for. Recorded on TradingView:
// a `qty_percent` of 0 stops the script in both calls with RE10025, "Use a
// positive value less than or equal to 100 for this parameter."
// The other sentences quoted below are from docs/order-machine.md.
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
constexpr double price = 100;
constexpr double units = 4;
constexpr int bars = 4;

void send_close(Host& host, const char* entry, double share, double size = omitted) {
    host.strategy_close(entry, "", size, share);
}

// The limit is the flat price, so the units of this exit trade at the next open.
void send_exit(Host& host, double share, double size = omitted) {
    host.strategy_exit("x", "a", price, omitted, omitted, omitted, omitted, share, "", size);
}

struct Row {
    const char* name;
    void (*send)(Host&);
    const char* stops = nullptr; // the call that stops the script
    double closes = 0;           // the units that trade when it goes on
    const char* rule = "must_be_positive"; // what a stop says about the share
};

const Row rows[] = {
    // Recorded on TradingView: 0 percent stops the script in both calls.
    {"close of 0 percent", [](Host& host) { send_close(host, "a", 0); }, "strategy.close"},
    {"exit of 0 percent", [](Host& host) { send_exit(host, 0); }, "strategy.exit"},
    // The recorded text asks for a positive value. A negative one is none either.
    {"close of a negative share", [](Host& host) { send_close(host, "a", -5); }, "strategy.close"},
    {"exit of a negative share", [](Host& host) { send_exit(host, -5); }, "strategy.exit"},
    // "Below one step, use `qty_percent` if given, otherwise everything in scope."
    {"close without a share", [](Host& host) { send_close(host, "a", omitted); }, nullptr, units},
    // "Use the share if given, otherwise the whole lot."
    {"exit without a share", [](Host& host) { send_exit(host, omitted); }, nullptr, units},
    // expectation corrected: 4 units closed -> a stop, because a share above 100
    // percent is recorded on TradingView now: it stops both calls with RE10025.
    // expectation corrected: must_be_positive -> must_not_exceed_100, because 150 is
    // positive and breaks the other half of the recorded text, "less than or equal to 100".
    {"close of 150 percent", [](Host& host) { send_close(host, "a", 150); }, "strategy.close", 0,
     "must_not_exceed_100"},
    {"exit of 150 percent", [](Host& host) { send_exit(host, 150); }, "strategy.exit", 0,
     "must_not_exceed_100"},
    {"close of 100 percent", [](Host& host) { send_close(host, "a", 100); }, nullptr, units},
    {"exit of 100 percent", [](Host& host) { send_exit(host, 100); }, nullptr, units},
    // Recorded on TradingView under FIFO, derived for ANY: beside a size the share isn't
    // looked at. Each of these six calls closes its one unit, and the script goes on.
    {"close of 1 unit and 0 percent", [](Host& host) { send_close(host, "a", 0, 1); }, nullptr, 1},
    {"close of 1 unit and -5 percent", [](Host& host) { send_close(host, "a", -5, 1); }, nullptr, 1},
    {"close of 1 unit and 150 percent", [](Host& host) { send_close(host, "a", 150, 1); }, nullptr, 1},
    {"exit of 1 unit and 0 percent", [](Host& host) { send_exit(host, 0, 1); }, nullptr, 1},
    {"exit of 1 unit and -5 percent", [](Host& host) { send_exit(host, -5, 1); }, nullptr, 1},
    {"exit of 1 unit and 150 percent", [](Host& host) { send_exit(host, 150, 1); }, nullptr, 1},
    // Recorded on TradingView for a close, derived for an exit: beside a size of `na`, of 0 or
    // below one step the share is asked. `na` is how the calls above name no size.
    {"close of 0 units and 0 percent", [](Host& host) { send_close(host, "a", 0, 0); }, "strategy.close"},
    {"close of a tenth of a step and 150 percent", [](Host& host) { send_close(host, "a", 150, 0.1); },
     "strategy.close", 0, "must_not_exceed_100"},
    {"exit of half a unit and 0 percent", [](Host& host) { send_exit(host, 0, 0.5); }, "strategy.exit"},
    // Derived: an exit left without a price asks the same. It never trades.
    {"exit without a price, 1 unit and 0 percent",
     [](Host& host) { host.strategy_exit_cancel_bracket("x", "a", "", 0, 1); }},
    {"exit without a price, 0 percent",
     [](Host& host) { host.strategy_exit_cancel_bracket("x", "a", "", 0); }, "strategy.exit"},
    // A close that names no open lot does nothing. No recording shows it with 0
    // percent, so the script goes on as before.
    {"close of 0 percent without a lot", [](Host& host) { send_close(host, "b", 0); }},
};

class Book final : public Host {
public:
    Book(const Row& row, bool is_long, bool any) : row_(row), is_long_(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.close_entries_rule_any = any;
        config.initial_capital = 1e6;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_order("a", is_long_, units);
        if (bar != 1) return;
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

bool check(const Row& row, bool is_long, bool any) {
    const char* side = is_long ? any ? "long, ANY" : "long" : any ? "short, ANY" : "short";
    const double sign = is_long ? 1 : -1;
    std::vector<Bar> feed;
    for (int i = 1; i <= bars; ++i) feed.push_back({price, price, price, price, 1, 60'000LL * i});
    Book book(row, is_long, any);
    book.run(feed.data(), bars, "1", "1");
    if (book.held != sign * units) {
        std::printf("NOT COMPARED %s, %s: expected %.0f units held at the call, got %.0f, error '%s'\n",
                    row.name, side, sign * units, book.held, book.last_error().c_str());
        return false;
    }

    const std::string code = run_failure_code_of(book);
    const std::string args = run_failure_args_of(book);
    double closed = 0;
    for (int i = 0; i < book.trade_count(); ++i) closed += book.get_trade(i).qty;
    const std::string expected = row.stops
        ? std::string(R"({"argument":"RE10025","function":")") + row.stops + R"(","rule":")" + row.rule + R"("})"
        : std::string();
    const bool outcome = row.stops
        ? !book.returned && book.last_run_status() == 1 && code == "pine_invalid_argument"
            && book.last_error().find(std::string("'qty_percent' argument in '") + row.stops + "'")
                != std::string::npos
        : book.returned && book.last_run_status() == 0 && code.empty() && book.last_error().empty()
            && book.script_bars_processed() == bars;
    const double left = sign * (units - row.closes);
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
        for (const bool is_long : {true, false})
            for (const bool any : {false, true}) ok = check(row, is_long, any) && ok; // one question for both rules
    return ok ? 0 : 1;
}

// SPDX-License-Identifier: Apache-2.0
// Calls made while the equity is no finite number. Recorded on TradingView with an
// equity far below a double's range: an entry whose default size is a share of
// equity has no size and stops the script with RE10024, "Invalid `qty` value (NaN)
// in the `strategy.entry()` call." A size that is no finite number counts as not
// given, so the default size is placed. The other calls trade as at any equity.
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double infinite = std::numeric_limits<double>::infinity();
constexpr double held = 2;
constexpr double prices[] = {1, 1, 3, 3, 3};
constexpr int bars = 5;
constexpr int call_bar = 2;

// The largest double is just below 2^1024, about 1.8e308. Two units cost 2 * 1e308
// to open, which is more. From 1 to 3 they gain (3 - 1) * 2 * 2^1022 = 2^1024.
constexpr double huge_fee = 1e308;
constexpr double huge_point = 0x1p1022;

void enter(Host& host, double qty) {
    host.strategy_entry("in", true, omitted, omitted, qty);
}

struct Row {
    const char* name;
    double equity; // at the call
    QtyType kind;  // the declared default size
    double size;
    void (*send)(Host&, double equity);
    const char* stops = nullptr; // the call that stops the script
    double position = 0;         // held at the end when it goes on
    double closed = 0;           // the units that traded by then
};

const Row rows[] = {
    // 10 percent of an equity that is no number is no size.
    {"entry without a size", -infinite, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { enter(host, omitted); }, "strategy.entry"},
    // Not recorded for these two. The same share is no number here either.
    {"entry without a size, equity above the range", infinite, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { enter(host, omitted); }, "strategy.entry"},
    {"entry without a size, equity not a number", omitted, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { enter(host, omitted); }, "strategy.entry"},
    // Derived: a plain order takes its default size by the same rule.
    {"plain order without a size", -infinite, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { host.strategy_order("in", true, omitted); }, "strategy.order"},
    // 6 in cash buys 6 / 3 = 2 units beside the 2 held.
    {"cash as the default size", -infinite, QtyType::CASH, 6,
     [](Host& host, double) { enter(host, omitted); }, nullptr, held + 2},
    // A tenth of minus infinity counts as not given. The default is 3 units.
    {"size worked out from the equity", -infinite, QtyType::FIXED, 3,
     [](Host& host, double equity) { enter(host, equity / 10 / prices[call_bar]); }, nullptr, held + 3},
    {"size of 1", -infinite, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { enter(host, 1); }, nullptr, held + 1},
    {"close", -infinite, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { host.strategy_close("a"); }, nullptr, 0, held},
    // The limit is the price of the next open.
    {"exit", -infinite, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { host.strategy_exit("x", "a", prices[call_bar + 1], omitted); }, nullptr, 0, held},
    {"close of all lots", -infinite, QtyType::PERCENT_OF_EQUITY, 10,
     [](Host& host, double) { host.strategy_close_all(); }, nullptr, 0, held},
};

bool same(double a, double b) {
    return a == b || (std::isnan(a) && std::isnan(b));
}

class Book final : public Host {
public:
    explicit Book(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.default_qty_type = static_cast<int>(row.kind);
        config.default_qty_value = row.size;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        // Only the fee takes the equity below the range, only the gain above it.
        // Both at once leave infinity less infinity.
        config.commission_value = row.equity == infinite ? 0 : huge_fee;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(row.equity == -infinite ? 1 : huge_point);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("a", true, omitted, omitted, held);
        if (index != call_bar) return;
        position = live_position_size();
        equity = current_equity() + open_profit(bar.close);
        row_.send(*this, equity);
        returned = true;
    }

    double position = 0;
    double equity = 0;
    bool returned = false;

private:
    const Row& row_;
};

bool check(const Row& row) {
    std::vector<Bar> feed;
    for (int i = 0; i < bars; ++i)
        feed.push_back({prices[i], prices[i], prices[i], prices[i], 1, 60'000LL * (i + 1)});
    Book book(row);
    book.run(feed.data(), bars, "1", "1");
    if (book.position != held || !same(book.equity, row.equity)) {
        std::printf("NOT COMPARED %s: expected %g units and an equity of %g at the call, got %g and %g, "
                    "error '%s'\n", row.name, held, row.equity, book.position, book.equity,
                    book.last_error().c_str());
        return false;
    }

    const std::string code = run_failure_code_of(book);
    const std::string args = run_failure_args_of(book);
    double closed = 0;
    for (int i = 0; i < book.trade_count(); ++i) closed += book.get_trade(i).qty;
    const std::string expected = row.stops
        ? std::string(R"({"argument":"RE10024","function":")") + row.stops + R"(","rule":"must_be_positive"})"
        : std::string();
    // After a stop nothing has traded since the call.
    const double position = row.stops ? held : row.position;
    const bool outcome = row.stops
        ? !book.returned && book.last_run_status() == 1 && code == "pine_invalid_argument"
            && book.last_error().find("RE10024: quantity must be between 0 and 1,000,000,000,000 units "
                                      "after the cut to whole steps.") != std::string::npos
        : book.returned && book.last_run_status() == 0 && code.empty() && book.last_error().empty()
            && book.script_bars_processed() == bars;
    if (outcome && args == expected && closed == row.closed && book.live_position_size() == position) {
        std::printf("PASS %s\n", row.name);
        return true;
    }
    std::printf("FAIL %s: expected %s, %g units closed and %g held, got status %d, code '%s', args '%s', "
                "%g closed and %g held, error '%s'\n",
                row.name, row.stops ? expected.c_str() : "a complete run", row.closed, position,
                book.last_run_status(), code.c_str(), args.c_str(), closed, book.live_position_size(),
                book.last_error().c_str());
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows) ok = check(row) && ok;
    return ok ? 0 : 1;
}

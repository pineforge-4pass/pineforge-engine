#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1'704'067'200'000LL;
constexpr std::int64_t step = 15 * 60 * 1000;

class Book : public source::PineStrategyHost {
public:
    Book(const source::PineStrategyConfig& config, double lot) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", lot);
    }

    template<int N>
    bool completed(const char* row, const Bar (&bars)[N]) {
        run(bars, N, "15", "15", false);
        if (last_run_status() == 0 && last_error().empty() && script_bars_processed() == N)
            return true;
        std::fprintf(stderr, "FAIL %s: status %d/0, error '%s'/'', bars %lld/%d; "
                     "fills NOT COMPARED\n", row, last_run_status(), last_error().c_str(),
                     static_cast<long long>(script_bars_processed()), N);
        return false;
    }
};

class ClosingStop final : public Book {
public:
    explicit ClosingStop(const source::PineStrategyConfig& config) : Book(config, 1) {}

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) {
            strategy_cancel("sell");
            strategy_entry("buy", true, missing, bar.high);
            strategy_exit("bracket", "buy", 136, 120);
        } else if (pine_bar_index() == 1 && live_position_size() == 0) {
            strategy_cancel("buy");
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "buy") return;
        ++buys;
        index = fill.interval_index();
        price = fill.resolved_price;
        units = fill.opened_units;
    }

    int buys = 0, index = -1;
    double price = missing, units = missing;
};

bool closing_stop(const char* row, QtyType size, double value, double expected) {
    source::PineStrategyConfig config;
    config.initial_capital = 8192;
    config.default_qty_type = static_cast<int>(size);
    config.default_qty_value = value;
    config.pyramiding = 0;
    config.process_orders_on_close = true;
    ClosingStop book(config);
    const Bar bars[] = {
        {125, 128, 124, 128, 10, start},
        {126, 137, 125, 134, 10, start + step},
        {134, 134, 134, 134, 10, start + 2 * step},
    };
    if (!book.completed(row, bars)) return false;
    if (book.buys != 1) {
        std::fprintf(stderr, "FAIL %s: buys %d/1; fill NOT COMPARED\n", row, book.buys);
        return false;
    }
    const bool ok = book.index == 0 && book.price == 128 && book.units == expected;
    std::printf("%s %s: buy bar %d/0, price %g/128, units %g/%g\n",
                ok ? "PASS" : "FAIL", row, book.index, book.price, book.units, expected);
    return ok;
}
} // namespace

int main() {
    // Both stops are reached at submission. The next bar touches the same
    // level, so a check of price and size alone would miss a late fill.
    bool ok = closing_stop("B1 equity", QtyType::PERCENT_OF_EQUITY, 12.5, 8);
    ok &= closing_stop("B2 fixed", QtyType::FIXED, 1, 1);
    return ok ? 0 : 1;
}

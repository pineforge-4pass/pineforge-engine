// #1631: a high-water mark belongs to the filled book, even when the next
// calculation sees only the remainder. All quantities and prices are exact.
#include "native_current_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
using namespace r4_test;

constexpr double unset = std::numeric_limits<double>::quiet_NaN();
const Bar bars[] = {
    {100, 100, 100, 100, 1, T},
    {100, 106,  93, 101, 1, T + 60000},
    {100, 106,  93, 101, 1, T + 120000},
};

struct Pine final : source::PineStrategyHost {
    using Orders = void (*)(Pine&, int);
    explicit Pine(Orders orders) : orders_(orders) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override { orders_(*this, pine_bar_index()); }
    Orders orders_;
};

void book(const BacktestEngine& h, double position, int trades) {
    const bool ready = h.last_error().empty() && h.live_position_size() == position
                       && h.trade_count() == trades;
    if (!ready) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s', position=%g trades=%d, want %g and %d\n",
                     scenario, h.last_error().c_str(), h.live_position_size(), h.trade_count(),
                     position, trades);
    }
    REQUIRE(ready);
}

void trade(const Trade& t, double units, int entry, int exit, double price) {
    const double actual = t.is_long ? t.qty : -t.qty;
    const bool filled = actual == units && t.entry_bar_index == entry && t.exit_bar_index == exit
                        && t.entry_price == 100 && t.exit_price == price;
    if (!filled) {
        std::fprintf(stderr, "NOT COMPARED %s: %g units %g@%d -> %g@%d, want %g units 100@%d -> %g@%d\n",
                     scenario, actual, t.entry_price, t.entry_bar_index, t.exit_price, t.exit_bar_index,
                     units, entry, price, exit);
    }
    REQUIRE(filled);
}

bool peaks(const BacktestEngine& h, double all, double longs, double shorts) {
    if (h.max_contracts_held_all() == all && h.max_contracts_held_long() == longs
        && h.max_contracts_held_short() == shorts) return true;
    std::fprintf(stderr, "%s: all/long/short=%g/%g/%g, want %g/%g/%g\n", scenario,
                 h.max_contracts_held_all(), h.max_contracts_held_long(),
                 h.max_contracts_held_short(), all, longs, shorts);
    return false;
}

void partial(const BacktestEngine& h, bool buy) {
    book(h, buy ? 1 : -1, 1);
    trade(h.get_trade(0), buy ? 1 : -1, 1, 1, buy ? 95 : 105);
}

// The host marks its report itself. It holds one unit; within the third bar it
// buys three more and sells two, so four are held between two calculations.
// `told` is the largest position as each calculation reads it, behind its mark.
void marked(bool (*marks)(int calculation), bool in_notices,
            const std::vector<double>& told, double largest, bool every_look = false) {
    std::vector<Bar> path;
    for (int i = 0; i < 5; ++i) path.push_back({100, 100, 100, 100, 1, T + i * 60000});
    path[2].high = 103;
    path[2].low = 97;
    Host h;
    auto settings = spec("position-peaks-at-marks");
    settings.close_execution = NativeCloseExecution::NextEligiblePoint;
    settings.path_order = NativePathOrder::LowFirst;
    settings.report_policy = NativeReportPolicy::KernelRecordedAtHostMarks;
    settings.report_every_look = every_look;
    REQUIRE(h.configure_native(settings).status == NativeSetupStatus::Applied);
    const auto mark = [](Host& host) {
        CHECK(host.mark_native_report_point(T + host.calculations * 60000));
    };
    std::vector<double> seen;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(1, "first"));
        if (host.calculations == 2) {
            auto buy = tx(3, "buy");
            buy.trigger = no::Limit{98};
            put(host, buy);
            auto sell = tx(-2, "sell");
            sell.trigger = no::Limit{102};
            put(host, sell);
        }
        if (marks(host.calculations)) mark(host);
        seen.push_back(host.max_contracts_held_all());
    };
    if (in_notices) h.notification = [&](Host& host, const no::ExecutionAppliedEvent&) { mark(host); };
    h.run(path.data(), int(path.size()));
    REQUIRE(h.last_error().empty() && h.notified.size() == 3 && h.live_position_size() == 2);
    if (seen != told) {
        std::fprintf(stderr, "%s: the calculations read", scenario);
        for (const double value : seen) std::fprintf(stderr, " %g", value);
        std::fprintf(stderr, "\n");
    }
    CHECK(seen == told);
    CHECK(peaks(h, largest, largest, 0));
}
} // namespace

int main() {
    using namespace r4_test;
    test("a: long", [] {
        Pine h([](Pine& p, int i) {
            if (i != 0) return;
            p.strategy_order("buy", true, 2);
            p.strategy_order("stop", false, 1, unset, 95);
        });
        h.run(bars, 2, "1", "1", false);
        partial(h, true);
        CHECK(peaks(h, 2, 2, 0));
    });
    test("b: short", [] {
        Pine h([](Pine& p, int i) {
            if (i != 0) return;
            p.strategy_order("sell", false, 2);
            p.strategy_order("stop", true, 1, unset, 105);
        });
        h.run(bars, 2, "1", "1", false);
        partial(h, false);
        CHECK(peaks(h, 2, 0, 2));
    });
    test("c: reversal", [] {
        Pine h([](Pine& p, int i) {
            if (i == 0) p.strategy_order("buy", true, 2);
            if (i == 1) {
                p.strategy_order("turn", false, 5); // +2 -> -3, never five held
                p.strategy_order("stop", true, 3, unset, 105);
            }
        });
        h.run(bars, 3, "1", "1", false);
        book(h, 0, 2);
        trade(h.get_trade(0), 2, 1, 2, 100);
        trade(h.get_trade(1), -3, 2, 2, 105);
        CHECK(peaks(h, 3, 2, 3));
    });
    test("d: two lots at the open, flat at the close", [] {
        Pine h([](Pine& p, int i) {
            if (i == 0) {
                p.strategy_order("one", true, 1);
                p.strategy_order("two", true, 2);
            }
            if (i == 1) p.strategy_close_all("", true);
        });
        h.run(bars, 2, "1", "1", false);
        book(h, 0, 2);
        trade(h.get_trade(0), 1, 1, 1, 101);
        trade(h.get_trade(1), 2, 1, 1, 101);
        CHECK(peaks(h, 3, 3, 0));
    });
    test("e: native long", [] {
        Host h;
        auto settings = spec("position-peaks");
        settings.close_execution = NativeCloseExecution::NextEligiblePoint;
        REQUIRE(h.configure_native(settings).status == NativeSetupStatus::Applied);
        h.calculation = [](Host& host) {
            if (host.calculations != 1) return;
            put(host, tx(2, "buy"));
            auto stop = tx(-1, "stop");
            stop.trigger = no::Stop{95};
            put(host, stop);
        };
        h.run(bars, 2);
        partial(h, true);
        CHECK(peaks(h, 2, 2, 0));
    });
    // The values of the next three are those of 1.16.0.
    test("f: native, a mark in every calculation", [] {
        marked([](int) { return true; }, false, {0, 1, 2, 2, 2}, 2);
    });
    test("g: native, one mark at the end", [] {
        marked([](int calculation) { return calculation == 5; }, false, {0, 0, 0, 0, 2}, 2);
    });
    test("h: native, a mark in every notice of a fill", [] {
        marked([](int) { return false; }, true, {0, 1, 4, 4, 4}, 4);
    });
    // With report_every_look each fill counts, wherever the host marks.
    test("i: native, every look, a mark in every calculation", [] {
        marked([](int) { return true; }, false, {0, 1, 4, 4, 4}, 4, true);
    });
    return failures ? 1 : 0;
}

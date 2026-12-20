// A29 native-route twin: a public reversal settles close/open rows atomically.
#include "l8d_twin_support.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <utility>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #condition); } } while (0)
void expect_throw(const std::function<void()>& action) {
    try { action(); CHECK(false); }
    catch (const std::runtime_error&) {}
}

class Probe final : public source::L4dPineHost {
public:
    using BacktestEngine::open_trade_entry_id;
    Probe() { configure_pine_strategy(fixed_config()); }
    std::size_t open_lot_count() const { return physical_position().lot_count; }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_order("seed", true, 4.0);
        if (pine_bar_index() == 2) strategy_order("reverse", false, 6.0);
    }
};

// The commands of the legacy Book (tests/test_pine_transaction_settlement.cpp:19),
// placed from on_source_bar: legacy settle() number n is bar n of the run, and
// a command placed on bar n fills at the open of bar n + 1.
class SettleBook final : public source::L4dPineHost {
public:
    using Script = std::function<void(SettleBook&, int)>;
    struct Snapshot {
        double exposure = 0.0;
        int trades = 0;
        std::uint64_t fills = 0;
    };
    explicit SettleBook(Script script) : script_(std::move(script)) {
        auto config = fixed_config(1'000'000.0, 1.0, 1);
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    void entry(const std::string& id, bool buy, double amount) {
        strategy_entry(id, buy, missing, missing, amount);
    }
    void close_seed() { strategy_close("seed"); }
    Snapshot snapshot() const {
        return {physical_position().signed_units, trade_count(), broker_fill_event_seq_};
    }
    double lot_total() const {
        double total = 0.0;
        for (const auto& lot : native_open_lots(100.0)) total += std::abs(lot.signed_units);
        return total;
    }
    bool lot_labelled(const std::string& label) const {
        for (const auto& lot : native_open_lots(100.0))
            if (lot.entry_label == label) return true;
        return false;
    }
    void on_source_bar(const Bar&) override { script_(*this, pine_bar_index()); }

private:
    Script script_;
};

// Ported from tests/test_pine_transaction_settlement.cpp:62 (the row check of :81 and :126).
void check_rows(const SettleBook& book, const std::vector<std::string>& ids,
                const std::vector<double>& amounts, bool seed_buy) {
    const std::size_t count = static_cast<std::size_t>(book.trade_count());
    CHECK(count == ids.size());
    if (count != ids.size()) return;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const Trade row = book.get_trade(static_cast<int>(i));
        CHECK(row.entry_id == ids[i]);
        CHECK(row.qty == amounts[i]);
        CHECK(row.is_long == (i == 0 ? seed_buy : true));
        CHECK(row.entry_price == 100 && row.exit_price == 100);
        CHECK(row.pnl == 0 && row.commission == 0);
        CHECK(row.exit_bar_index == 2);
        CHECK(row.entry_bar_index == (i == 0 ? 1 : 2));
        CHECK(row.entry_incarnation != 0);
        if (i > 0) CHECK(row.entry_incarnation != book.get_trade(0).entry_incarnation);
        if (i > 1) CHECK((row.entry_incarnation == book.get_trade(1).entry_incarnation) == seed_buy);
    }
}

// Ported from tests/test_pine_transaction_settlement.cpp:81.
// The legacy sixth argument alter_reservation (its :148 call) is not ported:
// it rewrote the pending close order's reservation in the retired owner.
void settle_batch(bool seed_buy, double seed, double opposite, double same, bool close) {
    SettleBook::Snapshot after_seed, after_batch, after_repeat;
    SettleBook book([&](SettleBook& host, int bar) {
        if (bar == 0) host.entry("seed", seed_buy, seed);
        if (bar == 1) {
            after_seed = host.snapshot();
            host.entry("opposite", !seed_buy, opposite);
            host.entry("seed", seed_buy, same);
            if (close) host.close_seed();
        }
        if (bar == 2) after_batch = host.snapshot();
        if (bar == 3) after_repeat = host.snapshot();
    });
    const Bar bars[] = {point(100, 0), point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    book.run(bars, 4, "1", "1");
    CHECK(book.last_error().empty());
    CHECK(after_seed.exposure == (seed_buy ? seed : -seed));
    CHECK(after_seed.trades == 0 && after_seed.fills == 1);

    // Buy-before-sell, frozen signed transaction quantities, and FIFO give
    // these independent integer conservation results at the same price.
    // The two turns project "same" units on the seed side. FIFO sizes
    // the close against that book and the still-open seed (rules :84, :94, :97).
    // expectation corrected: -2 -> -1 for the 3/2/4 short, because the
    // close buys three, not the two opened by the first turn.
    const double closing = close ? std::min(seed, same) : 0.0;
    const double expected = (seed_buy ? 1.0 : -1.0) * (same - closing);
    CHECK(after_batch.exposure == expected);
    CHECK(after_batch.fills == (close ? 4u : 3u));
    if (seed_buy) {
        if (close) check_rows(book, {"seed", "seed", "seed"},
                             {seed, opposite, closing}, true);
        else check_rows(book, {"seed", "seed"}, {seed, opposite}, true);
    } else {
        // Both buys precede the sell. The close opens its own lot, which
        // the sell then closes under the target's trade-list name (rules :109, :150, :196).
        // expectation corrected: 2 -> 3 units on that row for the 3/2/4 short.
        if (close) check_rows(book, {"seed", "opposite", "Close entry(s) order seed"},
                             {seed, opposite, closing}, false);
        else check_rows(book, {"seed", "opposite"}, {seed, opposite}, false);
    }
    CHECK(book.lot_total() == std::abs(expected));
    CHECK(after_repeat.exposure == expected);
    CHECK(after_repeat.trades == after_batch.trades && after_repeat.fills == after_batch.fills);
}

// Ported from tests/test_pine_transaction_settlement.cpp:126.
void collected_close_keeps_its_units_with_a_different_reentry_id() {
    SettleBook::Snapshot after_batch;
    SettleBook book([&](SettleBook& host, int bar) {
        if (bar == 0) host.entry("seed", false, 3);
        if (bar == 1) {
            host.entry("opposite", true, 2);
            host.entry("different", false, 4);
            host.close_seed();
        }
        if (bar == 2) after_batch = host.snapshot();
    });
    const Bar bars[] = {point(100, 0), point(100, 60'000), point(100, 120'000)};
    book.run(bars, 3, "1", "1");
    CHECK(book.last_error().empty());
    // expectation corrected: -4 -> -1, 3 -> 4 fills and 2 -> 3 rows,
    // because losing the target after collection does not cancel the buy
    // (rules :97, :150, :152, :191, :196). -3 + 5 + 3 - 6 = -1.
    CHECK(after_batch.exposure == -1);
    CHECK(after_batch.fills == 4);
    check_rows(book, {"seed", "opposite", "Close entry(s) order seed"}, {3, 2, 3}, false);
    CHECK(book.lot_labelled("different"));
    CHECK(!book.lot_labelled("Close entry(s) order strategy.close_0"));
    CHECK(!book.lot_labelled("Close entry(s) order seed"));
}
} // namespace

int main() {
    expect_throw([] { throw std::runtime_error("transaction validation"); });
    const Bar bars[] = {point(100, 0), point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    Probe probe; probe.run(bars, 4, "1", "1");
    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 1);
    CHECK(probe.get_trade(0).entry_id == "seed");
    CHECK(probe.get_trade(0).qty == 4.0);
    CHECK(probe.live_position_size() == -2.0);
    CHECK(probe.open_lot_count() == 1);
    CHECK(probe.open_trade_entry_id(0) == "reverse");
    for (bool buy : {false, true}) {
        settle_batch(buy, 1, 1, 1, false);
        settle_batch(buy, 1, 1, 1, true);
        settle_batch(buy, 3, 2, 4, false);
        settle_batch(buy, 3, 2, 4, true);
    }
    collected_close_keeps_its_units_with_a_different_reentry_id();
    return failures == 0 ? 0 : 1;
}

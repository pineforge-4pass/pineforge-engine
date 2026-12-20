#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
using source::PineStrategyConfig;
using source::PineStrategyHost;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1736121600000LL;

int failures = 0;
#define CHECK(condition) do {                                                   \
    if (!(condition)) {                                                         \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);  \
        ++failures;                                                             \
    }                                                                           \
} while (false)

bool have_count(const char* what, int actual, int expected) {
    if (actual == expected) return true;
    std::fprintf(stderr, "FAIL NOT COMPARED: %s: got %d, expected %d\n", what, actual, expected);
    ++failures;
    return false;
}

void configure(PineStrategyHost& host, const PineStrategyConfig& config, double tick = 0.25) {
    host.configure_pine_strategy(config);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_mintick(tick);
}

Bar minute(int index, double price = 100.0) {
    return {price, price + 1.0, price - 1.0, price, 1.0, start + index * 60000LL};
}

enum class Bracket { Paired, LateCancel, ReissuedStop };

class PartialExit final : public PineStrategyHost {
public:
    explicit PartialExit(Bracket kind) : kind_(kind) {
        PineStrategyConfig config;
        config.default_qty_value = 8;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 0;
        configure(*this, config);
        fixture_retain_all_events();
    }

    bool cancelled = false;

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("E", true, missing, missing, 8);
        if (bar == 1) {
            const double stop = kind_ == Bracket::Paired ? 50 : missing;
            strategy_exit("X", "E", 100.5, stop, missing, missing, missing, 50);
        }
        if (bar != (kind_ == Bracket::LateCancel ? 6 : 2)) return;
        if (kind_ == Bracket::ReissuedStop) {
            strategy_exit("X", "E", missing, 50);
            // Rules 9 and 10 (docs/order-machine.md:367–368,392,400): the spent id gets no stop.
            CHECK(pending_order_count() == 0);
        }

        // Rules 10 and 11: the limit takes half of the one opening.
        CHECK(live_position_size() == 4);
        if (have_count("trades before bracket cancellation", trade_count(), 1)) {
            const auto trade = get_trade(0);
            CHECK(trade.entry_id == "E" && trade.exit_id == "X");
            CHECK(trade.entry_bar_index == 1 && trade.exit_bar_index == 2);
            CHECK(trade.qty == 4);
        }
        strategy_exit_cancel_bracket("X", "E");
        if (kind_ == Bracket::ReissuedStop) {
            CHECK(pending_order_count() == 0);
            CHECK(trade_count() == 1);
            CHECK(live_position_size() == 4);
        }
        cancelled = true;
    }

private:
    Bracket kind_;
};

void cancelling_after_a_partial_limit() {
    std::vector<Bar> bars;
    for (int i = 0; i < 9; ++i)
        bars.push_back({100, i == 2 ? 101.0 : 100.25, 99.75, 100, 1, start + i * 60000LL});
    for (const auto kind : {Bracket::Paired, Bracket::LateCancel, Bracket::ReissuedStop}) {
        PartialExit host(kind);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        CHECK(host.last_error().empty());
        CHECK(host.cancelled);
        int fills = 0;
        for (const auto& row : host.native_events(0)) {
            if (!row.command) continue;
            const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*row.command);
            if (!fill || fill->interval_index() != 2) continue;
            ++fills;
            CHECK(fill->terminal && fill->resolved_price == 100.5);
            CHECK(fill->closed_units == 4 && fill->closed_trade_count == 1);
        }
        CHECK(fills == 1);
    }
}

std::vector<pf_pending_order_v1_t> pending_rows(PineStrategyHost& host) {
    auto* handle = static_cast<BacktestEngine*>(&host);
    const int count = strategy_pending_orders_len(handle);
    std::vector<pf_pending_order_v1_t> rows;
    if (count < 0) {
        std::fprintf(stderr, "FAIL NOT COMPARED: pending count %d, expected at least 0\n", count);
        ++failures;
        return rows;
    }
    for (int i = 0; i < count; ++i) {
        pf_pending_order_v1_t row{};
        const int status = strategy_pending_order_get(handle, i, &row, sizeof row);
        if (status != 0) {
            std::fprintf(stderr, "FAIL NOT COMPARED: pending row %d, status %d, expected 0\n",
                         i, status);
            ++failures;
        } else {
            rows.push_back(row);
        }
    }
    return rows;
}

enum class Cancel { None, Bracket, Name };

struct Stops {
    std::string target;
    double price;
    double units;
    double target_units;
    double control_units;
};

class WaitingStops final : public PineStrategyHost {
public:
    WaitingStops(const Stops& stops, Cancel cancel) : stops_(stops), cancel_(cancel) {
        configure(*this, PineStrategyConfig{});
        fixture_retain_all_events();
    }

    int target_at_release = -1;
    int control_at_release = -1;
    int control_after_crossing = -1;

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_entry("parent", true, missing, missing, stops_.units);
            strategy_exit(stops_.target, "parent", missing, stops_.price - 5,
                          missing, missing, missing, 100, {}, stops_.target_units, stops_.target);
            strategy_exit("control", "parent", missing, stops_.price - 10,
                          missing, missing, missing, 100, {}, stops_.control_units, "control");
        }
        if (bar < 1 || bar > 3) return;

        // Rules 8 and 14: the target and control belong to different groups.
        int targets = 0, controls = 0;
        for (const auto& row : pending_rows(*this)) {
            if (row.id == stops_.target) {
                ++targets;
                CHECK(row.stop_price == stops_.price - 5);
            }
            if (std::string(row.id) == "control") {
                ++controls;
                CHECK(row.stop_price == stops_.price - 10);
            }
        }
        if (bar == 1) {
            // Rules 9, 10 and 16 (docs/order-machine.md:358–360,390–398,552–555):
            // the new lot has enough units for both waiting stops before cancellation.
            CHECK(live_position_size() == stops_.units);
            CHECK(targets == 1 && controls == 1);
            if (cancel_ == Cancel::Bracket) strategy_exit_cancel_bracket(stops_.target, "parent");
            if (cancel_ == Cancel::Name) strategy_cancel(stops_.target);
        } else if (bar == 2) {
            target_at_release = targets;
            control_at_release = controls;
        } else {
            control_after_crossing = controls;
        }
    }

private:
    const Stops& stops_;
    Cancel cancel_;
};

void independent_stops_waiting_for_an_entry() {
    for (const auto& stops : {Stops{"take-out", 100, 10, 2, 3}, Stops{"remove-me", 124, 13, 4, 2}}) {
        std::vector<Bar> bars;
        for (int i = 0; i < 6; ++i)
            bars.push_back(minute(i, stops.price - (i == 3 ? 7 : i == 4 ? 12 : 0)));
        for (const auto cancel : {Cancel::None, Cancel::Bracket, Cancel::Name}) {
            WaitingStops host(stops, cancel);
            host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
            CHECK(host.last_error().empty());
            CHECK(host.target_at_release == (cancel == Cancel::None ? 1 : 0));
            // Bracket repeats the target with all prices na and keeps its claim on the
            // whole lot, leaving nothing for control. strategy_cancel removes the claim.
            CHECK(host.control_at_release == (cancel == Cancel::Bracket ? 0 : 1));
            CHECK(host.control_after_crossing == (cancel == Cancel::Bracket ? 0 : 1));
        }
    }
}

class RepeatedEntry final : public PineStrategyHost {
public:
    RepeatedEntry(int cycles, bool cancel, bool record) : end_(6 * cycles), cancel_(cancel) {
        PineStrategyConfig config;
        config.process_orders_on_close = true;
        configure(*this, config);
        set_broker_state_hash_recording(record);
    }

    bool sent_late_exit = false;

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar < end_) {
            if (bar % 6 == 0)
                strategy_entry("entry", true, cancel_ ? 50 : missing, missing, 1);
            if (bar % 6 == 2) {
                if (cancel_) strategy_cancel("entry");
                else strategy_close("entry");
            }
        }
        // Rule 9: the name has neither an open lot nor a waiting order.
        if (bar == end_ + 4) {
            strategy_exit("late", "entry", 200, 50);
            sent_late_exit = true;
        }
    }

private:
    int end_;
    bool cancel_;
};

void run_minutes(PineStrategyHost& host, int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) bars.push_back(minute(i));
    host.run(bars.data(), count, "1", "1");
    CHECK(host.last_error().empty());
}

void reusing_the_name_after_each_close() {
    for (const int cycles : {10, 256, 96}) {
        RepeatedEntry host(cycles, false, cycles == 96);
        run_minutes(host, cycles * 6 + 8);
        CHECK(host.sent_late_exit);
        if (!have_count("closed round trips", host.trade_count(), cycles)) continue;
        for (int i = 0; i < cycles; ++i) {
            const auto trade = host.get_trade(i);
            CHECK(trade.entry_id == "entry");
            CHECK(trade.qty == 1);
            CHECK(trade.entry_price == 100);
            CHECK(trade.exit_price == 100);
        }
    }
}

void reusing_the_name_after_each_cancel() {
    RepeatedEntry host(96, true, false);
    run_minutes(host, 96 * 6 + 8);
    CHECK(host.sent_late_exit);
    CHECK(host.trade_count() == 0);
}

class WaitingEntry final : public PineStrategyHost {
public:
    WaitingEntry() {
        PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.pyramiding = 2;
        configure(*this, config);
    }

    bool cancelled = false;

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("entry", true, missing, missing, 1);
        if (bar == 1) strategy_entry("anchor", true, 50, missing, 1);
        if (bar == 2) strategy_close("entry");
        if (bar == 9) {
            const auto rows = pending_rows(*this);
            if (have_count("entries before cancellation", static_cast<int>(rows.size()), 1))
                CHECK(std::string(rows.front().id) == "anchor");
            strategy_cancel("anchor");
            cancelled = true;
        }
    }
};

void cancelling_the_entry_that_outlived_the_trade() {
    WaitingEntry host;
    run_minutes(host, 20);
    CHECK(host.cancelled);
    CHECK(host.trade_count() == 1);
}

struct ScriptPath {
    int minutes;
    bool magnified;
    bool sparse;

    std::int64_t time(int bar, int offset = 0) const {
        const int bucket = sparse ? bar + bar / 7 : bar;
        return start + (bucket * minutes + offset) * 60000LL;
    }

    std::vector<Bar> bars(int count) const {
        std::vector<Bar> input;
        for (int i = 0; i < count; ++i) {
            const double price = 100 + (i % 5) * 0.25;
            for (int m = 0; m < minutes; ++m) {
                if (sparse && m > 0 && m < minutes - 1 && (m + i) % 3 == 0) continue;
                input.push_back({price, price + 1, price - 1, price, 1000, time(i, m)});
            }
        }
        return input;
    }
};

constexpr ScriptPath paths[] = {
    {1, false, false}, {15, false, false}, {15, true, false},
    {15, false, true}, {15, true, true},
};

struct RoundTrip {
    double buy;
    double sell;
    double closed_sum;
};

// Rules 3a, 13 and 17: each pair trades at the next two requested opens.
constexpr RoundTrip trips[] = {
    {100.25, 100.75, 0.50}, {100, 100.50, 1.00}, {101, 100.25, 0.25},
    {100.75, 100, -0.50}, {100.50, 101, 0.00}, {100.25, 100.75, 0.50},
    {100, 100.50, 1.00}, {101, 100.25, 0.25},
};

class ScriptBook final : public PineStrategyHost {
public:
    ScriptBook(bool trade, bool after_fills) : trade_(trade) {
        PineStrategyConfig config;
        config.pyramiding = 2;
        config.calc_on_order_fills = after_fills;
        configure(*this, config);
    }

    void play(const ScriptPath& path, int count) {
        path_index_ = static_cast<int>(&path - paths);
        count_ = count;
        const auto input = path.bars(count);
        run(input.data(), static_cast<int>(input.size()), "1", path.minutes == 1 ? "1" : "15",
            path.magnified, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(last_error().empty());
        if (have_count("script bars", last_signal_ + 1, count)) check_book(count - 1, true);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i < 0 || (trade_ && i >= 32)) {
            CHECK(i >= 0 && (!trade_ || i < 32));
            return;
        }
        check_book(i, false);
        if (last_signal_ == i) return;
        CHECK(i == last_signal_ + 1);
        last_signal_ = i;
        if (trade_) {
            if (i % 8 == 0) strategy_entry("L", true, missing, missing, 1);
            if (i % 8 == 2) strategy_close("L");
            if (i % 8 == 4) strategy_order("raw", true, 1);
            if (i % 8 == 6) strategy_order("raw", false, 1);
        } else {
            if (i == 0) strategy_order("parked", true, 1, 1);
            strategy_entry("cancel-entry", true, 50, missing, 1);
            strategy_order("cancel-order", true, 1, 50);
            strategy_cancel("cancel-entry");
            strategy_cancel("cancel-order");
        }
        check_book(i, true);
    }

private:
    bool trade_;
    int path_index_ = 0;
    int count_ = 0;
    int last_signal_ = -1;

    void check_book(int i, bool after_calls) {
        const auto rows = pending_rows(*this);
        if (!trade_) {
            const bool parked = i > 0 || after_calls;
            if (have_count("resting orders", static_cast<int>(rows.size()), parked ? 1 : 0)
                && parked) {
                CHECK(std::string(rows.front().id) == "parked");
                CHECK(rows.front().limit_price == 1 && rows.front().qty == 1);
            }
            CHECK(trade_count() == 0 && live_position_size() == 0);
            CHECK(live_current_equity() == 1000000);
            return;
        }

        // Rule 6: the call changes the book before it changes the position.
        CHECK(rows.size() == (after_calls && i % 2 == 0 ? 1u : 0u));
        const int closed = (i + 1) / 4;
        const bool held = i % 4 == 1 || i % 4 == 2;
        CHECK(trade_count() == closed);
        CHECK(live_position_size() == (held ? 1 : 0));
        const double realized = closed ? trips[closed - 1].closed_sum : 0;
        const double price = 100 + (i % 5) * 0.25;
        const double open = held ? price - trips[i / 4].buy : 0;
        if (held) CHECK(position_avg_price() == trips[i / 4].buy);
        const int before = failures;
        // The script's equity adds the open lots' profit at this price to capital and net profit.
        const double equity = current_equity() + open_profit(price);
        CHECK(equity == 1000000 + realized + open);
        if (failures != before) {
            std::fprintf(stderr, "FAIL equity path=%d count=%d i=%d closed=%d held=%d "
                         "equity=%.17g realized=%.17g open=%.17g price=%.17g "
                         "buy=%.17g position_avg_price=%.17g trade_count=%d live_position_size=%.17g\n",
                         path_index_, count_, i, closed, held, equity, realized,
                         open, price, trips[i / 4].buy, position_avg_price(), trade_count(),
                         live_position_size());
        }
    }
};

void reading_the_order_left_after_cancellations() {
    for (const auto& path : paths) {
        for (const int count : {24, 96}) {
            ScriptBook host(false, false);
            host.play(path, count);
        }
    }
}

void repeated_trades_across_script_bars() {
    for (const auto& path : paths) {
        for (const bool after_fills : {false, true}) {
            ScriptBook host(true, after_fills);
            host.play(path, 32);
            if (!have_count("trades across script bars", host.trade_count(), 8)) continue;
            for (int j = 0; j < 8; ++j) {
                const auto trade = host.get_trade(j);
                const int entry = 4 * j + 1;
                const int exit = entry + 2;
                CHECK(trade.entry_id == (j % 2 == 0 ? "L" : "raw"));
                CHECK(trade.entry_bar_index == entry && trade.exit_bar_index == exit);
                CHECK(trade.entry_time == path.time(entry) && trade.exit_time == path.time(exit));
                CHECK(trade.qty == 1 && trade.commission == 0);
                CHECK(trade.entry_price == trips[j].buy && trade.exit_price == trips[j].sell);
                CHECK(trade.pnl == trips[j].sell - trips[j].buy);
            }
        }
    }
}

class LeveragedLong final : public PineStrategyHost {
public:
    LeveragedLong() {
        PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.pyramiding = 0;
        config.margin_long = 25;
        config.margin_short = 100;
        configure(*this, config, 0.01);
        set_broker_state_hash_recording(true);
        fixture_retain_all_events();
    }

    double before_margin = missing;

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("L", true, missing, missing, 250);
        if (bar == 1) strategy_exit("X", "", 110, 90);
        if (bar == 2) {
            strategy_entry("S", false);
            strategy_close("L", "Declined reversal");
        }
        if (bar == 4) strategy_exit("X", "", 105, missing, missing, missing, missing, 50);
        if (bar == 6) before_margin = live_position_size();
    }
};

void liquidation_cuts_the_remaining_long() {
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        const auto day = static_cast<std::int64_t>(bars.size());
        bars.push_back({open, high, low, close, 1, 1704067200000LL + day * 86400000LL});
    };
    for (int i = 0; i < 3; ++i) add(100, 100.2, 99.8, 100);
    add(102, 111, 89, 102);
    add(102, 102.2, 101.8, 102);
    add(102, 106, 101.8, 105);
    add(105, 105.2, 104.8, 105);
    add(105, 105.2, 19, 19);
    add(19, 19.2, 18.8, 19);
    add(19, 19.2, 18.8, 19);

    LeveragedLong host;
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(host.before_margin == 125);
    bool liquidated = false;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*row.command);
        if (!fill || fill->interval_index() != 7 || !fill->closed_trade_count) continue;
        if (fill->first_trade_index >= host.closed_trade_count()) continue;
        const auto trade = host.get_trade(static_cast<int>(fill->first_trade_index));
        if (trade.close_cause != execution::CloseCause::Liquidation) continue;
        liquidated = true;
        // Rules 15 and 21: the sale cuts the lot without opening another.
        CHECK(fill->closed_units > 0 && fill->closed_units < host.before_margin);
        CHECK(fill->opened_units == 0 && fill->cycle_before == fill->cycle_after);
    }
    CHECK(liquidated);

    // Rules 9 and 21 (docs/order-machine.md:367–368,767–768): X is spent on bar 5.
    // The order is numbered; the trade uses the id in include/pineforge/pineforge.h:1581.
    if (have_count("closed trades after liquidation", host.trade_count(), 2)) {
        const auto partial = host.get_trade(0);
        const auto sale = host.get_trade(1);
        CHECK(partial.exit_id == "X" && partial.exit_bar_index == 5);
        CHECK(sale.exit_id == "Close position order" && sale.exit_bar_index == 7);
        CHECK(sale.exit_comment == "Margin call");
    }
}

class SharedGroupName final : public PineStrategyHost {
public:
    SharedGroupName() {
        PineStrategyConfig config;
        config.process_orders_on_close = true;
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("E", true, missing, 130, missing, "original parent", "G", 1);
            strategy_exit("X", "E", 130, 90, missing, missing, missing, 100, "retained child");
        } else if (pine_bar_index() == 1) {
            strategy_cancel("E");
            strategy_entry("E", true, missing, 110, missing, "fresh parent", "G", 1);
            strategy_exit("X", "E", 130, 90, missing, missing, missing, 100,
                          "retained child", missing, "G");
        }
    }
};

void a_cancel_group_does_not_take_a_stop_with_the_same_group_name() {
    const Bar bars[] = {
        {100, 101, 99, 100, 1000, 900000},
        {100, 105, 95, 100, 1000, 1800000},
        {100, 115, 80, 105, 1000, 2700000},
        {105, 108, 85, 95, 1000, 3600000},
    };
    SharedGroupName host;
    host.run(bars, 4);
    CHECK(host.last_error().empty());
    // Rule 14 (docs/order-machine.md:512–517,522–528): only the name is shared.
    // The buy at 110 leaves the reducing stop to sell at 90.
    if (have_count("trades with a shared group name", host.trade_count(), 1)) {
        const auto trade = host.get_trade(0);
        CHECK(trade.entry_id == "E" && trade.entry_price == 110);
        CHECK(trade.exit_id == "X" && trade.exit_price == 90);
    }
    CHECK(host.live_position_size() == 0);
}
} // namespace

int main() {
    cancelling_after_a_partial_limit();
    independent_stops_waiting_for_an_entry();
    reusing_the_name_after_each_close();
    reusing_the_name_after_each_cancel();
    cancelling_the_entry_that_outlived_the_trade();
    reading_the_order_left_after_cancellations();
    repeated_trades_across_script_bars();
    liquidation_cuts_the_remaining_long();
    a_cancel_group_does_not_take_a_stop_with_the_same_group_name();
    return failures ? 1 : 0;
}

// Measure retirement through ordinary strategy commands and the public run.
// Count the live book per bar separately from completed exits and id history.
#include "order_link_replay.hpp"

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
using order_machine::Ticket;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start_ms = INT64_C(1736121600000);

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

enum class Shape { RetiredBrackets, MissingFront, Churn };

const char* name(Shape shape) {
    switch (shape) {
    case Shape::RetiredBrackets: return "retired_brackets";
    case Shape::MissingFront: return "missing_front";
    case Shape::Churn: return "churn";
    }
    throw std::logic_error("unknown retirement probe shape");
}

struct Sample {
    Ticket lot = 0, tail = 0;
    std::size_t covers = 0, done = 0, names = 0;
    double units = 0.0, profit = 0.0;
    int trades = 0;
};

class RetirementProbe final : public source::PineStrategyHost {
public:
    RetirementProbe(Shape shape, int bars, int history, bool recording)
        : shape_(shape), bars_(bars), history_(history) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        set_broker_state_hash_recording(recording);
    }

    Sample begin_quiet{}, end_quiet{};
    bool saw_begin = false, saw_end = false;

    int quiet_begin() const { return bars_ / 2; }
    int quiet_end() const { return bars_ - 3; }

    Sample sample() const {
        const auto& machine = source::OrderLinkTest::active(link_).machine;
        const auto& s = machine.state();
        return {s.lots.empty() ? 0 : s.lots.front().number, s.tail,
                s.cover.size(), s.lots.empty() ? 0 : machine.done(s.lots.front()).size(), s.seen.size(),
                live_position_size(), net_profit(), trade_count()};
    }

    Ticket successor = 0;
    std::uint64_t live_rows = 0;

    void inspect(int i) {
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& s = run.machine.state();
        require(s.lots.size() == 1 && s.book.size() == 1 && run.openings.size() == 1
                && s.orders.empty(), "expected one held lot and no queued order");
        const auto& lot = s.lots.front();
        require(lot.number == begin_quiet.lot && s.book.front().lot == lot.number
                && s.book.front().steps == lot.steps && lot.steps * run.market.step == 1.0
                && run.list_index(lot.number) == std::size_t{0}, "residual lot changed");
        live_rows += s.lots.size() + s.book.size();
        if (shape_ == Shape::Churn) {
            // expectation corrected: 2 -> 1, because the host shows one row per exit with both prices.
            // The machine keeps two orders (rule 11).
            require(s.cover.size() == 1 && s.cover.front().legs.size() == 2
                    && lot.exits.size() == 1 && run.machine.done(lot).empty() && pending_order_count() == 1,
                    "churn accumulated or lost a bracket");
            double stop = missing, limit = missing, trail = missing;
            require(pending_order_effective_levels(0, &stop, &limit, &trail) == 0
                    && limit == 120.0 && stop == 80.0 + ((i - 1) % 2),
                    "the moving exit must show both current prices");
            const auto& exit = lot.exits.front();
            require(exit.terms.key == "moving" && exit.legs.size() == 2 && exit.work.size() == 2
                    && exit.work[0].kind == order_machine::Price::Limit && exit.work[0].level == 120.0
                    && exit.work[1].kind == order_machine::Price::Stop
                    && exit.work[1].level == 80.0 + ((i - 1) % 2),
                    "prior bar's replacement did not leave the two requested prices");
        } else {
            require(lot.exits.empty() && pending_order_count() == 0 && s.tail == begin_quiet.tail,
                    "quiet bar created a ticket or left working exits");
        }
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == quiet_begin()) {
            begin_quiet = sample();
            saw_begin = true;
        }
        if (i >= quiet_begin() && i <= quiet_end()) inspect(i);
        if (i == quiet_end()) {
            end_quiet = sample();
            saw_end = true;
            if (shape_ == Shape::Churn) strategy_cancel("moving");
            strategy_close(shape_ == Shape::MissingFront ? "successor" : "position");
            return;
        }
        if (i > quiet_end()) return;

        if (shape_ == Shape::RetiredBrackets) {
            if (i == 0)
                strategy_entry("position", true, missing, missing, history_ + 1.0);
            if (i == 1) {
                for (int exit = 0; exit < history_; ++exit) {
                    const auto id = "target-" + std::to_string(exit);
                    // Each bracket reserves one unit in its own OCA group.
                    strategy_exit(id, "position", 110.0, 90.0, missing, missing,
                                  missing, 100.0, {}, 1.0, id);
                }
            }
        } else if (shape_ == Shape::MissingFront) {
            if (i < 4 * history_) {
                const auto id = "history-" + std::to_string(i / 4);
                if (i % 4 == 0) strategy_entry(id, true, missing, missing, 1.0);
                if (i % 4 == 2) strategy_close(id);
            }
            // The first limit cannot fill. Replacing it creates a successor
            // that fills at 100. Only the replacement may own the lot.
            if (i == 4 * history_)
                strategy_entry("successor", true, 50.0, missing, 1.0);
            if (i == 4 * history_ + 1) {
                const auto& queue = source::OrderLinkTest::active(link_).machine.orders();
                require(queue.size() == 1 && queue.front().price.level == 50.0, "missing first limit");
                const Ticket first = queue.front().place;
                strategy_entry("successor", true, 100.0, missing, 1.0);
                require(queue.size() == 1 && queue.front().place > first
                        && queue.front().price.level == 100.0, "limit did not replace its predecessor");
                successor = queue.front().place;
            }
        } else {
            if (i == 0) strategy_entry("position", true, missing, missing, 1.0);
            if (i > 0) {
                // Neither price is reached. Every publication replaces the
                // previous bracket, with alternating stops to exercise peers.
                strategy_exit("moving", "position", 120.0, 80.0 + (i % 2),
                              missing, missing, missing, 100.0, {}, 1.0);
            }
        }
    }

private:
    Shape shape_;
    int bars_, history_;
};

std::vector<Bar> feed(Shape shape, int count) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const double high = shape == Shape::RetiredBrackets && i == 2 ? 110.0 : 100.0;
        bars.push_back({100.0, high, 100.0, 100.0, 1000.0,
                        start_ms + static_cast<std::int64_t>(i) * 60000});
    }
    return bars;
}

// Retired, not replaced: the before/after guard that each of the 24 work
// fields only grew. Internal 1.16.0 adapter counter; the order machine has
// no such table.
void print_phase(Shape shape, const char* phase, int n, int history, bool recording,
                 int bars, const Sample& before, const Sample& after) {
    std::printf("PF_RETIREMENT_WORK shape=%s phase=%s recording=%d N=%d "
                "bars=%d history=%d lot=%" PRIu64 " new_tickets=%" PRIu64
                " covers=%zu done=%zu names=%zu\n",
                name(shape), phase, recording ? 1 : 0, n, bars, history,
                after.lot, after.tail - before.tail, after.covers, after.done, after.names);
    std::fflush(stdout);
}

struct Report {
    ReportC value{};
    ~Report() { BacktestEngine::free_report(&value); }
};

struct QuietRate {
    std::uint64_t rows = 0, bars = 0;
};

QuietRate run_shape(Shape shape, int n, int history, bool recording) {
    RetirementProbe host(shape, n, history, recording);
    const auto bars = feed(shape, n);
    host.run(bars.data(), n, "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.saw_begin && host.saw_end, "retirement phase boundaries were not reached");
    const Sample initial{};
    const auto terminal = host.sample();
    print_phase(shape, "setup", n, history, recording, host.quiet_begin() + 1,
                initial, host.begin_quiet);
    print_phase(shape, shape == Shape::Churn ? "churn" : "quiet", n, history, recording,
                host.quiet_end() - host.quiet_begin(), host.begin_quiet, host.end_quiet);
    print_phase(shape, "close", n, history, recording, n - host.quiet_end() - 1,
                host.end_quiet, terminal);

    require(host.begin_quiet.units == 1.0 && host.end_quiet.units == 1.0,
            "retirement fixture did not keep its residual unit open");
    require(terminal.units == 0.0, "retirement fixture did not close its residual unit");
    const int closed_before = shape == Shape::Churn ? 0 : history;
    require(host.begin_quiet.trades == closed_before && host.end_quiet.trades == closed_before,
            "retirement fixture did not complete the expected historical exits");
    // Each target closes 1 * (110 - 100) = 10. All history/cleanup closes
    // use 1 * (100 - 100) = 0, with no fees or slippage.
    const double expected_profit = shape == Shape::RetiredBrackets ? 10.0 * history : 0.0;
    require(host.begin_quiet.profit == expected_profit
            && host.end_quiet.profit == expected_profit && terminal.profit == expected_profit,
            "retirement fixture disagrees with the hand money oracle");
    Report report;
    host.fill_report(&report.value);
    require(report.value.trades_len == closed_before + 1
            && report.value.net_profit == expected_profit,
            "retirement report disagrees with the hand money oracle");
    int targets = 0;
    for (int i = 0; i < report.value.trades_len; ++i) {
        const auto& trade = report.value.trades[i];
        require(!trade.open_at_end && trade.qty == 1.0 && trade.entry_price == 100.0
                && trade.commission == 0.0,
                "retirement fixture trade has an unexpected basis");
        if (trade.exit_price == 110.0) ++targets;
        else require(trade.exit_price == 100.0, "retirement fixture filled outside its price path");
    }
    require(targets == (shape == Shape::RetiredBrackets ? history : 0),
            "retirement fixture did not fill exactly its target brackets");

    const auto& begin = host.begin_quiet;
    const auto& end = host.end_quiet;
    require(begin.names == end.names && begin.covers == end.covers && begin.done == end.done,
            "id, cover or completed exit population changed");
    if (shape == Shape::RetiredBrackets) {
        require(begin.done == static_cast<std::size_t>(history) && begin.names == 1,
                "each target must finish once on the residual lot");
    } else if (shape == Shape::MissingFront) {
        require(begin.names == static_cast<std::size_t>(history + 1)
                && begin.lot == host.successor && !begin.done && !begin.covers,
                "expected only the replacement ticket after historical closes");
    } else {
        require(end.tail > begin.tail, "churn did not issue fresh tickets");
    }
    require(!terminal.lot && !terminal.covers && host.pending_order_count() == 0,
            "final close left a lot or order behind");
    return {host.live_rows, static_cast<std::uint64_t>(
        host.quiet_end() - host.quiet_begin() + 1)};
}

enum class Change { Publication, Withdrawal, Pending };

class RetentionChangeProbe final : public source::PineStrategyHost {
public:
    explicit RetentionChangeProbe(Change change) : change_(change) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.process_orders_on_close = true;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
    }

    bool saw_change = false, saw_age = false, saw_stable_pending = false;

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("position", true, missing, missing, 4.0);
        if (i == 1)
            strategy_exit("target", "position", 110.0, 90.0, missing, missing,
                          missing, 100.0, {}, 1.0, "target");
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& s = run.machine.state();
        if (i == 8) {
            require(live_position_size() == 3.0 && net_profit() == 10.0
                    && s.lots.size() == 1 && s.lots.front().exits.empty()
                    && run.machine.done(s.lots.front()) == std::vector<std::string>{"target"}
                    && s.cover.size() == 1 && pending_order_count() == 0,
                    "retention change fixture did not establish its retained bracket");
            lot_ = s.lots.front().number;
            before_ = s.tail;
        }
        if (i == 9)
            require(s.tail == before_ && s.orders.empty(), "quiet bracket issued work");
        if (i == 10) {
            if (change_ == Change::Publication) {
                // One unit closes at the same 100 basis; the original lot and
                // its incarnation still hold the other two units.
                strategy_order("partial", false, 1.0);
            } else if (change_ == Change::Withdrawal) {
                strategy_cancel("target");
            } else {
                strategy_order("waiting", false, 1.0, 120.0);
            }
        }
        if (i == 11) {
            // The partial sale took a unit from the same lot as the target.
            std::vector<std::string> spent{"target"};
            if (change_ == Change::Publication) spent.push_back("partial");
            require(s.lots.size() == 1 && s.lots.front().number == lot_
                    && run.machine.done(s.lots.front()) == spent
                    && s.lots.front().exits.empty()
                    && s.cover.size() == (change_ == Change::Withdrawal ? 0u : 1u),
                    "change lost the spent target or left a withdrawn cover");
            if (change_ == Change::Pending) {
                require(s.orders.size() == 1 && s.orders.front().terms.key == "waiting"
                        && s.orders.front().steps * run.market.step == 1.0, "missing waiting unit");
                before_ = s.orders.front().place;
            } else {
                require(s.orders.empty(), "unexpected work after withdrawal or fill");
            }
            require(live_position_size() == (change_ == Change::Publication ? 2.0 : 3.0),
                    "retention change fixture changed the wrong quantity");
            saw_change = true;
        }
        if (i == 13 && change_ == Change::Publication) {
            require(s.tail > before_ && s.orders.empty() && s.lots.size() == 1
                    && s.lots.front().number == lot_ && s.lots.front().steps * run.market.step == 2.0,
                    "partial order did not retire against its original lot");
            saw_age = true;
        }
        if (change_ == Change::Pending) {
            if (i == 14) strategy_order("waiting", false, 2.0, 120.0);
            if (i == 15) {
                require(s.orders.size() == 1 && s.orders.front().place > before_
                        && s.orders.front().steps * run.market.step == 2.0,
                        "resized pending order did not replace its ticket");
                before_ = s.orders.front().place;
            }
            if (i == 20) {
                require(pending_order_count() > 0 && live_position_size() == 3.0,
                        "pending retention fixture lost its resting request");
                require(s.orders.size() == 1 && s.orders.front().place == before_
                        && s.tail == before_, "resting order acquired a new ticket");
                saw_stable_pending = true;
            }
        }
        if (i == 24) strategy_cancel_all();
        if (i == 25) strategy_close("position");
    }

private:
    Change change_;
    Ticket before_ = 0, lot_ = 0;
};

void run_retention_changes() {
    const auto bars = feed(Shape::RetiredBrackets, 32);
    for (const auto change : {Change::Publication, Change::Withdrawal, Change::Pending}) {
        RetentionChangeProbe host(change);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        require(host.last_error().empty(), host.last_error().c_str());
        require(host.saw_change && (change != Change::Publication || host.saw_age)
                && (change != Change::Pending || host.saw_stable_pending),
                "retention change fixture missed its observation");
        Report report;
        host.fill_report(&report.value);
        // Four units entered at 100. One target earns (110 - 100) * 1 = 10;
        // the partial order and final close both earn zero at 100.
        require(host.live_position_size() == 0.0 && report.value.net_profit == 10.0
                && report.value.trades_len == (change == Change::Publication ? 3 : 2),
                "retention change report disagrees with the hand money oracle");
        double closed_units = 0.0;
        int targets = 0;
        for (int i = 0; i < report.value.trades_len; ++i) {
            const auto& trade = report.value.trades[i];
            require(!trade.open_at_end && trade.entry_price == 100.0 && trade.commission == 0.0,
                    "retention change trade has an unexpected basis");
            closed_units += trade.qty;
            if (trade.exit_price == 110.0) ++targets;
            else require(trade.exit_price == 100.0, "retention change trade left its price path");
        }
        require(closed_units == 4.0 && targets == 1,
                "retention change trades disagree with the hand quantity oracle");
    }
}

class RetentionBindingProbe final : public source::PineStrategyHost {
public:
    RetentionBindingProbe() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 4;
        config.process_orders_on_close = true;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
    }
    bool saw_binding = false;
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("position", true, missing, missing, 4.0);
        if (i == 1)
            strategy_exit("target", "position", 110.0, 90.0, missing, missing,
                          missing, 100.0, {}, 1.0, "target");
        if (i == 8) {
            strategy_entry("joining", true, 95.0, missing, 1.0);
            strategy_entry("waiting", true, 90.0, missing, 1.0);
        }
        if (i == 9) strategy_exit("protected", "joining", 120.0, 80.0);
        const auto& s = source::OrderLinkTest::active(link_).machine.state();
        if (i == 11) {
            require(s.orders.size() == 2 && s.orders[0].terms.key == "joining"
                    && s.orders[1].terms.key == "waiting" && s.cover.size() == 2
                    && s.cover.back().waiting && s.cover.back().scope.id == "joining"
                    && s.cover.back().legs.size() == 2
                    && s.lots.size() == 1 && live_position_size() == 3.0,
                    "retention binding fixture did not establish its pending entry and exits");
            joining_ = s.orders[0].place;
            waiting_ = s.orders[1].place;
        }
        if (i == 12)
            require(s.lots.size() == 2 && s.lots.back().number == joining_
                    && live_position_size() == 4.0, "joining limit did not open its lot");
        if (i == 13) {
            // expectation corrected: 3 -> 2, because the waiting entry and the joined exit each have one row.
            require(s.orders.size() == 1 && s.orders.front().place == waiting_
                    && s.lots.size() == 2 && s.lots.back().number == joining_
                    && s.lots.back().exits.size() == 1 && s.cover.size() == 2
                    && !s.cover.back().waiting && pending_order_count() == 2,
                    "expected waiting sibling and one bound exit");
            const auto& exit = s.lots.back().exits.front();
            require(exit.terms.key == "protected" && exit.work.size() == 2
                    && exit.work[0].level == 120.0 && exit.work[1].level == 80.0,
                    "joining lot did not inherit the waiting bracket");
            saw_binding = true;
        }
        if (i == 24) strategy_cancel_all();
        if (i == 25) strategy_close_all();
    }
private:
    Ticket joining_ = 0, waiting_ = 0;
};

void run_retention_binding() {
    auto bars = feed(Shape::RetiredBrackets, 32);
    bars[12].low = 95.0;
    RetentionBindingProbe host;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.saw_binding, "retention binding fixture missed its observation");
    Report report;
    host.fill_report(&report.value);
    // The target earns (110 - 100) * 1 = 10. The joined unit earns
    // (100 - 95) * 1 = 5; the other three units close at their 100 basis.
    require(host.live_position_size() == 0.0 && report.value.net_profit == 15.0
            && report.value.trades_len == 3,
            "retention binding report disagrees with the hand money oracle");
    double units = 0.0, profit = 0.0;
    for (int i = 0; i < report.value.trades_len; ++i) {
        const auto& trade = report.value.trades[i];
        require(!trade.open_at_end && trade.commission == 0.0,
                "retention binding trade has an unexpected basis");
        units += trade.qty;
        profit += (trade.exit_price - trade.entry_price) * trade.qty;
    }
    require(units == 5.0 && profit == 15.0,
            "retention binding trades disagree with the hand money oracle");
}
} // namespace

int main(int argc, char** argv) {
    struct Sweep {
        int bars;
        std::string_view fixed;
        std::string_view proportional[2];  // recording off, on
    };
    constexpr Sweep sweeps[] = {
        {2000, "retired_2000", {"retired_2000", "retired_2000"}},
        {4000, "retired_4000_fixed", {"retired_4000_off", "retired_4000_on"}},
        {8000, "retired_8000_fixed", {"retired_8000_off", "retired_8000_on"}},
    };
    const std::string_view group = argc > 1 ? argv[1] : "";
    const bool all_retired = argc == 1 || group == name(Shape::RetiredBrackets);
    bool retired = all_retired;
    for (const auto& sweep : sweeps)
        if (group == sweep.fixed || group == sweep.proportional[0] || group == sweep.proportional[1])
            retired = true;
    const bool missing_front = argc == 1 || group == name(Shape::MissingFront);
    const bool churn = argc == 1 || group == name(Shape::Churn);
    if (argc > 2 || !(retired || missing_front || churn)) return 2;
    try {
        // Every bracket part starts with the same first run, even when its
        // own history or recording mode occurs later in the sweep.
        QuietRate reference{};
        for (const auto& sweep : sweeps) {
            const int n = sweep.bars;
            // History and quiet length also vary independently: each size
            // runs both the same history and one proportional to its bars.
            for (const int history : {64, n / 16}) {
                for (const bool recording : {false, true}) {
                    const auto part = history == 64 ? sweep.fixed : sweep.proportional[recording];
                    if (retired && (!reference.bars || all_retired || group == part)) {
                        const auto quiet = run_shape(Shape::RetiredBrackets, n, history, recording);
                        if (!reference.bars) reference = quiet;
                        require(quiet.rows * reference.bars == reference.rows * quiet.bars,
                                "live rows per quiet bar changed with history or run length");
                    }
                    if (missing_front) run_shape(Shape::MissingFront, n, history, recording);
                }
            }
            if (churn) {
                for (const bool recording : {false, true})
                    run_shape(Shape::Churn, n, 0, recording);
            }
        }
        if (churn) {
            run_retention_changes();
            run_retention_binding();
        }
        std::puts("retirement work probe: OK");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "retirement work probe: %s\n", error.what());
        return 1;
    }
}

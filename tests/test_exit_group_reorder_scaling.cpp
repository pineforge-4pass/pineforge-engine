// Check the order of reported fills as the number of exits and resting
// orders grows. The bar rises through all the limits in one move.
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/command_scratch_production.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t epoch = 1704067200000LL;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Host final : public source::PineStrategyHost {
public:
    Host(int group, int parked, bool reverse, bool coof, bool churn, bool second)
        : group_(group), parked_(parked), reverse_(reverse), churn_(churn), second_(second) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000000.0;
        config.margin_long = config.margin_short = 0.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.calc_on_order_fills = coof;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1.0);
        syminfo_mintick_ = 0.25;
    }

    void submit_exits() {
        for (int index = 0; index < group_; ++index) {
            const int offset = reverse_ ? group_ - index : index + 1;
            strategy_exit("exit-" + std::to_string(offset), "position",
                          100.0 + offset, na, na, na, na, 100.0, "one unit", 1.0);
        }
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0 && !entered_) {
            entered_ = true;
            strategy_entry("position", true, na, na, static_cast<double>(group_));
            for (int index = 0; index < parked_; ++index)
                strategy_order("parked-" + std::to_string(index), true, 1.0, 1.0);
        }
        if (bar >= 1 && !exits_ && live_position_size() == group_) {
            exits_ = true;
            submit_exits();
        }
        if (second_ && bar == 14 && !second_entry_) {
            second_entry_ = true;
            strategy_entry("position", true, na, na, static_cast<double>(group_));
        }
        if (second_ && bar >= 15 && !second_exits_ && live_position_size() == group_) {
            second_exits_ = true;
            submit_exits();
        }
        if (bar >= 6 && bar <= 13) {
            check_rows();
            require(pending_order_count() == parked_ + (churn_ && bar > 6),
                    "resting order count changed after the exits");
            ++samples_;
            if (churn_)
                strategy_order("unrelated", true, 1.0, bar % 2 ? 2.0 : 3.0);
        }
    }

    void check_rows() const {
        const auto count = closed_trade_count();
        require(count == static_cast<std::size_t>(group_)
                    || (second_ && count == 2 * static_cast<std::size_t>(group_)),
                "setup: exits did not produce the complete bracket group");
        const auto start = count - static_cast<std::size_t>(group_);
        double profit = 0.0;
        const auto first = closed_trade(start);
        const int entry_bar = start == 0 ? 1 : 15;
        for (int index = 0; index < group_; ++index) {
            const auto at = start + static_cast<std::size_t>(index);
            const auto row = closed_trade(at);
            // The path reaches the lowest limit first in either call order.
            const int offset = index + 1;
            require(row.exit_from_bracket && row.entry_id == "position"
                        && row.entry_time == first.entry_time && row.exit_time == first.exit_time
                        && row.entry_bar_index == entry_bar && row.exit_bar_index == entry_bar + 1,
                    "rows do not belong to the expected rise");
            require(row.exit_id == "exit-" + std::to_string(offset)
                        && row.exit_price == 100.0 + offset,
                    "exits did not fill in rising price order");
            // One unit bought at 100 and sold at 100+j earns j. The sum is
            // 1+...+g = g*(g+1)/2, with no commission or slippage.
            require(row.entry_price == 100.0 && row.qty == 1.0
                        && row.pnl == offset && row.commission == 0.0,
                    "bracket trade differs from hand arithmetic");
            profit += row.pnl;
        }
        require(profit == static_cast<double>(group_) * (group_ + 1) / 2.0,
                "closed profit differs from triangular-sum oracle");
    }

    void finish() const {
        check_rows();
        require(samples_ == 8, "setup: quiet publication window was incomplete");
        require(closed_trade_count() == static_cast<std::size_t>(second_ ? 2 * group_ : group_),
                "setup: replacement tail was incomplete");
        require(live_position_size() == 0.0, "exits left an open position");
    }

    void restart() {
        entered_ = exits_ = second_entry_ = second_exits_ = false;
        samples_ = 0;
    }

private:
    int group_, parked_;
    bool reverse_, churn_, second_, entered_ = false, exits_ = false;
    bool second_entry_ = false, second_exits_ = false;
    int samples_ = 0;
};

void exercise(int group, int parked, bool reverse, bool coof, bool churn,
              bool second = false, bool reuse = false) {
    Host host(group, parked, reverse, coof, churn, second);
    std::vector<Bar> bars;
    for (int index = 0; index < 20; ++index)
        bars.push_back({100.0, index == 2 || (second && index == 16) ? 100.5 + group : 100.5,
                        99.5, 100.0, 1.0, epoch + 60000LL * index});
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    host.finish();
    if (reuse) {
        host.restart();
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        require(host.last_error().empty(), host.last_error().c_str());
        host.finish();
    }
    std::printf("exit group=%d resting=%d reverse=%d fill-recalculation=%d unrelated-orders=%d\n",
                group, parked, reverse, coof, churn);
}

void retained_identity_reference() {
    source::PlacementTable table;
    std::map<std::uint64_t, source::PlacementSnapshot> retained;
    std::vector<source::PlacementSnapshot> erased;
    const auto absent = std::numeric_limits<std::uint64_t>::max();
    const std::string binary("id\0tail", 7);
    const auto check = [&] {
        for (const auto& id : {std::string("id"), std::string("changed"), binary})
            for (const auto& from : {std::string(), std::string("a"), std::string("b")}) {
                auto any = absent, paired = absent;
                const auto visit = [&](const source::PlacementSnapshot& row) {
                    if (row.source_id != id) return;
                    any = std::min(any, row.command_sequence);
                    if (row.from_entry == from) paired = std::min(paired, row.command_sequence);
                };
                for (const auto& row : retained) visit(row.second);
                for (const auto& row : erased) visit(row);
                require(table.command_sequence_for(id, from) == (paired != absent ? paired : any),
                        "retained identity lookup differs from independent row-history oracle");
            }
    };
    const auto put = [&](std::uint64_t incarnation, std::string id,
                         std::string from, std::uint64_t sequence) {
        source::PlacementSnapshot row;
        row.source_id = std::move(id);
        row.from_entry = std::move(from);
        row.command_sequence = sequence;
        if (retained.count(incarnation)) {
            auto replacement = row;
            table.replace(incarnation, std::move(replacement));
            retained.at(incarnation) = row;
        } else {
            table.try_emplace(incarnation, row);
            retained.emplace(incarnation, row);
        }
        check();
    };
    const auto erase = [&](std::uint64_t incarnation) {
        require(table.erase(incarnation), "retained oracle row was absent");
        erased.push_back(retained.at(incarnation));
        retained.erase(incarnation);
        table.compact();
        check();
    };
    put(1, "id", "", 9);
    put(2, "id", "a", 7);
    put(3, "id", "a", 7); // Removing one equal minimum preserves the other.
    put(4, "id", "b", absent); // A present maximum still uses the any-entry fallback.
    put(5, binary, "", 3);
    put(2, "changed", "b", 20);
    put(3, "id", "a", 12); // Removing the last minimum must raise its answer.
    put(1, "changed", "", 30); // A same-size wholesale identity replacement.
    erase(3);
    put(6, "id", "a", 50); // Erased evidence wins over a later retained sequence.
    erase(4);
    put(5, "id", "", 2); // The old binary identity must disappear.
    source::PlacementTable moved(std::move(table));
    require(moved.command_sequence_for("id", "a") == 12,
            "move lost retained or erased sequence evidence");
    table.clear();
    table = std::move(moved);
    check();
    table.clear();
    retained.clear();
    erased.clear();
    check();
}

void failed_identity_publication() {
    const auto budget = std::make_shared<detail::CommandScratchByteBudget>(16u * 1024u * 1024u);
    const auto previous = detail::set_command_scratch_byte_cap(budget);
    struct Restore {
        detail::CommandScratchByteCap previous;
        ~Restore() { detail::set_command_scratch_byte_cap(previous); }
    } restore{previous};
    source::PlacementTable table;
    source::PlacementSnapshot row;
    row.source_id = "original";
    row.from_entry = "a";
    row.command_sequence = 7;
    table.try_emplace(1, row);
    const auto digest = table.erased_digest();
    const auto blocked = budget->limit - budget->live_bytes.load();
    require(budget->reserve(blocked), "setup: could not hold the remaining scratch budget");
    auto replacement = row;
    replacement.source_id.assign(1024u * 1024u, 'x');
    bool caught = false;
    try { table.replace(1, std::move(replacement)); }
    catch (const std::exception& error) {
        caught = classify_run_failure(error).code == RunFailureCode::scratch_io_failed;
    }
    budget->release(blocked);
    require(caught, "replacement did not report its injected backing failure");
    require(table.size() == 1 && table.at(1).source_id == row.source_id
                && table.at(1).command_sequence == row.command_sequence
                && table.erased_rows() == 0 && table.erased_digest() == digest
                && table.command_sequence_for("original", "a") == 7,
            "failed retained-index write changed the authoritative placement");
}

class BoundaryAmendmentHost final : public source::PineStrategyHost {
public:
    BoundaryAmendmentHost() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.margin_long = config.margin_short = 0.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 2;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("boundary", true, na, na, 1.0);
        if (bar == 1) {
            strategy_exit("boundary-exit", "boundary", 100.0, na);
            strategy_entry("position", true, na, na, 2.0);
        }
        if (bar == 2) {
            require(live_position_size() == 2.0, "setup: tail position did not open");
            // The path reaches 101 before 102 despite the order of the calls.
            strategy_exit("first", "position", 102.0, na, na, na, na, 100.0, "", 1.0);
            strategy_exit("second", "position", 101.0, na, na, na, na, 100.0, "", 1.0);
        }
        if (bar == 3) {
            check_trades();
            const auto boundary_phase = adapter_.exit_phase_value(0);
            const auto tail_phase = adapter_.exit_phase_value(1);
            require(boundary_phase != tail_phase,
                    "setup: predecessor and tail did not exercise different fill phases");
            // Amend the earlier phase without moving any of the trades.
            adapter_.permute_exit_phases(0, {1});
            require(adapter_.exit_phase_value(0) == tail_phase,
                    "predecessor phase amendment did not publish its source phase");
            amended_ = true;
        }
        if (bar == 4) {
            require(amended_, "setup: predecessor phase was not amended");
            check_trades();
            require(adapter_.exit_phase_value(0) == adapter_.exit_phase_value(1),
                    "the amended phase was lost on the next bar");
            observed = true;
        }
    }
    bool observed = false;
private:
    void check_trades() const {
        require(closed_trade_count() == 3, "setup: predecessor and bracket tail are incomplete");
        const auto boundary = closed_trade(0);
        const auto first = closed_trade(1);
        const auto second = closed_trade(2);
        require(boundary.entry_id == "boundary" && first.entry_id == "position"
                    && second.entry_id == "position" && boundary.exit_from_bracket
                    && first.exit_from_bracket && second.exit_from_bracket
                    && first.entry_time == second.entry_time && first.exit_time == second.exit_time
                    && boundary.exit_time != first.exit_time,
                "setup: final bracket group does not have exactly one predecessor");
        // The predecessor breaks even. The two later fills each sell one unit.
        require(boundary.entry_price == 100.0 && boundary.exit_price == 100.0
                    && boundary.qty == 1.0 && boundary.pnl == 0.0
                    && first.exit_id == "second" && first.entry_price == 100.0
                    && first.exit_price == 101.0 && first.qty == 1.0 && first.pnl == 1.0
                    && second.exit_id == "first" && second.entry_price == 100.0
                    && second.exit_price == 102.0 && second.qty == 1.0 && second.pnl == 2.0
                    && boundary.commission == 0.0 && first.commission == 0.0
                    && second.commission == 0.0,
                "phase amendment changed the trades or their price order");
    }
    bool amended_ = false;
};

void boundary_amendment_publication() {
    BoundaryAmendmentHost host;
    std::array<Bar, 6> bars{};
    for (std::size_t index = 0; index < bars.size(); ++index)
        bars[index] = {100.0, index == 3 ? 103.0 : 100.5, 99.5, 100.0,
                       1.0, epoch + 60000LL * static_cast<std::int64_t>(index)};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.observed, "setup: predecessor amendment publication was not observed");
}

struct FillHost : source::PineStrategyHost {
    explicit FillHost(bool any) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = 3;
        config.close_entries_rule_any = any;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_mintick(1.0);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    std::vector<native_order::ExecutionAppliedEvent> fills;
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back(event);
    }
};

struct Brackets final : FillHost {
    Brackets() : FillHost(false) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("lot", true, na, na, 3.0);
        if (pine_bar_index() == 1) {
            strategy_exit("near", "lot", 104.0, 80.0, na, na, na, 100.0, "", 1.0);
            strategy_exit("far", "lot", 107.0, 80.0, na, na, na, 100.0, "", 1.0);
        }
    }
};

// Rule 1. The way through a bar. Rule 13. A round.
void bracket_fill_order(bool touch_before_gap) {
    Brackets host;
    std::array<Bar, 20> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double price = i < 11 ? 100.0 : 109.0;
        bars[i] = {price, price, price, price, 1.0, epoch + static_cast<std::int64_t>(i) * 60000};
    }
    if (touch_before_gap) bars[10].high = 105.0;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "5", true);
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.fills.size() == 3 && host.closed_trade_count() == 2
            && host.report_trade_count() == 3 && host.get_report_trade(2).qty == 1.0,
            "expected two exits and one unit left");
    const auto& first = host.fills[1];
    const auto& second = host.fills[2];
    require(first.ordinal < second.ordinal && first.request().label == (touch_before_gap ? "near" : "far")
            && second.request().label == (touch_before_gap ? "far" : "near")
            && first.resolved_price == (touch_before_gap ? 104.0 : 109.0)
            && second.resolved_price == 109.0, "unexpected limit fill order");
    const auto a = host.closed_trade(0);
    const auto b = host.closed_trade(1);
    require(a.exit_time == b.exit_time && a.entry_incarnation == b.entry_incarnation
            && a.exit_from_bracket && b.exit_from_bracket
            && a.exit_id == first.request().label && b.exit_id == second.request().label
            && a.exit_price == first.resolved_price && b.exit_price == second.resolved_price,
            "range end moved a bracket exit away from its fill");
}

struct RepeatedEntry final : FillHost {
    using FillHost::FillHost;
    void on_source_bar(const Bar&) override {
        const auto bar = pine_bar_index();
        if (bar == 0) strategy_entry("Z", true, na, na, 2.0);
        if (bar == 1) strategy_entry("A", true, na, na, 2.0);
        if (bar == 3) strategy_entry("A", true, na, na, 3.0);
        if (bar == 2 || bar == 4) strategy_close("A");
    }
};

// Rule 15. What a fill closes.
void close_repeated_entry(bool any) {
    RepeatedEntry host(any);
    std::array<Bar, 7> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i] = {100.0, 100.0, 100.0, 100.0, 1.0, epoch + static_cast<std::int64_t>(i) * 60000};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.fills.size() == 5 && host.fills[2].closed_units == 2.0
            && host.fills[4].closed_units == 3.0, "the close did not spend the live A units");
    const auto z = host.fills[0].opened_lot_incarnation;
    const auto older = host.fills[1].opened_lot_incarnation;
    const auto newer = host.fills[3].opened_lot_incarnation;
    require(z && older && newer && z != older && older != newer && z != newer,
            "expected three distinct openings");
    const auto shown = [&](std::size_t index, std::uint64_t opening, double units, int exit_bar) {
        const auto row = host.closed_trade(index);
        return row.entry_incarnation == opening && row.qty == units && row.exit_bar_index == exit_bar;
    };
    if (any) {
        require(host.closed_trade_count() == 2 && shown(0, older, 2, 3) && shown(1, newer, 3, 5),
                "ANY did not show each A in full");
    } else {
        require(host.closed_trade_count() == 3 && shown(0, z, 2, 3)
                && shown(1, older, 2, 5) && shown(2, newer, 1, 5),
                "FIFO did not show Z, the older A and one step of the newer A");
    }
    const auto closed = [&](std::size_t index, std::uint64_t opening) {
        const auto& fill = host.fills[index];
        const auto* cuts = std::get_if<native_order::SelectedExposure>(&fill.scope);
        return cuts && cuts->incarnations.size() == 1 && cuts->incarnations.front() == opening;
    };
    require(closed(2, older) && closed(4, newer), "each close must name the A it actually took");
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view selection = argc > 1 ? argv[1] : "";
    const bool scaling = argc == 1 || selection == "scaling";
    const bool publication = argc == 1 || selection == "publication";
    if (argc > 2 || !(scaling || publication)) return 2;
    try {
        if (publication) boundary_amendment_publication();
        if (scaling) {
            for (const int parked : {500, 1000, 2000})
                for (const int group : {64, 128, 256, 512})
                    exercise(group, parked, false, false, false);
        }
        if (publication) {
            bracket_fill_order(false);
            bracket_fill_order(true);
            close_repeated_entry(false);
            close_repeated_entry(true);
            exercise(128, 1000, true, false, false);
            exercise(128, 1000, true, true, false);
            exercise(128, 1000, true, false, true);
            exercise(64, 500, true, false, true, true, true);
            retained_identity_reference();
            failed_identity_publication();
        }
        if (argc == 1) std::puts("exit groups filled in price order");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}

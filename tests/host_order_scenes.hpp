// SPDX-License-Identifier: Apache-2.0
// A C++ host on the script interface that sends native orders beside its script's calls, and small
// scenes for it. A scene says what the host does at each bar and at each fill. Its log says what
// became of that. Only calls that version 1.16.0 already had are used here.
#pragma once

#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace host_order_scenes {
using namespace pineforge;
namespace no = native_order;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60000;

// Open, high, low and close of each bar.
using Prices = std::vector<std::array<double, 4>>;
inline const Prices steps{{100, 100, 100, 100}, {110, 110, 110, 110}, {120, 120, 120, 120},
                          {130, 130, 130, 130}, {140, 140, 140, 140}, {150, 150, 150, 150}};
// The same opens. Each bar moves by 5 to both sides and ends at its open.
inline const Prices waves{{100, 105, 95, 100}, {110, 115, 105, 110}, {120, 125, 115, 120},
                          {130, 135, 125, 130}, {140, 145, 135, 140}, {150, 155, 145, 150}};
// Down again from 120.
inline const Prices falls{{100, 100, 100, 100}, {110, 110, 110, 110}, {120, 121, 119, 120},
                          {115, 116, 90, 100}, {95, 96, 94, 95}, {95, 96, 94, 95}};
// The same opens as the first. From there a bar goes up by 1 or 2, then down by 6 or 11, and then
// it comes up again.
inline const Prices paths{{100, 100, 100, 100}, {110, 112, 104, 108}, {120, 121, 109, 118},
                          {130, 131, 119, 128}, {140, 141, 129, 138}, {150, 151, 139, 148}};
// Bar 2 goes up to 3, down through 0 to -4 and up again.
inline const Prices past_zero{{4, 4, 4, 4}, {4, 4, 4, 4}, {2, 3, -4, -1}, {-1, -1, -1, -1}};

struct Setup {
    bool any = false, on_close = false, after_fills = false;
    int slippage = 0, limit_ticks = 0; // how many ticks a limit has to be passed by
    double tick = 1;
    bool every_point = false;  // the script calculates at the open, high, low and close of a bar
    bool smaller_bars = false; // five of the prices above are one bar of the chart
    bool prints = false;       // behind the first bar each one comes as four trades
    bool days = false;         // each bar has a day of its own
    bool scaled = false;       // the symbol says how fine its prices are, as every real one does: as fine as its tick
};
inline constexpr Setup fifo{}, any{true}, on_close{false, true}, after_fills{false, false, true};

struct Host;
struct Scene {
    const char* name;
    Setup setup;
    const Prices& prices;
    std::function<void(Host&, int)> at_bar;
    std::string expected;
    std::function<void(Host&, const std::string&)> at_fill = {};
    std::vector<double> chart_opens = {}; // of the chart's bars, where the first smaller ones open elsewhere
    std::vector<double> chart_closes = {}; // of the same bars, where the last smaller ones close elsewhere
};

// What the log says:
//   2 own 1/0@120          on bar 2 the order `own` closes 1 and opens 0 at 120
//   own nothing            it had nothing to close at its turn
//   own gone               the position or the order that it was sent for has ended
//   lists a own            these orders wait
//   holds 4                the position at the end
//   1 a 110>120 own 2=10   one unit of `a` from 110 to 120, closed by `own` on bar 2, earns 10
// The script's closes have no name of their own. They are `close` here.
struct Host final : source::PineStrategyHost {
    const Scene& scene;
    std::map<std::string, no::RequestHandle> sent, opened;
    std::optional<no::CohortHandle> cohort;
    std::set<std::string> names;
    std::ostringstream log;
    bool replying = false;
    // A script reads these of its closed trades. A scene can ask for them as well.
    using source::PineStrategyHost::closed_trade_entry_bar_index;
    using source::PineStrategyHost::closed_trade_entry_time;
    using source::PineStrategyHost::closed_trade_exit_bar_index;
    using source::PineStrategyHost::closed_trade_exit_time;

    explicit Host(const Scene& played) : scene(played) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.pyramiding = 5;
        config.close_entries_rule_any = scene.setup.any;
        config.process_orders_on_close = scene.setup.on_close;
        config.calc_on_order_fills = scene.setup.after_fills;
        config.slippage = scene.setup.slippage;
        config.backtest_fill_limits_assumption = scene.setup.limit_ticks;
        config.calc_on_every_history_tick = scene.setup.every_point;
        if (scene.setup.every_point) config.varip_storage = source::PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
        set_syminfo_mintick(scene.setup.tick);
        set_syminfo_metadata("qty_step", 1);
        if (scene.setup.scaled) {
            set_syminfo_metadata("pricescale", 1 / scene.setup.tick);
            set_syminfo_metadata("minmove", 1);
        }
        fixture_retain_all_events();
    }

    template<class... Words> void note(const Words&... words) {
        if (!log.str().empty()) log << ", ";
        (log << ... << words);
    }
    std::string name(const std::string& label) const { return names.count(label) ? label : "close"; }

    // The script's calls. The members of a group end one another.
    void enter(const char* id, double units, double limit = none, double stop = none, const char* group = "") {
        names.insert(id);
        strategy_entry(id, units > 0, limit, stop, units > 0 ? units : -units, "", group, *group ? 1 : 0);
    }
    void leave(const char* id, const char* entry, double limit, double stop) {
        names.insert(id);
        strategy_exit(id, entry, limit, stop);
    }

    // The host's own.
    static no::Request order(no::OrderIntent intent, no::Trigger trigger = no::Market{}) {
        no::Request request;
        request.intent = std::move(intent);
        request.trigger = std::move(trigger);
        return request;
    }
    static no::Request reduce(double units, no::Trigger trigger = no::Market{}) {
        return order(no::Reduce{no::ExplicitUnits{units}}, std::move(trigger));
    }
    static no::Request part(double of_position, no::Trigger trigger = no::Market{}) {
        return order(no::Reduce{no::ScopeFraction{of_position}}, std::move(trigger));
    }
    static no::Request flatten(no::Trigger trigger = no::Market{}) {
        return order(no::Flatten{}, std::move(trigger));
    }
    // Those of two cohorts reach each other, those of one don't.
    static no::Request in_group(no::Request request, std::int64_t cohort,
                                no::GroupEffect effect = no::GroupEffect::Cancel) {
        request.group = no::Member{7, cohort, effect};
        return request;
    }
    // Its level lies so far from the price of its parent's fill.
    static no::Request from_fill(no::Request request, double offset, bool in_ticks = false,
                                 no::NativeAnchorRounding rounding = no::NativeAnchorRounding::Raw) {
        request.anchor = no::FromOwnerFill{offset, in_ticks, rounding};
        return request;
    }
    void send(const char* label, no::Request request) {
        names.insert(label);
        request.label = label;
        const auto answer = submit(request);
        if (answer.handle) sent[label] = *answer.handle;
        else note(label, " rejected");
    }
    void resend(const char* label, no::Request request, no::ReplaceOptions options = {}) {
        request.label = label;
        const auto answer = replace(sent[label], request, options);
        if (answer.successor) sent[label] = *answer.successor;
        else note(label, " not replaced");
    }
    void at_once(const char* label) {
        const auto result = execute_current({sent[label], NativeCurrentPriceRule::AsPresented});
        if (std::holds_alternative<NativeCurrentRefusal>(result)) note(label, " not executed");
    }
    // For the lot that the order `label` has opened, or for the fill of a script's order.
    no::Request of_lot(const char* label, no::Request request) {
        request.owner = no::BindOpening{opened[label], position_cycle_seq_};
        return request;
    }
    no::Request after(const char* label, no::Request request) {
        for (const auto& row : native_working_requests())
            if (row.definition->request.label == label)
                request.owner = no::WaitForApplied{row.definition->handle};
        if (!std::holds_alternative<no::WaitForApplied>(request.owner)) note("no order ", label);
        return request;
    }
    // The same, but it doesn't see the price of that fill.
    no::Request behind(const char* label, no::Request request) {
        request = after(label, std::move(request));
        std::get<no::WaitForApplied>(request.owner).first_match = no::NativeArmFirstMatch::AfterArmPrint;
        return request;
    }
    // It closes from all that is held, not from its parent's lot.
    no::Request after_for_all(const char* label, no::Request request) {
        request = after(label, std::move(request));
        std::get<no::WaitForApplied>(request.owner).scope = no::NativeArmScope::Book;
        return request;
    }
    // An order whose lot joins the scene's cohort, a purchase of one unit, and a close of all that this cohort holds.
    void for_cohort(const char* label, no::Request request) {
        if (!cohort) cohort = cohort_open();
        send(label, std::move(request));
        cohort_add(*cohort, sent[label]);
    }
    void buy_for_cohort(const char* label, no::Trigger trigger = no::Market{}) {
        for_cohort(label, order(no::Transact{1}, std::move(trigger)));
    }
    no::Request of_cohort(no::Trigger trigger = no::Market{}) {
        if (!cohort) cohort = cohort_open();
        auto request = order(no::HostSized{no::HostSizedKind::Close, std::nullopt}, std::move(trigger));
        request.owner = no::BindCohort{*cohort};
        return request;
    }
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = PineStrategyHost::resolve_execution_terms(facts);
        if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
    void list() {
        std::string rows;
        for (const auto& row : native_working_requests()) rows += ' ' + row.definition->request.label;
        note("lists", rows.empty() ? " nothing" : rows);
    }

    void on_source_bar(const Bar&) override { scene.at_bar(*this, pine_bar_index()); }
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        const auto label = fill.request().label;
        note(fill.interval_index(), ' ', name(label), ' ', fill.closed_units, '/', fill.opened_units + 0.0,
             '@', fill.resolved_price);
        if (fill.opened_units != 0) opened[label] = fill.handle();
        if (!scene.at_fill || std::exchange(replying, true)) return;
        scene.at_fill(*this, label);
        replying = false;
    }

    // How the host's own orders ended that didn't trade.
    template<class Event> void end(const Event&) {}
    void end(const no::NoEffectEvent& e) { end(e.request().label, "nothing"); }
    void end(const no::MatchRejectedEvent& e) { end(e.request().label, "refused"); }
    void end(const no::CancelledEvent& e) {
        end(e.request().label, e.reason == no::CancelReason::OwnerGone ? "gone"
                               : e.reason == no::CancelReason::Group ? "out of its group" : "cancelled");
    }
    void end(const std::string& label, const char* how) {
        if (sent.count(label)) note(label, ' ', how);
    }

    // The nearer of a bar's extremes comes first.
    void feed_trades(const std::vector<Bar>& bars) {
        bool fed = stream_begin(bars.data(), 1, "1", "1");
        std::uint64_t number = 0;
        for (std::size_t i = 1; i < bars.size(); ++i) {
            const Bar& bar = bars[i];
            const bool falls = bar.open - bar.low <= bar.high - bar.open;
            std::int64_t behind = 0;
            for (const double price : {bar.open, falls ? bar.low : bar.high, falls ? bar.high : bar.low, bar.close}) {
                ++number;
                ++behind;
                fed = fed && stream_push_tick({bar.timestamp + behind, number, price, 1});
            }
        }
        if (!fed || !stream_end()) note("not fed");
    }

    std::string play() {
        const std::size_t wide = scene.setup.smaller_bars ? 5 : 1;
        const std::int64_t first = minute * static_cast<std::int64_t>(wide); // when the first bar opens
        const std::int64_t apart = scene.setup.days ? 1440 * minute : minute;
        std::vector<Bar> bars;
        for (const auto& p : scene.prices)
            bars.push_back({p[0], p[1], p[2], p[3], 1, first + apart * static_cast<std::int64_t>(bars.size())});
        std::vector<Bar> chart;
        for (const double open : scene.chart_opens) {
            Bar whole = bars[chart.size() * wide];
            for (std::size_t i = 0; i < wide; ++i) {
                const Bar& piece = bars[chart.size() * wide + i];
                whole = {open, std::max({whole.high, piece.high, open}), std::min({whole.low, piece.low, open}),
                         piece.close, whole.volume, whole.timestamp};
            }
            if (chart.size() < scene.chart_closes.size()) {
                whole.close = scene.chart_closes[chart.size()];
                whole.high = std::max(whole.high, whole.close);
                whole.low = std::min(whole.low, whole.close);
            }
            chart.push_back(whole);
        }
        if (!chart.empty() && !set_chart_bars(chart.data(), static_cast<int>(chart.size()))) note("no chart");
        if (scene.setup.prints) feed_trades(bars);
        else run(bars.data(), static_cast<int>(bars.size()), "1", std::to_string(wide), wide > 1);
        for (const auto& row : native_events(0))
            if (row.command) std::visit([this](const auto& event) { end(event); }, *row.command);
        note("holds ", signed_position_size() + 0.0);
        for (std::size_t i = 0; i < closed_trade_count(); ++i) {
            const Trade trade = closed_trade(i);
            note(trade.is_long ? trade.qty : -trade.qty, ' ', trade.entry_id, ' ', trade.entry_price, '>',
                 trade.exit_price, ' ', name(trade.exit_id), ' ',
                 (trade.exit_time - first) / (apart * static_cast<std::int64_t>(wide)), '=', trade.pnl + 0.0);
        }
        if (!last_error().empty()) note("error: ", last_error());
        return log.str();
    }
};

// Plays them all and says which ones came out otherwise.
inline int play(const std::vector<Scene>& scenes) {
    std::size_t failed = 0;
    for (const auto& scene : scenes) {
        Host host(scene);
        const auto got = host.play();
        if (got == scene.expected) continue;
        ++failed;
        std::cerr << "FAIL " << scene.name << "\n  got:  " << got << "\n  want: " << scene.expected << '\n';
    }
    std::cout << scenes.size() - failed << " of " << scenes.size() << " scenes\n";
    return failed ? 1 : 0;
}
} // namespace host_order_scenes

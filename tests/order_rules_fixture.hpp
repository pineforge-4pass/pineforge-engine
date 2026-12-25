#pragma once
// A script and a C++ program that send the same orders at the same closes. The program takes over
// the whole run spec of the script's run. Two things aren't in that spec, because a script's run asks
// for them on its own: the margins and the risk limits. The program names them in its spec.
#include "native_current_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace order_rules_test {
using namespace r4_test;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60000;

// Closes so many units of an entry's lot, or of all that is held where it names no entry. Without units
// it closes the whole of that.
struct Exit {
    std::string name, entry;
    double units = 0;
    double limit = none, stop = none;
    // From `start` on a stop follows the best price, so many ticks behind it.
    double start = none, ticks = none;
    int group = 0; // where a fill of another member takes its units off this one
};

// What a test sends, in words that both have. Units that sell are below 0.
struct Sender {
    virtual ~Sender() = default;
    virtual double held() const = 0;
    // One order waits under a name. The same call again leaves it alone, and another one changes it. In a
    // group a fill takes its units off the others (`lowers`), or the order that is filled ends them.
    virtual void order(const std::string& name, double units, double limit = none, double stop = none,
                       int group = 0, bool lowers = false) = 0;
    // Where the orders of a group end each other, the others go with it.
    virtual void cancel(const std::string& name) = 0;
    virtual void cancel_all() = 0;
    virtual void enter(const std::string& name, double units, double limit, double stop) = 0;
    // Sent with its entry it waits for that. Called again it moves its stop while that one waits, and a trail
    // with another distance goes on. One that a limit has left without units can get them at this call.
    virtual void exit(const Exit& call) = 0;
    virtual void close_all() = 0;
    // A close at market for the lots of a roster that has none. It waits, and nobody else may feel it. A
    // script has no word for it.
    virtual void close_nothing() {}

    void trail(double start, double ticks) { exit({"exit", "", 0, none, none, start, ticks}); }
    // An order at a limit, and a stop that closes what it opens.
    void guarded(const std::string& name, double units, double limit, double stop) {
        order(name, units, limit);
        exit({"exit", name, 0, none, stop});
    }
};

// Called at the close of each bar, from bar 0 on, and with calc_on_order_fills behind the fills of a
// stop, too. Each run has a copy of its own.
using Calls = std::function<void(Sender&, int bar)>;

struct Setting {
    Setting() { config.margin_long = config.margin_short = 0; }

    source::PineStrategyConfig config; // the margins in percent; 0 asks for none
    std::optional<NativeRiskLimits> risk;
    double tick = 1;
    double move = 0;         // the tick in whole price steps, or 0: the symbol gives only its tick
    const char* chart = "1"; // the bars of the calculation; those of the input have one minute
    // The chart's bars where they open or close at another price than their minutes. A script has them
    // beside its input. A program is fed with them and finds the minutes in its path.
    std::vector<Bar> own = {};
};

class Script final : public source::PineStrategyHost {
public:
    Script(const Setting& setting, const Calls& calls) : risk_(setting.risk), calls_(calls) {
        attach_pine_execution_adapter();
        configure_pine_strategy(setting.config);
        set_syminfo_string("tickerid", "TEST:RULES");
        set_syminfo_mintick(setting.tick);
        set_syminfo_metadata("qty_step", 1);
        if (!setting.own.empty()) CHECK(set_chart_bars(setting.own.data(), int(setting.own.size())));
        if (setting.move == 0) return;
        set_syminfo_metadata("pricescale", setting.move / setting.tick);
        set_syminfo_metadata("minmove", setting.move);
    }

    void on_source_bar(const Bar&) override {
        if (risk_ && risk_->max_drawdown)
            set_pine_risk_max_drawdown(risk_->max_drawdown->value, risk_->max_drawdown->percent);
        if (risk_ && risk_->max_intraday_loss)
            set_pine_risk_max_intraday_loss(risk_->max_intraday_loss->value, risk_->max_intraday_loss->percent);
        if (risk_ && risk_->max_consecutive_loss_days)
            set_pine_risk_max_cons_loss_days(int(*risk_->max_consecutive_loss_days));
        if (risk_ && risk_->max_fills_per_day)
            set_pine_risk_max_intraday_filled_orders(int(*risk_->max_fills_per_day));
        Voice voice(*this);
        calls_(voice, pine_bar_index());
    }

private:
    struct Voice final : Sender {
        explicit Voice(Script& script) : host(script) {}
        double held() const override { return host.physical_position().signed_units; }
        void order(const std::string& name, double units, double limit, double stop, int group,
                   bool lowers) override {
            constexpr int ends = 1, reduces = 2;
            if (!group) host.strategy_order(name, units > 0, std::abs(units), limit, stop);
            else host.strategy_order(name, units > 0, std::abs(units), limit, stop,
                                     "group" + std::to_string(group), lowers ? reduces : ends);
        }
        void cancel(const std::string& name) override { host.strategy_cancel(name); }
        void cancel_all() override { host.strategy_cancel_all(); }
        void enter(const std::string& name, double units, double limit, double stop) override {
            host.strategy_entry(name, units > 0, limit, stop, std::abs(units));
        }
        void exit(const Exit& call) override {
            host.strategy_exit(call.name, call.entry, call.limit, call.stop, none, call.ticks, call.start, none,
                               "", call.units > 0 ? call.units : none,
                               call.group ? "group" + std::to_string(call.group) : std::string());
        }
        void close_all() override { host.strategy_close_all(); }
        Script& host;
    };

    std::optional<NativeRiskLimits> risk_;
    Calls calls_;
};

class Program : public NativeStrategyHost {
public:
    explicit Program(const Calls& calls) : calls_(calls) {}

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override { send(context); }

    // An order at market trades at the next opening at the latest. This counts those that wait still.
    int left_waiting = 0;
    // The orders at market that were sent with nothing held, beside a close that has nothing.
    int beside_nothing = 0;
    // The closes that were sent with an account at 0 or below.
    int poor_closes = 0;

protected:
    void send(const NativeDecisionContext& context) {
        bar_ = context.coordinate.interval_index;
        for (const auto& order : native_working_requests()) {
            const auto sent = at_market_.find(order.definition->handle.incarnation);
            left_waiting += sent != at_market_.end() && sent->second < bar_;
        }
        Voice voice(*this);
        calls_(voice, bar_);
    }

private:
    // What has been sent last under a name, with the prices of that call.
    struct Sent {
        no::RequestHandle handle;
        double limit = none, stop = none;
    };

    // The orders of a script are all one batch. What is refused shows in the trades.
    struct Voice final : Sender {
        explicit Voice(Program& program) : host(program) {}
        double held() const override { return host.physical_position().signed_units; }

        void order(const std::string& name, double units, double limit, double stop, int group,
                   bool lowers) override {
            const auto waits = waiting(name);
            if (waits) {
                const auto* left = std::get_if<no::RemainingProjectionUnits>(&waits->remaining);
                const auto& last = host.sent_[name];
                if (left && left->q == std::abs(units) && same(last.limit, limit) && same(last.stop, stop)) return;
            }
            no::Trigger trigger = no::Market{};
            if (!std::isnan(limit)) trigger = no::Limit{limit};
            if (!std::isnan(stop)) trigger = no::Stop{stop};
            if (!std::isnan(limit) && !std::isnan(stop)) trigger = no::StopLimit{stop, limit};
            no::Request request{no::Transact{units}, name, "", trigger};
            // A script's group is found by its name and its kind.
            const auto effect = lowers ? no::GroupEffect::Reduce : no::GroupEffect::Cancel;
            if (group) request.group = member(2 * group + lowers, effect);
            request.batch = 1;
            const auto handle = waits ? host.replace(waits->definition->handle, request).successor
                                      : host.submit(request).handle;
            if (!handle) return;
            host.sent_[name] = {*handle, limit, stop};
            if (!std::holds_alternative<no::Market>(trigger)) return;
            host.at_market_[handle->incarnation] = host.bar_;
            host.beside_nothing += held() == 0 && waiting("nothing").has_value();
        }

        // A program's cancel names one order alone. It is a call also where there is none.
        void cancel(const std::string& name) override {
            const auto last = host.sent_.find(name);
            const auto waits = waiting(name);
            const auto* group = waits ? waits->definition->request.group_member() : nullptr;
            if (!group || group->effect == no::GroupEffect::Reduce) {
                host.cancel(last != host.sent_.end() ? last->second.handle : no::RequestHandle{});
                return;
            }
            for (const auto& other : host.native_working_requests()) {
                const auto* peer = other.definition->request.group_member();
                if (peer && peer->group == group->group) host.cancel(other.definition->handle);
            }
        }
        void cancel_all() override { host.cancel_all(); }

        void enter(const std::string& name, double units, double limit, double stop) override {
            order(name, units, limit, stop, 0, false);
        }

        void exit(const Exit& call) override {
            no::Request request;
            request.label = call.name;
            request.batch = 1;
            request.intent = no::Flatten{};
            double units = call.units;
            if (const auto entry = waiting(call.entry)) {
                request.owner = no::WaitForApplied{entry->definition->handle};
                request.intent = no::Reduce{no::OwnerOpenedUnits{}};
            } else if (const auto lot = lot_of(call.entry)) {
                // Like a script's exit it names its lot, and so it has the side of that from its call on.
                request.owner = no::BindOpening{host.sent_[call.entry].handle, lot->cycle};
                if (!(units > 0)) units = std::abs(lot->signed_units);
            } else if (!call.entry.empty()) {
                return;
            }
            if (units > 0) request.intent = no::Reduce{no::ExplicitUnits{units}};
            // An order for each of its prices, and one that is filled ends the others.
            const int prices = !std::isnan(call.stop) + !std::isnan(call.limit) + !std::isnan(call.start);
            const auto group = exits + host.sent_.size();
            const auto send = [&](const char* kind, double price, const no::Trigger& trigger) {
                if (std::isnan(price)) return;
                const auto name = call.name + kind;
                const auto last = host.sent_.find(name);
                if (last != host.sent_.end()) {
                    const auto waits = waiting(name);
                    if (!waits) return;
                    const auto* trail = std::get_if<no::Trail>(&trigger);
                    // Is it without units, though its lot is there? Then the call goes out also if it says nothing new.
                    const bool rests = std::holds_alternative<no::BindOpening>(request.owner)
                        && std::holds_alternative<no::RemainingProjectionUnbound>(waits->remaining);
                    if (!same(last->second.stop, price) || (rests && !trail)) {
                        CHECK(host.reprice(last->second.handle, price).successor.has_value());
                        last->second.stop = price;
                        return;
                    }
                    // With the same start and another distance a trail goes on from where it is and keeps its turn
                    // among the trails. One that was sent with its entry names the lot now: nobody can wait for an
                    // order that has traded.
                    const auto& old = waits->definition->request;
                    if (!trail || (!rests && std::get<no::Trail>(old.trigger).offset == trail->offset)) return;
                    auto again = request;
                    again.trigger = trigger;
                    again.group = old.group;
                    no::ReplaceOptions options;
                    options.retain_trigger_state = options.keep_handle = true;
                    const auto moved = host.replace(last->second.handle, again, options);
                    CHECK(moved.successor.has_value());
                    if (moved.successor) last->second.handle = *moved.successor;
                    return;
                }
                request.trigger = trigger;
                if (call.group) request.group = member(2 * call.group + 1, no::GroupEffect::Reduce);
                else if (prices > 1) request.group = member(group, no::GroupEffect::Cancel);
                if (const auto handle = host.submit(request).handle) host.sent_[name] = {*handle, none, price};
            };
            send(" stop", call.stop, no::Stop{call.stop});
            send(" limit", call.limit, no::Limit{call.limit});
            send(" trail", call.start, no::Trail{call.ticks * host.native_state().spec->price_tick, call.start});
        }

        // A script's close keeps the units of its call. Where another order has ended some of them before its
        // turn, it opens the other side with the rest, and nobody asks it for money. A market order does the same
        // while the account is above 0. Else it would be refused, so a close goes out there, and that never opens.
        void close_all() override {
            const auto here = host.current_execution_point();
            const bool poor = here && host.native_marked_equity(here->price) <= 0;
            no::Request request{no::Transact{-held()}, "close", ""};
            if (poor) request.intent = no::Reduce{no::ExplicitUnits{std::abs(held())}};
            request.batch = 1;
            if (const auto handle = host.submit(request).handle) host.at_market_[handle->incarnation] = host.bar_;
            host.poor_closes += poor;
        }

        void close_nothing() override {
            no::Request request{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "nothing", ""};
            request.owner = no::BindCohort{host.cohort_open()};
            request.batch = 1;
            if (const auto handle = host.submit(request).handle) host.sent_["nothing"] = {*handle, none, none};
        }

        static bool same(double one, double other) {
            return one == other || (std::isnan(one) && std::isnan(other));
        }
        std::optional<NativeWorkingRequest> waiting(const std::string& name) const {
            const auto last = host.sent_.find(name);
            if (last == host.sent_.end()) return {};
            return host.native_working_request(last->second.handle);
        }
        // The lot that the order under this name has opened.
        std::optional<NativeOpenLot> lot_of(const std::string& name) const {
            const auto last = host.sent_.find(name);
            if (last == host.sent_.end()) return {};
            for (const auto& lot : host.native_open_lots(none))
                if (lot.entry_incarnation == last->second.handle.incarnation) return lot;
            return {};
        }
        // Members of one cohort leave each other alone, so each order has a cohort of its own.
        no::Member member(std::uint64_t group, no::GroupEffect effect) const {
            return {group, ++host.cohort_, effect};
        }

        static constexpr std::uint64_t exits = 1000; // the groups from here on are those of an exit each
        Program& host;
    };

    Calls calls_;
    std::map<std::string, Sent> sent_;
    std::map<std::uint64_t, int> at_market_; // the bar in which each was sent
    std::int64_t cohort_ = 0;
    int bar_ = -1;
};

// Sends what a script with calc_on_order_fills sends behind its fills. At a price on the way of a bar it does so as
// it hears of them, once for all, and at an opening in its calculation. What fills on the way to the close shares
// the closing calculation, as in a script.
class Answering final : public Program {
public:
    using Program::Program;

    void on_native_applied(const no::ExecutionAppliedEvent&, const NativeDecisionContext& context) override {
        const auto phase = context.coordinate.path_phase;
        const bool turns = phase == NativePathPhase::High || phase == NativePathPhase::Low
            || (phase == NativePathPhase::Close && !context.is_terminal_sub_bar);
        if (!turns || std::exchange(answered_, true)) return;
        ++answers;
        send(context);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason, const no::ExecutionAppliedEvent* cause) override {
        const bool answered = std::exchange(answered_, false);
        if (reason != NativeCalculationReason::OrderFill || !answered)
            Program::on_native_recalculate(bar, context, reason, cause);
    }

    int answers = 0;

private:
    bool answered_ = false; // at the price where it stands
};

inline Bar ohlc(double open, double high, double low, double close) { return {open, high, low, close, 1, 0}; }
inline Bar still(double price) { return ohlc(price, price, price, price); }

// Bars of one minute, or of `each`, one behind the other.
inline std::vector<Bar> minutes(std::vector<Bar> bars, int each = 1) {
    for (std::size_t i = 0; i < bars.size(); ++i) bars[i].timestamp = T + std::int64_t(i) * each * minute;
    return bars;
}

// The closed trades, then the open lots: "+2 1:100 3:98" is two units that are bought in bar 1 at 100
// and sold in bar 3 at 98. An open lot ends with its entry.
inline std::string text(const NativeStrategyHost& host) {
    std::string all;
    const auto add = [&all](const char* form, auto... values) {
        char part[96];
        std::snprintf(part, sizeof part, form, values...);
        all += part;
    };
    for (int i = 0; i < host.trade_count(); ++i) {
        const Trade trade = host.get_trade(i);
        add("%s%+g %d:%g %d:%g", all.empty() ? "" : ", ", trade.is_long ? trade.qty : -trade.qty,
            trade.entry_bar_index, trade.entry_price + 0., trade.exit_bar_index, trade.exit_price + 0.);
    }
    for (const auto& lot : host.native_open_lots(none))
        add("%s%+g %d:%g", all.empty() ? "" : ", ", lot.signed_units, lot.entry_bar_index, lot.entry_price + 0.);
    return all;
}

inline void run_script(Script& script, const Setting& setting, const std::vector<Bar>& bars) {
    const std::string chart = setting.chart;
    script.run(bars.data(), int(bars.size()), "1", chart, chart != "1");
    if (!script.last_error().empty()) std::printf(" the script: %s\n", script.last_error().c_str());
    CHECK(script.last_error().empty() && script.last_run_status() == 0);
}

// The spec that a finished script's run had, for a program that is to trade like it.
inline NativeRunSpec taken_over(const Script& script, const Setting& setting, const std::vector<Bar>& bars) {
    const auto* spec = script.native_state().spec;
    REQUIRE(spec);
    NativeRunSpec taken = *spec;
    // Only the calendar gives a bar of the chart a length, and with it the minutes that lie in it. Under
    // the labels of a script's feed the program would find none and walk the bar's own four prices.
    if (!setting.own.empty()) taken.slot_label_policy = NativeSlotLabelPolicy::Canonical;
    // A script's run reads its smaller bars from its input while it runs.
    if (auto* path = taken.intrabar.lower()) path->bars = bars;
    if (!setting.own.empty()) taken.input_tf = taken.script_tf;
    const double longs = setting.config.margin_long / 100, shorts = setting.config.margin_short / 100;
    // A side without a margin names 0 for both its fractions.
    if (longs != 0 || shorts != 0) taken.margin = NativeMarginModel{longs, shorts, longs, shorts, 4, false};
    taken.risk = setting.risk;
    return taken;
}

inline void run_program(Program& program, const NativeRunSpec& spec, const std::vector<Bar>& bars) {
    REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
    program.run(bars.data(), int(bars.size()));
    if (!program.last_error().empty()) std::printf(" the program: %s\n", program.last_error().c_str());
    CHECK(program.last_error().empty() && program.native_state().kind == NativeLifecycleKind::Completed);
}

}  // namespace order_rules_test

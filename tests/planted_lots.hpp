#pragma once
// A fill no order asked for. The test names its units, price, fee, time and
// opening number, and picks the lots itself: oldest first, in whole steps of
// 0.00000001. An account with the same lots books it, then the settlement of a
// run writes it down, and a run's order machine is told of the lots it did not
// trade.
#include "../src/engine_settlement_stage.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../src/order_account_turn.hpp"

#include <pineforge/execution_reverse_to.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace planted {

using namespace pineforge;
using Steps = order_machine::Steps;

// Names a private member for a test: access is not checked in a template
// that is instantiated by hand.
template<class Tag, auto Member>
struct Reach {
    friend auto reach(Tag) { return Member; }
};
struct Machine { friend auto reach(Machine); };
struct ResetBook { friend auto reach(ResetBook); };
struct Money { friend auto reach(Money); };
struct LeaveRosters { friend auto reach(LeaveRosters); };
struct Rosters { friend auto reach(Rosters); };
struct JoinRosters { friend auto reach(JoinRosters); };
struct Spared { friend auto reach(Spared); };
struct ScriptHash { friend auto reach(ScriptHash); };
struct Uneven { friend auto reach(Uneven); };
template struct Reach<Machine, &NativeOrderLink::machine_>;
template struct Reach<ResetBook, &order_machine::Machine::reset_book>;
template struct Reach<Money, &NativeOrderLink::account_>;
template struct Reach<LeaveRosters, &NativeOrderLink::leave_rosters>;
template struct Reach<Rosters, &NativeOrderLink::rosters_>;
template struct Reach<JoinRosters, &NativeOrderLink::join_rosters>;
template struct Reach<Spared, &NativeOrderLink::spared_>;
template struct Reach<ScriptHash, &NativeExecutionConsumer::finish_script_hash>;
template struct Reach<Uneven, &NativeExecutionConsumer::uneven_lots_>;

// What the fill does. A transaction spends opposite lots before it opens; a
// turn closes every lot and opens its target.
struct Action {
    bool all = false;
    bool opens = false;
    double units = 0;

    Action(execution::Flatten) : all(true) {}
    Action(order_action::Reduce cut) : units(cut.units) {}
    Action(order_action::Transact flow) : opens(true), units(flow.signed_units) {}
    Action(execution::ReverseTo target) : all(true), opens(true), units(target.signed_units) {}
    Action(const execution::Action& any)
        : Action(std::visit([](const auto& one) { return Action(one); }, any)) {}
};

inline const order_action::SizeStep& unit() {
    static const order_action::SizeStep step{order_action::quantity_unit};
    return step;
}

inline Steps count(double units) {
    return order_machine::counted_size(units, unit()).steps.value_or(std::numeric_limits<Steps>::max());
}

// The lots that stay keep their tickets and claims. New ones come last.
inline void tell(NativeOrderLink& link, const pineforge::detail::OpenLots& lots, PositionSide side,
                 double gains = 0, double losses = 0) {
    auto& machine = link.*reach(Machine{});
    auto& account = link.*reach(Money{});
    auto book = machine.state();
    auto money = account.state();
    money.gain = gains;
    money.loss = -losses;
    money.fees.reset(); // those of the lots below
    std::size_t kept = 0;
    for (std::size_t i = 0; i < book.lots.size(); ++i) {
        const auto& lot = book.lots[i];
        const auto opening = lot.id.number();
        if (kept == lots.size() || opening != lots[kept].entry_incarnation) {
            (link.*reach(LeaveRosters{}))(opening);
            book.forget(lot);
            continue;
        }
        if (i != kept) {
            book.lots[kept] = std::move(book.lots[i]);
            money.lots[kept] = money.lots[i];
        }
        ++kept;
    }
    book.lots.resize(kept);
    money.lots.resize(kept);
    for (std::size_t i = kept; i < lots.size(); ++i) {
        const auto& source = lots[i];
        const auto ticket = ++book.tail;
        book.lots.push_back({ticket, order_machine::Name(source.entry_incarnation), 0, 0, source.price, {}});
        money.lots.push_back({ticket, 0, source.price, source.entry_commission(account.arithmetic())});
        (link.*reach(JoinRosters{}))(source.entry_incarnation);
    }
    for (std::size_t i = 0; i < lots.size(); ++i) {
        auto& lot = book.lots[i];
        const Steps size = order_machine::whole_step_size(lots[i].qty, unit()).steps.value();
        if (i >= kept) lot.size = size;
        lot.steps = money.lots[i].steps = side == PositionSide::SHORT ? -size : size;
    }
    machine.restore(std::move(book));
    (machine.*reach(ResetBook{}))(); // the book as the orders sent will leave it: these lots
    account.restore(std::move(money));
    if (!(link.*reach(Rosters{})).empty()) machine.rest_closes();
    (link.*reach(Spared{})).reset();
}

// Names the protected parts of an engine. No object of it is ever made.
struct Engine : BacktestEngine {
    using Stage = NativeSettlementStage;
    // What an account has booked for the cuts of a fill.
    using Rows = order_machine::CutRows<order_machine::Account::Posted>;
    // The openings a close may spend. None named: the whole book.
    using Only = std::vector<std::uint64_t>;

    static Stage cuts(const BacktestEngine& engine, const Action& action, const execution::Fill& fill,
                      double fx, const Only& only = {}) {
        const pineforge::detail::LotBook& lots = engine.*&Engine::pyramid_entries_;
        const auto side = engine.*&Engine::position_side_;
        const auto named = [&](const PyramidEntry& lot) {
            return only.empty() || std::find(only.begin(), only.end(), lot.entry_incarnation) != only.end();
        };
        Steps held = 0;
        for (const auto& lot : lots)
            if (named(lot)) held += count(lot.qty);
        const bool against = side != PositionSide::FLAT && (side == PositionSide::LONG) != (action.units > 0);
        const Steps wish = count(std::abs(action.units));
        const Steps closing = action.all ? held : !action.opens || against ? std::min(wish, held) : 0;
        const Steps opening = !action.opens ? 0 : action.all ? wish : wish - closing;

        Stage stage;
        stage.fx = fx;
        stage.was_long = side == PositionSide::LONG;
        stage.incoming = action.units < 0 ? PositionSide::SHORT : PositionSide::LONG;
        stage.closes = closing != 0;
        // A count reads as the engine's run reads it.
        const order_action::SizeStep step{order_action::quantity_unit, (engine.*&Engine::arithmetic)()};
        stage.closed = order_machine::book_units(closing, step);
        stage.opening = order_machine::book_units(opening, step);
        if (!closing && !opening) {
            stage.phase = Stage::Phase::NoEffect;
            return stage;
        }
        stage.prepare(engine, lots.size());
        Steps due = closing;
        for (std::size_t i = 0; i < lots.size(); ++i) {
            const Steps size = count(lots[i].qty);
            const Steps cut = named(lots[i]) ? std::min(size, due) : 0;
            if (!cut) continue;
            due -= cut;
            stage.closing_indices.push_back(i);
            stage.closing_quantities.push_back(
                cut == size ? lots[i].qty : order_machine::book_units(cut, step));
            auto left = detail::StagedLot::capture(i, lots[i]);
            left.reduce(order_machine::book_units(size - cut, step));
            stage.cut_lots.push_back(left);
            stage.rests += cut != size;
        }
        stage.untouched = lots.size() - stage.cut_lots.size();
        (engine.*&Engine::finish_native_settlement_stage)(stage, fill, step);
        // No account has booked this fill, so the fees of the lots behind it are added up here.
        stage.each_survivor(lots, [&](std::size_t i, double, double units) {
            stage.after_fees += lots[i].entry_fee(units, step.arithmetic());
        });
        stage.after_fees += order_action::commission_share(stage.ticket, stage.opening);
        return stage;
    }

    // A run's account books the cuts of a fill before the engine settles it. Here an account
    // that has the engine's lots does, for this one fill. The stage borrows its rows.
    static void book(const BacktestEngine& engine, Stage& stage, const execution::Fill& fill, Rows& rows) {
        if (stage.phase != Stage::Phase::Ready || !stage.closes) return;
        const pineforge::detail::LotBook& lots = engine.*&Engine::pyramid_entries_;
        const auto how = (engine.*&Engine::arithmetic)();
        const order_action::SizeStep step{order_action::quantity_unit, how};
        // The ticket is worked out already. It is one sum for the whole fill.
        order_machine::Terms terms;
        terms.point_value = (engine.*&Engine::syminfo_).pointvalue;
        terms.fee_kind = order_machine::Terms::PerOrder;
        terms.fee = stage.ticket.amount;
        terms.looks_after_each_lot = false;
        terms.arithmetic = how;
        order_machine::Account account(order_machine::Market{step}, terms);
        account.rate(stage.fx);
        order_machine::Account::State held;
        for (std::size_t i = 0; i < lots.size(); ++i) {
            const Steps size = count(lots[i].qty);
            held.lots.push_back({i + 1, stage.was_long ? size : -size, lots[i].price,
                                 lots[i].entry_commission(how)});
        }
        if ((engine.*&Engine::losses_hold_open_fees)()) held.fees = engine.*&Engine::open_entry_fee_total_;
        account.restore(std::move(held));

        order_machine::Cuts taken;
        Steps closed = 0;
        for (std::size_t i = 0; i < stage.closing_indices.size(); ++i) {
            const auto at = stage.closing_indices[i];
            const Steps size = count(stage.closing_quantities[i]);
            taken.push_back({at + 1, size, at});
            closed += size;
        }
        const Steps opened = count(stage.opening);
        order_machine::AccountTurn::post(account,
            {1, stage.was_long ? closed : -closed, fill.price, false, 0, closed + opened, taken, opened},
            0, step, &rows);
        stage.booked_cuts = &rows;
    }

    static double rate(const BacktestEngine& engine, const std::optional<double>& fx) {
        return fx ? *fx : (engine.*&Engine::active_account_currency_fx)();
    }

    static execution::SettlementInspection inspect(const BacktestEngine& engine, const Action& action,
                                                   const execution::Fill& fill, const Only& only = {}) {
        return cuts(engine, action, fill, rate(engine, {}), only).inspect(engine, fill);
    }

    static execution::AccountEffectProjection project(const BacktestEngine& engine, const Action& action,
                                                      const execution::Fill& fill, const Only& only = {}) {
        const auto stage = cuts(engine, action, fill, rate(engine, {}), only);
        return (engine.*&Engine::project_native_settlement_stage)(stage, fill);
    }

    static execution::Result settle(BacktestEngine& engine, const Action& action, const execution::Fill& fill,
                                    const execution::PhysicalExecutionContext& context, const Only& only = {}) {
        auto stage = cuts(engine, action, fill, rate(engine, context.account_fx), only);
        Rows rows;
        book(engine, stage, fill, rows);
        const auto result = (engine.*&Engine::commit_native_settlement_stage)(stage, fill, context);
        if (result.status == execution::Status::Applied) tell(engine);
        return result;
    }

    // A run's order machine and account, after the engine's book has moved. A planted lot can
    // have any size, so the next fill reads the lots.
    static void tell(BacktestEngine& engine) {
        const auto* link = NativeExecutionConsumer::settlement_book(engine);
        if (!link) return;
        auto& consumer = NativeExecutionConsumer::bound(engine);
        (consumer.*reach(ScriptHash{}))();
        consumer.*reach(Uneven{}) = true;
        // Without ten digits the account keeps one sum of all results, as the engine's net does.
        const bool plain = (engine.*&Engine::arithmetic)() == order_action::Arithmetic::Plain;
        planted::tell(const_cast<NativeOrderLink&>(*link), engine.*&Engine::pyramid_entries_,
                      engine.*&Engine::position_side_,
                      plain ? engine.*&Engine::net_profit_sum_ : engine.*&Engine::gross_profit_sum_,
                      plain ? 0.0 : engine.*&Engine::gross_loss_sum_);
    }
};

inline execution::SettlementInspection inspect(const BacktestEngine& engine, const Action& action,
                                               const execution::Fill& fill, const Engine::Only& only = {}) {
    return Engine::inspect(engine, action, fill, only);
}

inline execution::AccountEffectProjection project(const BacktestEngine& engine, const Action& action,
                                                  const execution::Fill& fill, const Engine::Only& only = {}) {
    return Engine::project(engine, action, fill, only);
}

inline execution::Result settle(BacktestEngine& engine, const Action& action, const execution::Fill& fill,
                                const execution::PhysicalExecutionContext& context,
                                const Engine::Only& only = {}) {
    return Engine::settle(engine, action, fill, context, only);
}

} // namespace planted

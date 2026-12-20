// Equal runs must hash equally, and each retained field must affect the hash.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

using namespace pineforge;

namespace {

int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

class Probe final : public pineforge::source::PineStrategyHost {
public:
    explicit Probe(bool extra) : extra_(extra) {
        initial_capital_ = 10'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 2;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true);
        if (extra_ && bar_index_ == 1) {
            const double missing = std::numeric_limits<double>::quiet_NaN();
            strategy_entry("A", true, missing, missing, 1.0);
        }
    }

    void check_receipts() {
        using namespace broker;
        const OpeningOwner owner{position_cycle_seq_, 17, 19, 2, 120000};
        const auto opening = [&](OpeningReceipt receipt) {
            opening_obligations_.replace(receipt);
            return broker_state_hash();
        };
        const auto base = opening(OpeningReceipt::check(owner, 102));
        opening_obligations_.invalidate();
        CHECK(broker_state_hash() != base);
        CHECK(opening(OpeningReceipt::exempt(owner, 102)) != base);
        CHECK(opening(OpeningReceipt::check(owner, 103)) != base);
        CHECK(opening(OpeningReceipt::check(owner, 102, OpeningContinuation::RemainingAdversePath)) != base);
        const auto change_owner = [&](auto member) {
            auto other = owner;
            ++(other.*member);
            return opening(OpeningReceipt::check(other, 102)) != base;
        };
        CHECK(change_owner(&OpeningOwner::positionCycle));
        CHECK(change_owner(&OpeningOwner::producerFill));
        CHECK(change_owner(&OpeningOwner::orderIncarnation));
        CHECK(change_owner(&OpeningOwner::barIndex));
        CHECK(change_owner(&OpeningOwner::timestamp));
        opening_obligations_.invalidate();

        auto& due = BacktestEngine::position_close_obligation_;
        const auto empty = broker_state_hash();
        const auto scheduled = [&](PositionCloseRequest request) {
            due.schedule(request);
            return broker_state_hash();
        };
        const auto pending = scheduled({1, 31, 3, "exit"});
        CHECK(pending != empty);
        CHECK(scheduled({2, 31, 3, "exit"}) != pending);
        CHECK(scheduled({1, 32, 3, "exit"}) != pending);
        CHECK(scheduled({1, 31, 4, "exit"}) != pending);
        CHECK(scheduled({1, 31, 3, "other"}) != pending);
        due = {};
        CHECK(broker_state_hash() == empty);
    }

    void check_cap() {
        namespace cap = compat::pine;
        auto& policy = adapter_.cap;
        const auto config_hash = [&](cap::CapConfiguration config) {
            policy.restore_replay_configuration(cap::CapAttachment::LegacySource, config, 0);
            return broker_state_hash();
        };
        const auto base = config_hash({9, false, false, false});
        CHECK(config_hash({8, false, false, false}) != base);
        CHECK(config_hash({9, true, false, false}) != base);
        CHECK(config_hash({9, false, true, false}) != base);
        CHECK(config_hash({9, false, false, true}) != base);
        policy.restore_replay_configuration(cap::CapAttachment::None, {9}, 0);
        CHECK(broker_state_hash() != base);
        policy.attach();
        policy.reset_run();
        const auto empty = broker_state_hash();
        // Seed the retained receipts on this test host only, after dispatch.
        auto& budget = const_cast<cap::IntradayOrderBudget&>(policy.budget());
        budget.enter_day({41});
        const auto day = broker_state_hash();
        CHECK(day != empty);
        budget.enter_day({42});
        CHECK(broker_state_hash() != day);
        budget.enter_day({41});
        auto& transfer = const_cast<std::optional<cap::CloseQuotaTransfer>&>(budget.transfer());
        transfer = cap::CloseQuotaTransfer{{41}, 9, 3, 23};
        const auto carried = broker_state_hash();
        CHECK(carried != day);
        auto& due = const_cast<std::optional<cap::CloseCause>&>(policy.due_cause());
        due = cap::CloseCause{1, {41}, 9, 3, 23};
        const auto both = broker_state_hash();
        CHECK(both != carried);
        const auto changes = [&](auto& field) {
            ++field;
            const auto changed = broker_state_hash();
            --field;
            return changed != both;
        };
        CHECK(changes(transfer->day.key));
        CHECK(changes(transfer->close_fill));
        CHECK(changes(transfer->source_bar));
        CHECK(changes(transfer->inheritor));
        CHECK(changes(due->action_id));
        CHECK(changes(due->charged_day.key));
        CHECK(changes(due->charged_slots));
        CHECK(changes(due->trigger_bar));
        CHECK(changes(due->trigger_order));
        policy.reset_run();
        CHECK(broker_state_hash() == empty);
    }

    void check_fields() {
        const auto baseline = broker_state_hash();
        const auto vary = [&](auto& field, auto replacement, const char* name) {
            const auto saved = field;
            field = replacement;
            if (broker_state_hash() == baseline) {
                std::fprintf(stderr, "FAIL: broker hash ignores %s\n", name);
                ++failures;
            }
            field = saved;
        };
        CHECK(position_side_ == PositionSide::LONG);
        vary(position_side_, PositionSide::SHORT, "position side");
        vary(fold_exit_trail_peak_, 123.0, "exit excursion peak");
        vary(account_currency_fx_broker_epoch_initialized_,
             !account_currency_fx_broker_epoch_initialized_, "broker FX clock");
#define VARY(field) vary(field, field + 1, #field)
        VARY(position_entry_price_);
        VARY(position_entry_time_);
        VARY(position_qty_);
        VARY(position_entry_count_);
        VARY(position_open_bar_);
        VARY(position_cycle_seq_);
        VARY(next_position_cycle_seq_);
        VARY(net_profit_sum_);
        VARY(gross_profit_sum_);
        VARY(gross_loss_sum_);
        VARY(max_equity_);
        VARY(max_drawdown_);
        VARY(min_equity_);
        VARY(next_order_incarnation_);
        VARY(broker_fill_event_seq_);
        VARY(account_currency_fx_broker_epoch_);
        VARY(account_currency_fx_broker_rate_);
        VARY(win_trades_count_);
        VARY(loss_trades_count_);
        VARY(eventrades_count_);
        VARY(max_runup_);
        VARY(max_contracts_held_all_);
        VARY(max_contracts_held_long_);
        VARY(max_contracts_held_short_);
#undef VARY
        CHECK(broker_state_hash() == baseline);
    }

private:
    bool extra_;
};

}  // namespace

int main() {
    const Bar bars[] = {
        {100, 101, 99, 100, 1, 0},
        {101, 102, 100, 101, 1, 60'000},
        {102, 103, 101, 102, 1, 120'000},
    };
    Probe first(false), second(false), changed(true);
    first.run(bars, 3);
    second.run(bars, 3);
    changed.run(bars, 3);
    CHECK(first.last_error().empty() && second.last_error().empty() && changed.last_error().empty());
    CHECK(first.broker_state_hash() != 0);
    CHECK(first.broker_state_hash() == second.broker_state_hash());
    CHECK(first.broker_state_hash() != changed.broker_state_hash());
    first.check_fields();
    first.check_receipts();
    first.check_cap();
    return failures == 0 ? 0 : 1;
}

#undef CHECK
#undef PineStrategyHost

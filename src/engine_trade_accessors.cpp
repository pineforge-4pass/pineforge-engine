/*
 * engine_trade_accessors.cpp — open-trade introspection methods.
 *
 * Carved out of engine.cpp during the v0.1 file-split (phase 6) so the
 * BacktestEngine implementation becomes navigable. These are the
 * Pine `strategy.opentrades.*` accessors — getters that report stats
 * about the *currently open* pyramid entries (in contrast to
 * `closed_trade_*` accessors which are inline in engine.hpp because
 * they read row values from trades_).
 *
 * The shared lot lookup checks the position and index before a field read.
 */

#include <pineforge/engine.hpp>
#include <pineforge/cache_policy.hpp>
#include "native_execution_consumer.hpp"

namespace pineforge {

double BacktestEngine::calculation_mark(double chart_price) const {
    // A fill reply publishes its own point while the chart retains its close.
    const double price = NativeExecutionConsumer::Unmoved(*this).calculation_price(chart_price);
    return position_mark(price);
}

double BacktestEngine::open_trade_profit(int idx) const {
    const auto* lot = open_trade_lot(idx);
    if (!lot) return na<double>();
    return lot_profit(lot->price, chart_close_mark(), lot->qty,
                      position_side_ == PositionSide::LONG, active_account_currency_fx())
        - open_entry_commission(*lot);
}

double BacktestEngine::open_trade_profit_percent(int idx) const {
    if (position_side_ == PositionSide::FLAT || idx < 0 || idx >= (int)pyramid_entries_.size())
        return na<double>();
    const PyramidEntry& pe = pyramid_entries_[(size_t)idx];
    if (pe.price <= 0.0) return na<double>();
    // TV net return-on-cost convention (same shape as the closed-trade
    // pnl_pct fixed 2026-06-12 in build_close_trade_with_costs): the profit value this
    // accessor pairs with — open_trade_profit, which is net of the
    // entry-leg commission — as a percent of entry cost (entry_price * qty
    // * pointvalue * account_currency_fx_, matching open_trade_profit's
    // fx-scaled pnl so the ratio is currency-invariant). No new commission
    // handling is invented here; the percent just mirrors open_trade_profit.
    const double entry_cost = accounting_price(pe.price) * pe.qty * syminfo_.pointvalue
                              * active_account_currency_fx();
    if (!(entry_cost > 0.0)) return na<double>();
    return open_trade_profit(idx) / entry_cost * 100.0;
}

double BacktestEngine::open_trade_commission(int idx) const {
    const auto* lot = open_trade_lot(idx);
    return lot ? open_entry_commission(*lot) : na<double>();
}

int BacktestEngine::open_trade_entry_bar_index(int idx) const {
    const auto* lot = open_trade_lot(idx);
    return lot ? lot->entry_bar_index : na<int>();
}

void BacktestEngine::visit_open_trade_entry(int idx, report::TradeTextV1 field,
        const std::function<void(std::string_view)>& emit, std::size_t window) const {
    using Field = report::TradeTextV1;
    if (!window || (field != Field::EntryComment && field != Field::EntryId))
        throw std::invalid_argument("invalid open trade text request");
    window = std::min(window, CacheDefaults::TextWindows::chunk_bytes);
    const auto* lot = open_trade_lot(idx);
    if (!lot) return;
    std::string_view text = field == Field::EntryId ? lot->entry_id : lot->entry_comment;
    while (!text.empty()) {
        const auto part = text.substr(0, window);
        emit(part);
        text.remove_prefix(part.size());
    }
}

std::string BacktestEngine::open_trade_entry_comment(int idx) const {
    const auto* lot = open_trade_lot(idx);
    return lot ? lot->entry_comment : std::string{};
}

std::string BacktestEngine::open_trade_entry_id(int idx) const {
    const auto* lot = open_trade_lot(idx);
    return lot ? lot->entry_id : std::string{};
}

double BacktestEngine::open_trade_entry_price(int idx) const {
    const auto* lot = open_trade_lot(idx);
    return lot ? lot->price : na<double>();
}

int64_t BacktestEngine::open_trade_entry_time(int idx) const {
    const auto* lot = open_trade_lot(idx);
    return lot ? lot->time : 0;
}

double BacktestEngine::open_trade_size(int idx) const {
    const auto* lot = open_trade_lot(idx);
    if (!lot) return na<double>();
    return position_side_ == PositionSide::LONG ? lot->qty : -lot->qty;
}

// pe.max_drawdown / pe.max_runup are tracked in price-points × qty (the
// consumer's per-lot sampler, NativeExecutionConsumer::apply_excursion); the
// currency accessors scale by pointvalue and account_currency_fx_ (default
// 1.0, no-op) so they match the closed-trade fields
// build_close_trade_with_costs writes. The percent accessors
// below intentionally use the UNSCALED excursion over the unscaled entry
// cost — pointvalue and fx both cancel in the ratio.
namespace {
ClosedLotExcursion open_amounts(const PyramidEntry* lot, double point, double fx) {
    if (!lot) return {};
    return {lot->max_runup * point * fx, lot->max_drawdown * point * fx};
}

ClosedLotExcursion open_percentages(const PyramidEntry* lot) {
    if (!lot) return {};
    const double cost = lot->price * lot->qty;
    if (!(cost > 0.0)) return {};
    return {lot->max_runup / cost * 100.0, lot->max_drawdown / cost * 100.0};
}
} // namespace

double BacktestEngine::open_trade_max_drawdown(int idx) const {
    NativeExecutionConsumer::note_question(*this);
    return open_amounts(open_trade_lot(idx), syminfo_.pointvalue, active_account_currency_fx()).adverse;
}

double BacktestEngine::open_trade_max_drawdown_percent(int idx) const {
    NativeExecutionConsumer::note_question(*this);
    return open_percentages(open_trade_lot(idx)).adverse;
}

double BacktestEngine::open_trade_max_runup(int idx) const {
    NativeExecutionConsumer::note_question(*this);
    return open_amounts(open_trade_lot(idx), syminfo_.pointvalue, active_account_currency_fx()).favorable;
}

double BacktestEngine::open_trade_max_runup_percent(int idx) const {
    NativeExecutionConsumer::note_question(*this);
    return open_percentages(open_trade_lot(idx)).favorable;
}

// The live ABI indexes settled trades and terminal marks together. A bad
// index returns -1, distinct from every reported cause.
int BacktestEngine::closed_trade_close_cause(int i) const {
    if (i < 0 || i >= report_trade_count()) {
        trades_.check_not_released();
        return -1;
    }
    // Retained sealed rows have the same close cause as before publication.
    // get_report_trade() checks the ledger's history-retirement policy.
    // A physically erased row still raises the typed retired-history error.

    return classify_report_close_cause(get_report_trade(i));
}

} // namespace pineforge

#pragma once
// A run with more closed rows than a test can make. The engine reads its counts of won,
// lost and even trades from the sums that the ledger keeps beside its rows. This sets them.

#include <cstddef>

// `kept` is what BacktestEngine::trade_percent_totals() returns.
template <class Fold>
void set_closed_counts(const Fold& kept, int wins, int losses, int evens) {
    auto& counts = const_cast<Fold&>(kept);
    counts.win_count = static_cast<std::size_t>(wins);
    counts.loss_count = static_cast<std::size_t>(losses);
    counts.all_count = counts.win_count + counts.loss_count + static_cast<std::size_t>(evens);
}

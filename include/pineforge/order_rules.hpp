#pragma once

// What a run's declaration (native_run_spec.hpp) makes of the order machine's own terms.

#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_money.hpp>

namespace pineforge {
inline namespace native_run_spec_v4 {

/// Apply the broker's margin policy to the account's capital, fees and booking terms.
order_machine::Terms margin_terms(const NativeMarginModel& margin, order_machine::Terms base);

/// Write the rules of a run, on and off, into what its orders, its prices, its account and its
/// risk limits go by. `smaller_bars`: the run walks its bars through smaller ones or a made path.
order_machine::Market market_rules(const NativeOrderRules& rules, order_machine::Market market,
                                   bool smaller_bars);
order_machine::PriceSteps price_rules(const NativeOrderRules& rules, order_machine::PriceSteps prices);
order_machine::Terms money_rules(const NativeOrderRules& rules, order_machine::Terms terms);
order_machine::Limits::Terms limit_rules(const NativeOrderRules& rules, order_machine::Limits::Terms terms);

}  // inline namespace native_run_spec_v4
} // namespace pineforge

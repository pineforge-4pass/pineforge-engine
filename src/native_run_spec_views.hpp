#pragma once

#include <pineforge/native_bar_views.hpp>
#include <pineforge/native_run_spec.hpp>

namespace pineforge {
inline namespace native_run_spec_v4 {

/// The judgement of a run's series and feeds at begin: the instrument feeds, then
/// the auxiliary feed in the price range of `tolerance`, then every series.
/// Without a tolerance it is what the public validators answer, which know no run.
NativeRunSpecValidation validate_subscription_views(
        const std::vector<NativeTimeframeSubscription>& subscriptions,
        const std::string& input_tf, bool timeframe_undetected,
        const std::optional<NativeAuxiliaryFeed>& auxiliary_feed,
        const std::vector<NativeInstrumentFeed>& instrument_feeds,
        const NativeBarViews& views,
        NativeFeedTolerance tolerance = NativeFeedTolerance::None) noexcept;

}  // inline namespace native_run_spec_v4
}  // namespace pineforge

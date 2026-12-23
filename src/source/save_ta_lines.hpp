#pragma once
// The lines of the indicators that Pine scripts call in the forms of source/pine_ta_*.hpp,
// and of the parts that they are made of. A new indicator needs its line here,
// PF_SAVED_APART in source/save_ta.hpp and PF_SAVED_HERE in save_pine_ta.cpp.
#include "../save_ta_lines.hpp"

#include <pineforge/source/pine_ta_cci.hpp>
#include <pineforge/source/pine_ta_flat_range.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_ma.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/source/save_ta.hpp>

namespace pineforge::save {

PF_SAVED_BY_HAND(source::FirstCallBound<ta::RSI>, object_);

PF_SAVED(source::PineEma, length_, object_);
PF_SAVED(source::PineTsi, short_length_, long_length_, object_);
PF_SAVED(source::PineMacd, fastlen_, slowlen_, siglen_, object_);
PF_SAVED(source::PineKc, length_, mult_, use_true_range_, object_);
PF_SAVED(source::PineKcw, length_, mult_, use_true_range_, object_);
PF_SAVED(source::PineFixedSupertrend, factor_, atr_period_, object_);
PF_SAVED(source::PineSupertrend, object_);

using FixedRma = source::PineFixedLength<ta::RMA>;
using FixedSma = source::PineFixedLength<ta::SMA>;
using FixedRsi = source::PineFixedLength<source::PineRsi>;
using FixedAtr = source::PineFixedLength<ta::ATR>;
using FixedHma = source::PineFixedLength<ta::HMA>;
using FixedVwma = source::PineFixedLength<source::PineVwma>;
using FixedMfi = source::PineFixedLength<source::PineMfi>;
using FixedHighest = source::PineFixedLength<ta::Highest>;
using FixedLowest = source::PineFixedLength<ta::Lowest>;
using FixedHighestBars = source::PineFixedLength<ta::HighestBars>;
using FixedLowestBars = source::PineFixedLength<ta::LowestBars>;
using FixedRange = source::PineFixedLength<ta::Range>;
using FixedStoch = source::PineFixedLength<ta::Stoch>;
using FixedWpr = source::PineFixedLength<ta::WPR>;
using FixedLinreg = source::PineFixedLength<ta::Linreg>;
using FixedPercentrank = source::PineFixedLength<ta::PercentRank>;
using FixedNearestRank = source::PineFixedLength<ta::PercentileNearestRank>;
using FixedRankBetween = source::PineFixedLength<ta::PercentileLinearInterpolation>;
using FixedMathSum = source::PineFixedLength<math::Sum>;
using FixedStdev = source::PineFixedLengthWith<ta::StdDev, bool>;
using FixedVariance = source::PineFixedLengthWith<ta::Variance, bool>;
using FixedAlma = source::PineFixedLengthWith<ta::ALMA, double, double, bool>;
using CheckedNearestRank = source::PineFixedPercentile<ta::PercentileNearestRank>;
using CheckedRankBetween = source::PineFixedPercentile<ta::PercentileLinearInterpolation>;
using FixedDmi = source::PineFixedDmiLengths<source::PineDmiReference>;
PF_SAVED(FixedRma, length_, object_);
PF_SAVED(FixedSma, length_, object_);
PF_SAVED(source::PineFixedSma, length_, object_);
PF_SAVED(FixedRsi, length_, object_);
PF_SAVED(FixedAtr, length_, object_);
PF_SAVED(FixedHma, length_, object_);
PF_SAVED(FixedVwma, length_, object_);
PF_SAVED(FixedMfi, length_, object_);
PF_SAVED(FixedHighest, length_, object_);
PF_SAVED(FixedLowest, length_, object_);
PF_SAVED(FixedHighestBars, length_, object_);
PF_SAVED(FixedLowestBars, length_, object_);
PF_SAVED(FixedRange, length_, object_);
PF_SAVED(FixedStoch, length_, object_);
PF_SAVED(FixedWpr, length_, object_);
PF_SAVED(FixedLinreg, length_, object_);
PF_SAVED(FixedPercentrank, length_, object_);
PF_SAVED(FixedNearestRank, length_, object_);
PF_SAVED(FixedRankBetween, length_, object_);
PF_SAVED(FixedMathSum, length_, object_);
PF_SAVED(FixedStdev, length_, settings_, object_);
PF_SAVED(FixedVariance, length_, settings_, object_);
PF_SAVED(FixedAlma, length_, settings_, object_);
PF_SAVED(source::PineFixedStdev, length_, settings_, object_);
PF_SAVED(source::PineFixedVariance, length_, settings_, object_);
PF_SAVED(source::PineFixedAlma, length_, settings_, object_);
PF_SAVED(CheckedNearestRank, object_);
PF_SAVED(CheckedRankBetween, object_);
PF_SAVED(FixedDmi, di_length_, adx_smoothing_, object_);
PF_NEVER_SAVED(source::PineLengthWording, "the words of an error");

// --- Forms that answer some cases as TradingView does ---

PF_SAVED(source::PositionalLag, lag_slots_, length_);
PF_SAVED(source::PineMom, lag_);
PF_SAVED(source::PineRoc, lag_);
PF_SAVED(source::PineVwma, product_, volume_);
PF_SAVED(source::PineDmiReference, rma_plus_, rma_minus_, rma_tr_, rma_adx_, close_, state_, saved_state_);
PF_SAVED(source::PineDmiReference::State, prev_high, prev_low, held_plus, held_minus);
PF_SAVED(source::PineSar, start_, increment_, maximum_, bar_, state_, saved_state_);
PF_SAVED(source::PineSar::State, af, ep, sar, is_long, initialized, prev_high, prev_low, prev_close,
         prev_prev_high, prev_prev_low);
PF_SAVED(source::PineMfi, mfi_, length_, warmup_, saved_warmup_);
PF_SAVED(source::PineMfi::Warmup, calls, prev_src, upper, lower);
PF_SAVED(source::PineRci, rci_, length_, bar_, answer_, before_);
PF_SAVED(source::PineRsi, rise_, fall_, prev_src_, saved_prev_src_);
PF_SAVED(source::PineCci, cci_, value_, value_before_);
PF_SAVED(source::PineWvad, impl_);
PF_SAVED(source::PineIii, impl_);

// --- A length that changes: windows of highest, lowest and rank, and the mean ---

PF_SAVED(source::HeldHistory, values_, head_, first_bar_, count_);
PF_SAVED(source::SourceHistory, values_, bars_, call_, keep_, oldest_, size_, numbers_, in_a_row_, before_, bar_,
         newest_, added_, missing_counts_);
using WmaAnew = source::ReplayedWindow<ta::WMA>;
using AlmaAnew = source::ReplayedWindow<ta::ALMA, source::WindowReach::Bars>;
using LinregAnew = source::ReplayedWindow<ta::Linreg, source::WindowReach::Ring>;
using DevAnew = source::ReplayedWindow<ta::Dev>;
PF_SAVED(WmaAnew, max_lookback_, history_, fixed_, length_);
PF_SAVED(AlmaAnew, max_lookback_, history_, fixed_, length_);
PF_SAVED(LinregAnew, max_lookback_, history_, fixed_, length_);
PF_SAVED(DevAnew, max_lookback_, history_, fixed_, length_);
PF_SAVED(source::SeriesWindowExtreme, max_lookback_, history_);
PF_NEVER_SAVED(source::SeriesWindowExtreme::Result, "an answer that is used at once");
PF_SAVED(source::SeriesHighest, core_);
PF_SAVED(source::SeriesLowest, core_);
PF_SAVED(source::SeriesHighestBars, core_);
PF_SAVED(source::SeriesLowestBars, core_);
PF_SAVED(source::SeriesPivotHigh, core_);
PF_SAVED(source::SeriesPivotLow, core_);
PF_SAVED(source::SeriesPercentileNearestRank, history_, window_, window_length_, max_lookback_);
PF_SAVED_NOT(source::SeriesPercentileNearestRank, cache_,
             "the memory rule of the indicator that is loaded into");
PF_SAVED(source::SeriesPercentileNearest, window_);
PF_SAVED(source::SeriesSma, history_, head_, count_, active_, pre_update_active_, pre_update_head_,
         pre_update_count_, pre_update_evicted_, current_pushed_, max_lookback_);
PF_SAVED(source::SeriesSma::Window, sum, correction, count);

// --- A length that changes: averages and bands ---

PF_SAVED(source::series_ma_detail::RecordedSamples, values_, head_, count_);
using SmaCalls = source::series_ma_detail::Rewindowed<source::series_ma_detail::SmaWindow>;
using BbCalls = source::series_ma_detail::Rewindowed<source::series_ma_detail::BbWindow>;
using BbwCalls = source::series_ma_detail::Rewindowed<source::series_ma_detail::BbwWindow>;
PF_SAVED(SmaCalls, samples_, fixed_, fixed_length_, fixed_arguments_, pending_, pending_recorded_,
         called_, max_lookback_);
PF_SAVED(BbCalls, samples_, fixed_, fixed_length_, fixed_arguments_, pending_, pending_recorded_,
         called_, max_lookback_);
PF_SAVED(BbwCalls, samples_, fixed_, fixed_length_, fixed_arguments_, pending_, pending_recorded_,
         called_, max_lookback_);
PF_NEVER_SAVED(source::series_ma_detail::Rewindowed<source::series_ma_detail::SmaWindow>::Unfinished,
               "a guard around one call");
PF_SAVED(source::series_ma_detail::BandArguments, mult);
PF_SAVED(source::SeriesWma, window_);
PF_SAVED(source::SeriesVwma, product_, volume_);
PF_SAVED(source::SeriesAlma, window_, offset_, sigma_, floor_);
PF_SAVED(source::SeriesLinreg, window_);
PF_SAVED(source::SeriesBb, window_);
PF_SAVED(source::SeriesBbw, window_);
PF_SAVED(source::SeriesVwapBands, day_, anchored_);

// --- A length that changes: oscillators ---

PF_SAVED(source::series_osc_detail::History, values_, limit_, next_, count_, pushed_, evicted_,
         evicted_value_);
PF_SAVED(source::SeriesStoch, max_lookback_, highest_, lowest_, result_);
PF_SAVED(source::SeriesWpr, max_lookback_, highest_, lowest_);
PF_SAVED(source::SeriesCci, max_lookback_, history_, value_, value_before_);
PF_SAVED(source::SeriesMfi, max_lookback_, upper_, lower_, prev_, saved_prev_, calls_);
PF_SAVED(source::SeriesMom, max_lookback_, history_);
PF_SAVED(source::SeriesChange, max_lookback_, history_);
PF_SAVED(source::SeriesRoc, max_lookback_, history_);
PF_SAVED(source::SeriesCmo, max_lookback_, rises_, falls_, prev_, saved_prev_);
PF_SAVED(source::SeriesCog, max_lookback_, history_);
PF_SAVED(source::SeriesRising, max_lookback_, run_);
PF_SAVED(source::SeriesFalling, max_lookback_, run_);

// --- A length that changes: statistics and the sum ---

PF_SAVED(source::series_stats_detail::Inputs, values_, keep_, oldest_, stored_);
using StdevSources = source::series_stats_detail::ValidSources<ta::StdDev>;
using VarianceSources = source::series_stats_detail::ValidSources<ta::Variance>;
using MedianSources = source::series_stats_detail::ValidSources<ta::Median>;
using ModeSources = source::series_stats_detail::ValidSources<ta::Mode>;
using PercentileCalls = source::series_stats_detail::EveryCall<ta::PercentileLinearInterpolation>;
PF_SAVED(StdevSources, max_lookback_, history_, window_, window_length_, window_option_,
         called_, pushed_, built_);
PF_SAVED(VarianceSources, max_lookback_, history_, window_, window_length_, window_option_,
         called_, pushed_, built_);
PF_SAVED(MedianSources, max_lookback_, history_, window_, window_length_, window_option_,
         called_, pushed_, built_);
PF_SAVED(ModeSources, max_lookback_, history_, window_, window_length_, window_option_,
         called_, pushed_, built_);
PF_SAVED(PercentileCalls, max_lookback_, history_, window_, window_length_, called_);
PF_SAVED(source::SeriesMathSum, core_, full_length_, replayed_);
PF_SAVED(source::SeriesStdev, core_);
PF_SAVED(source::SeriesVariance, core_);
PF_SAVED(source::SeriesDev, core_);
PF_SAVED(source::SeriesMedian, core_);
PF_SAVED(source::SeriesMode, core_);
PF_SAVED(source::SeriesRange, max_lookback_, highest_, lowest_);
PF_SAVED(source::SeriesPercentrank, max_lookback_, history_);
PF_SAVED(source::SeriesPercentileLinear, core_);
PF_SAVED(source::SeriesCorrelation, max_lookback_, window_);

} // namespace pineforge::save

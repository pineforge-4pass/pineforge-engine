#pragma once
// The lines of the indicators in ta.hpp and math.hpp, of the parts that they are
// made of, and of the stores in which they and the series keep their values.
//
// They stand here and not beside the declarations in save/ta.hpp and
// save/window.hpp, so that a strategy doesn't compile them. A new indicator needs
// its line here, PF_SAVED_APART in save/ta.hpp and PF_SAVED_HERE in save_ta.cpp.
#include <pineforge/save/ta.hpp>
#include <pineforge/window_sum.hpp>

namespace pineforge::save {

// --- The stores ---

PF_SAVED_BY_HAND(detail::WindowValues<double>, size_, initial_, spilled_, undecided_, pages_, backing_,
                 block_, flat_);
PF_SAVED_NOT(detail::WindowValues<double>, capacity_, "the memory rule of the window that is loaded into");
PF_SAVED_NOT(detail::WindowValues<double>, cache_, "read lines, filled again by reading");
PF_SAVED_NOT(detail::WindowValues<double>, cache_failure_, "a failure between two steps of one read");
PF_SAVED_NOT(detail::WindowValues<double>, stats_, "counts of work");
PF_SAVED_NOT(detail::WindowValues<double>, page_looks_, "a count of work");
PF_SAVED_NOT(detail::WindowValues<double>, notes_, "what differs from a copy; a loaded window has no copy");
PF_SAVED_NOT(detail::WindowValues<double>, open_, "flat_ once more, while no copy has to hear of a write");
PF_NEVER_SAVED(detail::WindowValues<double>::Page, "a page in memory; the window brings its values back");
PF_NEVER_SAVED(detail::WindowValues<double>::Backing, "a work file; the window brings its values back");
PF_NEVER_SAVED(detail::WindowValues<double>::RecordRef, "a place in a work file");
using ChargedPage = detail::WindowPin<double, true>;
PF_NEVER_SAVED(ChargedPage, "what a page is charged with; a loaded page is charged anew");
PF_NEVER_SAVED(detail::FlatBlock<double>, "the memory of a window, which brings its values back");
PF_NEVER_SAVED(detail::WindowNotes, "what differs from a copy; a loaded window has no copy");
PF_NEVER_SAVED(WindowCacheCapacity, "the memory rule of the run");
PF_NEVER_SAVED(WindowCacheScope, "a scope of the run, gone with its end");
PF_NEVER_SAVED(WindowCacheStats, "counts of work");

PF_SAVED_BY_HAND(detail::TaSlots<double>, flat_, backed_);
PF_SAVED_NOT(detail::TaSlots<double>, cache_, "the memory rule of the indicator that is loaded into");
PF_NEVER_SAVED(detail::TaWorkIterator<double>, "a place in a loop, gone with the loop");
PF_NEVER_SAVED(detail::TaWorkIterator<double>::reference, "a place in a loop, gone with the loop");
PF_SAVED(detail::TaSamples, slots_, head_, size_);
PF_NEVER_SAVED(detail::TaSamples::Iterator, "a place in a loop, gone with the loop");

PF_SAVED_BY_HAND(DynamicRingBuffer<double>, buffer_, head_, size_, capacity_);
PF_NEVER_SAVED(DynamicRingBuffer<double>::Oldest, "a place in a loop, gone with the loop");
using WindowOfObjects = detail::WindowValues<detail::ObjectHandle, true>;
PF_NEVER_SAVED(WindowOfObjects, "the store of a ring, which brings its values back");

PF_SAVED(Series<double>, buf);
PF_SAVED(Series<bool>, buf);
PF_SAVED(Series<int>, buf);
PF_SAVED(Series<std::int64_t>, buf);
PF_SAVED(Series<std::string>, buf);

// --- A sum over a window ---

PF_SAVED(KahanWindowSum, window_, head_, size_, length_, count_, sum_, comp_,
         saved_sum_, saved_comp_, saved_count_, saved_evicted_value_, saved_pushed_);
PF_SAVED(ta::ValidWindowBar, pushed_, evicted_);
PF_NEVER_SAVED(ta::BarContext, "set anew around every call of the script");
PF_NEVER_SAVED(ta::BarContextScope, "a scope around one call of the script");

// --- The windows of highest and lowest ---

PF_SAVED(detail::RingLap, start_);
PF_SAVED(detail::ExtremeCallWindow, keep_, values_, bars_, state_, before_, current_bar_, has_bar_, lap_);
PF_SAVED(detail::ExtremeCallWindow::State, count, value_at, value, bar);
PF_NEVER_SAVED(detail::ExtremeCallWindow::Result, "an answer that is used at once");
PF_SAVED(detail::SeriesCallWindow, keep_, values_, bars_, state_, before_, current_bar_, has_bar_, lap_);
PF_SAVED(detail::SeriesCallWindow::State, count, first, value_at, value, bar);
PF_NEVER_SAVED(detail::SeriesCallWindow::Result, "an answer that is used at once");

using HighestCalls = detail::FixedExtremeCore<true, false>;
using LowestCalls = detail::FixedExtremeCore<false, false>;
using HighestBarsCalls = detail::FixedExtremeCore<true, true>;
using LowestBarsCalls = detail::FixedExtremeCore<false, true>;
using HighPivots = detail::PivotCore<true>;
using LowPivots = detail::PivotCore<false>;
PF_SAVED(HighestCalls, length_, history_);
PF_SAVED(LowestCalls, length_, history_);
PF_SAVED(HighestBarsCalls, length_, history_);
PF_SAVED(LowestBarsCalls, length_, history_);
PF_SAVED(HighPivots, left_, right_, history_);
PF_SAVED(LowPivots, left_, right_, history_);

PF_SAVED(ta::Highest, core_);
PF_SAVED(ta::Lowest, core_);
PF_SAVED(ta::HighestBars, core_);
PF_SAVED(ta::LowestBars, core_);
PF_SAVED(ta::Range, length_, highest_, lowest_);

// --- What a source showed on the bars of the chart ---

PF_SAVED(detail::CallBar, bar_, called_);
PF_SAVED(detail::PreviousClose, bar_, given_, value_);
PF_SAVED(detail::HeldSamples, samples_, bar_);
PF_SAVED(detail::RingSamples, length_, samples_, bar_, stood_);
PF_SAVED(detail::TwoClockSamples, length_, numbers_, bars_, bar_, before_, in_a_row_, numbered_, left_);
PF_SAVED(detail::CorrelationWindow, keep_, x_, y_, products_, pushed_x_, pushed_y_);

// --- Averages ---

PF_SAVED(ta::SMA, window_);
PF_SAVED(ta::RMA, output_val, length, bar_count, seed_window_, seed_pushed_,
         saved_output_val_, saved_bar_count_);
PF_SAVED(ta::EMA, output_val, alpha, sum, bar_count, length_, ready_count_, saved_ready_count_,
         saved_output_val_, saved_sum_, saved_bar_count_, na_warmup_, warmup_latched_, settled_,
         seed_sources_);
PF_SAVED(ta::WMA, length_, buffer_, bar_, numbers_, saved_numbers_, shown_, saved_shown_);
PF_SAVED(ta::HMA, wma_half_, wma_full_, wma_sqrt_);
PF_SAVED(ta::VWMA, length_, pushed_, evicted_, saw_na_, sv_buffer_, v_buffer_, sv_sum_, v_sum_,
         saved_sv_sum_, saved_v_sum_, evicted_sv_, evicted_v_, sv_lost_, v_lost_, saved_sv_lost_,
         saved_v_lost_);
PF_SAVED(ta::ALMA, length_, offset_, sigma_, floor_, buffer_, weights_, norm_);
PF_SAVED(ta::SWMA, buffer_);
PF_SAVED(ta::Linreg, length_, buffer_);

// --- Crossings and changes ---

PF_SAVED(ta::Crossover, prev_a, prev_b, saved_prev_a_, saved_prev_b_);
PF_SAVED(ta::Crossunder, prev_a, prev_b, saved_prev_a_, saved_prev_b_);
PF_SAVED(ta::Cross, prev_a, prev_b, last_nonzero_sign_, saved_prev_a_, saved_prev_b_,
         saved_last_nonzero_sign_);
PF_SAVED(ta::Change, history_, head_, size_, max_length_, bar_);
PF_SAVED(ta::Mom, length_, buffer_, bar_);
PF_SAVED(ta::ROC, length_, buffer_, bar_);
PF_SAVED(ta::RisingRun, previous_, saved_previous_, moves_, saved_moves_);
PF_SAVED(ta::Rising, length_, run_);
PF_SAVED(ta::Falling, length_, run_);
PF_SAVED(ta::Cum, sum_, saved_sum_);
PF_SAVED(ta::AllTimeMax, max_, has_, saved_max_, saved_has_);
PF_SAVED(ta::AllTimeMin, min_, has_, saved_min_, saved_has_);
PF_SAVED(ta::BarsSince, count_, ever_true_, saved_count_, saved_ever_true_);
PF_SAVED(ta::ValueWhen, values_, max_occurrence_, evicted_value_, pushed_, evicted_);

// --- Oscillators ---

PF_SAVED(ta::RSI, rma_up, rma_down, prev_src, bar_count, saved_prev_src_, saved_bar_count_);
PF_SAVED(ta::MACD, fast_ema, slow_ema, signal_ema);
PF_SAVED(ta::MACDResult, macd_line, signal_line, histogram);
PF_SAVED(ta::StochResultHistory, current_, previous_, bar_, has_bar_);
PF_SAVED(ta::Stoch, highest, lowest, result_);
PF_SAVED(ta::CCI, length_, samples_, mean_deviation_);
PF_SAVED(ta::RCI, length_, buffer_, prices_, order_, price_rank_);
PF_SAVED(ta::MFI, length_, pos_buffer_, neg_buffer_, prev_src_, bar_count_,
         saved_prev_src_, saved_bar_count_, saved_pos_buffer_, saved_neg_buffer_);
PF_SAVED(ta::CMO, length_, up_buffer_, down_buffer_, prev_src_, bar_count_,
         saved_prev_src_, saved_bar_count_, saved_up_buffer_, saved_down_buffer_);
PF_SAVED(ta::TSI, ema_long_, ema_short_, ema_abs_long_, ema_abs_short_, prev_src_, bar_count_,
         saved_prev_src_, saved_bar_count_);
PF_SAVED(ta::WPR, highest_, lowest_);
PF_SAVED(ta::COG, length_, samples_);

// --- Ranges, bands and trends ---

PF_SAVED(ta::TR, bar_count_, handle_na_, saved_bar_count_, close_);
PF_SAVED(ta::ATR, rma, bar_count, saved_bar_count_, close_);
PF_SAVED(ta::BB, mult_, stdev_);
PF_SAVED(ta::BBResult, middle, upper, lower);
PF_SAVED(ta::BBW, bb_);
PF_SAVED(ta::KC, mult_, use_true_range_, ema_, range_ema_, close_);
PF_SAVED(ta::KCResult, middle, upper, lower);
PF_SAVED(ta::KCW, kc_);
PF_SAVED(ta::Supertrend, factor_, atr_period_, atr_, close_, prev_upper_, prev_lower_, prev_st_, missing_,
         initialized_, saved_prev_upper_, saved_prev_lower_, saved_prev_st_, saved_missing_);
PF_SAVED(ta::SupertrendResult, value, direction);
PF_SAVED(ta::DMI, rma_plus_, rma_minus_, rma_tr_, rma_adx_, close_, prev_high_, prev_low_,
         saved_prev_high_, saved_prev_low_);
PF_SAVED(ta::DMIResult, diplus, diminus, adx);
PF_SAVED(ta::SAR, start_, increment_, maximum_, af_, ep_, sar_, is_long_, initialized_,
         prev_high_, prev_low_, prev_close_, prev_prev_high_, prev_prev_low_,
         saved_af_, saved_ep_, saved_sar_, saved_is_long_, saved_initialized_,
         saved_prev_high_, saved_prev_low_, saved_prev_close_, saved_prev_prev_high_,
         saved_prev_prev_low_);

// --- Pivots ---

PF_SAVED(ta::PivotHigh, core_);
PF_SAVED(ta::PivotLow, core_);
PF_SAVED(ta::PivotPointLevels, period_, held_, saved_period_, saved_held_);
PF_SAVED(ta::PivotPointLevels::Period, open, high, low, close);
PF_SAVED(ta::PivotPointLevels::Levels, v);

// --- Statistics ---

PF_SAVED(ta::StdDev, length_, biased_, pushed_, evicted_, buffer_, sum_x_, sum_xx_, evicted_value_);
PF_SAVED(ta::Variance, length_, biased_, buffer_, bar_);
PF_SAVED(ta::Dev, length_, samples_);
PF_SAVED(ta::Median, length_, buffer_, scratch_, bar_, ordered_);
PF_SAVED_NOT(ta::Median, sorts_, "a count of work that tests read");
PF_SAVED(ta::Mode, length_, buffer_, counts_, bar_);
PF_SAVED(ta::Mode::CountEntry, value, count, state);
PF_SAVED(ta::Correlation, length_, window_);
PF_SAVED(ta::PercentRank, length_, buffer_);
PF_SAVED(ta::PercentileWindow, length_, history_, ranked_, paged_, last_);
PF_SAVED(ta::PercentileWindow::RankChange, entered_at, removed_at, evicted);
PF_NEVER_SAVED(ta::PercentileWindow::RankedView, "borrowed from its window until the next bar");
PF_SAVED(ta::PercentileNearestRank, window_);
PF_SAVED(ta::PercentileLinearInterpolation, window_);

// --- Volume ---

PF_SAVED(ta::OBV, sum_, prev_close_, bar_count_, saved_sum_, saved_prev_close_, saved_bar_count_);
PF_SAVED(ta::AccDist, sum_, saved_sum_);
PF_SAVED(ta::NVI, nvi_, prev_close_, prev_volume_, bar_count_,
         saved_nvi_, saved_prev_close_, saved_prev_volume_, saved_bar_count_);
PF_SAVED(ta::PVI, pvi_, prev_close_, prev_volume_, bar_count_,
         saved_pvi_, saved_prev_close_, saved_prev_volume_, saved_bar_count_);
PF_SAVED(ta::PVT, pvt_, prev_close_, saved_pvt_, saved_prev_close_);
PF_SAVED(ta::WAD, wad_, prev_close_, saved_wad_, saved_prev_close_);
PF_SAVED(ta::VWAP, cum_pv_, cum_vol_, cum_pv_sq_, anchor_day_,
         saved_cum_pv_, saved_cum_vol_, saved_cum_pv_sq_, saved_anchor_day_);
PF_SAVED(ta::VWAPBands, vwap_, stdev_mult_);
PF_SAVED(ta::VWAPBandsResult, vwap, upper, lower);
PF_SAVED(ta::AnchoredVWAP, cum_pv_, cum_vol_, cum_pv_sq_, started_,
         saved_cum_pv_, saved_cum_vol_, saved_cum_pv_sq_, saved_started_);
PF_SAVED(ta::AnchoredVWAPBands, vwap_, stdev_mult_);

// --- math.hpp ---

PF_SAVED(math::Sum, window_, length_);
PF_SAVED(math::RandomStream, first_, others_, taken_, last_);
PF_SAVED(math::RandomStream::Stream, seed, state);

} // namespace pineforge::save

// SPDX-License-Identifier: Apache-2.0
// A converted script names each of its members to be saved, and all that it reads about saving an
// indicator are the headers that declare it (save/ta.hpp, source/save_ta.hpp). One that is missing
// there compiles, and the first save of the run refuses it. So each kind of indicator that the
// converter writes goes out and comes back here, by those headers alone.
#include "saved_in_blocks.hpp"

#include <pineforge/math.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_ta_cci.hpp>
#include <pineforge/source/pine_ta_flat_range.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_ma.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/ta.hpp>

#include <pineforge/save/strategy.hpp>
#include <pineforge/save/ta.hpp>
#include <pineforge/source/save_ta.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>

namespace {

using namespace pineforge;
using namespace pineforge::source;

int kinds = 0, failures = 0;

template<class T>
std::string bytes_of(const T& value) {
    return saved_test::saved_by([&value](save::Writer& out) { save::write(out, value); });
}

// Out, in, and the same bytes out again.
template<class T>
void comes_back(const T& value) {
    ++kinds;
    try {
        const std::string bytes = bytes_of(value);
        T again = save::blank<T>();
        saved_test::loaded_by(bytes, [&again](save::Reader& in) { save::read(in, again); });
        if (bytes_of(again) == bytes) return;
        std::printf("FAIL %s comes back as another one\n", save::type_name<T>().c_str());
    } catch (const save::Refused& refused) {
        std::printf("FAIL %s: %s\n", save::type_name<T>().c_str(), refused.what());
    }
    ++failures;
}

template<class... Types>
void new_ones() {
    (comes_back(save::blank<Types>()), ...);
}

// Built by its first call: before it and behind it.
template<class T>
void built_late() {
    FirstCallBound<T> bound;
    comes_back(bound);
    bound.bind(save::blank<T>);
    comes_back(bound);
}
template<class... Types>
void built_late_ones() {
    (built_late<Types>(), ...);
}

} // namespace

int main() {
    new_ones<Series<double>, Series<bool>, Series<int>, Series<std::int64_t>, Series<std::string>,
             math::Sum, math::RandomStream>();
    new_ones<ta::Highest, ta::Lowest, ta::HighestBars, ta::LowestBars, ta::Range, ta::SMA, ta::RMA, ta::EMA,
             ta::WMA, ta::HMA, ta::VWMA, ta::ALMA, ta::SWMA, ta::Linreg, ta::Crossover, ta::Crossunder,
             ta::Cross, ta::Change, ta::Mom, ta::ROC, ta::Rising, ta::Falling, ta::Cum, ta::AllTimeMax,
             ta::AllTimeMin, ta::BarsSince, ta::ValueWhen, ta::RSI, ta::MACD, ta::MACDResult, ta::Stoch,
             ta::CCI, ta::RCI, ta::MFI, ta::CMO, ta::TSI, ta::WPR, ta::COG, ta::TR, ta::ATR, ta::BB,
             ta::BBResult, ta::BBW, ta::KC, ta::KCResult, ta::KCW, ta::Supertrend, ta::SupertrendResult,
             ta::DMI, ta::DMIResult, ta::SAR, ta::PivotHigh, ta::PivotLow, ta::PivotPointLevels, ta::StdDev,
             ta::Variance, ta::Dev, ta::Median, ta::Mode, ta::Correlation, ta::PercentRank,
             ta::PercentileNearestRank, ta::PercentileLinearInterpolation, ta::OBV, ta::AccDist, ta::NVI,
             ta::PVI, ta::PVT, ta::WAD, ta::VWAP, ta::VWAPBands, ta::VWAPBandsResult, ta::AnchoredVWAP,
             ta::AnchoredVWAPBands>();
    new_ones<PineEma, PineTsi, PineMacd, PineKc, PineKcw, PineFixedSupertrend, PineSupertrend, PineFixedRma,
             PineFixedSma, PineFixedRsi, PineFixedAtr, PineFixedHma, PineFixedVwma, PineFixedMfi,
             PineFixedHighest, PineFixedLowest, PineFixedHighestBars, PineFixedLowestBars, PineFixedRange,
             PineFixedStoch, PineFixedWpr, PineFixedLinreg, PineFixedPercentrank, PineFixedPercentileNearest,
             PineFixedPercentileLinear, PineFixedMathSum, PineFixedStdev, PineFixedVariance, PineFixedAlma,
             PineFixedDmi, PineMom, PineRoc, PineVwma, PineDmiReference, PineSar, PineMfi, PineRci, PineRsi,
             PineCci, PineWvad, PineIii>();
    new_ones<SeriesHighest, SeriesLowest, SeriesHighestBars, SeriesLowestBars, SeriesPivotHigh,
             SeriesPivotLow, SeriesPercentileNearestRank, SeriesPercentileNearest, SeriesSma, SeriesWma,
             SeriesVwma, SeriesAlma, SeriesLinreg, SeriesBb, SeriesBbw, SeriesVwapBands, SeriesStoch,
             SeriesWpr, SeriesCci, SeriesMfi, SeriesMom, SeriesChange, SeriesRoc, SeriesCmo, SeriesCog,
             SeriesRising, SeriesFalling, SeriesMathSum, SeriesStdev, SeriesVariance, SeriesDev,
             SeriesMedian, SeriesMode, SeriesRange, SeriesPercentrank, SeriesPercentileLinear,
             SeriesCorrelation>();
    built_late_ones<ta::RSI, ta::BB, ta::MACD, ta::ValueWhen, PineSar, PineFixedHighest, PineFixedStdev,
                    PineFixedPercentileNearest>();
    std::printf("%d kinds of member went out and came back, %d of them wrong\n", kinds, failures);
    return failures ? 1 : 0;
}

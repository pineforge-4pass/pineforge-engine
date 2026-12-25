#pragma once
// For the engine's own use: these names can change with any version.
//
// The indicators of this folder that a strategy can have as members: with a length
// that is checked at the first call, with a length that changes from bar to bar, and
// in the forms that answer some cases as TradingView does. Their lines stand in
// src/source/save_ta_lines.hpp, their code in src/source/save_pine_ta.cpp. The names
// are enough here: a strategy has read the headers of those that it uses.
#include <pineforge/save/ta.hpp>

namespace pineforge::source {

template<class Object> class FirstCallBound;
template<class Object> class PineFixedLength;
template<class Object> class PineFixedDmiLengths;
template<class Object> class PineFixedPercentile;
class PineCci;
class PineDmiReference;
class PineEma;
class PineFixedAlma;
class PineFixedSma;
class PineFixedStdev;
class PineFixedSupertrend;
class PineFixedVariance;
class PineIii;
class PineKc;
class PineKcw;
class PineMacd;
class PineMfi;
class PineMom;
class PineRci;
class PineRoc;
class PineRsi;
class PineSar;
class PineSupertrend;
class PineTsi;
class PineVwma;
class PineWvad;
class SeriesAlma;
class SeriesBb;
class SeriesBbw;
class SeriesCci;
class SeriesChange;
class SeriesCmo;
class SeriesCog;
class SeriesCorrelation;
class SeriesDev;
class SeriesFalling;
class SeriesHighest;
class SeriesHighestBars;
class SeriesLinreg;
class SeriesLowest;
class SeriesLowestBars;
class SeriesMathSum;
class SeriesMedian;
class SeriesMfi;
class SeriesMode;
class SeriesMom;
class SeriesPercentileLinear;
class SeriesPercentileNearest;
class SeriesPercentileNearestRank;
class SeriesPercentrank;
class SeriesPivotHigh;
class SeriesPivotLow;
class SeriesRange;
class SeriesRising;
class SeriesRoc;
class SeriesSma;
class SeriesStdev;
class SeriesStoch;
class SeriesVariance;
class SeriesVwapBands;
class SeriesVwma;
class SeriesWma;
class SeriesWpr;

} // namespace pineforge::source

namespace pineforge::save {

// An indicator, once its first call has built it. It goes by the functions of
// the class, so that one Kind serves every indicator.
template<class T>
struct Kind<source::FirstCallBound<T>> {
    using Bound = source::FirstCallBound<T>;
    static void write(Writer& out, const Bound& value) {
        out.number(value.bound());
        // It is bound, so nothing is built here.
        if (value.bound()) save::write(out, const_cast<Bound&>(value).bind(blank<T>));
    }
    static void read(Reader& in, Bound& value) {
        if (in.number<bool>()) save::read(in, value.bind(blank<T>));
        else value = Bound();
    }
};

PF_SAVED_APART(source::PineEma);
PF_SAVED_APART(source::PineTsi);
PF_SAVED_APART(source::PineMacd);
PF_SAVED_APART(source::PineKc);
PF_SAVED_APART(source::PineKcw);
PF_SAVED_APART(source::PineFixedSupertrend);
PF_SAVED_APART(source::PineSupertrend);

PF_SAVED_APART(source::PineFixedLength<ta::RMA>);
PF_SAVED_APART(source::PineFixedLength<ta::SMA>);
PF_SAVED_APART(source::PineFixedSma);
PF_SAVED_APART(source::PineFixedLength<source::PineRsi>);
PF_SAVED_APART(source::PineFixedLength<ta::ATR>);
PF_SAVED_APART(source::PineFixedLength<ta::HMA>);
PF_SAVED_APART(source::PineFixedLength<source::PineVwma>);
PF_SAVED_APART(source::PineFixedLength<source::PineMfi>);
PF_SAVED_APART(source::PineFixedLength<ta::Highest>);
PF_SAVED_APART(source::PineFixedLength<ta::Lowest>);
PF_SAVED_APART(source::PineFixedLength<ta::HighestBars>);
PF_SAVED_APART(source::PineFixedLength<ta::LowestBars>);
PF_SAVED_APART(source::PineFixedLength<ta::Range>);
PF_SAVED_APART(source::PineFixedLength<ta::Stoch>);
PF_SAVED_APART(source::PineFixedLength<ta::WPR>);
PF_SAVED_APART(source::PineFixedLength<ta::Linreg>);
PF_SAVED_APART(source::PineFixedLength<ta::PercentRank>);
PF_SAVED_APART(source::PineFixedLength<math::Sum>);
PF_SAVED_APART(source::PineFixedPercentile<ta::PercentileNearestRank>);
PF_SAVED_APART(source::PineFixedPercentile<ta::PercentileLinearInterpolation>);
PF_SAVED_APART(source::PineFixedStdev);
PF_SAVED_APART(source::PineFixedVariance);
PF_SAVED_APART(source::PineFixedAlma);
PF_SAVED_APART(source::PineFixedDmiLengths<source::PineDmiReference>);

PF_SAVED_APART(source::PineMom);
PF_SAVED_APART(source::PineRoc);
PF_SAVED_APART(source::PineVwma);
PF_SAVED_APART(source::PineDmiReference);
PF_SAVED_APART(source::PineSar);
PF_SAVED_APART(source::PineMfi);
PF_SAVED_APART(source::PineRci);
PF_SAVED_APART(source::PineRsi);
PF_SAVED_APART(source::PineCci);
PF_SAVED_APART(source::PineWvad);
PF_SAVED_APART(source::PineIii);

PF_SAVED_APART(source::SeriesHighest);
PF_SAVED_APART(source::SeriesLowest);
PF_SAVED_APART(source::SeriesHighestBars);
PF_SAVED_APART(source::SeriesLowestBars);
PF_SAVED_APART(source::SeriesPivotHigh);
PF_SAVED_APART(source::SeriesPivotLow);
PF_SAVED_APART(source::SeriesPercentileNearestRank);
PF_SAVED_APART(source::SeriesPercentileNearest);
PF_SAVED_APART(source::SeriesSma);
PF_SAVED_APART(source::SeriesWma);
PF_SAVED_APART(source::SeriesVwma);
PF_SAVED_APART(source::SeriesAlma);
PF_SAVED_APART(source::SeriesLinreg);
PF_SAVED_APART(source::SeriesBb);
PF_SAVED_APART(source::SeriesBbw);
PF_SAVED_APART(source::SeriesVwapBands);

PF_SAVED_APART(source::SeriesStoch);
PF_SAVED_APART(source::SeriesWpr);
PF_SAVED_APART(source::SeriesCci);
PF_SAVED_APART(source::SeriesMfi);
PF_SAVED_APART(source::SeriesMom);
PF_SAVED_APART(source::SeriesChange);
PF_SAVED_APART(source::SeriesRoc);
PF_SAVED_APART(source::SeriesCmo);
PF_SAVED_APART(source::SeriesCog);
PF_SAVED_APART(source::SeriesRising);
PF_SAVED_APART(source::SeriesFalling);

PF_SAVED_APART(source::SeriesMathSum);
PF_SAVED_APART(source::SeriesStdev);
PF_SAVED_APART(source::SeriesVariance);
PF_SAVED_APART(source::SeriesDev);
PF_SAVED_APART(source::SeriesMedian);
PF_SAVED_APART(source::SeriesMode);
PF_SAVED_APART(source::SeriesRange);
PF_SAVED_APART(source::SeriesPercentrank);
PF_SAVED_APART(source::SeriesPercentileLinear);
PF_SAVED_APART(source::SeriesCorrelation);

} // namespace pineforge::save

// What saves and loads the series and indicators of a strategy, by the lines in save_ta_lines.hpp.
#include "save_ta_lines.hpp"

namespace pineforge::save {

PF_SAVED_HERE(Series<double>);
PF_SAVED_HERE(Series<bool>);
PF_SAVED_HERE(Series<int>);
PF_SAVED_HERE(Series<std::int64_t>);
PF_SAVED_HERE(Series<std::string>);

PF_SAVED_HERE(ta::Highest);
PF_SAVED_HERE(ta::Lowest);
PF_SAVED_HERE(ta::HighestBars);
PF_SAVED_HERE(ta::LowestBars);
PF_SAVED_HERE(ta::Range);

PF_SAVED_HERE(ta::SMA);
PF_SAVED_HERE(ta::RMA);
PF_SAVED_HERE(ta::EMA);
PF_SAVED_HERE(ta::WMA);
PF_SAVED_HERE(ta::HMA);
PF_SAVED_HERE(ta::VWMA);
PF_SAVED_HERE(ta::ALMA);
PF_SAVED_HERE(ta::SWMA);
PF_SAVED_HERE(ta::Linreg);

PF_SAVED_HERE(ta::Crossover);
PF_SAVED_HERE(ta::Crossunder);
PF_SAVED_HERE(ta::Cross);
PF_SAVED_HERE(ta::Change);
PF_SAVED_HERE(ta::Mom);
PF_SAVED_HERE(ta::ROC);
PF_SAVED_HERE(ta::Rising);
PF_SAVED_HERE(ta::Falling);
PF_SAVED_HERE(ta::Cum);
PF_SAVED_HERE(ta::AllTimeMax);
PF_SAVED_HERE(ta::AllTimeMin);
PF_SAVED_HERE(ta::BarsSince);
PF_SAVED_HERE(ta::ValueWhen);

PF_SAVED_HERE(ta::RSI);
PF_SAVED_HERE(ta::MACD);
PF_SAVED_HERE(ta::MACDResult);
PF_SAVED_HERE(ta::Stoch);
PF_SAVED_HERE(ta::CCI);
PF_SAVED_HERE(ta::RCI);
PF_SAVED_HERE(ta::MFI);
PF_SAVED_HERE(ta::CMO);
PF_SAVED_HERE(ta::TSI);
PF_SAVED_HERE(ta::WPR);
PF_SAVED_HERE(ta::COG);

PF_SAVED_HERE(ta::TR);
PF_SAVED_HERE(ta::ATR);
PF_SAVED_HERE(ta::BB);
PF_SAVED_HERE(ta::BBResult);
PF_SAVED_HERE(ta::BBW);
PF_SAVED_HERE(ta::KC);
PF_SAVED_HERE(ta::KCResult);
PF_SAVED_HERE(ta::KCW);
PF_SAVED_HERE(ta::Supertrend);
PF_SAVED_HERE(ta::SupertrendResult);
PF_SAVED_HERE(ta::DMI);
PF_SAVED_HERE(ta::DMIResult);
PF_SAVED_HERE(ta::SAR);

PF_SAVED_HERE(ta::PivotHigh);
PF_SAVED_HERE(ta::PivotLow);
PF_SAVED_HERE(ta::PivotPointLevels);

PF_SAVED_HERE(ta::StdDev);
PF_SAVED_HERE(ta::Variance);
PF_SAVED_HERE(ta::Dev);
PF_SAVED_HERE(ta::Median);
PF_SAVED_HERE(ta::Mode);
PF_SAVED_HERE(ta::Correlation);
PF_SAVED_HERE(ta::PercentRank);
PF_SAVED_HERE(ta::PercentileNearestRank);
PF_SAVED_HERE(ta::PercentileLinearInterpolation);

PF_SAVED_HERE(ta::OBV);
PF_SAVED_HERE(ta::AccDist);
PF_SAVED_HERE(ta::NVI);
PF_SAVED_HERE(ta::PVI);
PF_SAVED_HERE(ta::PVT);
PF_SAVED_HERE(ta::WAD);
PF_SAVED_HERE(ta::VWAP);
PF_SAVED_HERE(ta::VWAPBands);
PF_SAVED_HERE(ta::VWAPBandsResult);
PF_SAVED_HERE(ta::AnchoredVWAP);
PF_SAVED_HERE(ta::AnchoredVWAPBands);

PF_SAVED_HERE(math::Sum);
PF_SAVED_HERE(math::RandomStream);

} // namespace pineforge::save

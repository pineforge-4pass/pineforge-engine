#pragma once
// For the engine's own use: these names can change with any version.
//
// The indicators in ta.hpp and math.hpp that a strategy can have as members.
// Their lines stand in src/save_ta_lines.hpp, their code in src/save_ta.cpp.
#include <pineforge/math.hpp>
#include <pineforge/save/value.hpp>
#include <pineforge/save/window.hpp>
#include <pineforge/ta.hpp>

namespace pineforge::save {

PF_SAVED_APART(ta::Highest);
PF_SAVED_APART(ta::Lowest);
PF_SAVED_APART(ta::HighestBars);
PF_SAVED_APART(ta::LowestBars);
PF_SAVED_APART(ta::Range);

PF_SAVED_APART(ta::SMA);
PF_SAVED_APART(ta::RMA);
PF_SAVED_APART(ta::EMA);
PF_SAVED_APART(ta::WMA);
PF_SAVED_APART(ta::HMA);
PF_SAVED_APART(ta::VWMA);
PF_SAVED_APART(ta::ALMA);
PF_SAVED_APART(ta::SWMA);
PF_SAVED_APART(ta::Linreg);

PF_SAVED_APART(ta::Crossover);
PF_SAVED_APART(ta::Crossunder);
PF_SAVED_APART(ta::Cross);
PF_SAVED_APART(ta::Change);
PF_SAVED_APART(ta::Mom);
PF_SAVED_APART(ta::ROC);
PF_SAVED_APART(ta::Rising);
PF_SAVED_APART(ta::Falling);
PF_SAVED_APART(ta::Cum);
PF_SAVED_APART(ta::AllTimeMax);
PF_SAVED_APART(ta::AllTimeMin);
PF_SAVED_APART(ta::BarsSince);
PF_SAVED_APART(ta::ValueWhen);

PF_SAVED_APART(ta::RSI);
PF_SAVED_APART(ta::MACD);
PF_SAVED_APART(ta::MACDResult);
PF_SAVED_APART(ta::Stoch);
PF_SAVED_APART(ta::CCI);
PF_SAVED_APART(ta::RCI);
PF_SAVED_APART(ta::MFI);
PF_SAVED_APART(ta::CMO);
PF_SAVED_APART(ta::TSI);
PF_SAVED_APART(ta::WPR);
PF_SAVED_APART(ta::COG);

PF_SAVED_APART(ta::TR);
PF_SAVED_APART(ta::ATR);
PF_SAVED_APART(ta::BB);
PF_SAVED_APART(ta::BBResult);
PF_SAVED_APART(ta::BBW);
PF_SAVED_APART(ta::KC);
PF_SAVED_APART(ta::KCResult);
PF_SAVED_APART(ta::KCW);
PF_SAVED_APART(ta::Supertrend);
PF_SAVED_APART(ta::SupertrendResult);
PF_SAVED_APART(ta::DMI);
PF_SAVED_APART(ta::DMIResult);
PF_SAVED_APART(ta::SAR);

PF_SAVED_APART(ta::PivotHigh);
PF_SAVED_APART(ta::PivotLow);
PF_SAVED_APART(ta::PivotPointLevels);

PF_SAVED_APART(ta::StdDev);
PF_SAVED_APART(ta::Variance);
PF_SAVED_APART(ta::Dev);
PF_SAVED_APART(ta::Median);
PF_SAVED_APART(ta::Mode);
PF_SAVED_APART(ta::Correlation);
PF_SAVED_APART(ta::PercentRank);
PF_SAVED_APART(ta::PercentileNearestRank);
PF_SAVED_APART(ta::PercentileLinearInterpolation);

PF_SAVED_APART(ta::OBV);
PF_SAVED_APART(ta::AccDist);
PF_SAVED_APART(ta::NVI);
PF_SAVED_APART(ta::PVI);
PF_SAVED_APART(ta::PVT);
PF_SAVED_APART(ta::WAD);
PF_SAVED_APART(ta::VWAP);
PF_SAVED_APART(ta::VWAPBands);
PF_SAVED_APART(ta::VWAPBandsResult);
PF_SAVED_APART(ta::AnchoredVWAP);
PF_SAVED_APART(ta::AnchoredVWAPBands);

PF_SAVED_APART(math::Sum);
PF_SAVED_APART(math::RandomStream);

} // namespace pineforge::save

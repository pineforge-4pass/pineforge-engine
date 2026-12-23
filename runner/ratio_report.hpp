#pragma once

#include "json.hpp"
#include <pineforge/pineforge.h>
#include <string>

namespace pineforge::live {

class SpooledReportDocument;

// Replace the four ratios using the batch routine and the
// cumulative presented curve. All other report fields remain untouched.
void refresh_report_ratios(Json& document, const std::string& chart_timezone);

// The same refresh for a document whose curve is spooled: the batch routine
// reads the curve through one fixed window, never as a resident array.
void refresh_report_ratios(SpooledReportDocument& document, const std::string& chart_timezone);

// Write the four ratios a committed delta states over those of the input
// before it. A delta leaves out the ones it did not change.
void replay_ratios(const Json& delta, pf_equity_stats_t& ratios);

}

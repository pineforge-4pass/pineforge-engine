// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "json.hpp"

#include <pineforge/native_calendar.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/pineforge.h>

#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::live {

struct NativeConfigValues {
    std::string session_key, input_tf, script_tf, ticker, tickerid, type, currency, basecurrency,
        description, country, volumetype, timezone, session, chart_timezone;
    SessionCorrections session_corrections;
    SessionHolidays session_holidays;
    std::uint64_t run_number = 1, max_open_lots = 0;
    double initial_capital = 0, point_value = 0, account_fx = 0, price_tick = 0, fee_value = 0,
        quantity_grid = 0, max_abs_units = 0, initial_margin_fraction = 0;
    std::uint32_t slippage_ticks = 0, fee_kind = 0, close_execution = 0, allowed_open_directions = 3,
        optional_mask = 0;
    bool present = false;
};

struct NativeClockBindings {
    std::string input_tf, script_tf, timezone, session, chart_timezone, symbol;
    std::set<std::string> explicit_flags;
};

struct LegacyIdentityFields {
    std::string mode, input_tf, script_tf, session, timezone, chart_timezone, symbol, name, webhook;
    std::vector<std::pair<std::string, std::string>> inputs, overrides, syminfo;
};

bool semantic_utf8(std::string_view bytes);
Json json_real(double value);
Json json_u64(std::uint64_t value);

NativeConfigValues parse_native_config(const std::string& text);
void apply_native_config(NativeClockBindings& clock, const NativeConfigValues& native);
void validate_native_config(NativeConfigValues& native);
pineforge::NativeRunSpec native_run_spec(const NativeConfigValues& native);

// Hands over the bytes of a file in pieces of up to 64 KiB.
void read_pieces(const std::string& path, std::size_t limit,
                 const std::function<void(std::string_view)>& use);
std::string file_sha256(const std::string& path, std::size_t limit);

// A warmup file whose text is not kept. What is wrong with its rows waits in
// `refused`: the runner loads the strategy first, and that can be refused too.
struct WarmupFile {
    std::vector<pf_bar_t> bars;
    std::string sha256;
    std::exception_ptr refused;
};
// rows: how many there are, where that was counted before.
WarmupFile read_warmup(const std::string& path, std::size_t limit, bool native,
                       std::optional<std::size_t> rows = std::nullopt);
std::vector<pf_bar_t> history(const std::string& csv, bool native = false);
void require_native_warmup(const NativeConfigValues& spec, const std::vector<pf_bar_t>& bars);
// One step of require_chart_calendar's walk over a daily, multi-day or weekly
// chart on a calendar without daylight saving: may the chart period `next`,
// read on the trading day `next_day`, follow `last`, the period read on the
// trading day before? Yes when both are one period, or when their first
// trading instants lie a whole number of chart periods apart.
// A multi-day chart restarts its periods on 1 January, as its history does
// (#811), so the last period of a year is short when the year's day count is
// not a multiple of the chart's count. That step is admitted too, in this
// shape only: `next` opens with the session day of 1 January, at the instant
// `last` ends, and first trades as that day does, a whole number of days,
// fewer than the chart's count, after `last` first traded. Every other gap,
// overlap or short period is refused.
bool chart_periods_tile(const pineforge::native_calendar::Timeframe& chart,
                        const pineforge::native_calendar::NativeInterval& last,
                        const pineforge::native_calendar::NativeInterval& next,
                        const pineforge::native_calendar::NativeSessionDay& next_day);
void require_chart_calendar(const std::string& script_tf, const std::string& timezone,
                            std::int64_t first_timestamp, const std::string& session = "24x7",
                            bool confirmed_chart_bars = true,
                            std::optional<std::int64_t> last_warmup_timestamp = std::nullopt);

Json timezone_rule_identity(std::string_view timezone, bool required);

// A deployment is bound to the bytes of two files, by their sha256.
struct ArtifactDigests {
    std::string warmup, library;
};
std::string identity(const LegacyIdentityFields& fields, const ArtifactDigests& artifacts);
std::string native_identity(const NativeConfigValues& native, const std::string& mode,
                            const std::string& name, const std::string& webhook,
                            const ArtifactDigests& artifacts);

// The same from the whole text of both files.
std::string identity_document(const LegacyIdentityFields& fields, const std::string& warmup,
                              const std::string& library);
std::string identity(const LegacyIdentityFields& fields, const std::string& warmup,
                     const std::string& library);

std::string native_identity_document(const NativeConfigValues& native, const std::string& mode,
                                     const std::string& name, const std::string& webhook,
                                     const std::string& warmup, const std::string& library);
std::string native_identity(const NativeConfigValues& native, const std::string& mode,
                            const std::string& name, const std::string& webhook,
                            const std::string& warmup, const std::string& library);

}  // namespace pineforge::live

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "json.hpp"

#include <pineforge/pineforge.h>  // ahead of engine.hpp, which would leave out the functions of a strategy
#include <pineforge/engine.hpp>   // SymInfo
#include <pineforge/native_calendar.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/timeframe.hpp>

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
    bool last_print = false;  // closing_prints was said with the word "last"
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
// Names a zone file, or a zone database, that cannot be read. An unknown zone is left to its caller.
void require_timezone_files(const std::string& timezone, const std::string& chart_timezone);
void validate_native_config(NativeConfigValues& native);
pineforge::NativeRunSpec native_run_spec(const NativeConfigValues& native);

// Hands over the bytes of a file in pieces of up to 64 KiB.
void read_pieces(const std::string& path, std::size_t limit,
                 const std::function<void(std::string_view)>& use);
std::string file_sha256(const std::string& path, std::size_t limit);

// The number of columns that the first line of a warmup names. Throws where it is no such line.
std::size_t warmup_columns(std::string_view header);
// A warmup file whose text is not kept. What is wrong with its rows waits in
// `refused`: the runner loads the strategy first, and that can be refused too.
// The file is not read behind such a row, so it has no sha256 then.
struct WarmupFile {
    std::vector<pf_bar_t> bars;
    std::string sha256;
    std::exception_ptr refused;
};
// rows: how many there are, where that was counted before.
WarmupFile read_warmup(const std::string& path, std::size_t limit,
                       std::optional<std::size_t> rows = std::nullopt);
std::vector<pf_bar_t> history(const std::string& csv);
// How a user gives a date hours of its own, on the command line or in a native configuration. The refusal of a bar behind
// the close of a day that can have gone on says it with them (native_calendar::longer_day_text).
using DayHoursSetting = std::string (*)(const std::string& date, const std::string& hours);
DayHoursSetting day_hours_setting(bool in_native_config);
// What a refusal of a bar at a close says behind its own words: the setting for a feed that sends such prints. Behind
// that of a `longer` day it is for the price of an auction alone.
std::string closing_prints_advice(bool in_native_config, bool longer = false);
// Behind the refusal of a bar ahead of the hours of its date or behind them: how to run a chart that has such bars.
// Nothing for any other bar.
std::string early_and_late_advice(const std::string& session, const std::string& timezone, std::int64_t timestamp);
// Where the rows of a feed open. It can stamp its days, weeks and months elsewhere, as at a midnight or at a close, and
// each of them stands for a trading day then (src/trading_day_of_row.hpp). Shorter rows open at their stamps, and so do
// all rows beside a native configuration, for it asks for the openings themselves.
class RowOpenings {
  public:
    RowOpenings() = default;
    // `listed` are all trading days, if the run knows them. The warmup shows how the feed stamps its rows.
    RowOpenings(const NativeConfigValues& spec, const std::vector<pf_bar_t>& warmup,
                pineforge::SessionDates listed = {});
    // A row out of place (RowOpening) opens at its stamp, so that it is refused.
    std::int64_t of(std::int64_t stamp) const;
    // Whether the date of this stamp is no trading day. of() gives the opening of the day beside it then.
    bool on_no_day(std::int64_t stamp) const;

  private:
    std::optional<pineforge::internal::RowStamps> stamps_;
    bool elsewhere_ = false;  // whether rows of the warmup aren't in place
    pineforge::SymInfo symbol_;
    pineforge::SessionDates listed_;
};
// With `advises` the refusal has that advice. Whoever chose a market profile has told the hours of the chart, and a
// native configuration has no such options.
void require_native_warmup(const NativeConfigValues& spec, const std::vector<pf_bar_t>& bars, bool advises = false);

Json timezone_rule_identity(std::string_view timezone, bool required);

// A deployment is bound to the bytes of two files, by their sha256.
struct ArtifactDigests {
    std::string warmup, library;
};
// What the run was given, as one document. Its identity begins with the sum of it.
Json identity_json(const LegacyIdentityFields& fields, const ArtifactDigests& artifacts);
Json native_identity_json(const NativeConfigValues& native, const std::string& mode,
                          const std::string& name, const std::string& webhook,
                          const ArtifactDigests& artifacts);
// A piece that the identity takes in beside that document, and the part that it belongs to.
struct IdentityPiece {
    std::string part, name, text;
};
// What an identity is made of, as JSON: a sum for each of its parts. The identity is one sum over all of them, so it
// tells that something has changed, and not what. A later version compares these sums with those of its own start:
// what goes into a part, and the way it is written, has to stay as it is.
std::string identity_parts(const Json& document, const std::vector<IdentityPiece>& bound);
// The names of those that are other ones in `now` than in `noted`. Empty where the ledger has noted none, as one of
// 2.0.2 and before.
std::string other_identity_parts(const std::string& noted, const std::string& now);

// The document and its sum from the whole text of both files.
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

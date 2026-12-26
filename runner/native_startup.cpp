// SPDX-License-Identifier: Apache-2.0
#include "native_startup.hpp"
#include "capabilities.hpp"
#include "transport.hpp"
#include "../src/odd_rows.hpp"
#include "../src/open_quote.hpp"
#include "../src/row_cells.hpp"
#include "../src/stamp_units.hpp"
#include "../src/timezone.hpp"
#include "../src/trading_day_of_row.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include "../src/native_calendar_memo.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstddef>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace pineforge::live {
namespace {

constexpr std::size_t kMaxFrame = 1024 * 1024;

std::string require_text(const Json& obj, const char* key) {
    auto value = obj.at(key).text();
    if (value.find('\0') != std::string::npos)
        throw std::runtime_error(std::string("native config string contains embedded NUL: ") + key);
    if (!semantic_utf8(value))
        throw std::runtime_error(std::string("native config string is not valid UTF-8: ") + key);
    return value;
}

double require_real(const Json& obj, const char* key) {
    double value = obj.at(key).real();
    if (value == 0.0)
        value = 0.0;
    return value;
}

const char* spec_error(pineforge::NativeRunSpecError error) {
    switch (error) {
    case pineforge::NativeRunSpecError::EmptyRequiredString:
        return "native spec has an empty required string";
    case pineforge::NativeRunSpecError::EmbeddedNul:
        return "native spec string contains embedded NUL";
    case pineforge::NativeRunSpecError::InvalidUtf8:
        return "native spec string is not valid UTF-8";
    case pineforge::NativeRunSpecError::ZeroRunNumber:
        return "native spec run_number must be positive";
    case pineforge::NativeRunSpecError::InvalidTimeframe:
        return "native spec timeframe is invalid";
    case pineforge::NativeRunSpecError::IncompatibleTimeframes:
        return "native spec timeframes are incompatible";
    case pineforge::NativeRunSpecError::UnresolvedTimezone:
        return "native spec timezone is unresolved";
    case pineforge::NativeRunSpecError::InvalidSession:
        return "native spec session is invalid";
    case pineforge::NativeRunSpecError::NotFinitePositive:
        return "native spec requires a finite positive number";
    case pineforge::NativeRunSpecError::SlippageOutOfRange:
        return "native spec slippage_ticks exceeds native integer range";
    case pineforge::NativeRunSpecError::UnknownFeeKind:
        return "unknown native fee_kind";
    case pineforge::NativeRunSpecError::NotFiniteNonnegative:
        return "native spec requires a finite nonnegative number";
    case pineforge::NativeRunSpecError::UnknownCloseExecution:
        return "unknown native close_execution";
    case pineforge::NativeRunSpecError::UnknownPathOrder:
        return "unknown native path_order";
    case pineforge::NativeRunSpecError::UnknownOpenDirections:
        return "unknown native allowed_open_directions";
    case pineforge::NativeRunSpecError::ZeroLotLimit:
        return "native spec max_open_lots must be positive when present";
    case pineforge::NativeRunSpecError::AllocationFailure:
        return "native spec validation allocation failed";
    case pineforge::NativeRunSpecError::CalendarFailure:
        return "native spec calendar validation failed";
    case pineforge::NativeRunSpecError::None:
        return "native spec is valid";
    }
    return "native spec is invalid";
}

Json identity_null() {
    Json j;
    j.kind = Json::Kind::Null;
    return j;
}

std::optional<std::string> read_resource_bytes(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return std::nullopt;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        static_cast<std::uint64_t>(st.st_size) > 8ULL * 1024 * 1024) {
        ::close(fd);
        return std::nullopt;
    }
    std::string bytes(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t off = 0;
    while (off < bytes.size()) {
        const ssize_t n = ::read(fd, bytes.data() + off, bytes.size() - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ::close(fd);
            return std::nullopt;
        }
        if (n == 0)
            break;
        off += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (off == 0)
        return std::nullopt;
    bytes.resize(off);
    return bytes;
}

const char* timezone_kind_name(pineforge::native_calendar::TimezoneSourceKind kind) {
    using Kind = pineforge::native_calendar::TimezoneSourceKind;
    switch (kind) {
    case Kind::Utc:
        return "utc";
    case Kind::FixedOffset:
        return "fixed-offset";
    case Kind::PosixExplicit:
        return "posix-explicit";
    case Kind::PosixDefaultDst:
        return "posix-default-dst";
    case Kind::Tzfile:
        return "tzfile";
    }
    return "unknown";
}

}  // namespace

bool semantic_utf8(std::string_view bytes) {
    std::uint32_t value = 0, minimum = 0;
    unsigned remaining = 0;
    for (const unsigned char byte : bytes) {
        if (remaining) {
            if ((byte & 0xc0) != 0x80)
                return false;
            value = (value << 6) | (byte & 0x3f);
            if (--remaining == 0 &&
                (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)))
                return false;
        } else if (byte <= 0x7f)
            continue;
        else if (byte >= 0xc2 && byte <= 0xdf) {
            value = byte & 0x1f;
            minimum = 0x80;
            remaining = 1;
        } else if (byte >= 0xe0 && byte <= 0xef) {
            value = byte & 0x0f;
            minimum = 0x800;
            remaining = 2;
        } else if (byte >= 0xf0 && byte <= 0xf4) {
            value = byte & 0x07;
            minimum = 0x10000;
            remaining = 3;
        } else
            return false;
    }
    return remaining == 0;
}

Json json_real(double value) {
    if (!std::isfinite(value))
        throw std::runtime_error("nonfinite native identity number");
    if (value == 0.0)
        value = 0.0;
    return Json::number(number_text(value));
}

Json json_u64(std::uint64_t value) { return Json::number(std::to_string(value)); }

NativeConfigValues parse_native_config(const std::string& text) {
    auto root = parse_json(text);
    only_fields(root, {"run", "clock", "instrument", "execution"});
    const auto& run = root.at("run");
    const auto& clock = root.at("clock");
    const auto& instrument = root.at("instrument");
    const auto& execution = root.at("execution");
    only_fields(run, {"session_key", "run_number"});
    only_fields(clock, {"input_tf", "script_tf", "timezone", "session", "chart_timezone"});
    only_fields(instrument, {"ticker", "tickerid", "type", "currency", "basecurrency", "description",
                             "country", "session_corrections", "session_holidays", "volumetype"});
    only_fields(execution, {"initial_capital", "point_value", "account_fx", "price_tick",
                            "slippage_ticks", "fee_kind", "fee_value", "quantity_grid",
                            "close_execution", "max_abs_units", "max_open_lots",
                            "allowed_open_directions", "initial_margin_fraction",
                            "limit_fill_penetration_ticks", "closing_prints"});
    NativeConfigValues n;
    n.present = true;
    n.session_key = require_text(run, "session_key");
    n.run_number = run.at("run_number").integer<std::uint64_t>();
    n.input_tf = require_text(clock, "input_tf");
    n.script_tf = require_text(clock, "script_tf");
    n.timezone = require_text(clock, "timezone");
    n.session = require_text(clock, "session");
    n.chart_timezone = require_text(clock, "chart_timezone");
    n.ticker = require_text(instrument, "ticker");
    n.tickerid = require_text(instrument, "tickerid");
    n.type = require_text(instrument, "type");
    n.currency = require_text(instrument, "currency");
    n.basecurrency = require_text(instrument, "basecurrency");
    n.description = require_text(instrument, "description");
    if (instrument.members.count("country")) n.country = require_text(instrument, "country");
    if (instrument.members.count("session_corrections")) {
        const auto& rows = instrument.at("session_corrections");
        if (rows.kind != Json::Kind::Array) throw std::runtime_error("expected session corrections");
        for (const auto& row : rows.items) {
            if (row.kind != Json::Kind::Array || row.items.size() != 2)
                throw std::runtime_error("expected [yyyymmdd, session]");
            const auto session = row.items[1].text();
            if (session.find('\0') != std::string::npos || !semantic_utf8(session))
                throw std::runtime_error("invalid session text");
            n.session_corrections.emplace_back(row.items[0].integer<std::int32_t>(), session);
        }
    }
    if (instrument.members.count("session_holidays")) {
        const auto& rows = instrument.at("session_holidays");
        if (rows.kind != Json::Kind::Array) throw std::runtime_error("expected session holidays");
        for (const auto& date : rows.items)
            n.session_holidays.push_back(date.integer<std::int32_t>());
    }
    n.volumetype = require_text(instrument, "volumetype");
    n.initial_capital = require_real(execution, "initial_capital");
    n.point_value = require_real(execution, "point_value");
    n.account_fx = require_real(execution, "account_fx");
    n.price_tick = require_real(execution, "price_tick");
    n.slippage_ticks = execution.at("slippage_ticks").integer<std::uint32_t>();
    if (n.slippage_ticks > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("native spec slippage_ticks exceeds native integer range");
    (void)parse_native_limit_fill_penetration(execution);
    auto fee = require_text(execution, "fee_kind");
    if (fee == "Percent")
        n.fee_kind = 0;
    else if (fee == "CashPerUnit")
        n.fee_kind = 1;
    else if (fee == "CashPerExecution")
        n.fee_kind = 2;
    else
        throw std::runtime_error("unknown native fee_kind");
    n.fee_value = require_real(execution, "fee_value");
    auto close = require_text(execution, "close_execution");
    if (close == "NextEligiblePoint")
        n.close_execution = 0;
    else if (close == "AfterCalculation")
        n.close_execution = 1;
    else
        throw std::runtime_error("unknown native close_execution");
    n.allowed_open_directions = execution.at("allowed_open_directions").integer<std::uint32_t>();
    const auto optional_field = [&](const char* key, auto apply) {
        if (!execution.members.count(key))
            throw std::runtime_error(std::string("missing field ") + key);
        if (execution.members.at(key).kind == Json::Kind::Null)
            return;
        apply();
    };
    optional_field("quantity_grid", [&] {
        n.quantity_grid = require_real(execution, "quantity_grid");
        n.optional_mask |= 1u;
    });
    optional_field("max_abs_units", [&] {
        n.max_abs_units = require_real(execution, "max_abs_units");
        n.optional_mask |= 2u;
    });
    optional_field("initial_margin_fraction", [&] {
        n.initial_margin_fraction = require_real(execution, "initial_margin_fraction");
        n.optional_mask |= 4u;
    });
    optional_field("max_open_lots", [&] {
        n.max_open_lots = execution.at("max_open_lots").integer<std::uint64_t>();
        n.optional_mask |= 8u;
    });
    // A file without the word is one of a feed that sends no closing prints. The facts of a script's symbol
    // say false, true and "all" with 0, 1 and 2, and these are taken here, too. "last" is true, said in full.
    if (const auto* prints = execution.find("closing_prints")) {
        const std::string word = prints->kind == Json::Kind::String ? prints->text() : "";
        n.last_print = word == "last";
        const double said = prints->kind == Json::Kind::Bool ? prints->value == "true"
            : prints->kind == Json::Kind::Number ? prints->real() : word == "all" ? 2 : n.last_print ? 1 : -1;
        if (said != 0 && said != 1 && said != 2)
            throw std::runtime_error("native spec closing_prints must be true, false, \"last\" or \"all\"");
        if (said > 0)
            n.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS;
        if (said == 2)
            n.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS;
    }
    return n;
}

void apply_native_config(NativeClockBindings& clock, const NativeConfigValues& native) {
    auto match = [&](const char* flag, const std::string& cli, const std::string& cfg) {
        if (clock.explicit_flags.count(flag) && cli != cfg)
            throw std::runtime_error(std::string("CLI ") + flag + " contradicts native-config");
    };
    match("--input-tf", clock.input_tf, native.input_tf);
    match("--script-tf", clock.script_tf, native.script_tf);
    match("--timezone", clock.timezone, native.timezone);
    match("--session", clock.session, native.session);
    match("--chart-timezone", clock.chart_timezone, native.chart_timezone);
    match("--symbol", clock.symbol, native.tickerid);
    if (!clock.explicit_flags.count("--input-tf"))
        clock.input_tf = native.input_tf;
    if (!clock.explicit_flags.count("--script-tf"))
        clock.script_tf = native.script_tf;
    if (!clock.explicit_flags.count("--timezone"))
        clock.timezone = native.timezone;
    if (!clock.explicit_flags.count("--session"))
        clock.session = native.session;
    if (!clock.explicit_flags.count("--chart-timezone"))
        clock.chart_timezone = native.chart_timezone;
    if (!clock.explicit_flags.count("--symbol"))
        clock.symbol = native.tickerid;
}

pineforge::NativeRunSpec native_run_spec(const NativeConfigValues& native) {
    pineforge::NativeRunSpec spec;
    spec.identity.session_key = native.session_key;
    spec.identity.run_number = native.run_number;
    spec.input_tf = native.input_tf;
    spec.script_tf = native.script_tf;
    spec.ticker = native.ticker;
    spec.tickerid = native.tickerid;
    spec.type = native.type;
    spec.currency = native.currency;
    spec.basecurrency = native.basecurrency;
    spec.description = native.description;
    spec.country = native.country;
    spec.session_corrections = native.session_corrections;
    spec.session_holidays = native.session_holidays;
    pineforge::take_days_off(spec.session_corrections, spec.session_holidays);
    spec.volumetype = native.volumetype;
    spec.timezone = native.timezone;
    spec.session = native.session;
    spec.chart_timezone = native.chart_timezone;
    spec.initial_capital = native.initial_capital;
    spec.point_value = native.point_value;
    spec.account_fx = native.account_fx;
    spec.price_tick = native.price_tick;
    spec.slippage_ticks = native.slippage_ticks;
    spec.fee_kind = static_cast<pineforge::NativeFeeKind>(native.fee_kind);
    spec.fee_value = native.fee_value;
    spec.close_execution = static_cast<pineforge::NativeCloseExecution>(native.close_execution);
    spec.allowed_open_directions =
        static_cast<pineforge::NativeOpenDirections>(native.allowed_open_directions);
    if (native.optional_mask & 1u)
        spec.quantity_grid = native.quantity_grid;
    if (native.optional_mask & 2u)
        spec.max_abs_units = native.max_abs_units;
    if (native.optional_mask & 4u)
        spec.initial_margin_fraction = native.initial_margin_fraction;
    if (native.optional_mask & 8u)
        spec.max_open_lots = native.max_open_lots;
    spec.closing_prints = (native.optional_mask & PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS) != 0;
    spec.prints_at_breaks = (native.optional_mask & PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS) != 0;
    // Without a native configuration these are the clocks of a script's chart.
    spec.restart_periods_each_year = !native.present;
    return spec;
}

void require_timezone_files(const std::string& timezone, const std::string& chart_timezone) {
    for (const auto* zone : {&timezone, &chart_timezone})
        (void)pineforge::native_calendar::timezone_lookup_accepted(*zone);
}

void validate_native_config(NativeConfigValues& native) {
    auto spec = native_run_spec(native);
    require_timezone_files(native.timezone, native.chart_timezone);
    const auto result = pineforge::normalize_native_run_spec(spec);
    if (!result)
        throw std::runtime_error(spec_error(result.error));
    native.fee_value = spec.fee_value;
    const auto input = pineforge::native_calendar::parse_timeframe(native.input_tf);
    const auto script = pineforge::native_calendar::parse_timeframe(native.script_tf);
    if (!input || !script)
        throw std::runtime_error("native spec timeframe is invalid");
    const auto stream = pineforge::native_calendar::stream_compatibility(*input, *script);
    switch (stream.pairing) {
    case pineforge::native_calendar::TimeframePairing::Passthrough:
    case pineforge::native_calendar::TimeframePairing::SameUnitMultiple:
    case pineforge::native_calendar::TimeframePairing::FixedDivisible:
    case pineforge::native_calendar::TimeframePairing::FixedToCalendar:
    case pineforge::native_calendar::TimeframePairing::CalendarToCalendar:
        break;
    default:
        throw std::runtime_error("native spec timeframes are incompatible");
    }
}

void read_pieces(const std::string& path, std::size_t limit,
                 const std::function<void(std::string_view)>& use) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read artifact: " + path);
    std::size_t size = 0;
    char buffer[65536];
    while (in) {
        in.read(buffer, sizeof buffer);
        const auto count = static_cast<std::size_t>(in.gcount());
        size += count;
        if (size > limit)
            throw std::runtime_error("artifact exceeds size limit");
        use({buffer, count});
    }
    if (!in.eof())
        throw std::runtime_error("artifact read failed");
}

std::string file_sha256(const std::string& path, std::size_t limit) {
    Sha256 digest;
    read_pieces(path, limit, [&](std::string_view piece) { digest.update(piece); });
    return digest.hex();
}

std::size_t warmup_columns(std::string_view header) {
    if (!header.empty() && header.back() == '\r')
        header.remove_suffix(1);
    if (header.substr(0, 3) == "\xef\xbb\xbf")  // some programs write a byte order mark in front of the names
        header.remove_prefix(3);
    if (header != "timestamp,open,high,low,close,volume" && header != "timestamp,open,high,low,close")
        throw std::runtime_error("warmup CSV header must be timestamp,open,high,low,close,volume");
    return 1 + static_cast<std::size_t>(std::count(header.begin(), header.end(), ','));
}

namespace {

// A market that publishes no volume: no such column, an empty cell or NaN.
bool no_volume(std::string_view cell) {
    return cell.find_first_not_of(" \t") == cell.npos || cell == "NaN" || cell == "nan";
}

// The rows of a warmup CSV, handed over in pieces of any size. Of the text only
// a line whose end has not come yet is kept.
class WarmupRows {
    std::size_t columns_ = 0;  // of the header, which comes first
    std::uint64_t line_ = 0;
    bool ends_ = false;  // whether the file ends in the line at hand
    std::string begun_;
    std::vector<pf_bar_t> bars_;
    pineforge::StampUnits units_{0};  // the times of all of them

    [[noreturn]] static void refuse_time(std::uint64_t line, std::int64_t stamp) {
        throw std::runtime_error("warmup line " + std::to_string(line) + pineforge::StampUnits::text(stamp));
    }
    void row(std::string_view text) {
        if (!columns_) {
            columns_ = warmup_columns(text);
            return;
        }
        if (!text.empty() && text.back() == '\r')
            text.remove_suffix(1);
        if (text.empty())
            throw std::runtime_error("blank warmup row");
        std::array<std::string_view, 6> cells;
        std::size_t count = 0, begin = 0;
        for (;;) {
            const auto end = text.find(',', begin);
            if (count < cells.size())
                cells[count] = text.substr(begin, end - begin);
            ++count;
            if (end == text.npos)
                break;
            begin = end + 1;
        }
        if (count != columns_)
            throw std::runtime_error("warmup"
                + pineforge::RowCells(columns_, columns_, false).text({line_, count}, ends_));
        auto stamp = parse_json(cells[0]).integer<std::int64_t>();
        if (pineforge::StampUnits::no_time(stamp))
            refuse_time(line_, stamp);
        pf_bar_t b{};
        b.timestamp = stamp;
        b.open = parse_json(cells[1]).real();
        b.high = parse_json(cells[2]).real();
        b.low = parse_json(cells[3]).real();
        b.close = parse_json(cells[4]).real();
        b.volume = no_volume(cells[5]) ? std::numeric_limits<double>::quiet_NaN()
                                       : parse_json(cells[5]).real();
        // A price at or below 0 can say that nothing traded, and then the others say nothing. The run judges it.
        const bool judged = std::min({b.open, b.high, b.low, b.close}) <= 0;
        if (!judged && (b.high < std::max(b.open, b.close) || b.low > std::min(b.open, b.close)))
            throw std::runtime_error("warmup line " + std::to_string(line_) + pineforge::odd_row_time(stamp) + ": "
                + pineforge::odd_price_text(b) + (b.low > b.high ? "" : pineforge::kWidenRow));
        if (b.volume < 0)
            throw std::runtime_error("invalid warmup bar");
        if (!bars_.empty() && stamp <= bars_.back().timestamp)
            throw std::runtime_error("native warmup timestamps must be strictly increasing");
        bars_.push_back(b);
        units_.add(stamp);
        if (bars_.size() >= static_cast<std::size_t>(INT_MAX))
            throw std::runtime_error("too many warmup rows");
    }
    // A warmup holds no quotation marks. The refusal of a line that leaves one open says where it stands.
    void line(std::string_view text) {
        ++line_;
        try {
            row(text);
        } catch (...) {
            const auto mark = pineforge::open_quote(text).at;
            if (mark == text.npos)
                throw;
            throw std::runtime_error("warmup" + pineforge::open_quote_text(
                line_, pineforge::column_behind(text.substr(0, mark))));
        }
    }

public:
    void reserve(std::size_t rows) { bars_.reserve(rows); }
    void add(std::string_view text) {
        for (;;) {
            const auto end = text.find('\n');
            const auto piece = text.substr(0, end);
            if (begun_.size() + piece.size() > kMaxFrame)
                throw std::runtime_error("input line exceeds 1 MiB");
            if (end == text.npos) {
                begun_.append(piece);
                return;
            }
            if (begun_.empty()) {
                line(piece);
            } else {
                begun_.append(piece);
                line(begun_);
                begun_.clear();
            }
            text.remove_prefix(end + 1);
        }
    }
    std::vector<pf_bar_t> finish() {
        if (!begun_.empty()) {
            ends_ = true;
            line(begun_);
        }
        if (!columns_)
            throw std::runtime_error("empty warmup");
        if (bars_.empty())
            throw std::runtime_error("warmup requires at least one bar");
        if (units_.seconds())
            refuse_time(2, bars_.front().timestamp);  // the first line behind the names
        return std::move(bars_);
    }
};

// No more rows than this can follow the header. The shortest row that is
// accepted, 0,1,1,1,1 and its line end, has 10 bytes.
std::size_t most_rows(const std::string& path, std::size_t limit) {
    std::size_t lines = 0, bytes = 0;
    read_pieces(path, limit, [&](std::string_view piece) {
        lines += static_cast<std::size_t>(std::count(piece.begin(), piece.end(), '\n'));
        bytes += piece.size();
    });
    return std::min(lines, bytes / 10);
}

}  // namespace

WarmupFile read_warmup(const std::string& path, std::size_t limit,
                       std::optional<std::size_t> counted) {
    WarmupFile file;
    WarmupRows rows;
    // Room for every row at once: an array that grows holds the rows twice for
    // a moment. A pipe can be read only once, so there it has to grow.
    std::error_code none;
    if (counted)
        rows.reserve(*counted);
    else if (std::filesystem::is_regular_file(path, none))
        rows.reserve(most_rows(path, limit));
    // A refused row ends the reading: nobody needs the digest then, and a pipe may have no end.
    struct Refused {};
    const auto keep_refusal = [&](const auto& step) {
        try {
            step();
        } catch (...) {
            file.refused = std::current_exception();
            throw Refused{};
        }
    };
    Sha256 digest;
    try {
        read_pieces(path, limit, [&](std::string_view piece) {
            digest.update(piece);
            keep_refusal([&] { rows.add(piece); });
        });
        keep_refusal([&] { file.bars = rows.finish(); });
        file.sha256 = digest.hex();
    } catch (const Refused&) {
        // file.refused says why.
    }
    return file;
}

std::vector<pf_bar_t> history(const std::string& csv) {
    WarmupRows rows;
    rows.add(csv);
    return rows.finish();
}

DayHoursSetting day_hours_setting(bool in_native_config) {
    using Text = const std::string&;
    if (!in_native_config)
        return [](Text date, Text hours) { return "--syminfo session_corrections=" + date + '=' + hours; };
    return [](Text date, Text hours) {
        return "[" + date + ",\"" + hours + "\"] in the native config's session_corrections";
    };
}

std::string closing_prints_advice(bool in_native_config, bool longer) {
    return std::string(longer ? ". If the feed sends the closing auction's price as a row of its own, set "
                              : ". If the feed sends closing prints, set ") +
           (in_native_config ?"closing_prints in the native config, \"last\"" : "--syminfo closing_prints=last") +
           " for one at the last close of each trading day, " + (in_native_config ? "\"all\"" : "closing_prints=all") +
           " if it sends one in front of each break inside that day as well, such as noon or the end of a night";
}

std::string early_and_late_advice(const std::string& session, const std::string& timezone, std::int64_t timestamp) {
    if (!session_in_premarket(session, timezone, timestamp) && !session_in_postmarket(session, timezone, timestamp))
        return {};
    return ". If the chart has early and late bars, give the run its whole day: all of its hours in --session, the"
           " regular ones in --syminfo regular_hours, and --syminfo session_kind=extended. For a share in New York"
           " --market-profile us-shares-extended has them";
}

// Both types have the same fields in the same order; the C interface of the
// engine takes the array the same way.
static const pineforge::Bar* rows_of(const std::vector<pf_bar_t>& bars) {
    static_assert(sizeof(pf_bar_t) == sizeof(pineforge::Bar) &&
                  offsetof(pf_bar_t, timestamp) == offsetof(pineforge::Bar, timestamp));
    return reinterpret_cast<const pineforge::Bar*>(bars.data());
}

// The hours of the run, and the dates that it lists by themselves.
static pineforge::SymInfo symbol_of(const NativeConfigValues& spec) {
    pineforge::SymInfo symbol;
    symbol.timezone = spec.timezone;
    symbol.session = spec.session;
    symbol.session_corrections = spec.session_corrections;
    symbol.session_holidays = spec.session_holidays;
    return symbol;
}

RowOpenings::RowOpenings(const NativeConfigValues& spec, const std::vector<pf_bar_t>& warmup,
                         pineforge::SessionDates listed)
    : listed_(std::move(listed)) {
    namespace internal = pineforge::internal;
    const auto unit = pineforge::calendar_period_for(spec.input_tf);
    if (spec.present || unit == pineforge::CalendarPeriod::NONE) return;
    symbol_ = symbol_of(spec);
    const internal::TradingCalendarScope dates(nullptr, &listed_, &symbol_);
    stamps_ = internal::row_stamps(rows_of(warmup), warmup.size(), unit, spec.timezone, spec.session);
    elsewhere_ = std::any_of(warmup.begin(), warmup.end(), [&](const pf_bar_t& row) {
        return !internal::opening_of_row(row.timestamp, *stamps_, spec.timezone, spec.session).in_place;
    });
}

std::int64_t RowOpenings::of(std::int64_t stamp) const {
    namespace internal = pineforge::internal;
    if (!stamps_) return stamp;
    const internal::TradingCalendarScope dates(nullptr, &listed_, &symbol_);
    const auto row = internal::opening_of_row(stamp, *stamps_, symbol_.timezone, symbol_.session);
    return row.in_place || elsewhere_ ? row.opens : stamp;
}

bool RowOpenings::on_no_day(std::int64_t stamp) const {
    namespace internal = pineforge::internal;
    if (!stamps_) return false;
    const internal::TradingCalendarScope dates(nullptr, &listed_, &symbol_);
    return internal::stands_for_no_day(stamp, *stamps_, symbol_.timezone, symbol_.session);
}

namespace {

// The hours whose bars count from the full hour ahead of the opening, if every bar of the history opens with one of
// them. TradingView's bars of an hour do in Hong Kong. `times` is what the history was judged by.
std::string hours_that_fit(pineforge::NativeRunSpec times, bool native, const pineforge::Bar* rows, int count) {
    namespace calendar = pineforge::native_calendar;
    const auto given = calendar::parse_session(times.session, times.timezone);
    times.session = given ? calendar::hours_from_full_hour(*given) : std::string();
    const auto hours = times.session.empty() ? std::nullopt : calendar::parse_session(times.session, times.timezone);
    if (!hours) return {};
    // A chart with early and late bars needs longer hours. A bar at a close can be the feed's print.
    calendar::SessionDayMemo memo;
    memo.own_hours(*hours, times.session_corrections);
    if (!std::all_of(rows, rows + count, [&](const pineforge::Bar& bar) {
            return calendar::in_session(*hours, bar.timestamp, memo)
                || calendar::in_session(*hours, bar.timestamp - 1, memo);
        })) return {};
    constexpr auto labels = pineforge::NativeInputPolicy::Batch;  // a bar that is missing is another matter
    const auto result = native ? pineforge::preflight_native_inputs(times, rows, count, labels)
                               : pineforge::preflight_native_inputs(times, rows, count, labels, calendar::as_written);
    return result.ok() ? ". Every bar of this history fits the hours " + times.session
                             + ", which count their bars from the full hour: give the run these" : std::string();
}

}  // namespace

void require_native_warmup(const NativeConfigValues& spec, const std::vector<pf_bar_t>& bars, bool advises) {
    if (bars.empty())
        throw std::runtime_error("warmup requires at least one bar");
    if (bars.size() > static_cast<std::size_t>(INT_MAX))
        throw std::runtime_error("too many warmup rows");
    const auto input = pineforge::native_calendar::parse_timeframe(spec.input_tf);
    const auto script = pineforge::native_calendar::parse_timeframe(spec.script_tf);
    if (!input || !script)
        throw std::runtime_error("native spec timeframe is invalid");
    const auto stream = pineforge::native_calendar::stream_compatibility(*input, *script);
    switch (stream.pairing) {
    case pineforge::native_calendar::TimeframePairing::Passthrough:
    case pineforge::native_calendar::TimeframePairing::SameUnitMultiple:
    case pineforge::native_calendar::TimeframePairing::FixedDivisible:
    case pineforge::native_calendar::TimeframePairing::FixedToCalendar:
    case pineforge::native_calendar::TimeframePairing::CalendarToCalendar:
        break;
    default:
        throw std::runtime_error("native spec timeframes are incompatible");
    }
    const auto* rows = rows_of(bars);
    auto count = static_cast<int>(bars.size());
    // A script's row behind a close where the hours go on for a while is in the last bar in front of it. The engine
    // joins the two in the same way, and it gets the rows as they are.
    std::vector<pineforge::Bar> joined;
    const auto symbol = symbol_of(spec);
    if (!spec.present && input->is_fixed()) {
        if (const auto behind = pineforge::native_calendar::rows_behind_close(rows, bars.size(), *input, symbol)) {
            joined.resize(behind->count);
            behind->copy(rows, bars.size(), joined.data());
            rows = joined.data();
            count = static_cast<int>(joined.size());
        }
    }
    // The times are judged here. Which prices and volumes a run takes, the
    // engine says when it begins. Without a native configuration a strategy takes
    // its feed's labels: a day, a week or a month stands for the trading day that
    // its stamp names. In a script's hours every comma starts a new grid.
    auto times = native_run_spec(spec);
    times.legacy_tolerance = pineforge::NativeFeedTolerance::BatchStructuralBars;
    const auto result = spec.present
        ? pineforge::preflight_native_inputs(times, rows, count, pineforge::NativeInputPolicy::StreamWarmup)
        : pineforge::preflight_native_inputs(times, rows, count, pineforge::NativeInputPolicy::FeedWarmup,
                                             pineforge::native_calendar::as_written);
    if (result.ok())
        return;
    constexpr auto alignment =
        "native warmup bar is not aligned to the configured calendar; warmup must contain chart bars "
        "at the input timeframe, labelled at session-aware opening times";
    switch (result.error) {
    case pineforge::NativeInputPreflightError::OffGridLabel:
    case pineforge::NativeInputPreflightError::Unaligned:
    case pineforge::NativeInputPreflightError::InSessionGap: {
        // What is wrong with a row of days is told by the opening of its day, which the hours know.
        const RowOpenings openings(spec, bars);
        const auto timestamp = openings.of(rows[result.index].timestamp);
        const auto calendar = pineforge::native_calendar::parse_session(spec.session, spec.timezone);
        pineforge::native_calendar::SessionDayMemo memo;
        if (calendar) memo.own_hours(*calendar, spec.session_corrections);
        const bool prints = (spec.optional_mask & PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS) != 0;
        if (result.error == pineforge::NativeInputPreflightError::OffGridLabel) {
            if (calendar && input->is_fixed() && pineforge::native_calendar::in_extension(*calendar, timestamp, memo))
                throw std::runtime_error(
                    pineforge::native_calendar::behind_close_text(alignment, *calendar, timestamp));
            // Its neighbours open by the hours as the judge above has read them.
            const auto judge = spec.present ? calendar
                : pineforge::native_calendar::parse_session(spec.session, spec.timezone,
                                                            pineforge::native_calendar::as_written);
            pineforge::native_calendar::SessionDayMemo its;
            if (judge) its.own_hours(*judge, spec.session_corrections);
            throw std::runtime_error(alignment + (judge ? pineforge::native_calendar::beside_bars_text(
                *judge, symbol, *input, timestamp, prints, its) : std::string())
                + hours_that_fit(times, spec.present, rows, count));
        }
        const auto trades = [&](std::int64_t ms) {
            return calendar && pineforge::native_calendar::in_session(*calendar, ms, memo);
        };
        // No interval of the calendar holds an unaligned bar. A gap can point
        // to an interval with no trading, even if earlier bars are missing. In
        // Monday's night on Sunday's evening the market trades beside the hours.
        if (result.error == pineforge::NativeInputPreflightError::InSessionGap
            && (!calendar || trades(timestamp) || (prints && trades(timestamp - 1))
                || pineforge::native_calendar::trades_beside_own_hours(*calendar, timestamp, memo)
                || pineforge::native_calendar::in_moved_night(*calendar, timestamp, memo)))
            throw std::runtime_error(pineforge::warmup_gap_text(
                "native warmup has an in-session gap", "native warmup has a bar outside the trading hours", times,
                openings.of(rows[result.index - 1].timestamp), timestamp)
                + (!spec.present && pineforge::native_calendar::counts_days(*input)
                    ? " A chart of several days needs finer bars where the market closes: --mode bars --input-tf 1D."
                    : ""));
        std::string words = std::string(alignment) + ". The market is closed at timestamp " +
                            std::to_string(timestamp) +
                            ". A ledger begun with such a bar cannot go on: begin a new one";
        // This check knows no list of all trading days, so it asks for the hours of such a day in any case.
        const auto longer = calendar ? pineforge::native_calendar::longer_day_text(
            *calendar, symbol, {}, timestamp, day_hours_setting(spec.present)) : std::string();
        words += longer;
        if (!prints && trades(timestamp - 1))  // the close itself
            words += closing_prints_advice(spec.present, !longer.empty());
        if (advises) words += early_and_late_advice(spec.session, spec.timezone, timestamp);
        throw std::runtime_error(words);
    }
    case pineforge::NativeInputPreflightError::OverlappingSlot:
        throw std::runtime_error("native warmup input intervals overlap");
    case pineforge::NativeInputPreflightError::NotStrictlyIncreasing:
        throw std::runtime_error("native warmup timestamps must be strictly increasing");
    case pineforge::NativeInputPreflightError::StructuralInvalid:
        throw std::runtime_error("invalid warmup bar");
    case pineforge::NativeInputPreflightError::CalendarFailure:
        throw std::runtime_error("native warmup calendar validation failed");
    default:
        throw std::runtime_error("native warmup preflight refused");
    }
}

Json timezone_rule_identity(std::string_view timezone, bool required) {
    if (timezone.empty()) {
        if (required)
            throw std::runtime_error("native spec timezone is unresolved");
        return identity_null();
    }
    if (!semantic_utf8(timezone) || timezone.find('\0') != std::string_view::npos)
        throw std::runtime_error("native spec timezone is unresolved");
    auto facts = pineforge::native_calendar::timezone_identity_descriptor(timezone);
    if (!facts || !facts->valid() ||
        facts->semantics_version !=
            pineforge::native_calendar::TimezoneIdentityDescriptor::kSemanticsVersion)
        throw std::runtime_error(
            "native timezone identity cannot be established: calendar resource facts are required");
    Json resources;
    resources.kind = Json::Kind::Array;
    for (const auto& path : facts->resource_paths) {
        auto bytes = read_resource_bytes(path);
        if (!bytes)
            throw std::runtime_error(
                "native timezone identity cannot be established: calendar resource is unreadable");
        resources.items.push_back(Json::object({{"sha256", Json::string(sha256_hex(*bytes))}}));
    }
    return Json::object({
        {"semantics_version", json_u64(facts->semantics_version)},
        {"kind", json_u64(static_cast<std::uint32_t>(facts->kind))},
        {"kind_name", Json::string(timezone_kind_name(facts->kind))},
        {"input", Json::string(facts->input)},
        {"effective_definition", Json::string(facts->effective_definition)},
        {"zoneinfo_root", facts->zoneinfo_root.empty() ? identity_null()
                                                       : Json::string(facts->zoneinfo_root)},
        {"resources", std::move(resources)},
    });
}

Json identity_json(const LegacyIdentityFields& fields, const ArtifactDigests& artifacts) {
    Json j = Json::object({{"schema", Json::string("pineforge-native-ledger/v1")},
                           {"library", Json::string(artifacts.library)},
                           {"warmup", Json::string(artifacts.warmup)},
                           {"mode", Json::string(fields.mode)},
                           {"input_tf", Json::string(fields.input_tf)},
                           {"script_tf", Json::string(fields.script_tf)},
                           {"session", Json::string(fields.session)},
                           {"timezone", Json::string(fields.timezone)},
                           {"chart_timezone", Json::string(fields.chart_timezone)},
                           {"symbol", Json::string(fields.symbol)},
                           {"name", Json::string(fields.name)},
                           {"webhook", Json::string(fields.webhook)},
                           {"parser", Json::string(sha256_hex(""))},
                           {"parser_config", Json::string(sha256_hex("{}"))}});
    Json input, overrides;
    input.kind = overrides.kind = Json::Kind::Array;
    for (const auto& [k, v] : fields.inputs)
        input.items.push_back(Json::object({{"key", Json::string(k)}, {"value", Json::string(v)}}));
    for (const auto& [k, v] : fields.overrides)
        overrides.items.push_back(
            Json::object({{"key", Json::string(k)}, {"value", Json::string(v)}}));
    Json metadata = Json::object({});
    for (const auto& [k, v] : fields.syminfo) {
        if (k == "session_corrections" || k == "session_holidays") {
            auto& rows = metadata.members[k];
            rows.kind = Json::Kind::Array;
            rows.items.push_back(Json::string(v));
        } else {
            metadata.members[k] = Json::string(v);
        }
    }
    j.members["syminfo"] = metadata;
    j.members["inputs"] = input;
    j.members["overrides"] = overrides;
    return j;
}

std::string identity_document(const LegacyIdentityFields& fields, const std::string& warmup,
                              const std::string& library) {
    return identity_json(fields, ArtifactDigests{sha256_hex(warmup), sha256_hex(library)}).dump();
}

std::string identity(const LegacyIdentityFields& fields, const std::string& warmup,
                     const std::string& library) {
    return sha256_hex(identity_document(fields, warmup, library));
}

Json native_identity_json(const NativeConfigValues& native, const std::string& mode,
                          const std::string& name, const std::string& webhook,
                          const ArtifactDigests& artifacts) {
    Json execution = Json::object({
        {"initial_capital", json_real(native.initial_capital)},
        {"point_value", json_real(native.point_value)},
        {"account_fx", json_real(native.account_fx)},
        {"price_tick", json_real(native.price_tick)},
        {"slippage_ticks", json_u64(native.slippage_ticks)},
        {"fee_kind", json_u64(native.fee_kind)},
        {"fee_value", json_real(native.fee_value)},
        {"close_execution", json_u64(native.close_execution)},
        {"allowed_open_directions", json_u64(native.allowed_open_directions)},
        {"quantity_grid", native.optional_mask & 1u ? json_real(native.quantity_grid) : identity_null()},
        {"max_abs_units", native.optional_mask & 2u ? json_real(native.max_abs_units) : identity_null()},
        {"initial_margin_fraction",
         native.optional_mask & 4u ? json_real(native.initial_margin_fraction) : identity_null()},
        {"max_open_lots", native.optional_mask & 8u ? json_u64(native.max_open_lots) : identity_null()},
    });
    if (native.optional_mask & PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS)
        execution.members["closing_prints"] = native.optional_mask & PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS
            ? Json::string("all") : Json::boolean(true);
    Json j = Json::object({
        {"schema", Json::string("pineforge-native-run/v1")},
        {"consumer", Json::string(pineforge::kNativeConsumerSemanticVersion)},
        {"driver", Json::string(pineforge::kNativeDriverSemanticVersion)},
        {"calendar", Json::string(pineforge::kNativeCalendarSemanticVersion)},
        {"library", Json::string(artifacts.library)},
        {"warmup", Json::string(artifacts.warmup)},
        {"mode", Json::string(mode)},
        {"parser", Json::string(sha256_hex(""))},
        {"parser_config", Json::string(sha256_hex("{}"))},
        {"timezone_dependency", timezone_rule_identity(native.timezone, true)},
        {"chart_timezone_dependency", timezone_rule_identity(native.chart_timezone, false)},
        {"run", Json::object({{"session_key", Json::string(native.session_key)},
                              {"run_number", json_u64(native.run_number)}})},
        {"clock", Json::object({{"input_tf", Json::string(native.input_tf)},
                                {"script_tf", Json::string(native.script_tf)},
                                {"timezone", Json::string(native.timezone)},
                                {"session", Json::string(native.session)},
                                {"chart_timezone", Json::string(native.chart_timezone)}})},
        {"instrument",
         Json::object({{"ticker", Json::string(native.ticker)},
                       {"tickerid", Json::string(native.tickerid)},
                       {"type", Json::string(native.type)},
                       {"currency", Json::string(native.currency)},
                       {"basecurrency", Json::string(native.basecurrency)},
                       {"description", Json::string(native.description)},
                       {"volumetype", Json::string(native.volumetype)}})},
        {"execution", execution},
        {"name", Json::string(name)},
        {"webhook", Json::string(webhook)},
    });
    auto& instrument = j.members["instrument"].members;
    if (!native.country.empty()) instrument["country"] = Json::string(native.country);
    for (const auto& [date, session] : native.session_corrections) {
        auto& rows = instrument["session_corrections"];
        rows.kind = Json::Kind::Array;
        Json row;
        row.kind = Json::Kind::Array;
        row.items = {json_u64(date), Json::string(session)};
        rows.items.push_back(std::move(row));
    }
    for (const auto date : native.session_holidays) {
        auto& rows = instrument["session_holidays"];
        rows.kind = Json::Kind::Array;
        rows.items.push_back(json_u64(date));
    }
    return j;
}

std::string native_identity_document(const NativeConfigValues& native, const std::string& mode,
                                     const std::string& name, const std::string& webhook,
                                     const std::string& warmup, const std::string& library) {
    return native_identity_json(native, mode, name, webhook,
                                ArtifactDigests{sha256_hex(warmup), sha256_hex(library)}).dump();
}

std::string native_identity(const NativeConfigValues& native, const std::string& mode,
                            const std::string& name, const std::string& webhook,
                            const std::string& warmup, const std::string& library) {
    return sha256_hex(native_identity_document(native, mode, name, webhook, warmup, library));
}

// The part that a name of the document belongs to. Whatever isn't named here is a setting of the run.
static const char* identity_part(const std::string& name) {
    for (const char* of_module : {"schema", "consumer", "driver", "calendar", "parser", "parser_config"})
        if (name == of_module) return "module";
    for (const char* fact : {"symbol", "session", "timezone"})
        if (name == fact) return "facts";
    // What the system's own files say of a zone. They can change without the run.
    if (name == "timezone_dependency" || name == "chart_timezone_dependency") return "zone_rules";
    return name == "webhook" ? "webhook" : "settings";
}

std::string identity_parts(const Json& document, const std::vector<IdentityPiece>& bound) {
    std::map<std::string, Json> parts;
    for (const char* always : {"module", "facts", "listed_days", "settings", "webhook"})
        parts[always] = Json::object({});
    const auto put = [&parts](const std::string& part, const std::string& name, Json value) {
        parts.try_emplace(part, Json::object({})).first->second.members[name] = std::move(value);
    };
    auto sums = Json::object({{"schema_version", Json::string("pineforge-ledger-identity-parts/v1")}});
    for (const auto& [name, value] : document.members) {
        if (name == "library" || name == "warmup") {
            sums.members[name] = value; // the sum of the file itself
        } else if (name == "clock") {
            for (const auto& [own, said] : value.members) put(identity_part(own), own, said);
        } else if (name == "syminfo" || name == "instrument") {
            auto facts = Json::object({});
            for (const auto& [own, said] : value.members) {
                if (own == "session_holidays" || own == "session_corrections") put("listed_days", own, said);
                else facts.members[own] = said;
            }
            put("facts", name, std::move(facts));
        } else {
            put(identity_part(name), name, value);
        }
    }
    for (const auto& [part, name, text] : bound) put(part, name, Json::string(text));
    for (const auto& [part, members] : parts) sums.members[part] = Json::string(sha256_hex(members.dump()));
    return sums.dump();
}

std::string other_identity_parts(const std::string& noted, const std::string& now) {
    if (noted.empty()) return {};
    const auto was = parse_json(noted), is = parse_json(now);
    auto all = was.members;
    all.insert(is.members.begin(), is.members.end());
    std::string names;
    for (const auto& [name, sum] : all) {
        const auto *before = was.find(name), *after = is.find(name);
        if (!before || !after || !(*before == *after)) names += (names.empty() ? "" : ", ") + name;
    }
    return names;
}

}  // namespace pineforge::live

// SPDX-License-Identifier: Apache-2.0
#include "native_startup.hpp"
#include "capabilities.hpp"
#include "transport.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_calendar.hpp>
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

bool posix_has_dst(std::string_view definition) {
    std::size_t position = 0;
    if (!definition.empty() && definition.front() == '<') {
        position = definition.find('>');
        if (position == std::string_view::npos)
            throw std::runtime_error("chart timezone rules cannot be inspected");
        ++position;
    } else {
        while (position < definition.size() &&
               ((definition[position] >= 'A' && definition[position] <= 'Z') ||
                (definition[position] >= 'a' && definition[position] <= 'z')))
            ++position;
    }
    while (position < definition.size() &&
           (definition[position] == '+' || definition[position] == '-' || definition[position] == ':' ||
            (definition[position] >= '0' && definition[position] <= '9')))
        ++position;
    return position < definition.size();
}

bool tzfile_has_dst(const std::string& bytes, std::int64_t first_timestamp) {
    const auto unsigned_value = [&](std::size_t offset, std::size_t width) {
        if (offset > bytes.size() || width > bytes.size() - offset)
            throw std::runtime_error("chart timezone rules cannot be inspected");
        std::uint64_t value = 0;
        for (std::size_t index = 0; index < width; ++index)
            value = (value << 8) | static_cast<unsigned char>(bytes[offset + index]);
        return value;
    };
    const auto block_size = [&](std::size_t header, std::size_t width) {
        if (header > bytes.size() || bytes.size() - header < 44 || bytes.compare(header, 4, "TZif"))
            throw std::runtime_error("chart timezone rules cannot be inspected");
        return unsigned_value(header + 36, 4) * 6 + unsigned_value(header + 40, 4) +
            unsigned_value(header + 32, 4) * (width + 1) +
            unsigned_value(header + 28, 4) * (width + 4) +
            unsigned_value(header + 24, 4) + unsigned_value(header + 20, 4);
    };
    std::size_t header = 0, width = 4;
    auto length = block_size(header, width);
    if (length > bytes.size() - 44)
        throw std::runtime_error("chart timezone rules cannot be inspected");
    if (bytes[4] != '\0') {
        if (bytes[4] != '2' && bytes[4] != '3' && bytes[4] != '4')
            throw std::runtime_error("chart timezone rules cannot be inspected");
        header = 44 + static_cast<std::size_t>(length);
        width = 8;
        length = block_size(header, width);
    }
    if (length > bytes.size() - header - 44)
        throw std::runtime_error("chart timezone rules cannot be inspected");
    const auto count = unsigned_value(header + 32, 4);
    const auto types = unsigned_value(header + 36, 4);
    const auto data = header + 44;
    const auto type_data = data + count * (width + 1);
    if (!types || types > 256)
        throw std::runtime_error("chart timezone rules cannot be inspected");
    const auto daylight = [&](std::uint64_t index) {
        if (index >= types)
            throw std::runtime_error("chart timezone rules cannot be inspected");
        return unsigned_value(type_data + index * 6 + 4, 1) != 0;
    };
    bool previous = daylight(0);
    for (std::uint64_t index = 0; index < count; ++index) {
        auto raw = unsigned_value(data + index * width, width);
        if (width == 4 && (raw & 0x80000000ULL)) raw |= 0xffffffff00000000ULL;
        const auto timestamp = raw <= static_cast<std::uint64_t>(INT64_MAX)
            ? static_cast<std::int64_t>(raw) : -static_cast<std::int64_t>(~raw) - 1;
        const bool next = daylight(unsigned_value(data + count * width + index, 1));
        if (timestamp >= first_timestamp / 1000 && previous != next)
            return true;
        previous = next;
    }
    const auto footer = data + static_cast<std::size_t>(length);
    if (width == 8 && footer < bytes.size() && bytes[footer] == '\n') {
        const auto end = bytes.find('\n', footer + 1);
        if (end == std::string::npos)
            throw std::runtime_error("chart timezone rules cannot be inspected");
        return posix_has_dst(std::string_view(bytes).substr(footer + 1, end - footer - 1));
    }
    return false;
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
                            "limit_fill_penetration_ticks"});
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
    return spec;
}

void validate_native_config(NativeConfigValues& native) {
    if (!native.input_tf.empty() && native.input_tf.back() == 'M')
        throw std::runtime_error("native stream refuses monthly input");
    auto spec = native_run_spec(native);
    const auto result = pineforge::normalize_native_run_spec(spec);
    if (!result)
        throw std::runtime_error(spec_error(result.error));
    native.fee_value = spec.fee_value;
    const auto input = pineforge::native_calendar::parse_timeframe(native.input_tf);
    const auto script = pineforge::native_calendar::parse_timeframe(native.script_tf);
    if (!input || !script)
        throw std::runtime_error("native spec timeframe is invalid");
    const auto stream = pineforge::native_calendar::stream_compatibility(*input, *script);
    if (stream.pairing == pineforge::native_calendar::TimeframePairing::StreamMonthlyInputRefused)
        throw std::runtime_error("native stream refuses monthly input");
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

namespace {

// The rows of a warmup CSV, handed over in pieces of any size. Of the text only
// a line whose end has not come yet is kept.
class WarmupRows {
    bool header_ = false;
    std::string begun_;
    std::vector<pf_bar_t> bars_;

    void row(std::string_view text) {
        if (!text.empty() && text.back() == '\r')
            text.remove_suffix(1);
        if (!header_) {
            if (text != "timestamp,open,high,low,close,volume")
                throw std::runtime_error("warmup CSV header must be timestamp,open,high,low,close,volume");
            header_ = true;
            return;
        }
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
        if (count != cells.size())
            throw std::runtime_error("warmup requires six CSV columns");
        auto stamp = parse_json(cells[0]).integer<std::int64_t>();
        pf_bar_t b{};
        b.timestamp = stamp;
        b.open = parse_json(cells[1]).real();
        b.high = parse_json(cells[2]).real();
        b.low = parse_json(cells[3]).real();
        b.close = parse_json(cells[4]).real();
        b.volume = parse_json(cells[5]).real();
        if (stamp < 0 || b.low <= 0 || b.high < std::max(b.open, b.close) ||
            b.low > std::min(b.open, b.close) || b.high < b.low || b.volume < 0)
            throw std::runtime_error("invalid warmup bar");
        if (!bars_.empty() && stamp <= bars_.back().timestamp)
            throw std::runtime_error("native warmup timestamps must be strictly increasing");
        bars_.push_back(b);
        if (bars_.size() >= static_cast<std::size_t>(INT_MAX))
            throw std::runtime_error("too many warmup rows");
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
                row(piece);
            } else {
                begun_.append(piece);
                row(begun_);
                begun_.clear();
            }
            text.remove_prefix(end + 1);
        }
    }
    std::vector<pf_bar_t> finish() {
        if (!begun_.empty())
            row(begun_);
        if (!header_)
            throw std::runtime_error("empty warmup");
        if (bars_.empty())
            throw std::runtime_error("warmup requires at least one bar");
        return std::move(bars_);
    }
};

// No more rows than this can follow the header. The shortest row that is
// accepted, 0,1,1,1,1,0 and its line end, has 12 bytes.
std::size_t most_rows(const std::string& path, std::size_t limit) {
    std::size_t lines = 0, bytes = 0;
    read_pieces(path, limit, [&](std::string_view piece) {
        lines += static_cast<std::size_t>(std::count(piece.begin(), piece.end(), '\n'));
        bytes += piece.size();
    });
    return std::min(lines, bytes / 12);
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
    const auto keep_refusal = [&](const auto& step) {
        if (file.refused)
            return;
        try {
            step();
        } catch (...) {
            file.refused = std::current_exception();
        }
    };
    Sha256 digest;
    read_pieces(path, limit, [&](std::string_view piece) {
        digest.update(piece);
        keep_refusal([&] { rows.add(piece); });
    });
    keep_refusal([&] { file.bars = rows.finish(); });
    file.sha256 = digest.hex();
    return file;
}

std::vector<pf_bar_t> history(const std::string& csv) {
    WarmupRows rows;
    rows.add(csv);
    return rows.finish();
}

void require_native_warmup(const NativeConfigValues& spec, const std::vector<pf_bar_t>& bars) {
    if (bars.empty())
        throw std::runtime_error("warmup requires at least one bar");
    if (bars.size() > static_cast<std::size_t>(INT_MAX))
        throw std::runtime_error("too many warmup rows");
    const auto input = pineforge::native_calendar::parse_timeframe(spec.input_tf);
    const auto script = pineforge::native_calendar::parse_timeframe(spec.script_tf);
    if (!input || !script)
        throw std::runtime_error("native spec timeframe is invalid");
    const auto stream = pineforge::native_calendar::stream_compatibility(*input, *script);
    if (stream.pairing == pineforge::native_calendar::TimeframePairing::StreamMonthlyInputRefused)
        throw std::runtime_error("native stream refuses monthly input");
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
    // Both types have the same fields in the same order; the C interface of the
    // engine takes the array the same way.
    static_assert(sizeof(pf_bar_t) == sizeof(pineforge::Bar) &&
                  offsetof(pf_bar_t, timestamp) == offsetof(pineforge::Bar, timestamp));
    const auto result = pineforge::preflight_native_inputs(
        native_run_spec(spec), reinterpret_cast<const pineforge::Bar*>(bars.data()),
        static_cast<int>(bars.size()), pineforge::NativeInputPolicy::StreamWarmup);
    if (result.ok())
        return;
    constexpr auto alignment =
        "native warmup bar is not aligned to the configured calendar; warmup must contain chart bars "
        "at the input timeframe, labelled at session-aware opening times";
    switch (result.error) {
    case pineforge::NativeInputPreflightError::OffGridLabel:
        throw std::runtime_error(alignment);
    case pineforge::NativeInputPreflightError::Unaligned:
    case pineforge::NativeInputPreflightError::InSessionGap: {
        const auto timestamp = bars[static_cast<std::size_t>(result.index)].timestamp;
        // No interval of the calendar holds an unaligned bar. A gap can point
        // to an interval with no trading, even if earlier bars are missing.
        if (result.error == pineforge::NativeInputPreflightError::InSessionGap) {
            const auto calendar = pineforge::native_calendar::parse_session(spec.session, spec.timezone);
            if (!calendar || pineforge::native_calendar::in_session(*calendar, timestamp))
                throw std::runtime_error("native warmup has an in-session gap");
        }
        throw std::runtime_error(std::string(alignment) + ". The market is closed at timestamp " +
                                 std::to_string(timestamp) +
                                 ". A ledger begun with such a bar cannot go on: begin a new one");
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

bool chart_periods_tile(const pineforge::native_calendar::Timeframe& chart,
                        const pineforge::native_calendar::NativeInterval& last,
                        const pineforge::native_calendar::NativeInterval& next,
                        const pineforge::native_calendar::NativeSessionDay& next_day) {
    using Unit = pineforge::native_calendar::TimeframeUnit;
    if (!chart.valid() || (chart.unit() != Unit::Day && chart.unit() != Unit::Week))
        return false;
    constexpr std::int64_t day_ms = 86400000;
    const auto period = static_cast<std::int64_t>(chart.count()) *
                        (chart.unit() == Unit::Week ? 7 * day_ms : day_ms);
    const auto elapsed = next.eligible_open_ms - last.eligible_open_ms;
    if (elapsed % period == 0)
        return true;
    if (chart.unit() != Unit::Day || chart.count() < 2)
        return false;
    // The year's short last period, and nothing else: a closed 1 January, a
    // period that runs past 1 January, a part of a day and a short period
    // anywhere else in the year each fail one of these.
    const auto opening = pineforge::native_calendar::native_civil_date(next_day.ordinal);
    return opening.month == 1 && opening.day == 1 &&
           !next_day.spans.empty() &&
           next.open_ms == next_day.origin_ms &&
           next.eligible_open_ms == next_day.spans.front().first &&
           next.open_ms == last.next_period_open_ms &&
           elapsed > 0 && elapsed < period && elapsed % day_ms == 0;
}

void require_chart_calendar(const std::string& script_tf, const std::string& timezone,
                            std::int64_t first_timestamp, const std::string& session,
                            bool confirmed_chart_bars,
                            std::optional<std::int64_t> last_warmup_timestamp) {
    const auto clock = pineforge::native_calendar::parse_timeframe(script_tf);
    if (!clock)
        throw std::runtime_error("chart timeframe is invalid");
    using Unit = pineforge::native_calendar::TimeframeUnit;
    const bool calendar_chart = clock->unit() == Unit::Day || clock->unit() == Unit::Week;
    bool calendar_successors = false;
    if (calendar_chart) {
        const auto facts = pineforge::native_calendar::timezone_identity_descriptor(timezone);
        if (!facts || !facts->valid())
            throw std::runtime_error("chart timezone rules cannot be inspected");
        using Kind = pineforge::native_calendar::TimezoneSourceKind;
        bool daylight = facts->kind == Kind::PosixDefaultDst;
        if (facts->kind == Kind::PosixExplicit)
            daylight = posix_has_dst(facts->effective_definition);
        for (const auto& resource : facts->resource_paths) {
            const auto bytes = read_resource_bytes(resource);
            if (!bytes)
                throw std::runtime_error("chart timezone rules cannot be inspected");
            daylight = daylight || tzfile_has_dst(*bytes, first_timestamp);
        }
        if (daylight && (!confirmed_chart_bars || clock->count() != 1))
            throw std::runtime_error("daily/weekly chart delivery on a daylight-saving calendar is not supported yet; only confirmed count-1 daily/weekly bars are supported. Other counts and tick/clock delivery require a supported intraday chart; keep the configured session and timezone.");
        calendar_successors = daylight;
    }
    if (!calendar_chart && (!confirmed_chart_bars || !clock->is_fixed()))
        return;
    const auto calendar = pineforge::native_calendar::parse_session(session, timezone);
    if (!calendar)
        throw std::runtime_error("chart session calendar is invalid");
    constexpr std::int64_t horizon = 1098LL * 86400000;
    const auto live_start = last_warmup_timestamp.value_or(first_timestamp);
    if (live_start < first_timestamp || live_start > std::numeric_limits<std::int64_t>::max() - horizon)
        throw std::runtime_error("chart calendar admission horizon is out of range");
    const auto last_timestamp = live_start + horizon;
    const auto period = calendar_successors ? 0 : static_cast<std::int64_t>(clock->count()) *
                        (clock->unit() == Unit::Second ? 1000 :
                         clock->unit() == Unit::Day ? 86400000 :
                         clock->unit() == Unit::Week ? 604800000 : 60000);
    const auto refuse_tiling = [&] {
        throw std::runtime_error("chart delivery for a " + script_tf +
            " chart on this session calendar is not supported yet: its bars do not tile the calendar's trading days. Keep the configured session and timezone, and use a supported chart timeframe (on a daylight-saving calendar, an intraday timeframe that divides 60 minutes).");
    };
    std::optional<std::int64_t> previous_origin;
    std::optional<pineforge::native_calendar::NativeInterval> previous_calendar_interval;
    pineforge::native_calendar::SessionDayMemo calendar_memo;
    auto cursor = first_timestamp;
    while (cursor <= last_timestamp) {
        const auto day = pineforge::native_calendar::session_day_at(*calendar, cursor, calendar_memo);
        if (!day || day->next_origin_ms <= cursor)
            throw std::runtime_error("chart session-day origins cannot be inspected");
        if (!day->spans.empty()) {
            if (calendar_chart) {
                const auto interval = pineforge::native_calendar::interval_containing(
                    *calendar, *clock, day->spans.front().first, calendar_memo);
                if (!interval)
                    throw std::runtime_error("chart calendar intervals cannot be inspected");
                if (calendar_successors) {
                    if (interval->last_traded_close_ms <= interval->eligible_open_ms ||
                        interval->next_input_open_ms <= interval->eligible_open_ms)
                        throw std::runtime_error("chart calendar intervals cannot be inspected");
                    // As in confirmed input admission, the calendar supplies
                    // the next eligible opening, including closed days and
                    // offset changes. A weekly interval is visited on each
                    // of its session days before advancing to that successor.
                    if (previous_calendar_interval &&
                        interval->eligible_open_ms != previous_calendar_interval->eligible_open_ms &&
                        interval->eligible_open_ms != previous_calendar_interval->next_input_open_ms)
                        refuse_tiling();
                } else if (previous_calendar_interval &&
                           !chart_periods_tile(*clock, *previous_calendar_interval,
                                               *interval, *day))
                    refuse_tiling();
                previous_calendar_interval = interval;
            } else {
                if (previous_origin && (day->origin_ms - *previous_origin) % period != 0)
                    refuse_tiling();
                for (const auto& span : day->spans)
                    if ((span.first - day->origin_ms) % period != 0)
                        refuse_tiling();
                previous_origin = day->origin_ms;
            }
        }
        cursor = day->next_origin_ms;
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

static std::string identity_document(const LegacyIdentityFields& fields, const ArtifactDigests& artifacts) {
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
    return j.dump();
}

std::string identity(const LegacyIdentityFields& fields, const ArtifactDigests& artifacts) {
    return sha256_hex(identity_document(fields, artifacts));
}

std::string identity_document(const LegacyIdentityFields& fields, const std::string& warmup,
                              const std::string& library) {
    return identity_document(fields, ArtifactDigests{sha256_hex(warmup), sha256_hex(library)});
}

std::string identity(const LegacyIdentityFields& fields, const std::string& warmup,
                     const std::string& library) {
    return sha256_hex(identity_document(fields, warmup, library));
}

static std::string native_identity_document(const NativeConfigValues& native, const std::string& mode,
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
    return j.dump();
}

std::string native_identity(const NativeConfigValues& native, const std::string& mode,
                            const std::string& name, const std::string& webhook,
                            const ArtifactDigests& artifacts) {
    return sha256_hex(native_identity_document(native, mode, name, webhook, artifacts));
}

std::string native_identity_document(const NativeConfigValues& native, const std::string& mode,
                                     const std::string& name, const std::string& webhook,
                                     const std::string& warmup, const std::string& library) {
    return native_identity_document(native, mode, name, webhook,
                                    ArtifactDigests{sha256_hex(warmup), sha256_hex(library)});
}

std::string native_identity(const NativeConfigValues& native, const std::string& mode,
                            const std::string& name, const std::string& webhook,
                            const std::string& warmup, const std::string& library) {
    return sha256_hex(native_identity_document(native, mode, name, webhook, warmup, library));
}

}  // namespace pineforge::live

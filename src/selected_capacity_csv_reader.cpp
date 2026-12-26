#include "selected_capacity_csv_reader.hpp"
#include "open_quote.hpp"
#include "twin_columns.hpp"

#include <pineforge/run_failure.hpp>

#include <charconv>
#include <algorithm>
#include <string_view>
#include <cmath>
#include <ios>
#include <limits>
#include <new>
#include <system_error>

namespace pineforge::detail::selected_capacity {
namespace {

constexpr const char* kColumns[] = {"timestamp", "open", "high", "low", "close", "volume"};

void format_error(CsvRead& result, CsvReason reason, const char* message) noexcept {
    result.status = CsvStatus::FormatError;
    result.reason = reason;
    result.message = message;
}

bool digit(char value) noexcept { return value >= '0' && value <= '9'; }

bool numeric_space(char value) noexcept {
    return value == ' ' || value == '\t' || value == '\n' || value == '\r'
        || value == '\v' || value == '\f';
}

// Compact in place, without a second field buffer or a lexical size limit.
// Python permits underscores only between digits, including in exponents.
bool number_text(ScratchSequence<char>& text, CsvRead& result) {
    for (unsigned char value : text) {
        if (value >= 128) {
            format_error(result, CsvReason::Encoding,
                         "CSV non-ASCII numeric spelling is outside the chart reader scope");
            return false;
        }
    }
    std::size_t begin = 0, end = text.size();
    while (begin < end && numeric_space(text[begin])) ++begin;
    while (end > begin && numeric_space(text[end - 1])) --end;
    for (std::size_t i = begin; i < end; ++i) {
        if (text[i] == '_' && (i == begin || i + 1 == end
            || !digit(text[i - 1]) || !digit(text[i + 1]))) {
            format_error(result, CsvReason::Value, "CSV numeric underscore must separate digits");
            return false;
        }
    }
    std::size_t out = 0;
    for (std::size_t i = begin; i < end; ++i) {
        const char ch = text[i];
        if (ch == '_') continue;
        if (out != i) text.set(out, ch);
        ++out;
    }
    if (out != text.size()) text.resize(out);
    return true;
}

// A binary64 rounding boundary is an integer times a power of two,
// with denominator at most 2^1075 and at most 54 significant binary
// digits before scaling. Its terminating decimal needs fewer than 1100
// significant digits. Beyond that, only whether the tail is zero matters.
// Keep the original from_chars conversion, including its range errors.
std::string decimal_token(const ScratchSequence<char>& text, bool integer) {
    constexpr std::size_t keep = 1100;
    const auto n = text.size();
    if (n <= keep) return {text.begin(), text.end()};
    std::size_t i = 0;
    std::string token;
    if (text[i] == '+' || text[i] == '-') token += text[i++];
    if (integer) {
        while (i < n && text[i] == '0') ++i;
        if (i == n) return token + '0';
        if (n - i > 20) return {};
        while (i < n) token += text[i++];
        return token;
    }
    bool dot = false, sticky = false;
    std::size_t digits = 0, whole = 0, leading = 0, kept = 0;
    for (; i < n; ++i) {
        const char c = text[i];
        if (c == '.' && !dot) { dot = true; continue; }
        if (!digit(c)) break;
        ++digits;
        if (!dot) ++whole;
        if (!kept && c == '0') { ++leading; continue; }
        if (kept == keep) { sticky |= c != '0'; continue; }
        if (kept == 1) token += '.';
        token += c;
        ++kept;
    }
    if (!digits) return {};
    bool negative = false;
    std::uint64_t exponent = 0;
    if (i < n) {
        if (text[i] != 'e' && text[i] != 'E') return {};
        ++i;
        if (i < n && (text[i] == '+' || text[i] == '-')) negative = text[i++] == '-';
        if (i == n) return {};
        for (; i < n; ++i) {
            if (!digit(text[i])) return {};
            // Beyond the field length plus 2048 no decimal shift can
            // bring the value back into the representable range.
            const auto d = static_cast<unsigned>(text[i] - '0');
            if (exponent <= (std::numeric_limits<std::uint64_t>::max() - d) / 10)
                exponent = exponent * 10 + d;
            else exponent = std::numeric_limits<std::uint64_t>::max();
        }
    }
    if (!kept) return token + '0';
    if (sticky) token += '1';
    const bool shift_negative = whole <= leading;
    const auto shift = shift_negative ? leading - whole + 1 : whole - leading - 1;
    if (negative == shift_negative) {
        if (shift > 2048 || exponent > 2048) return {};
        exponent += shift;
    } else if (exponent >= shift) {
        exponent -= shift;
    } else {
        exponent = shift - exponent;
        negative = shift_negative;
    }
    token += negative ? "e-" : "e";
    return token + std::to_string(exponent);
}

bool timestamp_value(const char* text, std::size_t size, std::int64_t& value) {
    const bool negative = size != 0 && text[0] == '-';
    std::size_t at = size != 0 && (text[0] == '-' || text[0] == '+') ? 1 : 0;
    if (at == size) return false;
    const std::uint64_t limit =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
        + (negative ? 1 : 0);
    std::uint64_t magnitude = 0;
    for (std::size_t i = at; i < size; ++i) {
        if (!digit(text[i])) return false;
        const unsigned next = static_cast<unsigned>(text[i] - '0');
        if (magnitude > (limit - next) / 10) return false;
        magnitude = magnitude * 10 + next;
    }
    if (negative && magnitude == limit) {
        value = std::numeric_limits<std::int64_t>::min();
    } else {
        value = static_cast<std::int64_t>(magnitude);
        if (negative) value = -value;
    }
    return true;
}

bool real_value(const char* text, std::size_t size, double& value) {
    std::size_t at = 0;
    if (at < size && (text[at] == '-' || text[at] == '+')) ++at;
    std::size_t digits = 0;
    while (at < size && digit(text[at])) {
        ++digits;
        ++at;
    }
    if (at < size && text[at] == '.') {
        ++at;
        while (at < size && digit(text[at])) {
            ++digits;
            ++at;
        }
    }
    if (digits == 0) return false;
    if (at < size && (text[at] == 'e' || text[at] == 'E')) {
        ++at;
        if (at < size && (text[at] == '-' || text[at] == '+')) ++at;
        const std::size_t exponent_start = at;
        while (at < size && digit(text[at])) ++at;
        if (at == exponent_start) return false;
    }
    if (at != size) return false;
    // from_chars accepts a minus but not a leading plus.
    const char* begin = text + (text[0] == '+' ? 1 : 0);
    const auto parsed = std::from_chars(begin, text + size, value, std::chars_format::general);
    return parsed.ec == std::errc{} && parsed.ptr == text + size && std::isfinite(value);
}

bool nan_volume_value(const char* text, std::size_t size, double& value) noexcept {
    const std::size_t at = size != 0 && (text[0] == '-' || text[0] == '+') ? 1 : 0;
    if (size - at != 3 || (text[at] != 'n' && text[at] != 'N')
        || (text[at + 1] != 'a' && text[at + 1] != 'A')
        || (text[at + 2] != 'n' && text[at + 2] != 'N')) {
        return false;
    }
    // Match float()'s signed, case-insensitive NaN token for volume only.
    value = std::copysign(std::numeric_limits<double>::quiet_NaN(),
                          text[0] == '-' ? -1.0 : 1.0);
    return true;
}

bool assign_field(Bar& bar, std::size_t column, const char* text, std::size_t size) {
    if (column == 0) return timestamp_value(text, size, bar.timestamp);
    double value = 0;
    if (column == 5 && nan_volume_value(text, size, value)) {
        bar.volume = value;
        return true;
    }
    if (!real_value(text, size, value)) return false;
    switch (column) {
    case 1: bar.open = value; break;
    case 2: bar.high = value; break;
    case 3: bar.low = value; break;
    case 4: bar.close = value; break;
    case 5: bar.volume = value; break;
    default: return false;
    }
    return true;
}

double field_value(const Bar& bar, std::size_t column) {
    const double values[] = {static_cast<double>(bar.timestamp), bar.open, bar.high, bar.low, bar.close, bar.volume};
    return values[column];
}

}  // namespace

int CsvReader::read_byte(CsvRead& result, bool peek) {
    std::istream::int_type value;
    try {
        value = peek ? input_.peek() : input_.get();
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        // A stream with EOF/fail exceptions enabled still has an ordinary EOF.
        // This catch covers only the borrowed stream read, never a callback.
        if (input_.eof() && !input_.bad()) {
            if (utf8_remaining_ != 0) {
                format_error(result, CsvReason::Encoding, "CSV ends inside a UTF-8 sequence");
                return kInvalid;
            }
            return kEnd;
        }
        result.status = CsvStatus::IoError;
        result.message = "CSV input read failed";
        return kIo;
    }
    if (std::istream::traits_type::eq_int_type(value, std::istream::traits_type::eof())) {
        if (input_.eof() && !input_.bad()) {
            if (utf8_remaining_ != 0) {
                format_error(result, CsvReason::Encoding, "CSV ends inside a UTF-8 sequence");
                return kInvalid;
            }
            return kEnd;
        }
        result.status = CsvStatus::IoError;
        result.message = "CSV input read failed";
        return kIo;
    }
    const unsigned byte =
        static_cast<unsigned char>(std::istream::traits_type::to_char_type(value));
    // Peeking after CR distinguishes CR from CRLF without charging the next
    // record's first byte. Only get() consumes, validates and charges a byte.
    if (peek) return static_cast<int>(byte);
    // Fields have no lexical cap. Keep physical byte-counter exhaustion on
    // the same invariant path as the driver's aggregate counters.
    if (result.csv_bytes == std::numeric_limits<std::uint64_t>::max()) {
        throw coded<std::runtime_error>(
            RunFailureCode::engine_invariant, {}, "run counter exhausted");
    }
    ++result.csv_bytes;
    if (utf8_remaining_ != 0) {
        if (byte < utf8_min_ || byte > utf8_max_) {
            format_error(result, CsvReason::Encoding, "CSV contains invalid UTF-8");
            return kInvalid;
        }
        --utf8_remaining_;
        ++ahead_;
        utf8_min_ = 0x80;
        utf8_max_ = 0xbf;
    } else if (byte >= 128) {
        utf8_min_ = 0x80;
        utf8_max_ = 0xbf;
        if (byte >= 0xc2 && byte <= 0xdf) {
            utf8_remaining_ = 1;
        } else if (byte >= 0xe0 && byte <= 0xef) {
            utf8_remaining_ = 2;
            if (byte == 0xe0) utf8_min_ = 0xa0;
            if (byte == 0xed) utf8_max_ = 0x9f;
        } else if (byte >= 0xf0 && byte <= 0xf4) {
            utf8_remaining_ = 3;
            if (byte == 0xf0) utf8_min_ = 0x90;
            if (byte == 0xf4) utf8_max_ = 0x8f;
        } else {
            format_error(result, CsvReason::Encoding, "CSV contains invalid UTF-8");
            return kInvalid;
        }
    }
    return static_cast<int>(byte);
}

bool CsvReader::read_field(int& value, std::uint64_t column, CsvRead& result) {
    field_.clear();
    bool quoted = value == '"';
    // The place of that mark, and whether rows or cells of the file stand behind it.
    const auto line = line_, character = result.csv_bytes - ahead_;
    bool rows = false, cells = false;
    const auto refuse = [&](std::uint64_t end) {
        refusal_ = "CSV" + open_quote_text(line, character, end);
        format_error(result, CsvReason::Syntax, refusal_.c_str());
        return false;
    };
    if (quoted) value = read_byte(result);
    for (;;) {
        if (value == kIo || value == kInvalid) return false;
        if (value == kEnd) {
            // DictReader's default dialect is non-strict: EOF also ends an unclosed
            // quoted field. It is taken where nothing is lost in it, and numeric
            // validation still applies afterwards.
            return !quoted || !(rows || (cells && column + 1 < names_)) || refuse(0);
        }
        if (quoted) {
            if (value == '"') {
                value = read_byte(result);
                if (value == kIo || value == kInvalid) return false;
                if (value != '"') {
                    quoted = false;
                    if (line_ == line) continue;
                    // With more text right behind a cell of several lines, a later cell's mark has closed it.
                    for (; value == ' ' || value == '\t'; value = read_byte(result))
                        field_.push_back(static_cast<char>(value));
                    if (value >= 0 && value != ',' && value != '\n' && value != '\r') return refuse(line_);
                    continue;
                }
            }
            if (value == '\n' || value == '\r') {
                // A line feed, a carriage return or both end a line.
                line_ += value == '\r' || field_.empty() || field_[field_.size() - 1] != '\r';
                ahead_ = result.csv_bytes;
            } else {
                rows = rows || (line_ != line && !numeric_space(static_cast<char>(value)));
                cells = cells || value == ',';
            }
        } else if (value == ',' || value == '\n' || value == '\r') {
            return true;
        }
        field_.push_back(static_cast<char>(value));
        value = read_byte(result);
    }
}

bool CsvReader::finish_line(int delimiter, CsvRead& result) {
    if (delimiter == kIo || delimiter == kInvalid) return false;
    if (delimiter == kEnd) {
        ended_ = true;
        return true;
    }
    if (delimiter == '\n') return true;
    if (delimiter == '\r') {
        const int next_byte = read_byte(result, true);
        if (next_byte == kIo || next_byte == kInvalid) return false;
        if (next_byte == kEnd) ended_ = true;
        if (next_byte == '\n') return read_byte(result) == '\n';
        return true;
    }
    format_error(result, CsvReason::Syntax, "CSV record terminator is invalid");
    return false;
}

// Whether the file ends behind the row at hand. Nothing behind it is read.
bool CsvReader::last_row() {
    CsvRead unread;
    return ended_ || read_byte(unread, true) == kEnd;
}

CsvRead CsvReader::read_header() {
    CsvRead result;
    if (header_read_) {
        format_error(result, CsvReason::Syntax, "CSV header was already read");
        return result;
    }
    int value = read_byte(result);
    // Some programs write a byte order mark in front of the names. It belongs to none of them, and no editor shows it
    // as a character. A name that only begins as the mark does is none of ours, with these bytes or without them.
    if (value == 0xef && read_byte(result, true) == 0xbb) {
        read_byte(result);
        value = read_byte(result);
        if (value == 0xbf) {
            ++ahead_;
            value = read_byte(result);
        }
    }
    std::uint64_t named = 0;  // the columns up to the last one with a name
    for (std::uint64_t column = 0;; ++column) {
        if (!read_field(value, column, result)) return result;
        if (!std::all_of(field_.begin(), field_.end(), numeric_space)) named = column + 1;
        for (std::size_t i = 0; i < columns_.size(); ++i) {
            const std::string_view name(kColumns[i]);
            if (field_.size() != name.size() || !std::equal(field_.begin(), field_.end(), name.begin())) continue;
            if (columns_[i] != kNoColumn) twins_.push_back({columns_[i], i, {}});
            columns_[i] = column;
        }
        if (value != ',') {
            names_ = column + 1;
            break;
        }
        value = read_byte(result);
    }
    if (!finish_line(value, result)) return result;
    for (std::size_t i = 0; i < columns_.size(); ++i) {
        if (columns_[i] == kNoColumn) {
            format_error(result, CsvReason::Columns, i == 5
                ? "CSV chart requires volume; optional-volume feeds require a feed reader"
                : "CSV chart requires timestamp,open,high,low,close,volume");
            return result;
        }
    }
    std::sort(twins_.begin(), twins_.end(), [](const Twin& a, const Twin& b) { return a.column < b.column; });
    cells_ = RowCells(names_, named, columns_[5] + 1 == named);
    header_read_ = true;
    return result;
}

// Whether all columns with one name say the same in this row. The bar holds the last one of each name in `seen`.
bool CsvReader::twins_agree(unsigned seen, CsvRead& result) {
    const auto same = [](const std::optional<double>& a, const std::optional<double>& b) {
        return a == b || (a && b && std::isnan(*a) && std::isnan(*b));
    };
    for (const std::size_t name : {1, 2, 3, 4, 5, 0}) {  // the prices first, as in pineforge-run
        const Twin* first = nullptr;
        const auto differs = [&](const Twin& other) {
            if (!first) first = &other;
            if (same(first->says, other.says)) return false;
            refusal_ = "CSV" + twin_columns_text(line_, first->column + 1, other.column + 1, kColumns[name]);
            format_error(result, CsvReason::Value, refusal_.c_str());
            return true;
        };
        for (const auto& twin : twins_)
            if (twin.name == name && differs(twin)) return false;
        if (!first) continue;
        Twin last{columns_[name], name, {}};
        if ((seen & (1u << name)) != 0) last.says = field_value(result.bar, name);
        if (differs(last)) return false;
    }
    return true;
}

void CsvReader::refuse_unit(std::uint64_t line, std::int64_t stamp, CsvRead& result) {
    refusal_ = "CSV line " + std::to_string(line) + StampUnits::text(stamp);
    format_error(result, CsvReason::Value, refusal_.c_str());
}

CsvRead CsvReader::next() {
    CsvRead result;
    if (!header_read_) {
        format_error(result, CsvReason::Syntax, "CSV header must be read first");
        return result;
    }
    int value = kEnd;
    if (!ended_) {
        ++line_;
        ahead_ = 0;
        value = read_byte(result);
        if (value == kIo || value == kInvalid) return result;
    }
    if (value == kEnd) {
        ended_ = true;
        result.status = CsvStatus::End;
        if (units_.seconds()) refuse_unit(first_line_, first_stamp_, result);
        return result;
    }

    if (value == '\n' || value == '\r') {
        format_error(result, CsvReason::Syntax, "CSV blank records are outside the chart reader scope");
        return result;
    }
    unsigned seen = 0;
    const char* bad = nullptr;  // why the first such cell holds no value; the row as a whole goes ahead of it
    RowCells::Row row{line_, 0};
    bool beyond = false;  // whether a text stands in a cell that the header doesn't have
    auto twin = twins_.begin();
    for (auto& other : twins_) other.says.reset();
    for (std::uint64_t column = 0;; ++column) {
        if (!read_field(value, column, result)) return result;
        ++row.cells;
        beyond = beyond || (column >= names_ && !std::all_of(field_.begin(), field_.end(), numeric_space));
        if (twin != twins_.end() && twin->column == column) {
            if (!number_text(field_, result)) return result;
            const auto token = decimal_token(field_, twin->name == 0);
            Bar bar{};
            if (assign_field(bar, twin->name, token.data(), token.size())) twin->says = field_value(bar, twin->name);
            ++twin;
        }
        for (std::size_t i = 0; i < columns_.size(); ++i) {
            if (columns_[i] != column) continue;
            if (!number_text(field_, result)) return result;
            const auto token = decimal_token(field_, i == 0);
            if (!assign_field(result.bar, i, token.data(), token.size())) {
                if (!bad) bad = i == 0
                    ? "CSV timestamp must be an int64 integer count of Unix milliseconds"
                    : i == 5 ? "CSV chart volume must be nonnegative finite or NaN, never missing"
                             : "CSV OHLC price must be a finite decimal double";
                continue;
            }
            seen |= 1u << i;
        }
        if (value != ',') break;
        value = read_byte(result);
    }
    if (!finish_line(value, result)) return result;
    row.line = line_;
    if (const auto wrong = cells_.wrong(row, beyond)) {
        refusal_ = "CSV" + cells_.text(*wrong, wrong->line == row.line && last_row());
        format_error(result, CsvReason::Value, refusal_.c_str());
        return result;
    }
    if (!twins_.empty() && !twins_agree(seen, result)) return result;
    if ((seen & 1u) != 0 && StampUnits::no_time(result.bar.timestamp)) {
        refuse_unit(line_, result.bar.timestamp, result);
        return result;
    }
    if (bad) {
        format_error(result, CsvReason::Value, bad);
        return result;
    }
    if (seen != (1u << columns_.size()) - 1) {
        format_error(result, CsvReason::Value, "CSV record is missing a required chart value");
        return result;
    }
    const Bar& bar = result.bar;
    if (bar.volume < 0) {
        format_error(result, CsvReason::Value, "CSV volume must be nonnegative or NaN");
    } else if (bar.low > bar.high || bar.open < bar.low || bar.open > bar.high
        || bar.close < bar.low || bar.close > bar.high) {
        format_error(result, CsvReason::Value, "CSV OHLC range violates the chart reader invariant");
    }
    if (!first_line_) {
        first_line_ = line_;
        first_stamp_ = bar.timestamp;
    }
    units_.add(bar.timestamp);
    return result;
}

}  // namespace pineforge::detail::selected_capacity

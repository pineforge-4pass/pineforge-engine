#pragma once

// A small reader of the part of a result file that the library writes. It was
// written from the page of the format and shares no code with the writer but
// the SHA-256. It throws where that page lets a reader refuse.
#include <pineforge/report_sink_writer.hpp>
#include "../src/sha256.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace result_file {

using Numbers = std::vector<std::uint64_t>;
constexpr std::uint64_t missing = UINT64_C(0x7ff8000000000000);
constexpr std::uint64_t no_time = UINT64_C(1) << 63;

inline void need(bool right, const char* what) {
    if (!right) throw std::runtime_error(std::string("result file: ") + what);
}

inline double double_of(std::uint64_t bits) {
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

inline std::uint64_t bits_of(double value) {
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

inline std::uint64_t unzigzag(std::uint64_t value) { return (value >> 1) ^ (0 - (value & 1)); }

struct Source {
    std::string_view rest;

    std::string_view take(std::size_t count) {
        need(count <= rest.size(), "a part is shorter than what it says");
        const auto part = rest.substr(0, count);
        rest.remove_prefix(count);
        return part;
    }

    std::uint64_t number(std::size_t bytes) {
        const auto part = take(bytes);
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < bytes; ++i)
            value |= static_cast<std::uint64_t>(static_cast<unsigned char>(part[i])) << (8 * i);
        return value;
    }

    Numbers packed(std::size_t count) {
        Numbers values;
        while (values.size() < count) {
            const auto size = std::min<std::size_t>(128, count - values.size());
            const auto width = static_cast<std::size_t>(number(1));
            need(width <= 64, "a width of more than 64 bits");
            const auto bytes = take((size * width + 7) / 8);
            const auto bit = [bytes](std::size_t at) {
                return static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[at / 8]) >> (at % 8) & 1);
            };
            for (std::size_t i = 0; i < size; ++i) {
                std::uint64_t value = 0;
                for (std::size_t at = 0; at < width; ++at) value |= bit(i * width + at) << at;
                values.push_back(value);
            }
            for (auto at = size * width; at < 8 * bytes.size(); ++at)
                need(!bit(at), "set bits behind the last number");
        }
        return values;
    }

    Numbers integers(std::size_t count, unsigned lowest = 0) {
        Numbers values;
        if (!count) return values;
        const auto form = number(1);
        need(form >= lowest && form <= 3, "an encoding that doesn't fit whole numbers");
        if (form == 0) {
            while (values.size() < count) values.push_back(number(8));
        } else if (form == 1) {
            const auto base = number(8);
            for (const auto value : packed(count)) values.push_back(base + value);
        } else {
            values.push_back(number(8));
            auto step = number(8);
            need(form == 2 || count > 1 || step == 0, "a step without a second value");
            if (form == 3 && count > 1) values.push_back(values.back() + step);
            for (const auto value : packed(count - values.size())) {
                if (form == 3) step += unzigzag(value);
                values.push_back(values.back() + step + (form == 2 ? value : 0));
            }
        }
        return values;
    }

    Numbers doubles(std::size_t count) {
        Numbers values;
        if (!count) return values;
        const auto form = number(1);
        need(form == 0 || form == 4, "an encoding that doesn't fit doubles");
        if (form == 0) {
            while (values.size() < count) values.push_back(number(8));
            return values;
        }
        const auto k = number(1);
        const auto gaps = static_cast<std::size_t>(number(4));
        need(k <= 22 && gaps <= count, "a power of ten or a number of missing rows");
        const auto gone = gaps ? packed(count) : Numbers(count, 0);
        need(static_cast<std::size_t>(std::count(gone.begin(), gone.end(), 1)) == gaps
                 && static_cast<std::size_t>(std::count(gone.begin(), gone.end(), 0)) == count - gaps,
             "the missing rows");
        const auto there = count - gaps;
        const auto whole = integers(there, 1);
        const auto rests = packed(there);
        double ten = 1.0;
        for (std::uint64_t i = 0; i < k; ++i) ten *= 10.0;
        for (std::size_t i = 0; i < there; ++i) {
            const auto number = static_cast<double>(static_cast<std::int64_t>(whole[i]));
            need(number > -0x1p53 && number < 0x1p53, "a whole number of more than 53 bits");
            values.push_back(bits_of(number / ten) + unzigzag(rests[i]));
        }
        std::size_t least = 0;
        for (auto odd = number(4); odd; --odd) {
            const auto place = static_cast<std::size_t>(number(4));
            need(place >= least && place < there, "the place of an odd value");
            values[place] = number(8);
            least = place + 1;
        }
        Numbers rows;
        std::size_t next = 0;
        for (const auto flag : gone) rows.push_back(flag ? missing : values[next++]);
        return rows;
    }
};

struct Column {
    char type = '\0';
    int form = -1;           // its first byte
    int k = -1;              // the power of ten of a decimal
    std::size_t bytes = 0;
    Numbers numbers;         // doubles by their bits
    std::vector<std::optional<std::string>> texts;
};
struct Block {
    std::string kind;
    std::size_t at = 0, length = 0, rows = 0;
    std::vector<Column> columns;
};
struct File {
    std::string head;                                          // its JSON text
    std::vector<Block> blocks;                                 // those with rows
    std::uint64_t more = 0;                                    // these three from the end
    std::vector<std::pair<std::string, std::uint64_t>> counts;
    std::string sum;                                           // empty without an end

    std::vector<std::size_t> rows(std::string_view kind) const {
        std::vector<std::size_t> each;
        for (const auto& block : blocks) if (block.kind == kind) each.push_back(block.rows);
        return each;
    }
    const Block& block(std::string_view kind, std::size_t number = 0) const {
        for (const auto& block : blocks)
            if (block.kind == kind && number-- == 0) return block;
        throw std::runtime_error("result file: no such block of " + std::string(kind));
    }
};

struct Kind { const char* name; char tag; const char* types; };
// The types in the order of the page: i64 (i), i64? (t), u64 (u), hex64 (h),
// bool (b), f64? (f), str (s), str? (m).
inline constexpr Kind kinds[] = {
    {"equity", 'E', "iff"}, {"trades", 'T', "isiiffffffffiibuisssf"},
    {"series", 'O', "itt"}, {"events", 'V', "uiittiiifhm"}, {"constant", 'K', ""},
    {"trace", 'X', "iisf"}, {"hashes", 'H', "h"},
};

inline std::string types(std::string_view kind, std::size_t columns) {
    for (const auto& known : kinds) {
        if (known.name != kind) continue;
        std::string all = known.types;
        const bool numbered = known.tag == 'O' || known.tag == 'K';
        need(numbered ? columns >= all.size() : columns == all.size(), "the columns of a block");
        all.resize(columns, 'f');
        return all;
    }
    throw std::runtime_error("result file: an unknown kind");
}

inline void read_column(Block& block, std::size_t place, std::string_view content) {
    auto& column = block.columns[place];
    Source source{content};
    if (column.type == 's' || column.type == 'm') {
        need(source.number(1) == 6, "an encoding that doesn't fit texts");
        const auto count = static_cast<std::size_t>(source.number(4));
        need(count <= block.rows, "more texts than rows");
        const auto sizes = source.integers(count);
        std::vector<std::optional<std::string>> known(1);
        for (const auto size : sizes) known.emplace_back(source.take(static_cast<std::size_t>(size)));
        for (const auto number : source.packed(block.rows)) {
            need(number < known.size() && (number || column.type == 'm'), "the number of a text");
            column.texts.push_back(known[static_cast<std::size_t>(number)]);
        }
    } else if (column.form == 5) {
        source.take(1);
        const auto other = static_cast<std::size_t>(source.number(4));
        const auto runs = static_cast<std::size_t>(source.number(4));
        need(other < block.columns.size() && block.columns[other].type == 'f'
                 && (block.columns[other].form == 0 || block.columns[other].form == 4)
                 && runs >= 1 && runs <= block.rows, "a sum of another column");
        const auto starts = source.integers(runs);
        const auto bases = source.doubles(runs);
        need(starts[0] == 0, "the first run");
        const auto& parts = block.columns[other].numbers;
        const auto gaps = static_cast<std::size_t>(std::count(parts.begin(), parts.end(), missing));
        const auto rests = source.packed(block.rows - gaps);
        std::size_t run = 0, next = 0;
        for (std::size_t row = 0; row < block.rows; ++row) {
            if (run + 1 < runs && starts[run + 1] == row) ++run;
            column.numbers.push_back(parts[row] == missing ? missing
                : bits_of(double_of(bases[run]) + double_of(parts[row])) + unzigzag(rests[next++]));
        }
        need(run + 1 == runs, "the first rows of the runs");
    } else if (column.type == 'f') {
        column.numbers = source.doubles(block.rows);
    } else {
        column.numbers = source.integers(block.rows);
    }
    need(source.rest.empty(), "bytes behind a column");
}

inline File read(std::string_view bytes) {
    File file;
    std::size_t at = 0;
    while (at < bytes.size()) {
        need(file.sum.empty(), "bytes behind the end");
        Source source{bytes.substr(at)};
        need(source.take(8) == "PFRESULT", "the name of a block");
        const auto version = source.number(2), flags = source.number(2);
        const auto head = static_cast<std::size_t>(source.number(4));
        const auto length = static_cast<std::size_t>(source.number(8));
        const auto rows = static_cast<std::size_t>(source.number(8));
        const auto name = source.take(8);
        const std::string kind(name.substr(0, name.find('\0')));
        const auto columns = static_cast<std::size_t>(source.number(4));
        need(version == 1 && flags == 0 && source.number(4) == 0 && head == 48 + 4 * columns
                 && length >= head && length <= bytes.size() - at && rows >= 1 && rows <= 65536,
             "the head of a block");
        need((at == 0) == (kind == "head"), "the head stands first, and once");
        auto content = bytes.substr(at + head, length - head);
        if (kind == "head") {
            file.head = content;
        } else if (kind == "end") {
            Source end{content};
            file.more = end.number(4);
            for (auto tables = end.number(4); tables; --tables) {
                const auto table = end.take(8);
                file.counts.emplace_back(table.substr(0, table.find('\0')), end.number(8));
            }
            pineforge::report_sink::Sha256 hash;
            hash.update(bytes.substr(0, at + length - 32));
            const auto sum = hash.digest();
            need(end.take(32) == std::string_view(reinterpret_cast<const char*>(sum.data()), sum.size())
                     && end.rest.empty(), "the check sum");
            file.sum = hash.hex_digest();
        } else {
            Block block{kind, at, length, rows, std::vector<Column>(columns)};
            const auto known = types(kind, columns);
            std::vector<std::string_view> parts;
            for (std::size_t i = 0; i < columns; ++i) {
                const auto size = static_cast<std::size_t>(source.number(4));
                need(size >= 1 && size <= content.size(), "the bytes of a column");
                parts.push_back(content.substr(0, size));
                content.remove_prefix(size);
                auto& column = block.columns[i];
                column.type = known[i];
                column.form = static_cast<unsigned char>(parts[i][0]);
                column.k = column.type == 'f' && column.form == 4 ? parts[i][1] : -1;
                column.bytes = size;
            }
            need(content.empty(), "the bytes of the columns");
            // A sum needs the column that it is a sum of.
            for (const bool sums : {false, true})
                for (std::size_t i = 0; i < columns; ++i)
                    if ((block.columns[i].form == 5) == sums) read_column(block, i, parts[i]);
            file.blocks.push_back(std::move(block));
        }
        at += length;
    }
    for (const auto& [kind, count] : file.counts) {
        std::uint64_t rows = 0;
        for (const auto each : file.rows(kind)) rows += each;
        need(rows == count, "the counts of the end");
    }
    return file;
}

// The rows of one kind as the lines of version 1, so that both forms compare.
inline std::vector<std::string> lines(const File& file, const Kind& kind) {
    namespace sink = pineforge::report_sink;
    std::vector<std::string> out;
    for (const auto& block : file.blocks) {
        if (block.kind != kind.name) continue;
        for (std::size_t row = 0; row < block.rows; ++row) {
            std::string line = std::string("[\"") + kind.tag + '"';
            for (const auto& column : block.columns) {
                line += ',';
                if (column.type == 's' || column.type == 'm') {
                    const auto& text = column.texts[row];
                    line += text ? sink::escaped_string(*text) : "null";
                    continue;
                }
                const auto value = column.numbers[row];
                char hash[24];
                if (column.type == 'f' ? value == missing : column.type == 't' && value == no_time) {
                    line += "null";
                } else if (column.type == 'f') {
                    line += sink::f64(double_of(value));
                } else if (column.type == 'b') {
                    line += value ? "true" : "false";
                } else if (column.type == 'h') {
                    std::snprintf(hash, sizeof hash, "\"%016llx\"", static_cast<unsigned long long>(value));
                    line += hash;
                } else {
                    line += column.type == 'u' ? std::to_string(value)
                                               : std::to_string(static_cast<std::int64_t>(value));
                }
            }
            out.push_back(line + ']');
        }
    }
    return out;
}

// A file of lines and a file of blocks from the same rows have to say the same.
inline void need_same_rows(std::string_view text, const File& blocks) {
    std::vector<std::vector<std::string>> want(std::size(kinds));
    while (!text.empty()) {
        const auto line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(text.size(), line.size() + 1));
        for (std::size_t i = 0; i < want.size(); ++i)
            if (line.size() > 4 && line[0] == '[' && line[2] == kinds[i].tag) want[i].emplace_back(line);
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto got = lines(blocks, kinds[i]);
        const std::string kind = kinds[i].name;
        if (got.size() != want[i].size())
            throw std::runtime_error(kind + ": " + std::to_string(got.size()) + " rows in blocks, "
                                     + std::to_string(want[i].size()) + " in lines");
        for (std::size_t row = 0; row < got.size(); ++row)
            if (got[row] != want[i][row])
                throw std::runtime_error(kind + " row " + std::to_string(row) + ": "
                                         + got[row].substr(0, 600) + "\ninstead of "
                                         + want[i][row].substr(0, 600));
    }
}

} // namespace result_file

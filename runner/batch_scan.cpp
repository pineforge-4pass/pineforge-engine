// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include <filesystem>
#include <fstream>

namespace pineforge::batch {
Wire scan(const string& path, const string& schema, const string& identity,
          const std::function<void(char, Value&&)>& consume, const TakeLines& take) {
    std::ifstream stream(path, std::ios::binary);
    stream.seekg(0); // on macOS the path of a descriptor goes on where the last reader stopped
    Wire result;
    Sha256 hash;
    string line;
    std::size_t number = 0;
    auto fail = [&](const char* reason) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path,ec);
        throw std::runtime_error(string(schema == "pf-report-sink" ? "primary" : "companion") +
            " sink line " + std::to_string(number) + " bytes=" + (ec ? "unknown" : std::to_string(size)) +
            ": " + reason);
    };
    auto next = [&] {
        ++number;
        if (!stream.is_open()) fail("open failed");
        if (!std::getline(stream, line)) {
            if (stream.bad() || !stream.eof()) fail("read failed");
            fail(number == 1 ? "empty file, missing header" : "EOF before trailer");
        }
        if (stream.eof()) fail("missing LF");
        if (line.empty()) fail("blank line");
        if (line.size() >= 1024*1024) fail("line exceeds 1 MiB including LF");
    };
    auto include = [&] { hash.update(line); hash.update("\n"); };
    next();
    result.header = parse(line, true);
    const auto& header = result.header;
    check(header.at("schema").value == schema && header.at("version").integer() == 1 &&
          header.at("run_id").value == identity, "report sink header mismatch");
    include();
    std::array<const Value*, 256> fields{};
    auto& descriptors = header.at("records").items;
    for (const auto& descriptor : descriptors) {
        const auto& tag = descriptor.at("type").value;
        check(tag.size() == 1 && !fields[static_cast<unsigned char>(tag[0])], "invalid sink descriptor");
        const auto& names = descriptor.at("fields");
        check(names.kind == Value::Kind::Array &&
              names.items.size() == descriptor.at("types").items.size() &&
              names.items.size() == descriptor.at("units").items.size(), "invalid sink columns");
        fields[static_cast<unsigned char>(tag[0])] = &names;
    }
    // Says no at the trailer, which is no row.
    auto parse_row = [&](string_view text) {
        auto item = parse(text, true);
        if (item.kind == Value::Kind::Object) {
            result.trailer = std::move(item);
            return false;
        }
        check(item.kind == Value::Kind::Array && !item.items.empty() && item.items[0].value.size() == 1,
              "invalid sink row");
        const auto tag = static_cast<unsigned char>(item.items[0].value[0]);
        const auto* names = fields[tag];
        check(names && item.items.size() == names->items.size()+1, "sink row width mismatch");
        ++result.counts[tag];
        auto row = object();
        row.keys.reserve(names->items.size());
        row.items.reserve(names->items.size());
        for (std::size_t i = 0; i < names->items.size(); ++i) {
            row.keys.push_back(names->items[i].value);
            row.items.push_back(std::move(item.items[i+1]));
        }
        consume(static_cast<char>(tag), std::move(row));
        return true;
    };
    if (take) {
        string window(64*1024, '\0');
        std::size_t have = 0, used = 1;
        auto at = stream.tellg();
        // A line that is longer than the window makes it grow. The trailer ends this.
        while (stream && (used || (have == window.size() && have < 1024*1024))) {
            if (!used) window.resize(2*have);
            stream.read(window.data()+have, window.size()-have);
            have += stream.gcount();
            used = 0;
            for (std::size_t taken = 1; taken; used += taken) {
                const string_view text(window.data()+used, have-used);
                taken = take(text, result.counts);
                if (taken || text.empty() || text[0] != '[') continue;
                // A row that stays is parsed here, when the whole of it is here.
                taken = text.find('\n')+1;
                if (taken) parse_row(text.substr(0, taken-1));
            }
            hash.update({window.data(),used});
            at += used;
            have -= used;
            std::memmove(window.data(), window.data()+used, have);
        }
        stream.clear();
        stream.seekg(at);
    }
    for (next(); parse_row(line); next()) include();
    const auto& trailer = result.trailer;
    if (stream.peek() != EOF || stream.bad()) fail("bytes or read error after trailer");
    if (trailer.at("trailer").value != schema || trailer.at("version").integer() != 1 ||
        trailer.at("sha256").value != hash.hex_digest()) fail("trailer or digest mismatch");
    const auto& counts = trailer.at("counts");
    check(counts.keys.size() == descriptors.size(), "sink count shape mismatch");
    for (const auto& d : descriptors) {
        const auto& tag = d.at("type").value;
        if (counts.at(tag).integer() != result.counts[static_cast<unsigned char>(tag[0])])
            fail("sink record count mismatch");
    }
    return result;
}
} // namespace pineforge::batch

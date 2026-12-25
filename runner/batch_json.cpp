// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include "json.hpp"
#include <pineforge/report_sink_writer.hpp>
#include <cctype>
#include <fstream>
#include <limits>
#include <numeric>

namespace pineforge::batch {
string trim(string_view s) {
    constexpr auto space = " \t\r\n\v\f";
    auto first = s.find_first_not_of(space);
    return first == s.npos ? "" : string(s.substr(first, s.find_last_not_of(space) + 1 - first));
}
string lowercase(string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
string read_file(const string& path) {
    std::ifstream in(path, std::ios::binary);
    check(in.good(), "cannot read " + path);
    string out;
    std::array<char, 65536> buf;
    while (in.read(buf.data(), buf.size()) || in.gcount())
        out.append(buf.data(), static_cast<std::size_t>(in.gcount()));
    check(in.eof() && !in.bad(), "read failed: " + path);
    return out;
}
// Canonical fingerprints keep UTF-8; the report itself uses ensure_ascii.
std::u16string units(string_view s);
void quote(string& out, const string& s, bool canonical) {
    constexpr char hex[] = "0123456789abcdef";
    out += '"';
    auto append = [&](unsigned c) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 32 || (!canonical && c > 126)) {
                out += "\\u";
                for (int shift : {12, 8, 4, 0}) out += hex[(c >> shift) & 15];
            } else out += static_cast<char>(c);
        }
    };
    if (canonical || std::all_of(s.begin(), s.end(), [](unsigned char c) { return c < 128; })) {
        for (unsigned char c : s) append(c);
    } else {
        for (auto c : units(s)) append(c);
    }
    out += '"';
}
string sha(string_view bytes) {
    Sha256 hash;
    hash.update(bytes);
    return hash.hex_digest();
}
string real(double d) {
    if (!std::isfinite(d))
        throw Failure("the report document holds a non-finite number", "report_result_invalid",
                      object({{"field", "report.document"}, {"reason", "nonfinite"}}));
    return report_sink::f64(d);
}
double round4(double d) {
    // Round the binary value directly to a decimal place (including negative
    // zero); multiplying by 10000 first would introduce a second rounding.
    char buf[336];
    const auto end = std::to_chars(buf, buf + sizeof buf, d, std::chars_format::fixed, 4);
    check(end.ec == std::errc{}, "cannot round report number");
    double result{};
    const auto parsed = std::from_chars(buf, end.ptr, result);
    check(parsed.ec == std::errc{} && parsed.ptr == end.ptr, "invalid rounded number");
    return result;
}
Value Value::number(std::string token) {
    if (token.find_first_of(".eE") != token.npos)
        return Value(std::strtod(token.c_str(), nullptr));
    Value v;
    v.kind = Kind::Number;
    v.value = token == "-0" ? "0" : std::move(token);
    return v;
}
bool Value::has(const std::string& key) const {
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}
bool Value::insert(std::string key, Value item, bool unique) {
    auto it = std::find(keys.begin(), keys.end(), key);
    if (it != keys.end()) {
        if (unique) return false;
        items[it - keys.begin()] = std::move(item);
    } else {
        keys.push_back(std::move(key));
        items.push_back(std::move(item));
    }
    return true;
}
bool Value::insert(std::string key, Value item, bool unique, Places& places) {
    // Few keys are looked through faster than an index is kept.
    if (keys.size() < 64) return insert(std::move(key), std::move(item), unique);
    // A key stands at the first free place from its hash on. A place holds the key's number, counted from one.
    const auto place_of = [&](const std::string& name) -> std::uint32_t& {
        auto at = std::hash<std::string>{}(name) % places.size();
        while (places[at] && keys[places[at] - 1] != name) at = (at + 1) % places.size();
        return places[at];
    };
    if (places.size() < 2 * keys.size() + 2) {
        places.assign(4 * keys.size(), 0);
        for (std::size_t i = 0; i < keys.size(); ++i) place_of(keys[i]) = static_cast<std::uint32_t>(i + 1);
    }
    auto& place = place_of(key);
    if (!place) {
        keys.push_back(std::move(key));
        items.push_back(std::move(item));
        place = static_cast<std::uint32_t>(keys.size());
    } else if (unique) {
        return false;
    } else {
        items[place - 1] = std::move(item);
    }
    return true;
}
Value& Value::operator[](const std::string& key) {
    check(kind == Kind::Object, "expected JSON object");
    auto it = std::find(keys.begin(), keys.end(), key);
    if (it != keys.end()) return items[it - keys.begin()];
    keys.push_back(key);
    return items.emplace_back();
}
const Value& Value::get(const std::string& key) const {
    static const Value none;
    auto it = std::find(keys.begin(), keys.end(), key);
    return it == keys.end() ? none : items[it - keys.begin()];
}
const Value& Value::at(const std::string& key) const {
    if (!has(key)) throw std::runtime_error("missing " + key);
    return get(key);
}
int64_t Value::integer() const {
    int64_t v{};
    auto end = value.data() + value.size();
    auto p = std::from_chars(value.data(), end, v);
    check(integral() && p.ec == std::errc{} && p.ptr == end, "expected integer");
    return v;
}
double Value::numeric() const {
    check(kind == Kind::Number, "expected number");
    auto v = std::strtod(value.c_str(), nullptr);
    check(std::isfinite(v), "expected finite number");
    return v;
}
double Value::reported() const {
    return null() ? std::numeric_limits<double>::quiet_NaN() : numeric();
}
Value reported(double value) { return std::isfinite(value) ? Value(value) : Value{}; }
Value object(std::initializer_list<std::pair<string, Value>> entries) {
    Value v;
    v.kind = Value::Kind::Object;
    v.keys.reserve(entries.size());
    v.items.reserve(entries.size());
    for (const auto& entry : entries) v.insert(entry.first, entry.second, false);
    return v;
}
Value array(std::initializer_list<Value> entries) {
    Value v;
    v.kind = Value::Kind::Array;
    v.items = entries;
    return v;
}
Value parse(string_view s, bool unique) {
    return live::BasicJsonParser<Value>(s, unique, s.size()).run();
}

std::u16string units(string_view s) {
    std::u16string out;
    for (std::size_t i = 0; i < s.size();) {
        unsigned c = static_cast<unsigned char>(s[i++]);
        if (c >= 128) {
            unsigned n = c >= 240 ? 3 : c >= 224 ? 2 : 1;
            check(c >= 194 && c <= 244 && n <= s.size() - i, "invalid UTF-8");
            c &= (1u << (6 - n)) - 1;
            const auto min = n == 3 ? 65536u : n == 2 ? 2048u : 128u;
            while (n--) {
                const auto b = static_cast<unsigned char>(s[i++]);
                check((b & 192) == 128, "invalid UTF-8");
                c = c * 64 + (b & 63);
            }
            check(c >= min && c <= 0x10ffff && (c < 0xd800 || c > 0xdfff), "invalid UTF-8");
        }
        if (c > 65535) {
            c -= 65536;
            out += static_cast<char16_t>(0xd800 + (c >> 10));
            c = 0xdc00 + (c & 1023);
        }
        out += static_cast<char16_t>(c);
    }
    return out;
}

static string canonical_number(const Value& v) {
    if (v.integral()) {
        auto n = v.integer();
        check(n >= -9007199254740991LL && n <= 9007199254740991LL, "unsafe integer");
        return v.value;
    }
    if (v.numeric() == 0) return "0";
    string digits = v.value;
    auto e = digits.find('e');
    if (e == string::npos) {
        if (digits.size() > 2 && digits.compare(digits.size()-2, 2, ".0") == 0)
            digits.resize(digits.size()-2);
        return digits;
    }
    const int exp = std::stoi(digits.substr(e + 1));
    digits.resize(e);
    if (exp < -6 || exp >= 21)
        return digits + (exp >= 0 ? "e+" : "e") + std::to_string(exp);
    const string sign = digits.front() == '-' ? "-" : "";
    digits.erase(0, sign.size());
    if (digits.size() > 1) digits.erase(1, 1);
    if (exp < 0) return sign + "0." + string(-exp - 1, '0') + digits;
    digits.resize(static_cast<std::size_t>(exp + 1), '0');
    return sign + digits;
}

static void encode(string& out, const Value& v, bool canonical) {
    using Kind = Value::Kind;
    if (v.null()) { out += "null"; return; }
    if (v.kind == Kind::String) { quote(out, v.value, canonical); return; }
    if (v.kind == Kind::Number || v.kind == Kind::Bool) {
        if (canonical && v.kind == Kind::Number) out += canonical_number(v);
        else out += v.value;
        return;
    }
    bool dict = v.kind == Kind::Object;
    vector<std::size_t> order;
    if (canonical && dict) {
        order.resize(v.keys.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](auto a, auto b) {
            return units(v.keys[a]) < units(v.keys[b]);
        });
    }
    out += dict ? '{' : '[';
    for (std::size_t i = 0; i < v.items.size(); ++i) {
        const auto index = order.empty() ? i : order[i];
        if (i) out += ',';
        if (dict) {
            quote(out, v.keys[index], canonical);
            out += ':';
        }
        encode(out, v.items[index], canonical);
    }
    out += dict ? '}' : ']';
}
std::string Value::dump(bool canonical) const {
    std::string out;
    encode(out, *this, canonical);
    return out;
}
} // namespace pineforge::batch

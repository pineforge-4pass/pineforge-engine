// SPDX-License-Identifier: Apache-2.0
#include "batch_memory.hpp"
#include <regex>

namespace pineforge::batch {
namespace {
string base64(string_view bytes) {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    string result;
    result.reserve(4*((bytes.size()+2)/3));
    unsigned bits = 0, remaining = 0;
    for (unsigned char c : bytes) {
        bits = (bits << 8) | c;
        remaining += 8;
        while (remaining >= 6) {
            remaining -= 6;
            result += alphabet[(bits >> remaining) & 63];
        }
    }
    if (remaining) result += alphabet[(bits << (6-remaining)) & 63];
    while (result.size() % 4) result += '=';
    return result;
}
Value engine_version(const Library& lib) {
    Value engine = object({{"version_string",""},{"major",{}},{"minor",{}},{"patch",{}},{"commit_sha",""}});
    if (auto fn = PF_BATCH_OPTION(lib, pf_version_string)) engine["version_string"] = text(fn());
    if (auto fn = PF_BATCH_OPTION(lib, pf_version_get)) {
        auto v = fn();
        engine["major"] = v.major;
        engine["minor"] = v.minor;
        engine["patch"] = v.patch;
        engine["commit_sha"] = text(v.commit_sha);
    }
    return engine;
}

Value scalar(const string& s, const string& type) {
    if (type == "string" || type == "unknown" || type == "enum") return s;
    if (type == "source") {
        const vector<string> choices = {"open","high","low","close","volume","hl2","hlc3","ohlc4","hlcc4"};
        check(std::find(choices.begin(),choices.end(),s) != choices.end(), "unknown source");
        return s;
    }
    if (type == "bool") {
        check(s == "true" || s == "false" || s == "1" || s == "0", "invalid bool");
        return s == "true" || s == "1";
    }
    const auto token = trim(s);
    char* end = nullptr;
    auto d = std::strtod(token.c_str(), &end);
    check(!token.empty() && end == token.c_str()+token.size() && std::isfinite(d), "invalid scalar");
    if (type == "int" || type == "int64") {
        check(std::trunc(d) == d && std::abs(d) <= 9007199254740991.0, "invalid integer");
        return static_cast<int64_t>(d);
    }
    check(type == "double" || type == "float", "unsupported scalar");
    return d;
}
Value unresolved(const string& reason, const Value& raw = {}) {
    return object({{"status","unresolved"},{"reason",reason},{"raw_default",raw}});
}
Value rows(const Value& receipt, const char* section) {
    const auto& records = receipt.at(section);
    check(records.kind == Value::Kind::Array, "missing settings section");
    auto table = object();
    for (const auto& row : records.items) {
        for (auto key : {"name","type","default","effective_value"})
            check(row.at(key).kind == Value::Kind::String, "invalid receipt");
        check(row.at("supported").kind == Value::Kind::Bool &&
              table.insert(row.at("name").value, row, true), "invalid setting");
    }
    return table;
}
Value declarations(const Options& o, const Value& receipt, Value& applied) {
    auto declared = object();
    auto table = rows(receipt, "inputs");
    for (const auto& name : table.keys) {
        const auto& row = table.at(name);
        const bool supported = row.at("supported").yes();
        const auto type = row.get("kind").value == "source" ? "source" : row.at("type").value;
        const auto conversion = supported && type == "enum" ? "int" : type;
        Value actual = scalar(row.at("effective_value").value, conversion);
        Value initial = supported ? scalar(row.at("default").value, conversion) : actual;
        if (!o.transpiled && !supported) {
            declared[name] = object({{"type",type},{"default",{}},{"value",{}},
                {"resolution",unresolved("foreign_unverified_source",row.at("default"))}});
        } else declared[name] = object({{"type",type},{"default",initial},{"value",actual}});
    }
    for (const auto& key : applied.keys) {
        const string name(key.c_str());
        if (!declared.has(name))
            declared[key] = object({{"type","unknown"},{"default",{}},{"value",applied.at(key)}});
        else if (!declared.at(name).has("resolution")) applied[key] = declared.at(name).at("value");
    }
    return declared;
}

Value seed() {
    return object({{"initial_capital",1000000.0},{"process_orders_on_close",false},
        {"default_qty_type","fixed"},{"default_qty_value",1.0},{"pyramiding",1},
        {"commission_type","percent"},{"commission_value",0.0},{"slippage",0},{"close_entries_rule","FIFO"}});
}
const std::pair<const char*, const char*> types[] = {
    {"initial_capital","float"},{"commission_value","float"},{"default_qty_value","float"},
    {"pyramiding","int"},{"slippage","int"},{"process_orders_on_close","bool"},
    {"calc_on_order_fills","bool"},{"close_entries_rule","string"},{"default_qty_type","string"},
    {"commission_type","string"}};

vector<string> members(const string& key) {
    if (key == "close_entries_rule") return {"FIFO","ANY"};
    if (key == "default_qty_type") return {"fixed","percent_of_equity","cash"};
    if (key == "commission_type") return {"percent","cash_per_order","cash_per_contract"};
    return {};
}
void settings(Value& strategy, Value& applied, const Value& receipt) {
    auto table = rows(receipt, "overrides");
    for (const auto& [name, type] : types) {
        const auto& row = table.at(name);
        check(row.at("type").value == type && row.at("supported").yes(), "missing override");
        auto value = scalar(row.at("effective_value").value, type);
        auto options = members(name);
        check(options.empty() || std::find(options.begin(),options.end(),value.value) != options.end(),
              "unknown override enum");
        strategy[name] = value;
        for (const auto& key : applied.keys)
            if (string_view(key.c_str()) == name) applied[key] = value;
    }
}

// Older modules have no checked setter group. Only literal declarations in
// generated source can supply a default without the settings receipt.
Value legacy_inputs(const Options& o, const string& cpp, Value& applied) {
    auto declared = object();
    static const std::regex getter(
        R"rx(\bget_input_(int64|int|double|bool|string|source)\s*\(\s*("(?:[^"\\]|\\.)*")\s*,\s*((?:std::string\("[^"]*"\))|[^();]+)\s*\))rx");
    for (std::sregex_iterator it(cpp.begin(), cpp.end(), getter), end; it != end; ++it) {
        const auto name = parse((*it)[2].str()).value;
        const auto type = (*it)[1].str();
        const auto raw = trim((*it)[3].str());
        Value initial, actual;
        string reason;
        try {
            auto token = raw;
            if (token.compare(0,12,"std::string(") == 0) token = trim(token.substr(12,token.size()-13));
            if (type == "string" || type == "source") token = parse(token).value;
            initial = actual = scalar(token, type);
            if (applied.has(name)) {
                try { actual = scalar(applied.at(name).value, type); }
                catch (const std::runtime_error&) { actual = initial; }
            }
        } catch (const std::runtime_error&) { reason = "unsupported_default"; }
        if (declared.has(name)) {
            if (declared.at(name).at("default").dump() == initial.dump() &&
                declared.at(name).at("type").value == type) continue;
            reason = "ambiguous_binding";
        }
        if (!o.transpiled) reason = "foreign_unverified_source";
        if (!reason.empty()) {
            declared[name] = object({{"type",type},{"default",{}},{"value",{}},
                                      {"resolution",unresolved(reason,raw)}});
        } else declared[name] = object({{"type",type},{"default",initial},{"value",actual}});
    }
    for (const auto& key : applied.keys) {
        const string name(key.c_str());
        if (declared.has(name)) {
            if (!declared.at(name).has("resolution")) applied[key] = declared.at(name).at("value");
        } else if (!o.transpiled) {
            declared[key] = object({{"type","unknown"},{"default",{}},{"value",{}},
                                    {"resolution",unresolved("foreign_unverified_source")}});
        } else declared[key] = object({{"type","unknown"},{"default",{}},{"value",applied.at(key)}});
    }
    return declared;
}

Value legacy_strategy(const Options& o, const string& cpp, Value& strategy, Value& overrides) {
    auto raw = object(), unresolved_fields = object();
    auto defaults = seed();
    defaults["calc_on_order_fills"] = false;
    const auto begin = cpp.find("pineforge::source::PineStrategyConfig");
    const auto end = cpp.find("configure_pine_strategy(", begin);
    const bool bound = cpp.find("GeneratedStrategy()") != string::npos && end != string::npos;
    if (bound) {
        auto body = cpp.substr(begin,end-begin);
        static const std::regex write(R"(\b\w+\.(\w+)\s*=\s*([^;]+);)");
        for (std::sregex_iterator it(body.begin(),body.end(),write), last; it != last; ++it) {
            auto key = (*it)[1].str();
            if (key == "close_entries_rule_any") key = "close_entries_rule";
            raw[key] = trim((*it)[2].str());
        }
    }
    for (const auto& [name, type] : types) {
        const string key(name);
        auto value = defaults.at(key);
        auto alternatives = members(key);
        const auto& literal = raw.get(key);
        string reason = bound ? "" : "unsupported_binding";
        if (!literal.null()) {
            auto token = literal.value;
            try {
                if (key == "close_entries_rule") value = scalar(token, "bool").yes() ? "ANY" : "FIFO";
                else if (!alternatives.empty()) {
                    auto at = token.rfind("::");
                    if (at != token.npos) {
                        token = lowercase(token.substr(at+2));
                        if (!token.empty() && token.back() == ')') token.pop_back();
                    }
                    if (token == "0" || token == "1" || token == "2") token = alternatives[token[0]-'0'];
                    check(std::find(alternatives.begin(),alternatives.end(),token) != alternatives.end(),
                          "unresolved enum");
                    value = token;
                } else value = scalar(token,type);
            } catch (const std::runtime_error&) { reason = "unsupported_default"; }
        }
        if (overrides.has(key)) {
            const auto token = overrides.at(key).value;
            if (key == "close_entries_rule") {
                value = token == "1" || lowercase(token) == "any" ? "ANY" : "FIFO";
                reason.clear();
            } else if (!alternatives.empty()) {
                for (std::size_t i = 0; i < alternatives.size(); ++i)
                    if (token == alternatives[i] || token == std::to_string(i) ||
                        token == (key == "commission_type" ? "strategy.commission." : "strategy.") + alternatives[i]) {
                        value = alternatives[i];
                        reason.clear();
                    }
            } else {
                auto candidate = string_view(type) == "bool" ? Value(token == "1" || token == "true")
                                                             : scalar(token,type);
                if (string_view(type) != "int" || candidate.integer() >= 0) {
                    value = candidate;
                    reason.clear();
                }
            }
        }
        if (!o.transpiled) reason = "foreign_unverified_source";
        if (!reason.empty()) {
            unresolved_fields[key] = unresolved(reason,literal);
            strategy[key] = Value{};
        } else {
            strategy[key] = value;
            if (overrides.has(key)) overrides[key] = value;
        }
    }
    return unresolved_fields;
}
} // namespace

Value fingerprint(const Options& o, const Inputs& in, const Run& run, const Value& runtime) {
    try {
        auto strategy = seed();
        Value inputs = o.inputs, overrides = o.overrides;
        for (const auto& key : overrides.keys) strategy[key] = overrides.at(key);
        // The source itself is only read for a library without a settings receipt.
        const bool receipt = PF_BATCH_OPTION(run.lib, strategy_settings_api_version) != nullptr;
        string cpp;
        Value digest;
        if (!o.cpp.empty()) {
            if (!receipt) cpp = read_file(o.cpp);
            digest = receipt ? file_sha(o.cpp) : sha(cpp);
        }
        Value declared, resolution;
        if (receipt) {
            declared = declarations(o, run.settings, inputs);
            settings(strategy, overrides, run.settings);
        } else {
            declared = legacy_inputs(o, cpp, inputs);
            resolution = legacy_strategy(o, cpp, strategy, overrides);
        }
        auto feed = object({{"canonicalization","pf-ohlcv-barc-le-v1"},{"source_values_sha256",in.chart.digest}});
        auto codegen = object({{"version",env("PINEFORGE_CODEGEN_VERSION","unknown")},
                               {"generated_cpp_sha256",digest},{"transpiled_from_pine",o.transpiled}});
        auto applied = object({{"inputs",inputs},{"overrides",overrides}});
        auto provenance = object({{"engine",engine_version(run.lib)},{"feed",feed},{"codegen",codegen},
            {"strategy",strategy},{"inputs",declared},{"applied",applied},{"runtime",runtime}});
        if (!resolution.keys.empty()) provenance["strategy_resolution"] = std::move(resolution);
        if (o.selected) provenance["schema_version"] = 2;
        auto canonical = provenance.dump(true);
        auto fp = object({{"token",base64(canonical)},{"digest","sha256:"+sha(canonical)},{"provenance",provenance}});
        if (o.selected) {
            fp["version"] = 2;
            const auto hashed = parse(canonical,true);
            if (hashed.at("schema_version").integer() != 2 ||
                hashed.at("runtime").at("report_window").dump(true) != in.window.dump(true) ||
                fp.at("token").value != base64(canonical) || fp.at("digest").value != "sha256:" + sha(canonical))
                throw Failure("invalid selected fingerprint", "engine_invariant");
        }
        return fp;
    } catch (const std::bad_alloc&) {
        // Under a memory limit a report is complete or it is a failure.
        if (o.selected || o.limited()) throw;
        return {};
    } catch (const std::exception&) {
        if (o.selected) throw;
        // Ordinary reports permit an unavailable fingerprint.
        return {};
    }
}
} // namespace pineforge::batch

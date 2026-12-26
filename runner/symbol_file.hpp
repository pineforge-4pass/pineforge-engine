// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "batch.hpp"
#include <filesystem>

namespace pineforge::batch {
// The folder that this program is installed in, above its bin.
std::filesystem::path install_prefix();

// Catalog field spelling for the canonical instrument identity.
inline constexpr char canonical_key[] = "tick" "erid";

[[noreturn]] void bad_info(const string& message);
double as_number(const Value& v);

// Whether this market can trade at 0 or below (trades_at_zero): true and false become 1 and 0 in its record, and any
// other word is refused by name, with `whose` in front of the refusal. The answer is whether the record says yes.
// read_trades_at_zero in docker/pf_bars.py has the same rule for the Python programs.
bool read_trades_at_zero(Value& record, const string& whose = {});

// The record in the file that --syminfo names, with its closing_prints as a number. `last_print` gets whether the file
// says it with the word "last".
Value read_symbol_file(const string& path, bool* last_print = nullptr);

// A market profile: a file of the same form with a head of its own, from the folder of this installation. It has the
// facts that the user leaves open.
struct MarketProfile {
    Value facts; // those that count beside what the user has said
    Value told;  // for the report: the head, the file's sum, what the user has set over it, whose days count
    runner::SisterProfile sister;
};
MarketProfile market_profile(const string& name, const Value& said);
// Puts into a record what of the one below it still counts. Both can have hours of single dates, and all of them count.
void add_facts(Value& record, const Value& lower);
// Where a profile of this name lies, if there is one.
string market_profile_file(const string& name);

template<class Emit>
void sessions(const Value& info, Emit emit) {
    for (const string key : {"session_corrections", "session_holidays"}) {
        if (!info.has(key)) continue;
        const auto& rows = info.at(key);
        check(rows.kind == Value::Kind::Array, "syminfo." + key + " must be an array");
        const bool correction = key == "session_corrections";
        for (const auto& row : rows.items) {
            if (correction) check(row.kind == Value::Kind::Array && row.items.size() == 2 &&
                                  row.items[1].kind == Value::Kind::String &&
                                  row.items[1].value.find('\0') == string::npos, "expected [yyyymmdd, session]");
            const auto& date = correction ? row.items[0] : row;
            check(date.integral() && date.value.size() == 8 && date.value.front() != '-' &&
                  date.integer() >= 10000101 && date.integer() <= 99991231, "invalid syminfo." + key + " date");
            auto day = date.integer();
            emit(key, static_cast<int>(day), correction ? row.items[1].value.c_str() : nullptr);
        }
    }
}

// Every other text and number of a symbol's record, in the record's own order: the engine
// knows which of them it works with, and a script reads all of them by name. An empty text
// and a number that no double holds set nothing.
template<class Emit>
void other_fields(const Value& record, const vector<string>& checked, Emit emit) {
    for (std::size_t i = 0; i < record.keys.size(); ++i) {
        const auto& key = record.keys[i];
        const auto& v = record.items[i];
        const bool text = v.kind == Value::Kind::String;
        if (!text && v.kind != Value::Kind::Number) continue;
        if (key.empty() || v.value.empty() || (key + v.value).find('\0') != string::npos ||
            std::find(checked.begin(), checked.end(), key) != checked.end()) continue;
        if (text) emit(key, v);
        else if (std::isfinite(std::strtod(v.value.c_str(), nullptr))) emit(key, Value(v.numeric()));
    }
}
} // namespace pineforge::batch

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "json.hpp"

#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace pineforge::live {

// The facts of a warning, without what to do about it and without what is null.
inline std::string warning_facts(const Json& args) {
    std::string facts;
    for (const auto& [name, fact] : args.members) {
        if (name == "hint" || fact.kind == Json::Kind::Null) continue;
        auto shown = fact.kind == Json::Kind::Object ? warning_facts(fact) : fact.dump();
        if (fact.kind == Json::Kind::String) shown = shown.substr(1, shown.size() - 2);
        if (fact.kind != Json::Kind::Object) shown = name + ": " + shown;
        if (!shown.empty()) facts += (facts.empty() ? "" : ", ") + shown;
    }
    return facts;
}

// A warning as the screen has it: its code, what to do, and its facts.
inline std::string warning_line(const std::string& code, const Json& args) {
    const auto* const hint = args.find("hint");
    const auto facts = warning_facts(args);
    return code + (hint ? ": " + hint->text() : "") + (facts.empty() ? "" : " (" + facts + ")");
}

// What a live run warns of beside the engine's own list, one entry a code: the program's own warnings, and those that
// the ledger has from an earlier start. A start from the saved state doesn't meet all of them again.
class OtherWarnings {
    std::map<std::string, Json> entries_;

  protected:
    std::set<std::string> said_;  // on the screen, since this start
    bool changed_ = true;         // since the ledger has noted them all

    void say_others() {
        for (const auto& [code, args] : entries_)
            if (said_.insert(code).second) std::cerr << "pineforge-live: warning: " << warning_line(code, args) << '\n';
    }
    // All of them as one JSON list, the ones of the list `engine` first. Nothing where there are none.
    std::string behind(const std::string& engine) const {
        auto all = engine.size() > 2 ? engine.substr(1, engine.size() - 2) : std::string();
        for (const auto& [code, args] : entries_)
            all += (all.empty() ? "" : ",") + Json::object({{"args", args}, {"code", Json::string(code)}}).dump();
        return all.empty() ? all : '[' + all + ']';
    }

  public:
    // `noted` is what the ledger has of a run that goes on from its saved state, else nothing: a start that plays every
    // input again meets each of them again, if it is still true.
    explicit OtherWarnings(const std::string& noted) {
        if (noted.empty()) return;
        try {
            for (const auto& entry : parse_own_json(noted).items) entries_[entry.at("code").text()] = entry.at("args");
        } catch (const std::runtime_error&) {}  // a note that nobody can read does not end the run
    }
    // An entry of the program's own. A later one takes its place, so a count in it can grow. The screen has it already
    // if it is `said` in words of its own.
    void keep(const std::string& code, const Json& args, bool said = false) {
        entries_[code] = args;
        changed_ = true;
        if (said) said_.insert(code);
        say_others();
    }
    // The engine's list has this one itself, or it is true no more.
    void leave_out(const std::string& code) {
        if (entries_.erase(code)) changed_ = true;
    }
    // The entry as it stands, also from an earlier start. Null where there is none.
    const Json* kept(const std::string& code) const {
        const auto entry = entries_.find(code);
        return entry == entries_.end() ? nullptr : &entry->second;
    }
};

}  // namespace pineforge::live

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::runner {

// Whether the value of --syminfo names a file. A pair has its name in front of the first "=", and no name has a "/".
inline bool names_a_file(std::string_view value) {
    const auto equals = value.find('=');
    return equals == value.npos || value.substr(0, equals).find('/') != value.npos;
}

// A market can have two profiles: one for its regular hours alone, and one with the early and late bars, too. Each
// names the other one in its head as its sister.
struct SisterProfile {
    std::string chosen, other; // `other` is empty without a sister, and where the user has said hours
    bool extended = false;     // whether the chosen one has the early and late bars
};
// One sentence where the run calls for the other one, else nothing: a chart of days or longer (`days`) by itself, any
// other one where its bars have shown that they are of the other kind (`shown`).
std::string sister_fits(const SisterProfile& profiles, bool days, bool shown);

// The facts of a symbol for pineforge-live, from a file (--syminfo FILE) and a market profile (--market-profile NAME).
struct MarketFacts {
    // As --syminfo NAME=VALUE has it, with one for each day of a list.
    struct Fact {
        std::string name, value;
        bool number; // the file has a number there, and no text
    };
    std::vector<Fact> facts;
    std::vector<std::string> unused; // names in the user's file whose value sets nothing
    std::string told;                // the profile in one line, for the screen
    std::string noted;               // the profile with its name, as a ledger keeps it
    std::string days_off;            // whose count: "profile", "own" or "none"
    std::string days_off_until;      // the last day that the profile's cover
    SisterProfile sister;
};
// `line` has what the user has said without a file. That goes before the file, and both go before the profile.
MarketFacts market_facts(const std::string& file, const std::string& profile,
                         const std::vector<std::pair<std::string, std::string>>& line);

// One sentence where a run lacks days off: its profile has none, or they end ahead of the last bar. Nothing beside a
// list of the user's own, and nothing for hours round the clock.
std::string days_off_missing(const std::string& profile, const std::string& days_off, const std::string& until,
                             const std::string& session, std::int64_t last_bar_ms);

// --list-market-profiles and --show-market-profile NAME as a program's only options: prints, and gives the exit code.
std::optional<int> print_market_profiles(int argc, char** argv, const char* program);

} // namespace pineforge::runner

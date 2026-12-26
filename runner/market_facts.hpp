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
// The number for a word of these two facts: true and false, for closing prints also "last" and "all", and for
// trades_at_zero also yes and no. Any other text comes back as it is.
inline std::string number_of(std::string_view name, const std::string& said) {
    const bool prints = name == "closing_prints";
    if (!prints && name != "trades_at_zero") return said;
    if (said == "true" || said == (prints ? "last" : "yes")) return "1";
    if (said == "false" || (!prints && said == "no")) return "0";
    return prints && said == "all" ? "2" : said;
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
    std::vector<std::string> told;   // of the profile, for the screen
    std::string noted;               // all that the run goes by, as a ledger keeps it
    std::string days_off;            // whose count: "profile", "own" or "none"
    std::string days_off_until;      // the last day that the profile's cover
    SisterProfile sister;
    bool last_print = false;         // the user's file says closing_prints with the word "last"
};
// What a ledger keeps of the facts of its run (MarketFacts::noted), and the time that its inputs have come to.
struct LedgerNote {
    std::string text;
    std::optional<std::int64_t> last;
};
using FactPairs = std::vector<std::pair<std::string, std::string>>;
// `line` has what the user has said without a file. That goes before the file, and both go before the profile. A run
// that goes on with its ledger keeps the profile's facts as they are noted there. From the profile of today it takes
// the days from that of the last input on.
MarketFacts market_facts(const std::string& file, const std::string& profile, const FactPairs& line,
                         const LedgerNote& ledger);
// What these facts have otherwise than the noted ones, name by name, or nothing. A day that lies ahead can differ.
std::string other_facts(const FactPairs& facts, const LedgerNote& ledger);

// What to say where a run lacks days off: its profile has none, or they end ahead of the last bar. Nothing beside a
// list of the user's own, and nothing for hours round the clock.
std::string days_off_missing(const std::string& profile, const std::string& days_off, const std::string& until,
                             const std::string& session, std::int64_t last_bar_ms);
// 20300329 for "2030-03-29", 0 for what is no date. The engine takes the last day that the profile's days off cover as
// such a number, days_off_until, where these count. It doesn't know the profile, and up to that day it warns of none.
int day_number(const std::string& day);

// --list-market-profiles and --show-market-profile NAME as a program's only options: prints, and gives the exit code.
std::optional<int> print_market_profiles(int argc, char** argv, const char* program);

} // namespace pineforge::runner

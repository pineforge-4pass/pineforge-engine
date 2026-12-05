#pragma once

#include <pineforge/native_order.hpp>
#include <pineforge/source/pine_adapter.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>

namespace pineforge::source::detail {

struct CommandScratchRun;

struct EntryCallBook {
    using Token = std::shared_ptr<const std::uint64_t>;

    struct Cut {
        std::uint64_t sequence = 0;
        std::weak_ptr<CommandScratchRun> owner;
        ~Cut();
    };

    std::map<std::uint64_t, std::weak_ptr<const std::uint64_t>> cuts;
    std::map<std::uint64_t, Token> placed;
    std::map<std::uint64_t, native_order::RequestHandle> percent_closes;
    // Units already claimed by a named close when this reversal was accepted.
    std::map<std::uint64_t, double> entry_close_units;
    std::map<std::uint64_t, std::uint64_t> closing_reversal_parents;

    Token lookup(std::uint64_t sequence) const {
        if (sequence == 0) return {};
        const auto at = cuts.find(sequence);
        return at == cuts.end() ? nullptr : at->second.lock();
    }

    Token mark(std::uint64_t sequence, const std::shared_ptr<CommandScratchRun>& owner) {
        if (sequence == 0) return {};
        if (auto token = lookup(sequence)) return token;
        auto cut = std::make_shared<Cut>();
        cut->sequence = sequence;
        cut->owner = owner;
        Token token(cut, &cut->sequence);
        cuts.emplace(sequence, token);
        return token;
    }
};

struct PineExitComments {
    std::string common;
    std::optional<std::string> profit, loss, trailing;
};
using PineExitCommentDefinition = std::shared_ptr<const PineExitComments>;

// The three definition books each have one row per (exit id, from_entry).
// A queued placement additionally names its source call and leg. Submission
// gives individual placements their ordinal and queue sequence; a copy of a
// placement, including one read back from scratch, carries those same keys.
enum class ExitCommentOwner { Placement, Relative, PerEntry, IdBound };
template<class Text>
using ExitCommentKey = std::tuple<ExitCommentOwner, Text, Text, PineOrderFamily,
                                  std::uint64_t, std::uint64_t, std::uint64_t>;

struct ExitCommentBook {
    std::map<ExitCommentKey<std::string>, PineExitCommentDefinition, std::less<>> rows;
    PineExitCommentDefinition issuing;
    const PineExitCommentDefinition* next_submission = nullptr;
};

// A full stop from a market opening can start a new position in its fill
// callback. Keep its price and the identity of the fill that can start it.
struct StopReentry {
    SourceId exit_id, from_entry;
    bool buy = false;
    double level = 0;
    std::int64_t bar = 0;
    std::uint64_t stop_fill = 0;
    std::uint64_t reentry_fill = 0;
    std::int64_t owner = 0;
    int cycles = 0;
};

struct CommandScratchRun {
    EntryCallBook entry_calls;
    ExitCommentBook exit_comments;
    StopReentry stop_reentry;
    double issuing_activation_stop = std::numeric_limits<double>::quiet_NaN();
};

} // namespace pineforge::source::detail

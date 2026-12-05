#pragma once

#include <pineforge/source/pine_adapter.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>

namespace pineforge::source::detail {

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

    // A re-entry at this print is held by its own stop: the print is through
    // the kept level but has not reached that stop.
    bool own_stop_holds(double print, double stop) const noexcept {
        return buy ? stop < print && print <= level : level <= print && print < stop;
    }
};

struct CommandScratchRun {
    ExitCommentBook exit_comments;
    StopReentry stop_reentry;
    double issuing_activation_stop = std::numeric_limits<double>::quiet_NaN();
};

} // namespace pineforge::source::detail

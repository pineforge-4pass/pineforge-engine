#pragma once

#include <pineforge/source/pine_adapter.hpp>

#include <cstddef>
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

struct CommandScratchRun {
    ExitCommentBook exit_comments;
    // Consecutive closed rows from limit fills at one opening print, from
    // the applied receipts. Indices are global even after a ledger seal.
    struct OpenLimitFills {
        std::uint64_t point = 0;
        std::size_t first = 0, end = 0;
    } open_limits;
};

} // namespace pineforge::source::detail

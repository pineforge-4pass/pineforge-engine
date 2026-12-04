#pragma once

#include <pineforge/native_order.hpp>

#include <cstdint>
#include <map>
#include <memory>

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

struct CommandScratchRun {
    EntryCallBook entry_calls;
};

} // namespace pineforge::source::detail

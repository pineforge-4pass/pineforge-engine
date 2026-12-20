#pragma once

#include <pineforge/engine.hpp>
#include <pineforge/detail/scratch_sequence.hpp>

#include <algorithm>
#include <limits>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {

// BrokerStateHashSink itself is public (engine.hpp): a host folds its own
// state through it. What stays here are the kernel's own fold helpers.
//
// The input is immutable through this synchronous walk. Only borrowed node
// addresses enter the sort, never copies of variable-length keys. Scratch
// offsets and the order of the original hash buckets are not hash inputs.
template<class Container, class Key, class Emit>
std::size_t hash_sorted_rows(BrokerStateHashSink& sink, const Container& input,
                             std::size_t bytes, Key key, Emit emit) {
    using Ptr = const typename Container::value_type*;
    const auto before = [&](Ptr a, Ptr b) { return key(*a) < key(*b); };
    sink.u(input.size());
    if (input.empty()) return 0;
    if (input.size() == 1) { emit(*input.begin()); return 0; }
    if (input.size() <= bytes / sizeof(Ptr)) {
        std::vector<Ptr> rows;
        rows.reserve(input.size());
        for (const auto& row : input) rows.push_back(&row);
        std::sort(rows.begin(),rows.end(),before);
        for (const auto* row : rows) emit(*row);
        return rows.capacity() * sizeof(Ptr);
    }
    auto rows = std::make_unique<detail::ScratchSequence<Ptr>>();
    for (const auto& row : input) rows->push_back(&row);
    rows->stable_sort(before);
    for (const auto* row : *rows) emit(*row);
    return 0; // Only the fixed sequence merge workspace, no optional array.
}

inline std::size_t hash_str_double_map(
        BrokerStateHashSink& f, const std::unordered_map<std::string, double>& m,
        std::size_t bytes = CacheDefaults::hash_cache_bytes) {
    return hash_sorted_rows(f,m,bytes,[](const auto& row) -> const auto& { return row.first; },
        [&](const auto& row) { f.s(row.first); f.d(row.second); });
}

inline std::size_t hash_token_owned_map(
        BrokerStateHashSink& f,
        const std::unordered_map<uint64_t, std::unordered_map<std::string, double>>& m,
        std::size_t bytes = CacheDefaults::hash_cache_bytes) {
    std::size_t inner = 0;
    const auto outer = hash_sorted_rows(f,m,bytes/2,[](const auto& row) { return row.first; },
        [&](const auto& row) {
            f.u(row.first);
            inner = std::max(inner,hash_str_double_map(f,row.second,bytes-bytes/2));
        });
    return outer + inner;
}

inline std::size_t hash_str_set(BrokerStateHashSink& f, const std::unordered_set<std::string>& s,
                                std::size_t bytes = CacheDefaults::hash_cache_bytes) {
    return hash_sorted_rows(f,s,bytes,[](const auto& name) -> const auto& { return name; },
        [&](const auto& name) { f.s(name); });
}

} // inline namespace engine_script_run_v23
} // namespace pineforge

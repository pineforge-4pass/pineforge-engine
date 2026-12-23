// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/engine.hpp>

#include <array>
#include <cstddef>
#include <vector>

namespace pineforge::detail {

// The names of the entries only grow by appending. Cache the effect of each
// prefix on the broker hash, since its incoming seed changes every bar.
struct HashPrefix {
    std::size_t folded = 0;
    std::array<BrokerStateHashSink, 257> basis;

    HashPrefix() {
        for (std::size_t i = 0; i < basis.size(); ++i) basis[i].h = i;
    }

    template<class Rows, class Write>
    std::size_t apply(BrokerStateHashSink& sink, const Rows& rows, Write write) {
        sink.u(rows.size());
        const auto first = folded;
        for (; folded < rows.size(); ++folded) {
            const auto& row = rows[folded];
            for (auto& seed : basis) write(seed, row);
        }

        // FNV-1a XORs only the low byte. Seeds differing by 256*q
        // keep the same low byte; each multiply scales their difference
        // by the same factor. F(256)-F(0) gives the final stride.
        const auto h = sink.h;
        sink.h = basis[h % 256].h + (h / 256) * (basis[256].h - basis[0].h);
        return (folded - first) * basis.size();
    }
};

} // namespace pineforge::detail

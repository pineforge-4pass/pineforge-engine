#pragma once

#include <pineforge/detail/scratch_slab.hpp>

namespace cohort_fixture {

// Only the standalone tree tests populate this table. Give its packed
// records an empty directory slot and leave the adjacent stores intact.
class TreeSlab final : public pineforge::detail::ScratchSlab {
    static pineforge::detail::Layout tree_layout(const pineforge::detail::ScratchManifest& m) {
        using namespace pineforge::detail;
        using namespace scratch_layout_detail;
        auto layout = compute_layout(m);
        const auto bytes = m.U ? add(add(1, multiply(96, m.U)), m.B_U) : 0;
        layout.regions.front() = {ScratchResource::cohort, layout.slab_size, bytes, page(bytes)};
        layout.slab_size = add(layout.slab_size, page(bytes));
        return layout;
    }
public:
    explicit TreeSlab(const pineforge::detail::ScratchManifest& m, std::uint64_t live = 0)
        : ScratchSlab(m, live, tree_layout(m)) {}
};

} // namespace cohort_fixture

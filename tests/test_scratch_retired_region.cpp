#include <pineforge/detail/scratch_defaults.hpp>
#include <pineforge/detail/scratch_slab.hpp>

#include <limits>
#include <stdexcept>

int main() {
    using namespace pineforge::detail;
    // A descriptor can still carry old allowances. They buy no pages and
    // cannot change either the next store's address or the live name limit.
    ScratchManifest m{};
    m.R = 1;
    m.U = 65536;
    m.B_U = 4194304;
    ScratchSlab slab(m, 17);
    if (slab.layout().slab_size != 4096 || slab.regions().size() != 8 ||
        slab.region(ScratchResource::successor_roots).base != slab.regions().front().base ||
        slab.live_order_ids_limit() != 17 || slab.can_extend(ScratchResource::cohort, 0))
        throw std::runtime_error("unused table still reserves a run region");
    m.U = m.B_U = std::numeric_limits<std::uint64_t>::max();
    if (compute_layout(m).slab_size != 4096)
        throw std::runtime_error("retired allowances entered layout arithmetic");
}

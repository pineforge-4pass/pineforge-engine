#pragma once

#include <pineforge/detail/scratch_errors.hpp>
#include <pineforge/detail/scratch_tables.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <sys/types.h>

namespace pineforge::detail {

inline constexpr std::size_t kScratchRegionCount = 8;
inline constexpr std::uint64_t kScratchPageSize = 4096;

struct Region {
    std::uint8_t* base;
    std::uint64_t capacity;
    std::uint64_t logical_extent;
    ScratchResource resource;
};

struct RegionLayout {
    ScratchResource resource;
    std::uint64_t offset;
    std::uint64_t capacity; // Exact admitted bytes; page padding is not capacity.
    std::uint64_t span;
};

struct Layout {
    std::array<RegionLayout, kScratchRegionCount> regions{};
    std::uint64_t slab_size = kScratchPageSize;
};

namespace scratch_layout_detail {
inline std::uint64_t add(std::uint64_t left, std::uint64_t right) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left)
        throw ScratchCapacityError(ScratchResource::layout);
    return left + right;
}
inline std::uint64_t multiply(std::uint64_t left, std::uint64_t right) {
    if (left != 0 && right > std::numeric_limits<std::uint64_t>::max() / left)
        throw ScratchCapacityError(ScratchResource::layout);
    return left * right;
}
inline std::uint64_t slots(std::uint64_t keys) {
    if (keys == 0) return 0;
    const auto minimum = std::max(std::uint64_t{64}, multiply(2, keys));
    std::uint64_t result = 64;
    while (result < minimum) result = multiply(result, 2);
    return result;
}
inline std::uint64_t page(std::uint64_t bytes) {
    const auto pages = add(bytes / kScratchPageSize,
                          bytes % kScratchPageSize == 0 ? 0 : 1);
    return multiply(pages, kScratchPageSize);
}
template<class HostSize>
inline bool fits(std::uint64_t bytes) noexcept {
    if constexpr (std::numeric_limits<HostSize>::digits
                  < std::numeric_limits<std::uint64_t>::digits)
        return bytes <= static_cast<std::uint64_t>(std::numeric_limits<HostSize>::max());
    else
        return true;
}
} // namespace scratch_layout_detail

// No allocation or mutation. Every intermediate, page ceiling and prefix sum
// is checked before the caller can allocate or publish any run ownership.
inline Layout compute_layout(const ScratchManifest& manifest) {
    using namespace scratch_layout_detail;
    if (manifest.V > 27) throw ScratchCapacityError(ScratchResource::layout);
    if (manifest.K_q != 0 || manifest.B_q != 0) throw ScratchCapacityError(ScratchResource::layout);
    const std::array<std::uint64_t, kScratchRegionCount> capacities{{
        add(multiply(40, manifest.K_q), manifest.B_q),
        multiply(16, slots(manifest.K_q)),
        add(multiply(40, manifest.K_e), manifest.B_e),
        multiply(16, slots(manifest.K_e)),
        add(multiply(40, manifest.K_c), manifest.B_c),
        multiply(16, slots(manifest.K_c)),
        manifest.V == 0 ? 0 : add(add(1, multiply(60, manifest.V)), manifest.B_V),
        multiply(16, manifest.R),
    }};
    Layout layout;
    std::uint64_t offset = 0;
    for (std::size_t i = 0; i < capacities.size(); ++i) {
        const auto span = page(capacities[i]);
        layout.regions[i] = {static_cast<ScratchResource>(i + 1), offset,
                             capacities[i], span};
        offset = add(offset, span);
    }
    layout.slab_size = std::max(kScratchPageSize, offset);
    if (!fits<std::size_t>(layout.slab_size) || !fits<off_t>(layout.slab_size))
        throw ScratchCapacityError(ScratchResource::layout);
    return layout;
}

// One 4096-aligned backing allocation, never grown, moved or replaced by an
// operation on this object. Region metadata is outside that allocation.
// Binders retain Region identities, not byte views: base is directory metadata
// only. Callers must not dereference/cache base or retain a pointer into the
// slab; all payload access copies through read_at/write_at. This also permits
// a future mapped-window byte store without exposing window lifetimes.
class ScratchSlab {
public:
    explicit ScratchSlab(const ScratchManifest& manifest,
                         std::uint64_t live_order_ids_limit = 0)
        : ScratchSlab(manifest, live_order_ids_limit, compute_layout(manifest)) {}

protected:
    ScratchSlab(const ScratchManifest& manifest, std::uint64_t live_order_ids_limit,
                const Layout& layout)
        : manifest_(manifest), layout_(layout),
          allocation_(static_cast<std::uint8_t*>(::operator new(
              static_cast<std::size_t>(layout_.slab_size),
              std::align_val_t{static_cast<std::size_t>(kScratchPageSize)}))),
          live_order_ids_limit_(live_order_ids_limit) {
        for (std::size_t i = 0; i < regions_.size(); ++i) {
            const auto& item = layout_.regions[i];
            regions_[i] = {allocation_ + static_cast<std::size_t>(item.offset),
                           item.capacity, 0, item.resource};
        }
        zero();
    }
public:
    ~ScratchSlab() {
        ::operator delete(allocation_,
            std::align_val_t{static_cast<std::size_t>(kScratchPageSize)});
    }
    ScratchSlab(const ScratchSlab&) = delete;
    ScratchSlab& operator=(const ScratchSlab&) = delete;
    ScratchSlab(ScratchSlab&&) = delete;
    ScratchSlab& operator=(ScratchSlab&&) = delete;

    const ScratchManifest& manifest() const noexcept { return manifest_; }
    std::uint64_t live_order_ids_limit() const noexcept { return live_order_ids_limit_; }
    const Layout& layout() const noexcept { return layout_; }
    const std::array<Region, kScratchRegionCount>& regions() const noexcept { return regions_; }
    const Region& region(ScratchResource resource) const { return regions_[index(resource)]; }

    // Read-only reservation: neither bytes nor logical_extent change, even
    // on success. Backend row/key tickets must precede their own first mutation.
    bool can_extend(ScratchResource resource, std::uint64_t new_extent) const noexcept {
        const auto* item = lookup(resource);
        return item && new_extent <= item->capacity;
    }
    bool can_extend(const Region& item, std::uint64_t new_extent) const {
        validate(item);
        return can_extend(item.resource, new_extent);
    }
    void require_extend(ScratchResource resource, std::uint64_t new_extent) const {
        if (!can_extend(resource, new_extent)) throw ScratchCapacityError(resource);
    }
    void require_extend(const Region& item, std::uint64_t new_extent) const {
        validate(item);
        require_extend(item.resource, new_extent);
    }

    // Publish a zero-initialized readable prefix (e.g. the entire fixed hash
    // index at bind). Extents are monotonic until reset; this never resizes.
    void extend(ScratchResource resource, std::uint64_t new_extent) {
        require_extend(resource, new_extent);
        auto& item = regions_[index(resource)];
        item.logical_extent = std::max(item.logical_extent, new_extent);
    }

    // Reads require [offset,offset+len) inside BOTH capacity and logical_extent.
    // Writes require capacity and publish max(old extent,offset+len) only after
    // the copy; zeroed holes are permitted. A zero-length operation checks its
    // offset but neither dereferences its buffer nor extends the prefix.
    void read_at(ScratchResource resource, std::uint64_t offset,
                 void* destination, std::size_t length) const {
        const auto& item = region(resource);
        if (offset > item.capacity || length > item.capacity - offset
            || offset > item.logical_extent || length > item.logical_extent - offset)
            throw AuxiliaryScratchIoError(EIO, "scratch read outside logical extent");
        if (length == 0) return;
        if (!destination) throw AuxiliaryScratchIoError(EINVAL, "scratch read null destination");
        std::memcpy(destination, item.base + static_cast<std::size_t>(offset), length);
    }
    void read_at(const Region& item, std::uint64_t offset,
                 void* destination, std::size_t length) const {
        validate(item);
        read_at(item.resource, offset, destination, length);
    }
    void write_at(ScratchResource resource, std::uint64_t offset,
                  const void* source, std::size_t length) {
        auto& item = regions_[index(resource)];
        if (offset > item.capacity || length > item.capacity - offset)
            throw ScratchCapacityError(resource);
        if (length == 0) return;
        if (!source) throw AuxiliaryScratchIoError(EINVAL, "scratch write null source");
        std::memcpy(item.base + static_cast<std::size_t>(offset), source, length);
        item.logical_extent = std::max(item.logical_extent,
                                      offset + static_cast<std::uint64_t>(length));
    }
    void write_at(const Region& item, std::uint64_t offset,
                  const void* source, std::size_t length) {
        validate(item);
        write_at(item.resource, offset, source, length);
    }

    // zero preserves readable extents; reset reinitializes bytes AND extents.
    // Per-region reset supports clearing/refolding one store in the same run.
    void zero() noexcept {
        std::memset(allocation_, 0, static_cast<std::size_t>(layout_.slab_size));
    }
    void zero(ScratchResource resource) {
        auto& item = regions_[index(resource)];
        if (item.capacity != 0)
            std::memset(item.base, 0, static_cast<std::size_t>(item.capacity));
    }
    void reset() noexcept {
        zero();
        for (auto& item : regions_) item.logical_extent = 0;
    }
    void reset(ScratchResource resource) {
        zero(resource);
        regions_[index(resource)].logical_extent = 0;
    }

private:
    const Region* lookup(ScratchResource resource) const noexcept {
        for (const auto& item : regions_)
            if (item.resource == resource) return &item;
        return nullptr;
    }
    std::size_t index(ScratchResource resource) const {
        const auto* item = lookup(resource);
        if (!item) throw ScratchCapacityError(ScratchResource::layout);
        return static_cast<std::size_t>(item - regions_.data());
    }
    void validate(const Region& item) const {
        if (&item != &regions_[index(item.resource)])
            throw ScratchCapacityError(ScratchResource::layout,
                                       "scratch region belongs to another slab");
    }
    const ScratchManifest manifest_;
    const Layout layout_;
    std::uint8_t* const allocation_;
    std::array<Region, kScratchRegionCount> regions_{};
    const std::uint64_t live_order_ids_limit_; // 0 sets no separate live-cohort limit.
};

} // namespace pineforge::detail

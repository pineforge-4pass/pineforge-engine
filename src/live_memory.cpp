#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/waiting_pages.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <sys/mman.h>
#include <utility>

namespace pineforge::detail {
namespace {

// The work file gives space in segments of 16 pieces. A larger block has a segment
// of its own. One segment is one chunk of a scratch area.
constexpr std::size_t piece_bytes = 64 * 1024;
constexpr std::size_t segment_pieces = 16;
static_assert(segment_pieces * piece_bytes == ScratchArena::kChunkBytes);

// Blocks of up to half a piece share one with others of their size, larger ones have
// whole pieces. There is a size for every 16 bytes up to 256, and then eight for each
// doubling, so that at most an eighth of a block stays unused.
constexpr std::size_t unit = 16;
constexpr std::size_t shared_bytes = piece_bytes / 2;

constexpr unsigned size_of(std::size_t bytes) noexcept {
    auto units = (bytes + unit - 1) / unit - 1;
    unsigned doublings = 0;
    for (; units >= 16; units /= 2) ++doublings;
    return static_cast<unsigned>(units + 8 * doublings);
}
constexpr std::size_t units_of(unsigned size) noexcept {
    if (size < 16) return size + 1;
    const unsigned doublings = size / 8 - 1;
    return (std::size_t{size} - 8 * doublings + 1) << doublings;
}
constexpr unsigned sizes = size_of(shared_bytes) + 1;
constexpr bool sizes_hold() noexcept {
    for (std::size_t units = 1; units * unit <= shared_bytes; ++units) {
        const auto held = units_of(size_of(units * unit));
        if (held < units || (held - units) * 8 >= units) return false;
    }
    return units_of(sizes - 1) * unit == shared_bytes;
}
static_assert(sizes_hold() && unit % LiveMemory::alignment == 0);

} // namespace

struct LiveMemory::Files {
    static constexpr std::uint16_t none = 0xffff;
    static constexpr std::uint32_t all = (std::uint32_t{1} << segment_pieces) - 1;

    struct Segment;
    // Places within a shared piece are counted in units.
    struct Piece {
        Segment* segment = nullptr;
        Piece* next = nullptr; // of the same size, each with a free place
        Piece* previous = nullptr;
        std::uint16_t size = 0, units = 0;
        std::uint16_t used = 0;     // blocks that are out
        std::uint16_t fresh = 0;    // from here on no block was ever cut
        std::uint16_t given = none; // the block given back last, it names the one before

        bool has_place() const noexcept {
            return given != none || std::size_t{fresh} + units <= piece_bytes / unit;
        }
    };
    struct Segment {
        explicit Segment(LiveMemory& run) : owner(run) {
            for (auto& piece : pieces) piece.segment = this;
        }
        ~Segment() { if (start) ::munmap(start, bytes); }
        unsigned char* at(const Piece& piece) const noexcept {
            return start + static_cast<std::size_t>(&piece - pieces.data()) * piece_bytes;
        }
        // The first of so many free pieces side by side.
        Piece* find(std::size_t count) noexcept {
            auto first = free;
            for (std::size_t i = 1; i < count; ++i) first &= first >> 1;
            for (std::size_t i = 0; first; ++i, first >>= 1)
                if (first & 1) return &pieces[i];
            return nullptr;
        }

        // The file keeps the run, and with it the owner, until its last segment is gone.
        LiveMemory& owner;
        ScratchFile file{ScratchFile::IoRaiser::auxiliary};
        unsigned char* start = nullptr;
        std::size_t bytes = 0;
        std::uint32_t free = 0;  // a bit for each free piece
        Segment* next = nullptr; // each with a free piece
        Segment* previous = nullptr;
        Segment* after = nullptr; // all that are mapped
        Segment* before = nullptr;
        std::array<Piece, segment_pieces> pieces;
    };
    struct Place {
        Piece* piece;
        unsigned char* at;
    };

    std::mutex mutex; // blocks come back from any thread
    std::array<Piece*, sizes> open{};
    Segment* roomy = nullptr;
    Segment* spare = nullptr; // empty, kept while the run is at work
    Segment* segments = nullptr;
    std::size_t mapped = 0; // bytes in all of them

    template<class Item>
    static void link(Item*& first, Item& item) noexcept {
        item.previous = nullptr;
        item.next = first;
        if (first) first->previous = &item;
        first = &item;
    }
    template<class Item>
    static void unlink(Item*& first, Item& item) noexcept {
        (item.previous ? item.previous->next : first) = item.next;
        if (item.next) item.next->previous = item.previous;
    }

    Segment& add(LiveMemory& owner, std::size_t pieces) {
        auto segment = std::make_unique<Segment>(owner);
        segment->file.open("pineforge-live");
        const auto bytes = pieces * piece_bytes;
        segment->start = static_cast<unsigned char*>(segment->file.map_space(bytes));
        segment->bytes = bytes;
        mapped += bytes;
        segment->after = segments;
        if (segments) segments->before = segment.get();
        segments = segment.get();
        if (pieces == segment_pieces) {
            segment->free = all;
            link(roomy, *segment);
        }
        return *segment.release();
    }
    Piece& cut(LiveMemory& owner, std::size_t count) {
        if (count > segment_pieces) return add(owner, count).pieces.front();
        Piece* first = nullptr;
        for (auto* segment = roomy; segment && !first; segment = segment->next)
            first = segment->find(count);
        if (!first) first = add(owner, segment_pieces).find(count);
        auto& segment = *first->segment;
        segment.free &= ~(((std::uint32_t{1} << count) - 1) << (first - segment.pieces.data()));
        if (!segment.free) unlink(roomy, segment);
        if (spare == &segment) spare = nullptr;
        return *first;
    }

    Place take(LiveMemory& owner, std::size_t bytes) {
        if (bytes > shared_bytes) {
            auto& piece = cut(owner, bytes / piece_bytes + (bytes % piece_bytes != 0));
            return {&piece, piece.segment->at(piece)};
        }
        const auto size = size_of(bytes);
        if (!open[size]) {
            auto& piece = cut(owner, 1);
            piece.size = static_cast<std::uint16_t>(size);
            piece.units = static_cast<std::uint16_t>(units_of(size));
            piece.used = piece.fresh = 0;
            piece.given = none;
            link(open[size], piece);
        }
        auto& piece = *open[size];
        auto* const start = piece.segment->at(piece);
        auto place = piece.given;
        if (place != none) {
            std::memcpy(&piece.given, start + place * unit, sizeof(piece.given));
        } else {
            place = piece.fresh;
            piece.fresh = static_cast<std::uint16_t>(piece.fresh + piece.units);
        }
        ++piece.used;
        if (!piece.has_place()) unlink(open[size], piece);
        return {&piece, start + place * unit};
    }

    // Answers with the segment if nothing is left in it and nobody needs it.
    Segment* give(Piece& piece, unsigned char* block, std::size_t bytes) noexcept {
        auto& segment = *piece.segment;
        std::size_t count = 1;
        if (bytes > shared_bytes) {
            if (segment.bytes > segment_pieces * piece_bytes) return release(segment);
            count = bytes / piece_bytes + (bytes % piece_bytes != 0);
        } else {
            if (!piece.has_place()) link(open[piece.size], piece);
            std::memcpy(block, &piece.given, sizeof(piece.given));
            piece.given = static_cast<std::uint16_t>((block - segment.at(piece)) / unit);
            if (--piece.used) return nullptr;
            unlink(open[piece.size], piece);
        }
        if (!segment.free) link(roomy, segment);
        segment.free |= ((std::uint32_t{1} << count) - 1) << (&piece - segment.pieces.data());
        if (segment.free != all) return nullptr;
        if (!spare && current() == &segment.owner) {
            spare = &segment;
            return nullptr;
        }
        unlink(roomy, segment);
        return release(segment);
    }
    Segment* release(Segment& segment) noexcept {
        (segment.before ? segment.before->after : segments) = segment.after;
        if (segment.after) segment.after->before = segment.before;
        mapped -= segment.bytes;
        return &segment;
    }
};

void* LiveMemory::take_above(std::size_t bytes) {
    take_back();
    if (has(bytes)) return take(bytes - sizeof(Head));
    if (!files_) files_ = new Files;
    const std::lock_guard<std::mutex> lock(files_->mutex);
    const auto place = files_->take(*this, bytes);
    return (::new (place.at) Head{place.piece, bytes | in_file}) + 1;
}

void LiveMemory::give_to_file(Head* head) noexcept {
    auto& piece = *static_cast<Files::Piece*>(head->owner);
    auto& files = *piece.segment->owner.files_;
    // The last segment can take the run with it, so it ends after the lock.
    std::unique_ptr<Files::Segment> done;
    const std::lock_guard<std::mutex> lock(files.mutex);
    done.reset(files.give(piece, reinterpret_cast<unsigned char*>(head), head->bytes & ~in_file));
}

void LiveMemory::give_back() noexcept {
    auto* const pages = WaitingPages::of_container();
    int file = -1;
    std::size_t bytes;
    {
        const std::lock_guard<std::mutex> lock(files_->mutex);
        bytes = files_->mapped;
        if (bytes <= least_limit) return;
        for (const auto* segment = files_->segments; segment; segment = segment->after)
            (void)give_back_pages(segment->start, segment->bytes);
        if (pages) file = files_->segments->file.number();
    }
    // This can wait for the disk, and other threads give blocks back meanwhile. All segments lie in the
    // one file of the run, and that is open as long as the run is at work.
    if (file >= 0) pages->changed(file, bytes);
}

void LiveMemory::drop_spare() noexcept {
    std::unique_ptr<Files::Segment> done;
    const std::lock_guard<std::mutex> lock(files_->mutex);
    if (!files_->spare) return;
    done.reset(std::exchange(files_->spare, nullptr));
    Files::unlink(files_->roomy, *done);
    files_->release(*done);
}

void LiveMemory::end_files() noexcept { delete files_; }

std::size_t LiveMemory::mapped() const noexcept {
    if (!files_) return 0;
    const std::lock_guard<std::mutex> lock(files_->mutex);
    return files_->mapped;
}

} // namespace pineforge::detail

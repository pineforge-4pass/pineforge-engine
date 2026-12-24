#pragma once

// All L8c / L6b-4 binding lives here. Reconcile this file when those lanes
// land; the footer codec and percentage-exit predicate have no dependency
// on their implementation details.
#include "pine_position_tail.hpp"
#include "../report_scratch.hpp"

#include <pineforge/detail/cache_capacity.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/run_failure.hpp>

#include <limits>
#include <stdexcept>

namespace pineforge::source::detail {

struct PositionTailBinding {
    // L6b-4: empty directory uses disk-backed TMPDIR or /tmp, then /var/tmp.
    class File {
    public:
        explicit File(const std::string& directory)
            : file_(directory, pineforge::detail::ScratchStore::position_tail) {}
        int descriptor() const noexcept { return file_.descriptor(); }
        std::uint64_t read_count() const noexcept { return file_.read_count(); }
        std::uint64_t read_bytes() const noexcept { return file_.read_bytes(); }
        void write(std::uint64_t offset, const void* bytes, std::size_t count) {
            file_.write(static_cast<std::int64_t>(offset), bytes, count);
        }
        void read(std::uint64_t offset, void* bytes, std::size_t count) const {
            file_.read(static_cast<std::int64_t>(offset), bytes, count);
        }
        void clear() { file_.clear(); }
        void release() noexcept { file_.release(); }
    private:
        report_sink::ScratchFile file_;
    };

    // L8c: call once on the approved resident prefix BEFORE trades.seal(end).
    // A failure propagates before any row can be discarded.
    static void preserve(std::shared_ptr<PositionTailSpill>& spill,
                         const TradeLedger& trades, std::size_t end,
                         std::int64_t position_open, const std::string& directory,
                         std::size_t cache_bytes = PositionTailSpill::kWindowBytes) {
        preserve_with_capacity(spill, trades, end, position_open, directory, cache_bytes);
    }
    static void preserve(std::shared_ptr<PositionTailSpill>& spill,
                         const TradeLedger& trades, std::size_t end,
                         std::int64_t position_open, const std::string& directory,
                         CacheCapacity capacity) {
        preserve_with_capacity(spill, trades, end, position_open, directory, capacity);
    }

private:
    template<class Capacity>
    static void preserve_with_capacity(std::shared_ptr<PositionTailSpill>& spill,
                         const TradeLedger& trades, std::size_t end,
                         std::int64_t position_open, const std::string& directory,
                         Capacity cache_bytes) {
        if (end < trades.base() || end > trades.size()) {
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "invalid Pine position-tail seal prefix");
        }
        if (position_open == std::numeric_limits<std::int64_t>::min()) {
            spill.reset();
            return;
        }
        // Exit times can go backwards. Only rows after the last cutoff
        // can be read again, and they must be written in ledger order.
        const auto base = trades.base();
        auto first = end;
        while (first > base && !before_position(trades.numeric_at(first - 1).exit_time, position_open))
            --first;
        if (first != base && spill && spill->row_count()) spill->clear();
        if (first == end) return;
        if (!spill) spill = std::make_shared<PositionTailSpill>(directory, cache_bytes);
        for (auto i = first; i < end; ++i) spill->append(trades.read_once(i));
    }
};

} // namespace pineforge::source::detail

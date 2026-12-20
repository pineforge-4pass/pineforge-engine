#include "../src/source/pine_position_tail_binding.hpp"
#include "../src/source/pine_position_tail_summary.hpp"

#include <cassert>
#include <cstring>
#include <memory>

int main() {
    using namespace pineforge;
    using namespace source::detail;
    TradeLedger trades;
    Trade row{};
    row.entry_id.assign(4096, 'x');
    row.exit_time = 12;
    row.qty = 4;
    trades.push_back(row);
    row.exit_time = 9;
    trades.push_back(row);

    // No row before the last cutoff needs an identifier or a spill file.
    std::shared_ptr<PositionTailSpill> spill;
    const auto reads = trades.read_cache_stats().string_read_bytes;
    PositionTailBinding::preserve(spill, trades, 2, 10, ".");
    assert(!spill && trades.read_cache_stats().string_read_bytes == reads);

    row.entry_id = "kept";
    row.exit_time = 10;
    row.qty = 0x1p-40;
    trades.push_back(row);
    row.exit_time = 11;
    row.qty = 0.125;
    trades.push_back(row);
    PositionTailBinding::preserve(spill, trades, 4, 10, ".");
    assert(spill && spill->row_count() == 2);
    auto cursor = spill->size_bytes();
    PositionTailSpill::Row saved;
    for (std::size_t i = 4; i > 2;) {
        const auto expected = trades[--i];
        assert(spill->previous(cursor, saved));
        assert(saved.exit_time == expected.exit_time);
        assert(std::memcmp(&saved.qty, &expected.qty, sizeof(double)) == 0);
        assert(spill->entry_id_equals(saved, expected.entry_id));
    }
    assert(!cursor);

    // A later opening excludes the older row, even on disk.
    source::PineExecutionAdapter::PositionTailWork work{};
    const auto qty = replay_position_tail(4, 4, [&](std::size_t i) { return trades[i]; },
        spill.get(), 11, [](bool, std::uint64_t, bool, auto matches) { return matches(); },
        "kept", work);
    assert(qty == 0.125 && work.replay_rows == 1);
}

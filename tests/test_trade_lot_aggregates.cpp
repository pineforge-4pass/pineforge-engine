#include <pineforge/engine.hpp>

#include <type_traits>

using pineforge::PyramidEntry;
using pineforge::Trade;
using pineforge::execution::CloseCause;

static_assert(std::is_aggregate_v<PyramidEntry>);
static_assert(std::is_aggregate_v<Trade>);

int main() {
    // Complete v1.16.0 initializers. Distinct values also catch swaps between
    // adjacent fields of the same type that the compiler would accept.
    const PyramidEntry lot{
        101.5, 1000, 2.5, "open", 3, "entry", 17.0, 4.5, true, false,
        0.25, 42, 15.0, 3.5
    };
    const Trade row{
        1000, 2000, 101.5, 106.5, 2.5, 12.0, 4.75, true, 3, 8,
        "open", "entry", "exit", "close", false, 17.0, 4.5, 0.5, 42,
        true, CloseCause::RangeEnd, 15.0, 3.5
    };
    if (lot.price != 101.5 || lot.time != 1000 || lot.qty != 2.5 ||
        lot.entry_id != "open" || lot.entry_bar_index != 3 || lot.entry_comment != "entry" ||
        lot.max_runup != 17.0 || lot.max_drawdown != 4.5 ||
        !lot.skip_entry_bar_high || lot.skip_entry_bar_low ||
        lot.entry_commission_account != 0.25 || lot.entry_incarnation != 42 ||
        lot.sampled_max_runup_pct != 15.0 || lot.sampled_max_drawdown_pct != 3.5)
        return 1;
    if (row.entry_time != 1000 || row.exit_time != 2000 ||
        row.entry_price != 101.5 || row.exit_price != 106.5 || row.qty != 2.5 ||
        row.pnl != 12.0 || row.pnl_pct != 4.75 || !row.is_long ||
        row.entry_bar_index != 3 || row.exit_bar_index != 8 ||
        row.entry_id != "open" || row.entry_comment != "entry" ||
        row.exit_comment != "exit" || row.exit_id != "close" || row.exit_from_bracket ||
        row.max_runup != 17.0 || row.max_drawdown != 4.5 || row.commission != 0.5 ||
        row.entry_incarnation != 42 || !row.open_at_end || row.close_cause != CloseCause::RangeEnd ||
        row.sampled_max_runup_pct != 15.0 || row.sampled_max_drawdown_pct != 3.5)
        return 1;
    return 0;
}

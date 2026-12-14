#include "adapter_rule_inputs.hpp"

#include <algorithm>
#include <string>

namespace adapter_inputs {
struct ErasedIds { friend auto member(ErasedIds); };
template struct Access<ErasedIds, &Table::erased_foreign_ids_>;
} // namespace adapter_inputs

int main() {
    using namespace adapter_inputs;
    Table table;
    table.fixture_use_memory_auxiliary_tables();
    std::uint64_t sequence = 0;
    const auto erase = [&](Family family, const std::string& id) {
        Row row;
        row.family = family;
        row.source_id = id;
        row.command_sequence = ++sequence;
        table.try_emplace(sequence, std::move(row));
        require(table.erase(sequence), "placement was not erased");
    };
    erase(Family::Entry, "A");
    erase(Family::Order, "B");
    erase(Family::Margin, "M");
    require(!table.erased_non_margin_id_outside("A", "B"), "margin counted as an order");
    erase(Family::Entry, "C");
    erase(Family::Order, "D");
    erase(Family::Close, "D");
    const auto& ids = table.*member(ErasedIds{});
    require(std::find(ids.begin(), ids.end(), "D") != ids.end(),
            "the fourth distinct erased ID is missing");
    require(ids.size() == 4 && table.erased_rows() == 6, "one name per distinct non-margin ID");
    require(table.command_sequence_for("D", "") == 5, "reused ID lost its earliest sequence");
    table.clear();
    require(!table.erased_non_margin_id_outside("A", "B"), "erased IDs survived reset");
}

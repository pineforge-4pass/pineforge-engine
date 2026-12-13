// A placement record may carry any mix of its optional fields.
// Every mix must survive a scratch write and read, state its fields in one way
// only, and leave a record without flagged fields on its earlier schema word.
// Engine guard only: a codec round-trip of the scratch record, with no TradingView side.
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/source/exit_scratch_versions_production.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace pd = pineforge::detail;
namespace sd = source::detail;
using Status = pd::ScratchStatus;
using Bytes = std::vector<std::byte>;

struct NotCompared {};
template<class A, class B>
void same(const std::string& what, const A& actual, const B& expected) {
    if (actual == expected) return;
    std::cerr << "NOT COMPARED " << what << ": expected=" << expected << " actual=" << actual << '\n';
    throw NotCompared{};
}

std::string status_name(Status s) {
    switch (s) {
    case Status::ok: return "ok";
    case Status::corrupt: return "corrupt";
    case Status::programming_error: return "programming_error";
    case Status::not_found: return "not_found";
    default: return "status " + std::to_string(static_cast<unsigned>(s));
    }
}

struct Checks {
    int compared = 0, failures = 0;
    template<class A, class B>
    void equal(const std::string& row, const A& actual, const B& expected) {
        ++compared;
        if (actual == expected) return;
        std::cerr << "FAIL " << row << ": expected=" << expected << " actual=" << actual << '\n';
        ++failures;
    }
};

// The bit of each optional field in the record's flags word.
constexpr unsigned history = 1, coplaced_stop = 2, requested_percent = 8;
constexpr unsigned later_fields = coplaced_stop | requested_percent;

// The same test builds with the previous header: no member is a different
// result from a decoded member containing NaN.
template<class T> auto request_field(T& p, int) -> decltype(&p.requested_qty_percent) {
    return &p.requested_qty_percent;
}
template<class T> auto request_field(T& p, long) -> decltype(&p.qty_percent) { return nullptr; }

std::string fields_name(unsigned fields) {
    if (!fields) return "none";
    std::string name;
    const auto add = [&](unsigned bit, const char* text) {
        if (!(fields & bit)) return;
        if (!name.empty()) name += '+';
        name += text;
    };
    add(history, "history");
    add(coplaced_stop, "coplaced-stop");
    add(requested_percent, "requested-percent");
    return name;
}

source::PlacementSnapshot placement_with(unsigned fields) {
    source::PlacementSnapshot p;
    p.family = source::PineOrderFamily::Risk;
    p.source_id = "exit-optional-fields";
    p.requested_qty = 2.0;
    p.pooc_old_exit_cancel_flip = true;
    if (fields & history) {
        p.sizing.placement_evaluation = 7;
        p.history_cancel_close = true;
        p.history_whole_lot_close = true;
    }
    if (fields & coplaced_stop) p.coplaced_stop_over_pyramiding = true;
    if (auto* percent = request_field(p, 0); percent && (fields & requested_percent))
        *percent = 150.0;
    return p;
}

std::uint64_t word_at(const Bytes& bytes, std::size_t index) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value |= std::to_integer<std::uint64_t>(bytes.at(index * 8 + i)) << (8u * i);
    return value;
}

struct Stored {
    Bytes bytes;
    std::optional<source::PlacementSnapshot> restored;
};

// One record in its own fresh store: its stored bytes and what a read restores.
Stored store_and_restore(const std::string& row, const source::PlacementSnapshot& placement,
                         Checks& check) {
    Stored out;
    Bytes arena(512 * 1024);
    pd::FixedMemoryScratchBacking backing({arena.data(), arena.size()}, 512);
    pd::CommandScratchStore store({2, 512, 1, 1, sd::exit_scratch_key_order(),
                                   pd::ScratchOpenMode::create_empty}, &backing);
    same(row + " open store", status_name(store.status()), "ok");
    sd::ExitScratchVersionsProduction versions(store);
    const sd::ExitScratchVersions& read = versions;

    const pd::ScratchHandle handle = versions.placement(1, placement);
    pd::ScratchRecordInfo info{};
    same(row + " point at record", status_name(store.point(handle, info)), "ok");
    out.bytes.resize(static_cast<std::size_t>(info.value_bytes));
    same(row + " read record bytes", status_name(store.read(handle, pd::ScratchField::value, 0,
         {out.bytes.data(), out.bytes.size()})), "ok");
    same(row + " record holds two words", out.bytes.size() >= 2 * sizeof(std::uint64_t), true);
    try {
        out.restored.emplace(read.placement(handle));
    } catch (const sd::ExitScratchError& e) {
        check.equal(row + " restore status", status_name(e.status()), std::string("ok"));
    }
    return out;
}

void round_trip(unsigned fields, Checks& check) {
    const std::string row = "fields=" + fields_name(fields);
    const auto written = placement_with(fields);
    const auto first = store_and_restore(row, written, check);

    // Schema 4 and 5 keep their meaning; only a later field makes a flagged
    // record, whose second word names every field it carries.
    const std::uint64_t expected_schema = (fields & later_fields) ? 6 : (fields & history) ? 5 : 4;
    check.equal(row + " schema word", word_at(first.bytes, 0), expected_schema);
    if (fields & later_fields)
        check.equal(row + " flags word", word_at(first.bytes, 1), static_cast<std::uint64_t>(fields));

    if (!first.restored) return;
    const auto& restored = *first.restored;
    check.equal(row + " source id", restored.source_id, written.source_id);
    check.equal(row + " requested qty", restored.requested_qty, written.requested_qty);
    check.equal(row + " placement evaluation", restored.sizing.placement_evaluation,
                written.sizing.placement_evaluation);
    check.equal(row + " history cancel close", restored.history_cancel_close, written.history_cancel_close);
    check.equal(row + " history whole lot close", restored.history_whole_lot_close,
                written.history_whole_lot_close);
    check.equal(row + " co-placed stop mark", restored.coplaced_stop_over_pyramiding,
                written.coplaced_stop_over_pyramiding);
    if (fields & requested_percent) {
        const auto* percent = request_field(restored, 0);
        check.equal(row + " requested percent", percent && *percent == 150.0, true);
    }

    // Writing the restored record again gives the same bytes.
    const auto second = store_and_restore(row + " rewritten", restored, check);
    check.equal(row + " rewritten record size", second.bytes.size(), first.bytes.size());
    check.equal(row + " rewritten record bytes", second.bytes == first.bytes, true);
}

// The mirror reads standing orders. Give the decoded exit a held lot
// so it is the only working order when the second bar is evaluated.
class RestoredExit final : public source::PineStrategyHost {
public:
    explicit RestoredExit(const source::PlacementSnapshot& restored) : exit_(restored) {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("held", true, missing, missing, 4.0);
            return;
        }
        const auto& levels = exit_.exit_levels;
        strategy_exit(exit_.source_id, exit_.from_entry, levels.limit, levels.stop,
                      levels.trail_points, levels.trail_offset, levels.trail_price,
                      exit_.qty_percent, exit_.comment, exit_.requested_qty);
        status = pending_intent_view().copy_v1(0, &row);
    }

    pf_pending_order_v1_t row{};
    int status = -1;

private:
    const source::PlacementSnapshot& exit_;
    static constexpr double missing = std::numeric_limits<double>::quiet_NaN();
};

int decode_without_requested_percent_flag() {
    Checks check;
    for (double stored_percent : {75.0, 100.0}) {
        source::PlacementSnapshot written;
        written.family = source::PineOrderFamily::ExitLimit;
        written.exit_levels.limit = 120.0;
        written.qty_percent = stored_percent;
        const auto label = "previous format at " + std::to_string(stored_percent);
        const auto stored = store_and_restore(label, written, check);
        same(label + " schema word", word_at(stored.bytes, 0), 4U);
        // With four empty strings, the old prefix holds the share in word 10
        // and is_long in word 11. No requested-percent word lies between them.
        same(label + " side follows stored percent", word_at(stored.bytes, 11), 1U);
        if (!stored.restored) continue;
        const auto* requested = request_field(*stored.restored, 0);
        check.equal(label + " decoded requested percent is NaN", requested && std::isnan(*requested), true);
        RestoredExit host(*stored.restored);
        const Bar bars[] = {{100, 100, 100, 100, 1, 60'000},
                            {100, 100, 100, 100, 1, 120'000}};
        host.run(bars, 2, "1", "1");
        same(label + " copy restored exit", host.last_error().empty() ? host.status : -1, 0);
        const auto& row = host.row;
        check.equal(label + " stored percent", row.qty_percent, stored_percent);
        check.equal(label + " percent kind", row.quantity_intent_kind, 3U);
        check.equal(label + " numerator", row.quantity_intent_numerator, stored_percent);
        check.equal(label + " denominator", row.quantity_intent_denominator, 100.0);
    }
    return check.failures ? 1 : 0;
}

int run() {
    Checks check;
    // expectation corrected: 16 -> 8 combinations, because one of the four optional fields is gone.
    constexpr unsigned known = history | later_fields;
    unsigned mixes = 0;
    for (unsigned fields = 0; fields <= known; ++fields) {
        if (fields & ~known) continue;
        round_trip(fields, check);
        ++mixes;
    }
    if (check.failures) {
        std::cerr << "FAIL optional placement fields: " << check.failures << " of " << check.compared
                  << " comparisons differ\n";
        return 1;
    }
    same("comparisons made", check.compared > 0, true);
    std::cout << "PASS optional placement fields: " << mixes << " field mixes written, read back and rewritten to the "
                 "same bytes (" << check.compared << " comparisons)\n";
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "previous-percent-format")
            return decode_without_requested_percent_flag();
        return argc == 1 ? run() : 1;
    }
    catch (const NotCompared&) { return 1; }
    catch (const std::exception& e) {
        std::cerr << "NOT COMPARED optional placement fields fixture: expected=valid record actual="
                  << e.what() << '\n';
        return 1;
    }
}

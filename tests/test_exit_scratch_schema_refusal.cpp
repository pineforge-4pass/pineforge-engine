#include <pineforge/source/pine_adapter.hpp>
#include "../src/source/exit_scratch_versions_production.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace pd = pineforge::detail;
namespace sd = source::detail;
using Status = pd::ScratchStatus;
using Bytes = std::vector<std::byte>;
using Word = std::array<std::byte, 8>;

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

Word le64(std::uint64_t n) {
    Word bytes{};
    for (auto& b : bytes) { b = static_cast<std::byte>(n & 0xffu); n >>= 8; }
    return bytes;
}

struct Record {
    pd::CommandScratchStore& store;
    pd::ScratchHandle handle;
    std::array<std::byte, sd::exit_scratch_key_bytes> key{};
    Bytes original;

    pd::ScratchRecordInfo info() const {
        pd::ScratchRecordInfo result{};
        same("point at frozen record", status_name(store.point(handle, result)), "ok");
        same("frozen handle", result.handle, handle);
        return result;
    }
    Record(pd::CommandScratchStore& s, pd::ScratchHandle h) : store(s), handle(h) {
        const auto row = info();
        same("frozen key size", row.key_bytes, static_cast<std::uint64_t>(key.size()));
        same("read key", status_name(store.read(handle, pd::ScratchField::key, 0,
             {key.data(), key.size()})), "ok");
        original.resize(static_cast<std::size_t>(row.value_bytes));
        same("read frozen payload", status_name(store.read(handle, pd::ScratchField::value, 0,
             {original.data(), original.size()})), "ok");
        same("frozen payload has schema word", original.size() >= sizeof(std::uint64_t), true);
        check_word("frozen schema", 0, 4);
    }
    void check_word(const std::string& row, std::size_t offset, std::uint64_t expected) const {
        std::uint64_t actual = 0;
        for (unsigned i = 0; i < 8; ++i)
            actual |= std::to_integer<std::uint64_t>(original.at(offset + i)) << (8u * i);
        same(row + " original word", actual, expected);
    }
    void replace(const std::string& row, const Bytes& bytes) const {
        pd::ScratchHandle written = 0;
        same(row + " begin", status_name(store.begin()), "ok");
        same(row + " put", status_name(store.put(pd::ScratchSpanSource({key.data(), key.size()}),
             pd::ScratchSpanSource({bytes.data(), bytes.size()}), written)), "ok");
        same(row + " commit", status_name(store.commit(pd::ScratchDurability::buffered)), "ok");
        same(row + " replaced handle", written, handle);
        same(row + " committed size", info().value_bytes, static_cast<std::uint64_t>(bytes.size()));
        Bytes actual(bytes.size());
        same(row + " read back", status_name(store.read(handle, pd::ScratchField::value, 0,
             {actual.data(), actual.size()})), "ok");
        const auto diff = std::mismatch(actual.begin(), actual.end(), bytes.begin());
        if (diff.first != actual.end())
            same(row + " committed byte " + std::to_string(diff.first - actual.begin()),
                 std::to_integer<unsigned>(*diff.first), std::to_integer<unsigned>(*diff.second));
    }
};

struct Checks {
    int compared = 0, failures = 0;
    template<class Restore> void refuses(const std::string& row, Status expected, Restore restore) {
        std::string actual = "restored";
        try { restore(); }
        catch (const sd::ExitScratchError& e) {
            if (e.status() == expected) { ++compared; return; }
            actual = status_name(e.status());
        }
        catch (const std::exception& e) { actual = e.what(); }
        std::cerr << "FAIL " << row << ": expected=" << status_name(expected) << " actual=" << actual << '\n';
        ++failures;
    }
};

source::PlacementSnapshot placement_fixture() {
    source::PlacementSnapshot p;
    p.family = source::PineOrderFamily::Risk;
    p.source_id = "exit-schema-4";
    p.requested_qty = 2.0;
    p.pooc_old_exit_cancel_flip = true;
    return p;
}

int run() {
    Bytes arena(512 * 1024);
    pd::FixedMemoryScratchBacking backing({arena.data(), arena.size()}, 512);
    pd::CommandScratchStore store({2, 512, 1, 1, sd::exit_scratch_key_order(),
                                   pd::ScratchOpenMode::create_empty}, &backing);
    same("open store", status_name(store.status()), "ok");
    sd::ExitScratchVersionsProduction versions(store);
    const sd::ExitScratchVersions& read = versions;
    Checks check;

    const auto p = placement_fixture();
    const Record placed(store, versions.placement(1, p));

    // Control: the record with the schema word left at 4 restores.
    const auto valid = read.placement(placed.handle);
    same("control placement source id", valid.source_id, p.source_id);
    same("control placement family", static_cast<int>(valid.family), static_cast<int>(p.family));
    same("control placement requested qty", valid.requested_qty, p.requested_qty);
    same("control placement flip flag", valid.pooc_old_exit_cancel_flip, p.pooc_old_exit_cancel_flip);

    // Overwrite the first payload word (LE64 schema word at offset 0) with 2.
    Bytes schema2 = placed.original;
    const auto old_schema = le64(2);
    std::copy(old_schema.begin(), old_schema.end(), schema2.begin());
    placed.replace("schema=2", schema2);
    check.refuses("schema=2", Status::corrupt, [&] { (void)read.placement(placed.handle); });
    // Overwrite the schema word with 3: a version-3 record of either earlier layout is refused.
    Bytes schema3 = placed.original;
    const auto prior_schema = le64(3);
    std::copy(prior_schema.begin(), prior_schema.end(), schema3.begin());
    placed.replace("schema=3", schema3);
    check.refuses("schema=3", Status::corrupt, [&] { (void)read.placement(placed.handle); });

    if (check.failures) return 1;
    same("completed refusal checks", check.compared, 2);
    std::cout << "PASS exit-scratch schema refusal: schema 4 restored, schema 3 and schema 2 refused (corrupt)\n";
    return 0;
}
} // namespace

int main() {
    try { return run(); }
    catch (const NotCompared&) { return 1; }
    catch (const std::exception& e) {
        std::cerr << "NOT COMPARED exit-scratch schema fixture: expected=valid record actual=" << e.what() << '\n';
        return 1;
    }
}

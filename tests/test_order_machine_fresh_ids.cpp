#include "order_words.hpp"

#include <pineforge/order_run.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <ratio>
#include <string>
#include <vector>

namespace pineforge::order_machine::storage {
struct NameReads {
    static std::uint64_t count(const Pool& pool) { return pool.file_.backing_reads(); }
    static std::uint64_t writes(const Pool& pool) { return pool.file_writes_; }

    static bool lookup_steps() {
        // A row's highest bit selects its extent in one step. For bytes,
        // dividing by the first piece size gives the same selection with
        // one index adjustment. Neither search needs a second pass.
        constexpr std::size_t limit = 1;
        const auto check = [](const char* kind, std::size_t key, std::size_t expected,
                              auto lookup, bool& ok) {
            std::size_t steps = 0;
            const auto piece = lookup([&] { ++steps; });
            if (!ok) return; // Report the first failure for each search.
            if (piece != expected || (expected && !steps)) {
                std::cerr << "NOT COMPARED: " << kind << ' ' << key << " expected piece " << expected
                          << " and a counted search beyond piece zero, got " << piece
                          << " and " << steps << " steps\n";
                ok = false;
            } else if (steps > limit) {
                std::cerr << "FAIL: " << kind << ' ' << key << " took " << steps
                          << " lookup steps, limit " << limit << '\n';
                ok = false;
            }
        };

        bool rows_ok = true;
        const auto row = [&](std::size_t number, std::size_t expected) {
            check("name row", number, expected, [=](auto step) {
                return NameRows<Text>::piece(number - 1, step);
            }, rows_ok);
        };
        // Extents hold 1, 2, 4, ... rows. Visit both sides of every boundary.
        std::size_t expected = 0;
        for (std::size_t number = 1; number <= 5000; ++number) {
            if (number == (std::size_t{2} << expected)) ++expected;
            row(number, expected);
        }
        row(1'000'000, 19);

        constexpr auto unit = Pool::first_piece;
        Pool pool(4 * unit);
        pool.allocate(3 * unit);
        if (pool.pieces_ != 3 || pool.usage().spilled) {
            std::cerr << "NOT COMPARED: expected 3 resident pieces without spill, got "
                      << pool.pieces_ << " pieces and spill=" << pool.usage().spilled << '\n';
            return false;
        }
        bool bytes_ok = true;
        const auto byte = [&](std::size_t offset, std::size_t index) {
            check("resident offset", offset, index, [&](auto step) {
                return pool.resident_piece(offset, step);
            }, bytes_ok);
        };
        byte(0, 0);
        byte(unit - 1, 0);
        byte(unit, 1);
        byte(unit + 1, 1);
        byte(2 * unit - 1, 1);
        byte(2 * unit, 2);
        byte(2 * unit + 1, 2);
        byte(3 * unit - 1, 2);
        return rows_ok && bytes_ok;
    }

    // A row is the same wherever it lies: in one piece of the memory, across two of them, or
    // half of it on disk.
    static bool rows_apart() {
        using Row = std::array<std::uint64_t, 3>;
        constexpr auto unit = Pool::first_piece;
        Pool pieces(4 * unit), small(1024);
        pieces.allocate(3 * unit);
        small.allocate(4096);
        if (pieces.pieces_ != 3 || pieces.usage().spilled || !small.usage().spilled
            || small.resident_prefix() != 768) {
            std::cerr << "NOT COMPARED: expected 3 pieces in memory and 768 bytes in front of a file, got "
                      << pieces.pieces_ << " pieces and " << small.resident_prefix() << " bytes\n";
            return false;
        }
        bool ok = true;
        const auto same = [&](Pool& pool, std::size_t offset) {
            const Row in{offset + 1, ~std::uint64_t{offset}, 7};
            Row whole{}, words{};
            pool.write(offset, in.data(), sizeof(Row));
            pool.read(offset, whole.data(), sizeof(Row));
            for (std::size_t i = 0; i < words.size(); ++i)
                pool.read(offset + i * sizeof(words[i]), &words[i], sizeof(words[i]));
            if (whole == in && words == in) return;
            std::cerr << "FAIL: a row at " << offset << " comes back changed\n";
            ok = false;
        };
        for (const std::size_t at : {std::size_t{0}, unit - 24, unit - 16, unit - 8, unit,
                                     2 * unit - 16, 3 * unit - 24}) same(pieces, at);
        for (const std::size_t at : {std::size_t{0}, std::size_t{744}, std::size_t{752}, std::size_t{760},
                                     std::size_t{768}, std::size_t{4072}}) same(small, at);
        return ok;
    }
};
} // namespace pineforge::order_machine::storage

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;
using Milliseconds = std::chrono::duration<double, std::milli>;

struct FreshIds final : Host {
    Machine machine{{1, 1}};
    Run run{machine, {}, *this};
    std::size_t entries = 0, opened = 0, closed = 0;

    bool passed(double) override { return false; }

    void calculate(double, bool) override {
        if (!machine.held()) {
            const auto id = "e" + std::to_string(++entries);
            machine.entry({id, id}, Side::Buy, 1, 1);
        }
        machine.exit({"exit", "exit"}, {}, QuantityIntent::all(),
                     {{Price::Stop, 5, true}, {Price::Limit, 5, true}});
    }

    void filled(const Fill& fill) override {
        if (fill.opened) ++opened;
        closed += fill.taken.size();
    }

    Milliseconds bars(int first, int last) {
        const auto start = std::chrono::steady_clock::now();
        for (int bar = first; bar <= last; ++bar) {
            // Open on even bars. Odd bars reach the stop or the limit in turn.
            run.open(100);
            run.move(bar % 4 == 1 ? 94 : 99);
            run.move(bar % 4 == 3 ? 106 : 101);
            run.close(100);
        }
        return std::chrono::steady_clock::now() - start;
    }
};

bool fresh_ids() {
    FreshIds host;
    const auto early = host.bars(1, 1000);
    host.bars(1001, 4000);
    const auto late = host.bars(4001, 5000);
    std::cout << "bars 1-1000: " << early.count() << " ms, bars 4001-5000: "
              << late.count() << " ms\n";
    const auto& state = host.machine.state();
    if (host.entries != 2500 || host.opened != host.entries || host.closed != 2499 ||
        state.seen.size() != host.entries || state.seen_at.size() != state.seen.size()) {
        std::cerr << "NOT COMPARED: expected 2500 entries and openings, 2499 closes and 2500 ids; got "
                  << host.entries << " entries, " << host.opened << " openings, "
                  << host.closed << " closes, " << state.seen.size() << " ids and "
                  << state.seen_at.size() << " positions\n";
        return false;
    }
    return storage::NameReads::lookup_steps();
}

bool tree_reads() {
    // 31*'A'+'a' = 31*'B'+'B' = 2112. Twelve pairs give 4096 distinct
    // names with the same hash, hence one tree even after every doubling.
    const auto name = [](std::size_t i) {
        std::string id;
        for (unsigned bit = 12; bit; --bit) id += (i >> (bit - 1)) & 1 ? "BB" : "Aa";
        return id;
    };
    // No read-ahead or shared pages: one row fetch costs one backing read.
    using pineforge::detail::ScratchRun;
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(0));
    Machine machine({1, 1});
    const auto& state = machine.state();
    const auto& pool = state.seen.pool();
    pool->configure(0);
    bool ok = true;
    for (std::size_t k : {500u, 2250u}) {
        for (auto i = state.seen.size(); i < k; ++i) order_words::remember(machine, name(i), 1);
        if (state.seen.size() != k || state.seen_at.size() != k || !machine.lots().empty()) {
            std::cerr << "NOT COMPARED: expected " << k << " names and indexes and no lots, got "
                      << state.seen.size() << " names, " << state.seen_at.size() << " indexes and "
                      << machine.lots().size() << " lots\n";
            return false;
        }
        const auto id = name(k);
        machine.start();
        machine.order({id, id}, Side::Buy, 1);
        const auto before = storage::NameReads::count(*pool);
        const auto written = storage::NameReads::writes(*pool);
        const auto fills = machine.jump(100);
        const auto reads = storage::NameReads::count(*pool) - before;
        const auto writes = storage::NameReads::writes(*pool) - written;
        const auto at = state.seen_at.find({0, id});
        if (fills.size() != 1 || state.seen.size() != k + 1 || state.seen.back() != id || at != k || !reads) {
            std::cerr << "NOT COMPARED: expected 1 fill, " << k + 1 << " ids ending in " << id << " at " << k
                      << " and positive reads; got " << fills.size() << " fills, " << state.seen.size()
                      << " ids ending in " << (state.seen.empty() ? "" : state.seen.back())
                      << " at " << (at ? std::to_string(*at) : "missing") << " and " << reads << " reads\n";
            return false;
        }
        // A red-black path has at most twice ceil(log2(k+1)) levels:
        // each black level doubles the leaves, and reds cannot touch.
        std::size_t depth = 0;
        for (auto n = k; n; n >>= 1) depth += 2;
        // Per level: <= 7 reads for two key walks (node and text), 4
        // for visit paths, and 3 balances at <= 8 reads per level
        // (recolouring climbs two). Allow five more for the extra level
        // of retired root visits, plus 64 fixed reads for splices and
        // at most two turns per balance: 40*18+64=784, 40*24+64=1024.
        const auto limit = 40 * depth + 64;
        if (reads > limit) {
            std::cerr << "FAIL: one new id after " << k << " read " << reads
                      << " rows, limit " << limit << '\n';
            ok = false;
        }
        // The first ten form the tree (8 and 9 doubled the table).
        // Subsequent keys grow the right edge; visits grow just before
        // the old third visit. Each odd step >= 3 splits a full level
        // and carries (step-1)/2 up two links. 491 -> 245 -> 122,
        // 2241 -> 1120: two and one recolours per tree. No root move.
        // One key turn; the visit turns twice at the old fourth visit
        // in the first case, once in the second. Each touches <= 4 rows.
        // Text bytes, Text, three splice nodes, two left counts, new
        // visit and the tree's own row = 9, so <= 33 and 23 in all.
        // expectation corrected: 10 -> 9, because a name has no route
        // any more. The tree keeps its one entry in its bucket.
        std::size_t climbs = 0;
        for (auto step = k + 1 - 10; step >= 3 && step % 2; step >>= 1) ++climbs;
        const auto turns = k == 500 ? 3u : 2u;
        const auto write_limit = 9 + 2 * 3 * climbs + 4 * turns;
        if (!writes) {
            std::cerr << "NOT COMPARED: expected positive name writes after " << k
                      << ", got " << writes << '\n';
            return false;
        }
        if (writes > write_limit) {
            std::cerr << "FAIL: one new id after " << k << " wrote " << writes
                      << " rows, limit " << write_limit << '\n';
            ok = false;
        }
        machine.start();
        machine.order({id, id}, Side::Sell, 1);
        machine.jump(100);
    }
    return ok;
}

bool two_ranks() {
    const std::vector<std::string> ids{
        "A", "Q", "B", "C", "D", "E", "F", "G", "H", "I", "J", "q", "K", "L"};
    Machine machine({1, 1});
    for (const auto& id : ids) order_words::remember(machine, id, 1);
    machine.start();
    machine.order({"Q", "Q"}, Side::Buy, 1);
    machine.order({"q", "q"}, Side::Buy, 1);
    const auto opened = machine.jump(100);
    if (opened.size() != 2 || machine.lots().size() != 2 || machine.state().seen != ids) {
        std::cerr << "NOT COMPARED: expected 2 openings, 2 lots and 14 ids in order; got "
                  << opened.size() << " openings, " << machine.lots().size() << " lots and "
                  << machine.state().seen.size() << " ids\n";
        return false;
    }
    machine.start();
    machine.exit({"exit", "exit"}, {}, QuantityIntent::all(), {{Price::Limit, 105}});

    // Q and q both land in slot 17 with the wider mask.
    const auto fills = machine.jump(105);
    if (fills.size() != 2 || fills[0].owner != opened[1].lot || fills[1].owner != opened[0].lot) {
        std::cerr << "the younger id should trade first in the shared slot\n";
        return false;
    }
    return true;
}

// An exit for all lots goes through them by the slots of their ids, whichever opened first.
// Thirteen ids widen the table to 32 slots: "20" has slot 1598 & 31 = 30 and "22" has slot
// 1600 & 31 = 0.
bool lots_by_slot() {
    Machine machine({1, 1});
    for (char id = 'a'; id <= 'm'; ++id) order_words::remember(machine, std::string(1, id), 1);
    machine.start();
    machine.order({"20", "20"}, Side::Buy, 1);
    machine.order({"22", "22"}, Side::Buy, 1);
    const auto opened = machine.jump(100);
    if (opened.size() != 2 || machine.state().name_places != 32) {
        std::cerr << "NOT COMPARED: expected 2 openings and 32 slots, got " << opened.size()
                  << " and " << machine.state().name_places << '\n';
        return false;
    }
    machine.start();
    machine.exit({"exit", "exit"}, {}, QuantityIntent::all(), {{Price::Limit, 105}});
    const auto fills = machine.jump(105);
    if (fills.size() == 2 && fills[0].owner == opened[1].lot) return true;
    std::cerr << "FAIL: expected 2 fills, lot " << opened[1].lot << " first, got " << fills.size() << '\n';
    return false;
}

// The slot of an id comes from its UTF-16 units, as Java counts a text: a letter up to U+FFFF is one of
// them, a higher one such as an emoji is two. Twelve ids leave the table at 16 slots. The bytes of UTF-8
// would give 6, 11, 2, 3, 1, 0, 4, 7, 10, 9, 5, 8 and whole letters 9, 7, 11, 5, 1, 0, 6, 8, 3, 10, 4, 2.
// Recorded on TradingView with these ids.
bool slots_of_other_letters() {
    const std::vector<std::string> ids{"Long", "Лонг", "Шорт", "多", "买入", "ロング", "Köpa", "Alış", "Posição",
                                       "🟢", "🔴 Sell", "📈 Buy"};
    const std::vector<std::size_t> turns{11, 7, 5, 1, 0, 10, 6, 8, 3, 4, 2, 9};
    Machine machine({1, 1});
    machine.start();
    for (const auto& id : ids) machine.order({id, id}, Side::Buy, 1);
    const auto opened = machine.jump(100);
    if (opened.size() != ids.size() || machine.state().name_places != 16) {
        std::cerr << "NOT COMPARED: expected 12 openings and 16 slots, got " << opened.size() << " and "
                  << machine.state().name_places << '\n';
        return false;
    }
    machine.start();
    machine.exit({"exit", "exit"}, {}, QuantityIntent::all(), {{Price::Limit, 105}});
    std::vector<std::size_t> got;
    for (const auto& fill : machine.jump(105))
        for (std::size_t i = 0; i < opened.size(); ++i)
            if (opened[i].lot == fill.owner) got.push_back(i);
    if (got == turns) return true;
    std::cerr << "FAIL: the lots of the other letters go in the order";
    for (const auto i : got) std::cerr << ' ' << i;
    std::cerr << '\n';
    return false;
}
} // namespace

// A copy moves several short rows at once. A row written after a first
// copy must be in the next one, also once the rows are in the file.
bool copied_rows() {
    struct Row {
        std::uint64_t first, second;
    };
    auto pool = std::make_shared<storage::Pool>(4096);
    storage::NameRows<Row> rows(pool);
    rows.prefer(0);
    pool->allocate(4096); // the rows follow in the file
    for (std::uint64_t i = 0; i < 3; ++i) rows.push_back({i, 10 * i});
    const auto before = rows;
    rows.set(2, {7, 70});
    const auto after = rows;
    if (before[2].first != 2 || before[2].second != 20 || after[2].first != 7 || after[2].second != 70) {
        std::cerr << "FAIL: copies hold " << before[2].first << " and " << after[2].first
                  << " in the third row, expected 2 and 7\n";
        return false;
    }
    return true;
}

int main() {
    return copied_rows() && storage::NameReads::rows_apart() && tree_reads() && fresh_ids() && two_ranks()
        && lots_by_slot() && slots_of_other_letters() ? 0 : 1;
}

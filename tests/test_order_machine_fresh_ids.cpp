#include "order_words.hpp"

#include <pineforge/order_run.hpp>

#include <algorithm>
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
};
} // namespace pineforge::order_machine::storage

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;
using Milliseconds = std::chrono::duration<double, std::milli>;

struct FreshIds final : Host {
    Machine machine{{1, 1}, order_words::lot_rank};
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
    if (late > 2 * early + std::chrono::milliseconds(50)) {
        std::cerr << "last 1000 bars exceeded twice the first 1000 plus 50 ms\n";
        return false;
    }
    return true;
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
    Machine machine({1, 1}, order_words::lot_rank);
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
        // Text bytes, Text, route, three splice nodes, two left counts,
        // new visit and place = 10. Previously 13 plus four redundant
        // colour writes per tree: 45 and 35 writes; now <= 34 and 24.
        std::size_t climbs = 0;
        for (auto step = k + 1 - 10; step >= 3 && step % 2; step >>= 1) ++climbs;
        const auto turns = k == 500 ? 3u : 2u;
        const auto write_limit = 10 + 2 * 3 * climbs + 4 * turns;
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
    std::vector<std::size_t> ranks;
    Machine machine({1, 1}, [&](const std::string& id, std::size_t count, std::size_t younger) {
        const auto rank = order_words::lot_rank(id, count, younger);
        ranks.push_back(rank);
        return rank;
    });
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
    const auto old_rank = [&](const std::string& id) -> std::size_t {
        const auto younger = std::find(ids.rbegin(), ids.rend(), id) - ids.rbegin();
        return 17 * 14 + younger;
    };
    if (ranks != std::vector<std::size_t>{old_rank("Q"), old_rank("q")}) {
        std::cerr << "expected one rank per lot in opening order: 250, 240\n";
        return false;
    }
    const auto fills = machine.jump(105);
    if (fills.size() != 2 || fills[0].owner != opened[1].lot || fills[1].owner != opened[0].lot) {
        std::cerr << "the younger id should trade first in the shared slot\n";
        return false;
    }
    return true;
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
    return copied_rows() && tree_reads() && fresh_ids() && two_ranks() ? 0 : 1;
}

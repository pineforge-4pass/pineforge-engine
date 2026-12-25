// A script may read every closed trade on every bar. While the newest rows lie in the cache at their own numbers, one
// comparison finds such a row. These checks hold that a reader gets the row's own numbers behind everything that
// changes, cuts off or loses rows, and that the counters still call each read a hit at the first look.
#include "p2cx_tledger_fixture.hpp"
#include "../src/retired_trade_history_read.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace pineforge::detail {
struct TradeLedgerStorageProbe {
    static void retire(TradeLedger& ledger) { ledger.set_history_retirement(true); }
    static void release(TradeLedger& ledger) { ledger.release(); }
    static const auto* numbers(const TradeLedger& ledger, int index) { return ledger.numbers(index); }
};
} // namespace pineforge::detail

namespace {
using namespace p2cx_tledger;
using Probe = pineforge::detail::TradeLedgerStorageProbe;
using Size = TradeLedger::size_type;
using Rows = std::vector<Trade>;

constexpr Size page = 256;

void append(TradeLedger& ledger, Rows& rows, int first, int count) {
    for (int i = first; i < first + count; ++i) {
        rows.push_back(row(i));
        ledger.push_back(rows.back());
    }
}

void change(TradeLedger& ledger, Rows& rows, Size changed) {
    rows[changed] = row(static_cast<int>(changed) + 5000);
    ledger.replace(changed, rows[changed]);
}

// The first round brings the rows into the cache, the second finds them there.
void same_rows(const TradeLedger& ledger, const Rows& rows, Size first = 0) {
    CHECK(ledger.size() == rows.size());
    for (int round = 0; round < 2; ++round)
        for (Size i = first; i < rows.size(); ++i) {
            same_numeric_fields(ledger, i, rows[i]);
            const auto* found = Probe::numbers(ledger, static_cast<int>(i));
            CHECK(found && found->entry_time == rows[i].entry_time && same_bits(found->pnl, rows[i].pnl));
        }
    for (const int index : {-1, std::numeric_limits<int>::min(), static_cast<int>(rows.size()),
                            std::numeric_limits<int>::max()})
        CHECK(Probe::numbers(ledger, index) == nullptr);
}

template<class Read>
bool refused(Read read) {
    try { (void)read(); }
    catch (const pineforge::detail::RetiredTradeHistoryRead&) { return true; }
    return false;
}

void rows_that_change() {
    TradeLedger ledger;
    ledger.set_scratch_directory(".");
    Rows rows;
    append(ledger, rows, 0, 2 * page + 9);
    same_rows(ledger, rows);
    change(ledger, rows, 5);
    same_rows(ledger, rows);
    change(ledger, rows, rows.size() - 1);
    append(ledger, rows, 700, 3);
    same_rows(ledger, rows);

    // Rows are cut off, and others take their numbers.
    rows.resize(page + 3);
    ledger.resize(rows.size());
    same_rows(ledger, rows);
    append(ledger, rows, 9000, page);
    same_rows(ledger, rows);

    const TradeLedger copy(ledger);
    same_rows(copy, rows);
    ledger.clear();
    rows.clear();
    append(ledger, rows, 300, 4);
    same_rows(ledger, rows);
}

void a_reader_of_the_newest_rows() {
    TradeLedger ledger;
    ledger.set_scratch_directory(".");
    Rows rows;
    append(ledger, rows, 0, 2 * page + 9);
    for (int i = 0; i < 30; ++i) {
        same_rows(ledger, rows, rows.size() - 20);
        append(ledger, rows, 3000 + i, 1);
        // One row that it has read, and one that it hasn't.
        change(ledger, rows, rows.size() - 7);
        change(ledger, rows, static_cast<Size>(i));
    }
    // Later it wants the older ones too.
    same_rows(ledger, rows, page);
    same_rows(ledger, rows);
}

void more_rows_than_the_cache_holds() {
    TradeLedger ledger;
    ledger.set_scratch_directory(".");
    ledger.set_cache_rows(page);
    Rows rows;
    append(ledger, rows, 0, page);
    same_rows(ledger, rows);
    // One more, and a row has no place of its own any longer.
    append(ledger, rows, page, 1);
    same_rows(ledger, rows);
    append(ledger, rows, page + 1, page);
    same_rows(ledger, rows);
    rows.resize(page - 6);
    ledger.resize(rows.size());
    same_rows(ledger, rows);

    TradeLedger bare;
    bare.set_scratch_directory(".");
    bare.set_cache_rows(0);
    Rows few;
    append(bare, few, 0, 70);
    same_rows(bare, few);
}

void rows_given_up() {
    TradeLedger ledger;
    ledger.set_scratch_directory(".");
    Probe::retire(ledger);
    Rows rows;
    append(ledger, rows, 0, page + 40);
    same_rows(ledger, rows);
    ledger.seal(page);
    same_rows(ledger, rows, page);
    append(ledger, rows, page + 40, 5);
    same_rows(ledger, rows, page);
    for (const int index : {3, static_cast<int>(page) - 1})
        CHECK(refused([&] { return Probe::numbers(ledger, index); }));

    TradeLedger released;
    released.set_scratch_directory(".");
    Rows others;
    append(released, others, 0, 12);
    same_rows(released, others);
    Probe::release(released);
    for (const int index : {3, -1, 12})
        CHECK(refused([&] { return Probe::numbers(released, index); }));
}

void each_read_is_a_hit() {
    TradeLedger ledger;
    ledger.set_scratch_directory(".");
    Rows rows;
    append(ledger, rows, 0, page + 40);
    same_rows(ledger, rows);
    const auto before = ledger.read_cache_stats();
    double sum = 0.0, expected = 0.0;
    for (Size i = 0; i < rows.size(); ++i) {
        sum += ledger.pnl_at(i) + Probe::numbers(ledger, static_cast<int>(i))->pnl;
        expected += rows[i].pnl + rows[i].pnl;
    }
    const auto after = ledger.read_cache_stats();
    CHECK(sum == expected);
    CHECK(after.hot_hit_count - before.hot_hit_count == 2 * rows.size());
    CHECK(after.lookup_probe_count - before.lookup_probe_count == 2 * rows.size());
    CHECK(after.cold_miss_count == before.cold_miss_count);
}
} // namespace

int main() {
    test("rows that change, are cut off and come anew", rows_that_change);
    test("a reader of the newest rows only", a_reader_of_the_newest_rows);
    test("more rows than the cache holds", more_rows_than_the_cache_holds);
    test("rows given up are refused", rows_given_up);
    test("each read is a hit at the first look", each_read_is_a_hit);
    std::printf("test_ledger_rows_at_hand: %d checks, %d failures\n", r4_test::checks, r4_test::failures);
    return r4_test::failures ? 1 : 0;
}

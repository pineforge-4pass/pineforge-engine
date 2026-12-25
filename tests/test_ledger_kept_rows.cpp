// A run whose ledger nobody has given a size keeps the newest rows in memory, and more of them only when a reader
// comes back to older ones (trade_ledger.hpp, set_cache_auto). These checks hold how much that takes for which
// reader, that the rows are there from then on for one who comes back, and that each reader gets the row's own
// values behind everything that books, changes or cuts off rows.
#include "p2cx_tledger_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace pineforge::detail {
struct TradeLedgerStorageProbe {
    static LentText name(const TradeLedger& ledger, TradeLedger::size_type global) {
        return ledger.lend(global, TradeLedger::ReportText::EntryId);
    }
    static Trade report_row(const TradeLedger& ledger, TradeLedger::size_type global) {
        return ledger.report_row(global);
    }
};
} // namespace pineforge::detail

namespace {
using namespace p2cx_tledger;
using Probe = pineforge::detail::TradeLedgerStorageProbe;
using Size = TradeLedger::size_type;

constexpr Size page = TradeLedger::kCachePageSlots;
constexpr Size table = (default_cache_rows() + page - 1) / page * sizeof(void*);
// What so many pages of rows take, with the table of their places.
constexpr Size room(Size pages) { return table + pages * page * TradeLedger::kLedgerEntryBytes; }
// The size that has room for so many pages with their places, and for nothing else.
constexpr Size share(Size pages) { return pages * (page * TradeLedger::kLedgerEntryBytes + sizeof(void*)); }

// Reads as a program does: a row at hand without a word to the ledger, any other through it.
struct Program final : Host {
    TradeLedger& ledger() { return trades_; }
    using Host::closed_trade_profit, Host::closed_trade_entry_bar_index;
};

struct Run {
    Program program;
    TradeLedger& ledger = program.ledger();
    std::vector<int> numbers; // the ledger's row i is row(numbers[i])

    explicit Run(Size most = TradeLedger::kDefaultLedgerCacheMaxBytes) {
        ledger.set_scratch_directory(".");
        ledger.set_cache_auto(most);
    }
    void book(Size count, int first = 0) {
        for (Size i = 0; i < count; ++i) {
            numbers.push_back(first + static_cast<int>(numbers.size()));
            ledger.push_back(row(numbers.back()));
        }
    }
    double profit(Size i) const { return program.closed_trade_profit(static_cast<int>(i)); }
    // The bar of its entry tells which row it is. Most reads ask for that alone: a row to compare it with takes
    // far longer to build than to read.
    void ask(Size i) const { CHECK(program.closed_trade_entry_bar_index(static_cast<int>(i)) == numbers[i]); }
    void read(Size i) const {
        ask(i);
        const auto expected = row(numbers[i]);
        CHECK(same_bits(profit(i), expected.pnl));
        CHECK(Probe::name(ledger, i) == expected.entry_id);
    }
    void walk(Size first = 0) const {
        for (Size i = first; i < numbers.size(); ++i) ask(i);
    }
    void read_the_last(Size count) const { walk(numbers.size() - std::min(count, numbers.size())); }

    Size taken() const { return ledger.cache_resident_bytes() - TradeLedger::resident_cache_bytes(0); }
    // How often a row had to come from its file.
    std::uint64_t fetched() const { return ledger.read_cache_stats().cold_miss_count; }
};

void rows_for_a_report() {
    for (const Size most : {TradeLedger::kDefaultLedgerCacheMaxBytes, share(10)}) {
        Run run(most);
        run.book(5 * page);
        for (Size i = 0; i < run.numbers.size(); ++i)
            same_trade(Probe::report_row(run.ledger, i), row(run.numbers[i]));
        CHECK(run.taken() == 0);
    }
}

void a_reader_of_the_newest_rows() {
    Run run;
    run.book(100);
    run.read_the_last(100);
    for (Size i = 0; i < 10 * page; ++i) {
        run.book(1);
        run.read_the_last(100);
    }
    CHECK(run.taken() == room(3));
    CHECK(run.fetched() == 100);
}

template<class Walk>
void once(Walk walk) {
    Run run;
    // A ledger that is emptied goes on in the same way.
    run.book(10);
    run.walk();
    run.ledger.clear();
    run.numbers.clear();
    run.book(20 * page);
    const auto before = run.fetched();
    walk(run);
    CHECK(run.taken() == room(5));
    CHECK(run.fetched() - before == run.numbers.size());

    const TradeLedger copy(run.ledger);
    for (Size i = 0; i < copy.size(); ++i) CHECK(copy.entry_time_at(i) == row(run.numbers[i]).entry_time);
    CHECK(copy.cache_resident_bytes() == run.ledger.cache_resident_bytes());
}

void one_walk() {
    once([](const Run& run) { run.walk(); });
    once([](const Run& run) {
        for (Size i = run.numbers.size(); i-- != 0;) run.read(i);
    });
    // Each row beside the one before it.
    once([](const Run& run) {
        for (Size i = 1; i < run.numbers.size(); ++i) {
            run.read(i);
            run.read(i - 1);
        }
    });
}

void a_walk_behind_every_trade() {
    Run run;
    double expected = 0.0;
    for (int i = 0; i < 4000; ++i) {
        run.book(1);
        expected += row(i).pnl;
        double sum = 0.0;
        for (Size j = 0; j < run.numbers.size(); ++j) sum += run.profit(j);
        CHECK(sum == expected);
    }
    // The first row was there before anybody read one. No other has ever been away.
    CHECK(run.fetched() == 1);
}

void a_walk_that_begins_late() {
    Run run;
    run.book(20 * page);
    run.walk();
    run.walk();
    // The second walk asked again for rows that had to go. From there on all of them stay.
    const auto fetched = run.fetched();
    CHECK(fetched <= 2 * run.numbers.size());
    for (int i = 0; i < 30; ++i) {
        run.walk();
        run.book(100);
    }
    run.walk();
    CHECK(run.fetched() == fetched);
    CHECK(run.taken() <= room(run.numbers.size() / page + 1));
}

void a_reader_of_the_first_and_the_last_row() {
    Run run;
    for (Size i = 0; i < 15 * page; ++i) {
        run.book(1);
        run.read(0);
        run.read(i);
    }
    CHECK(run.taken() == room(4));
    CHECK(run.fetched() == 2);
}

void a_reader_of_the_last_thousand() {
    Run run;
    run.book(20 * page);
    for (int i = 0; i < 600; ++i) {
        run.read_the_last(1000);
        run.book(1);
    }
    CHECK(run.fetched() == 1000);
    CHECK(run.taken() == room(6));
}

void a_reader_who_jumps() {
    Run run;
    run.book(20 * page);
    const auto rounds = [&](int count) {
        for (int i = 0; i < count; ++i)
            for (const int far : {100, 1400, 2700}) run.read(static_cast<Size>(far));
    };
    rounds(100);
    const auto fetched = run.fetched();
    CHECK(fetched < 200);
    rounds(100);
    CHECK(run.fetched() == fetched);
}

void a_lent_text_stays() {
    Run run;
    run.book(1);
    run.read(0);
    run.book(20 * page - 1);
    // One reader has the text of a row whose page others take over: it is a copy.
    const auto older = Probe::name(run.ledger, 300);
    // The other has texts of the newest rows. They lie in the ledger while a page of rows is booked.
    const std::vector<Size> newest{18 * page, 19 * page - 1, 19 * page, 20 * page - 1};
    std::vector<pineforge::LentText> lent;
    for (const Size i : newest) {
        lent.push_back(Probe::name(run.ledger, i));
        CHECK(Probe::name(run.ledger, i).data() == lent.back().data());
    }
    run.book(page);
    for (Size i = 0; i < newest.size(); ++i) CHECK(lent[i] == row(run.numbers[newest[i]]).entry_id);
    run.walk();
    CHECK(older == row(300).entry_id);
}

// The same steps in every run: books, reads near and far, walks, changes and cuts in turn.
void every_reader_gets_the_rows_own_values() {
    Run run;
    std::uint64_t state = 1;
    const auto any = [&](Size count) {
        state = state * 6364136223846793005u + 1442695040888963407u;
        return static_cast<Size>(state >> 33) % count;
    };
    for (int step = 1; step <= 3000; ++step) {
        const Size rows = run.numbers.size();
        const Size turn = rows == 0 ? 0 : any(8);
        if (turn < 3) {
            // Numbers of its own, so that a row that was cut off can't pass for the one that has its place now.
            run.book(1 + any(60), 5000 * step);
        } else if (turn == 3) {
            run.read(any(rows));
        } else if (turn == 4) {
            run.read_the_last(any(900));
        } else if (turn == 5) {
            for (Size last = any(rows), i = 0; i < 200 && i <= last; ++i) run.read(last - i);
        } else if (turn == 6) {
            const Size changed = any(rows);
            run.numbers[changed] = 5000 * step;
            run.ledger.replace(changed, row(run.numbers[changed]));
            if (any(2) == 0) run.read(changed);
        } else if (any(16) == 0) {
            run.numbers.resize(any(4) == 0 ? any(rows) : rows - any(std::min(rows, Size{300})));
            run.ledger.resize(run.numbers.size());
        } else if (any(4) == 0) {
            run.walk();
        }
    }
    CHECK(run.ledger.size() == run.numbers.size());
    run.walk();
    for (Size i = 0; i < run.numbers.size(); ++i) same_trade(run.ledger.at(i), row(run.numbers[i]));
}

void more_rows_than_there_is_room_for() {
    Run run;
    while (run.numbers.size() < default_cache_rows()) {
        run.book(500);
        run.read_the_last(100);
    }
    run.book(2000);
    CHECK(run.taken() == room(3));
    run.walk();
    CHECK(run.taken() == room(5));
    run.walk();
    CHECK(run.taken() <= TradeLedger::kDefaultLedgerCacheMaxBytes);
    const auto fetched = run.fetched();
    run.walk();
    // Only the pages for which there is no room come from the file again.
    CHECK(run.fetched() - fetched <= run.numbers.size() + 4 * page - default_cache_rows());
    run.book(3 * page);
    run.read_the_last(5000);
    CHECK(run.taken() <= TradeLedger::kDefaultLedgerCacheMaxBytes);
}

// One limit for all stores leaves the ledger a share. A reader of the newest rows takes no more of it than of the
// default, and one who comes back to all rows gets the whole share and never more. The smallest two have no room for
// three pages of new rows and two of old ones.
void a_share_of_one_limit() {
    Run newest(share(10));
    for (int i = 0; i < 100; ++i) {
        newest.book(100);
        newest.read_the_last(100);
    }
    CHECK(newest.taken() == 10 * sizeof(void*) + 3 * page * TradeLedger::kLedgerEntryBytes);
    for (const Size pages : {Size{1}, Size{4}, Size{5}, Size{10}}) {
        Run run(share(pages));
        run.book(40 * page);
        for (int i = 0; i < 3; ++i) run.walk();
        CHECK(run.taken() == share(pages));
        run.book(3 * page);
        run.walk();
        for (Size i = 0; i < run.numbers.size(); i += 97) run.read(i);
        CHECK(run.taken() == share(pages));
    }
}

void a_size_that_somebody_sets() {
    Run run;
    run.ledger.set_cache_rows(10 * page);
    run.book(5 * page);
    run.walk();
    CHECK(run.taken() == 10 * sizeof(void*) + 5 * page * TradeLedger::kLedgerEntryBytes);
    const auto fetched = run.fetched();
    run.walk();
    CHECK(run.fetched() == fetched);
}
} // namespace

int main() {
    test("the rows of a report take no memory", rows_for_a_report);
    test("a reader of the newest rows", a_reader_of_the_newest_rows);
    test("one walk over all rows", one_walk);
    test("a walk behind every trade", a_walk_behind_every_trade);
    test("a walk that begins late", a_walk_that_begins_late);
    test("a reader of the first and the last row", a_reader_of_the_first_and_the_last_row);
    test("a reader of the last thousand rows", a_reader_of_the_last_thousand);
    test("a reader who jumps", a_reader_who_jumps);
    test("a lent text stays", a_lent_text_stays);
    test("every reader gets the row's own values", every_reader_gets_the_rows_own_values);
    test("more rows than there is room for", more_rows_than_there_is_room_for);
    test("a share of one limit for all stores", a_share_of_one_limit);
    test("a size that somebody sets", a_size_that_somebody_sets);
    std::printf("test_ledger_kept_rows: %d checks, %d failures\n", r4_test::checks, r4_test::failures);
    return r4_test::failures ? 1 : 0;
}

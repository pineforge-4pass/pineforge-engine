// SPDX-License-Identifier: Apache-2.0
// Inside a run closed rows wait in the window and go to their files 64 at a
// time. Every reader still sees each row as it was appended.
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/trade_ledger.hpp>

#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace pineforge::detail {
struct TradeLedgerStorageProbe {
    // Compare the bits: absent samples are NaN.
    static auto numbers(const Trade& row) {
        const auto numbers = TradeLedger::numbers_of(row);
        std::array<std::byte, sizeof(numbers)> bytes;
        std::memcpy(bytes.data(), &numbers, sizeof(numbers));
        return bytes;
    }
    static double profit(const TradeLedger& ledger) { return ledger.percent_fold().pnl_sum; }
    // As a fill does it: the numbers are built where the row will stay, if there is room.
    static void build(TradeLedger& ledger, const Trade& row) {
        const TradeLedger::Texts texts{row.entry_id, row.entry_comment, row.exit_comment, row.exit_id};
        auto* place = ledger.room(texts);
        if (!place) return ledger.push_back(row);
        *place = TradeLedger::numbers_of(row);
        ledger.append(*place, texts);
    }
};
} // namespace pineforge::detail

namespace {
using namespace pineforge;
using Probe = detail::TradeLedgerStorageProbe;

Trade make_row(std::size_t i, std::size_t text) {
    Trade row{};
    row.entry_time = static_cast<std::int64_t>(i) * 60'000;
    row.exit_time = row.entry_time + 60'000;
    row.entry_price = 100.0 + static_cast<double>(i % 7);
    row.exit_price = row.entry_price + 0.25;
    row.qty = 1.0 + static_cast<double>(i % 3);
    row.pnl = (i % 2 ? 0.1 : -0.3) * static_cast<double>(i + 1);
    row.pnl_pct = row.pnl / 100.0;
    row.is_long = i % 2 != 0;
    row.entry_bar_index = static_cast<int>(i);
    row.exit_bar_index = static_cast<int>(i) + 1;
    row.entry_incarnation = i + 1;
    row.entry_id = "in" + std::to_string(i);
    for (std::size_t k = 0; k < text; ++k) row.entry_comment += static_cast<char>('a' + (i + k) % 26);
    if (i % 3 == 0) row.exit_comment = "note" + std::to_string(i);
    row.exit_id = "out" + std::to_string(i);
    return row;
}

// No decoded copies: each read comes from the window, its text or a file.
struct Book {
    TradeLedger ledger{std::size_t{0}};
    std::vector<Trade> rows;

    void append(std::size_t count, std::size_t text = 6) {
        for (; count; --count) {
            rows.push_back(make_row(rows.size(), text));
            if (rows.size() % 3) Probe::build(ledger, rows.back());
            else ledger.push_back(rows.back());
        }
    }
    void change(std::size_t i) {
        rows[i].pnl += 1.0;
        rows[i].exit_comment += " changed";
        ledger.replace(i, rows[i]);
    }
    void rewind(std::size_t size) {
        rows.resize(size);
        ledger.resize(size);
    }
    bool same(const TradeLedger& other, const char* step) const {
        double profit = 0.0;
        for (const auto& row : rows) profit += row.pnl;
        if (other.size() != rows.size() || Probe::profit(other) != profit) {
            std::printf("%s: %zu rows for %zu, profit %a for %a\n", step, other.size(), rows.size(),
                        Probe::profit(other), profit);
            return false;
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto got = other.at(i);
            const auto& row = rows[i];
            if (Probe::numbers(got) == Probe::numbers(row) && got.entry_id == row.entry_id
                && got.entry_comment == row.entry_comment && got.exit_comment == row.exit_comment
                && got.exit_id == row.exit_id) continue;
            std::printf("%s: row %zu of %zu differs\n", step, i, rows.size());
            return false;
        }
        return true;
    }
    bool same(const char* step) const { return same(ledger, step); }
};

bool readers(std::size_t budget) {
    const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(budget));
    Book book;
    book.append(150);
    if (!book.same("appended")) return false;
    book.append(100, 500); // the text fills its place before 64 rows wait
    if (!book.same("long text")) return false;
    book.append(1, 20'000); // wider than the place for all waiting text
    book.append(20);
    if (!book.same("wide text")) return false;
    // Each short length is copied its own way. Together they go round the place
    // for waiting text three times, so that its end cuts texts in two.
    for (std::size_t i = 0; i < 2000; ++i) book.append(1, i % 18);
    if (!book.same("short text")) return false;
    for (const auto i : {std::size_t{3}, book.rows.size() - 15, book.rows.size() - 1}) book.change(i);
    if (!book.same("changed")) return false;
    book.append(10);
    if (!book.same(TradeLedger(book.ledger), "copied")) return false;
    for (const std::size_t back : {3, 100}) {
        book.append(20);
        book.rewind(book.rows.size() - back);
        if (!book.same("rewound")) return false;
        book.append(70);
        if (!book.same("appended again")) return false;
    }
    book.ledger.seal(book.rows.size() - 5);
    if (!book.same("sealed")) return false;
    book.append(80);
    return book.same("appended behind the seal");
}

// The first row opens the files and goes out alone. From then on each write
// takes the 64 rows that wait, so n rows need 1 + (n - 2) / 64 of them. Their
// text waits longer: it goes out when the next row's no longer fits behind it.
bool counted(std::size_t count, std::uint64_t writes) {
    const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(1 << 20));
    order_action::TradeWork work;
    order_action::TradeWork::active = &work;
    Book book;
    book.append(count);
    order_action::TradeWork::active = nullptr;
    constexpr auto place = TradeLedger::kResidentRows * TradeLedger::kRecordBytes;
    std::uint64_t text_writes = 0;
    std::size_t waiting = 0;
    for (std::size_t i = 1; i < book.rows.size(); ++i) {
        const auto& row = book.rows[i];
        const auto bytes = row.entry_id.size() + row.entry_comment.size()
            + row.exit_comment.size() + row.exit_id.size();
        if (waiting + bytes > place) {
            ++text_writes;
            waiting = 0;
        }
        waiting += bytes;
    }
    if (work.row_writes == writes && work.row_text_writes == text_writes) return true;
    std::printf("%zu rows went out in %llu writes, expected %llu, and their text in %llu, expected %llu\n",
                count, static_cast<unsigned long long>(work.row_writes),
                static_cast<unsigned long long>(writes),
                static_cast<unsigned long long>(work.row_text_writes),
                static_cast<unsigned long long>(text_writes));
    return false;
}

// A refused write leaves its rows in the window for the next try.
bool refused() {
    std::signal(SIGXFSZ, SIG_IGN);
    const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(0));
    Book book;
    book.append(65);
    rlimit limit{};
    if (::getrlimit(RLIMIT_FSIZE, &limit) != 0) return false;
    auto none = limit;
    none.rlim_cur = 1;
    if (::setrlimit(RLIMIT_FSIZE, &none) != 0) return false;
    bool thrown = false;
    try {
        book.ledger.push_back(make_row(65, 6));
    } catch (const std::exception&) {
        thrown = true;
    }
    if (::setrlimit(RLIMIT_FSIZE, &limit) != 0) return false;
    if (!thrown) std::printf("the full window met no refusal\n");
    if (!thrown || !book.same("refused")) return false;
    book.append(100);
    return book.same("written later");
}
} // namespace

int main() {
    // No page in memory, four of them, and room for the whole book.
    for (const std::size_t budget : {0, 270'000, 1 << 23})
        if (!readers(budget)) return 1;
    return counted(1000, 16) && counted(4000, 63) && refused() ? 0 : 1;
}

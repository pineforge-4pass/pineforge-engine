// An order is found by its number in one step, and none moves for another.
//
// Random changes run beside a plain list that says who stands where. Then the work is
// counted: a look reads as little among 4,096 numbers as among 64, an old number that
// stays keeps no trace of the million that went past it, numbers that go at once need no
// page, and in the journal an order that leaves or is replaced moves none of the others,
// at 100 orders as at 400.
#include <pineforge/detail/live_rows.hpp>
#include <pineforge/native_order.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <random>
#include <utility>
#include <vector>

namespace {
namespace no = pineforge::native_order;
using pineforge::detail::LiveRows;
using pineforge::detail::NumberPages;

int failures = 0;
void check(bool good, const char* what, std::uint64_t at) {
    if (good) return;
    ++failures;
    std::printf("FAIL at %llu: %s\n", static_cast<unsigned long long>(at), what);
}

struct Row {
    std::uint64_t number = 0;
    std::uint64_t priority = 0;
    std::unique_ptr<std::uint64_t> own; // its number again, on the heap
};
struct Key {
    static std::uint64_t number(const Row& row) noexcept { return row.number; }
    static std::uint64_t priority(const Row& row) noexcept { return row.priority; }
};
Row row(std::uint64_t number, std::uint64_t priority) {
    return {number, priority, std::make_unique<std::uint64_t>(number)};
}

struct Plain {
    std::uint64_t number;
    std::uint64_t priority;
    const Row* place;
};

void changes(unsigned seed) {
    std::mt19937_64 random(seed);
    LiveRows<Row, Key> rows;
    std::vector<Plain> plain;
    std::uint64_t gone = 0;
    std::uint64_t next = 1;
    // With enough room from the start no row may ever change its place in memory.
    const bool still = seed % 2 != 0;
    if (still) rows.reserve(8192);

    const auto same = [&] {
        if (rows.size() != plain.size() || rows.empty() != plain.empty()) return false;
        for (std::size_t i = 0; i != plain.size(); ++i) {
            const auto& want = plain[i];
            const Row* found = rows.find(want.number);
            if (!found || found != &rows[i] || found->number != want.number
                || found->priority != want.priority || !found->own || *found->own != want.number
                || (still && found != want.place)
                || rows.position(want.number) != i || rows.at_priority(want.priority) != i
                || rows.place(want.priority) != i) return false;
        }
        return !rows.find(gone) && rows.position(gone) == rows.size()
            && rows.at_priority(gone) == rows.size()
            && (plain.empty() || &rows.back() == rows.find(plain.back().number));
    };

    for (std::uint64_t round = 0; round != 24000; ++round) {
        next += random() % 8 ? 1 : 1 + random() % 1000;
        const std::size_t at = plain.empty() ? 0 : random() % plain.size();
        const auto where = plain.begin() + static_cast<std::ptrdiff_t>(at);
        const bool grows = round / 4000 % 2 == 0;
        auto kind = plain.empty() ? 0 : random() % 6;
        if (!grows && !plain.empty() && kind < 2) kind = 2;
        if (kind < 2) { // a new one, last: made elsewhere, or written where it stays
            rows.room(next);
            if (kind == 0) rows.push_back(row(next, next));
            else rows.push_back(next, next, [&] { return row(next, next); });
            plain.push_back({next, next, rows.find(next)});
        } else if (kind == 2) { // one goes
            gone = plain[at].number;
            rows.erase(at);
            plain.erase(where);
        } else if (kind == 3) { // another takes over from it, last
            gone = plain[at].number;
            const Row* place = plain[at].place;
            rows.room_to_renumber(next);
            if (random() % 2) {
                rows.to_back(at, row(next, next));
            } else {
                rows[at] = row(next, next);
                rows.to_back(at, gone);
            }
            plain.erase(where);
            plain.push_back({next, next, place});
        } else if (kind == 4) { // it keeps its number and stands last
            auto moved = plain[at];
            moved.priority = next;
            rows[at].priority = next;
            rows.to_back(at);
            plain.erase(where);
            plain.push_back(moved);
        } else { // it leaves and comes back to where it stood
            Row away = std::move(rows[at]);
            rows.erase(at);
            check(!rows.find(away.number), "a row that is away is not found", round);
            const auto number = away.number;
            rows.room(number);
            rows.insert(rows.place(away.priority), std::move(away));
            plain[at].place = rows.find(number);
        }
        if (round % 97 == 0) check(same(), "the rows are those of the plain list", round);
    }
    check(same(), "the rows are those of the plain list", seed);
    rows.clear();
    plain.clear();
    check(same(), "cleared", seed);
}

// How many entries of the directory the looks for all living numbers read.
void looks() {
    for (const std::uint64_t apart : {1u, 64u, 4096u, 1000003u}) {
        for (const std::uint64_t living : {64u, 4096u}) {
            NumberPages pages;
            for (std::uint64_t i = 0; i != living; ++i) {
                pages.room(1 + i * apart);
                pages.set(1 + i * apart, static_cast<std::uint32_t>(i));
            }
            std::uint64_t steps = 0;
            bool found = true;
            for (std::uint64_t i = 0; i != living; ++i) {
                steps += pages.steps(1 + i * apart);
                found = found && pages.find(1 + i * apart) == i;
            }
            check(found, "every living number is found", apart);
            check(steps <= 2 * living, "a look reads two entries at most, on average", apart);
        }
    }
}

void stays() {
    NumberPages pages;
    pages.room(1);
    pages.set(1, 7);
    std::size_t early = 0;
    for (std::uint64_t number = 2; number != 1000000; ++number) {
        pages.room(number);
        pages.set(number, 8);
        pages.erase(number);
        if (number == 1000) early = pages.bytes();
    }
    check(pages.find(1) == 7, "the old number is still there", 1);
    check(early != 0 && pages.bytes() == early, "those that went past it left nothing", pages.bytes());
}

void passes() {
    NumberPages pages;
    for (std::uint64_t number = 1; number != 1000; ++number) {
        pages.room(number);
        pages.set(number, 3);
        check(pages.find(number) == 3, "a new number is found", number);
        pages.erase(number);
    }
    check(pages.bytes() == 0, "numbers that go at once need no page", pages.bytes());
}

no::Request limit(double price) {
    no::Request request{no::Transact{1.0}, "", ""};
    request.trigger = no::Limit{price};
    return request;
}

void journal(std::uint64_t orders) {
    no::WorkingRequestCore core{no::RunIdentity{"live-rows", orders}};
    std::uint64_t incarnation = 1;
    std::uint64_t ordinal = 1;
    std::vector<no::RequestHandle> handles;
    for (std::uint64_t i = 0; i != orders; ++i) {
        const auto placed = core.submit(limit(50.0), 0, incarnation, ordinal);
        if (!placed.handle) return check(false, "an order is accepted", i);
        handles.push_back(*placed.handle);
    }
    auto written = [&, last = core.book_lookup_reads().moved]() mutable {
        const auto now = core.book_lookup_reads().moved;
        return now - std::exchange(last, now);
    };

    const auto gone = core.cancel(handles[0], ordinal);
    check(gone.status == no::CancelStatus::Cancelled, "the oldest order is cancelled", orders);
    check(written() == 0, "an order that leaves moves none", orders);

    const auto next = core.replace(handles[1], limit(51.0), 0, incarnation, ordinal);
    check(next.successor.has_value(), "the oldest order is replaced", orders);
    check(written() == 1, "a replaced order is the only one written", orders);

    no::ReplaceOptions keep;
    keep.keep_handle = true;
    const auto same = core.replace(handles[2], limit(52.0), 0, incarnation, ordinal, std::nullopt, keep);
    check(same.successor == handles[2], "the oldest order has a new price", orders);
    check(written() == 1, "an order at a new price is the only one written", orders);

    const auto* found = core.find_live(handles[2]);
    check(found && found->handle() == handles[2] && found == &core.live().back(),
          "it stands last and is found by its number", orders);
    check(!core.find_live(handles[0]) && !core.find_live(handles[1]), "the others are gone", orders);
    check(core.live_at(0).handle() == handles[3], "the queue closed up", orders);
}
}  // namespace

int main() {
    for (unsigned seed = 1; seed != 5; ++seed) changes(seed);
    looks();
    stays();
    passes();
    journal(100);
    journal(400);
    if (!failures) std::printf("live rows: all checks passed\n");
    return failures ? 1 : 0;
}

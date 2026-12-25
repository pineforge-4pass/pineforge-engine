#pragma once

#include "live_memory.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::detail {

// Finds what is alive by its number, in one step. The numbers set last stand in a small
// table, and most looks are for one of them. A number that is still alive when a newer one
// needs its place there goes to a page. 64 numbers share a page, and a page goes with the
// last of them. Numbers that have gone leave nothing behind, however many there were
// between two that stay.
class NumberPages {
public:
    static constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max();

    std::uint32_t find(std::uint64_t number) const noexcept {
        const auto& last = last_[number % lasts];
        if (last.number == number) return last.slot;
        ++searched_;
        const auto at = seek(block_of(number));
        return at == nowhere ? none : pages_[directory_[at].page].slot[number % numbers];
    }
    // How many entries of the directory a look for this number reads.
    std::size_t steps(std::uint64_t number) const noexcept {
        if (directory_.empty()) return 0;
        std::size_t count = 1;
        for (auto i = home(block_of(number));
             directory_[i].block && directory_[i].block != block_of(number); i = after(i)) ++count;
        return count;
    }
    // Everything set() can need for this number, whatever is erased before it: a page for
    // the number whose place it takes.
    void room(std::uint64_t number) {
        const auto& last = last_[number % lasts];
        if (last.slot != none) room_to_keep(last.number);
    }
    // For a number that is not here.
    void set(std::uint64_t number, std::uint32_t slot) noexcept {
        auto& last = last_[number % lasts];
        assert(last.number != number || last.slot == none);
        if (last.slot != none) keep(last);
        last = {number, slot};
    }
    void erase(std::uint64_t number) noexcept {
        auto& last = last_[number % lasts];
        if (last.number == number) last.slot = none;
        else erase_kept(number);
    }
    void clear() noexcept {
        std::fill(std::begin(last_), std::end(last_), Last{});
        std::fill(directory_.begin(), directory_.end(), Entry{});
        pages_.clear();
        free_ = none;
        blocks_ = 0;
    }
    std::size_t bytes() const noexcept {
        return directory_.capacity() * sizeof(Entry) + pages_.capacity() * sizeof(Page);
    }
    // How many looks were not for one of the numbers set last.
    std::uint64_t searched() const noexcept { return searched_; }

private:
    static constexpr std::uint64_t numbers = 64, lasts = 16;
    static constexpr std::size_t nowhere = std::numeric_limits<std::size_t>::max();
    struct Last {
        std::uint64_t number = 0;
        std::uint32_t slot = none; // none: this number has gone
    };
    struct Entry {
        std::uint64_t block = 0; // which 64 numbers, counted from 1; 0 is an empty entry
        std::uint32_t page = 0;
        std::uint32_t used = 0;
    };
    struct Page {
        std::uint32_t slot[numbers];
        Page() noexcept { std::fill(std::begin(slot), std::end(slot), none); }
    };

    static std::uint64_t block_of(std::uint64_t number) noexcept { return number / numbers + 1; }
    // Most numbers never see a page, so what one needs is a call of its own.
    [[gnu::noinline]] void erase_kept(std::uint64_t number) noexcept {
        const auto at = look(block_of(number));
        if (at == nowhere) return;
        auto& entry = directory_[at];
        auto& page = pages_[entry.page];
        if (std::exchange(page.slot[number % numbers], none) == none || --entry.used) return;
        // The free pages are a list of their own, linked through their first place.
        page.slot[0] = std::exchange(free_, entry.page);
        --blocks_;
        close(at);
    }
    // Room for keep().
    [[gnu::noinline]] void room_to_keep(std::uint64_t number) {
        if (look(block_of(number)) != nowhere) return;
        if (directory_.size() < 2 * (blocks_ + 1)) grow();
        if (free_ == none && pages_.size() == pages_.capacity())
            pages_.reserve(std::max<std::size_t>(2, 2 * pages_.size()));
    }
    // Writes a number that is alive to its page.
    [[gnu::noinline]] void keep(const Last& old) noexcept {
        auto at = look(block_of(old.number));
        if (at == nowhere) {
            const Entry fresh{block_of(old.number), take_page(), 0};
            at = recent_ = put(fresh);
            ++blocks_;
        }
        auto& entry = directory_[at];
        pages_[entry.page].slot[old.number % numbers] = old.slot;
        ++entry.used;
    }
    std::size_t after(std::size_t i) const noexcept { return (i + 1) & (directory_.size() - 1); }
    // Spreads blocks that lie at even distances, too. The directory has a power of two
    // of entries, and never more than half of them are in use.
    std::size_t home(std::uint64_t block) const noexcept {
        return static_cast<std::size_t>((block * 0x9E3779B97F4A7C15u) >> shift_);
    }
    std::size_t seek(std::uint64_t block) const noexcept {
        if (directory_.empty()) return nowhere;
        for (auto i = home(block);; i = after(i)) {
            if (directory_[i].block == block) return i;
            if (!directory_[i].block) return nowhere;
        }
    }
    // The same for a change. Numbers come one after the other, so it is mostly the block
    // of the last one.
    std::size_t look(std::uint64_t block) noexcept {
        if (recent_ < directory_.size() && directory_[recent_].block == block) return recent_;
        const auto at = seek(block);
        if (at != nowhere) recent_ = at;
        return at;
    }
    std::size_t put(const Entry& entry) noexcept {
        auto i = home(entry.block);
        while (directory_[i].block) i = after(i);
        directory_[i] = entry;
        return i;
    }
    // Takes one entry out. Those behind it that would no longer be found move up.
    void close(std::size_t gap) noexcept {
        const auto mask = directory_.size() - 1;
        for (auto i = after(gap); directory_[i].block; i = after(i)) {
            if (((i - home(directory_[i].block)) & mask) < ((i - gap) & mask)) continue;
            directory_[gap] = directory_[i];
            gap = i;
        }
        directory_[gap] = {};
    }
    void grow() {
        std::vector<Entry, Live<Entry>> old(std::max<std::size_t>(8, 2 * directory_.size()));
        old.swap(directory_);
        shift_ = 64;
        for (auto size = directory_.size(); size > 1; size /= 2) --shift_;
        for (const auto& entry : old) if (entry.block) put(entry);
    }
    std::uint32_t take_page() noexcept {
        if (free_ == none) {
            pages_.emplace_back();
            return static_cast<std::uint32_t>(pages_.size() - 1);
        }
        const auto page = free_;
        free_ = std::exchange(pages_[page].slot[0], none);
        return page;
    }

    Last last_[lasts];
    std::vector<Entry, Live<Entry>> directory_;
    std::vector<Page, Live<Page>> pages_;
    std::size_t blocks_ = 0;
    std::size_t recent_ = 0; // the entry looked for last
    unsigned shift_ = 64;
    std::uint32_t free_ = none;
    mutable std::uint64_t searched_ = 0;
};

// What is alive, in the order of its queue and by its number. A row keeps its place in
// memory while others come and go: only the list of the queue closes up behind it.
//
// Key::number(row) is the row's own, and Key::priority(row) is where it stands. No two rows
// share either. After room() no change needs memory, so none of them can fail.
template <class Row, class Key>
class LiveRows {
    static_assert(std::is_nothrow_move_constructible_v<Row>);

public:
    std::size_t size() const noexcept { return queue_.size(); }
    bool empty() const noexcept { return queue_.empty(); }
    std::size_t capacity() const noexcept { return body_ ? body_->held : 0; }
    // By its place in the queue.
    Row& operator[](std::size_t at) noexcept { return *rows_[queue_[at].slot]; }
    const Row& operator[](std::size_t at) const noexcept { return *rows_[queue_[at].slot]; }
    const Row& back() const noexcept { return (*this)[size() - 1]; }
    // The priority at this place, from the queue alone.
    std::uint64_t priority(std::size_t at) const noexcept { return queue_[at].priority; }

    const Row* find(std::uint64_t number) const noexcept {
        const auto slot = slot_of(number);
        return slot == NumberPages::none ? nullptr : &*rows_[slot];
    }
    // The place in the queue of a number, or of a priority; size() if nothing has it.
    std::size_t position(std::uint64_t number) const noexcept {
        const auto slot = slot_of(number);
        if (slot == NumberPages::none) return size();
        // Mostly it is one of the last four. The row itself is read only for an older one.
        for (std::size_t at = size(), left = 4; at && left; --left)
            if (queue_[--at].slot == slot) return at;
        return at_priority(Key::priority(*rows_[slot]));
    }
    std::size_t at_priority(std::uint64_t priority) const noexcept {
        // An order that trades at market mostly is the first.
        if (!empty() && queue_.front().priority == priority) return 0;
        const auto at = place(priority);
        return at < size() && queue_[at].priority == priority ? at : size();
    }
    // Where a row of this priority belongs.
    std::size_t place(std::uint64_t priority) const noexcept {
        const auto found = std::lower_bound(queue_.begin(), queue_.end(), priority,
            [](const Place& row, std::uint64_t value) { return row.priority < value; });
        return static_cast<std::size_t>(found - queue_.begin());
    }

    void reserve(std::size_t rows) {
        if (!body_) body_ = std::make_unique<Body>();
        queue_.reserve(rows);
        body_->free.reserve(rows);
        if (rows > body_->rows.capacity()) {
            moved_ += body_->rows.size();
            body_->rows.reserve(rows);
            rows_ = body_->rows.data();
        }
        body_->held = std::max(body_->held, rows);
    }
    // For one more row under this number.
    void room(std::uint64_t number) {
        if (size() == capacity()) reserve(std::max<std::size_t>(1, 2 * size()));
        body_->numbers.room(number);
    }
    // For another number of a row that is here.
    void room_to_renumber(std::uint64_t number) { body_->numbers.room(number); }

    void push_back(Row&& row) noexcept { insert(size(), std::move(row)); }
    void insert(std::size_t at, Row&& row) noexcept {
        const auto number = Key::number(row), priority = Key::priority(row);
        ++body_->carried;
        const auto slot = put(number, std::move(row));
        if (at == size()) queue_.emplace_back(priority, slot);
        else queue_.insert(queue_.begin() + static_cast<std::ptrdiff_t>(at), Place{priority, slot});
    }
    // A new row behind all others. What `make` gives is made where it stays.
    template <class Make>
    Row& push_back(std::uint64_t number, std::uint64_t priority, const Make& make) noexcept {
        struct Made {
            const Make& make;
            operator Row() const { return make(); }
        };
        const auto slot = put(number, Made{make});
        queue_.emplace_back(priority, slot);
        return *rows_[slot];
    }
    void erase(std::size_t at) noexcept { erase(at, Key::number((*this)[at])); }
    // The same for a row that no longer says its number.
    void erase(std::size_t at, std::uint64_t number) noexcept {
        const auto slot = queue_[at].slot;
        body_->numbers.erase(number);
        body_->rows[slot].reset();
        body_->free.push_back(slot);
        queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(at));
    }
    // The row at this place has a new priority, later than any other.
    void to_back(std::size_t at) noexcept {
        const auto slot = queue_[at].slot;
        const auto here = queue_.begin() + static_cast<std::ptrdiff_t>(at);
        std::move(here + 1, queue_.end(), here);
        queue_.back() = {Key::priority(*rows_[slot]), slot};
    }
    // Another row takes over from the one at this place, behind all others.
    void to_back(std::size_t at, Row&& row) noexcept {
        auto& here = body_->rows[queue_[at].slot];
        const auto before = Key::number(*here);
        here.reset();
        here.emplace(std::move(row));
        ++body_->carried;
        to_back(at, before);
    }
    // The row at this place was number `before` and has been written anew, behind all others.
    void to_back(std::size_t at, std::uint64_t before) noexcept {
        const auto slot = queue_[at].slot;
        const auto number = Key::number(*rows_[slot]);
        if (number != before) {
            body_->numbers.erase(before);
            body_->numbers.set(number, slot);
        }
        ++moved_;
        to_back(at);
    }
    void clear() noexcept {
        queue_.clear();
        if (!body_) return;
        body_->rows.clear();
        body_->free.clear();
        body_->numbers.clear();
    }

    // How many rows have been written to a place in memory, the first time counted.
    std::uint64_t moved() const noexcept { return moved_; }
    // How many of them were made elsewhere before, and how many looks for a number were not
    // for one of the last sixteen.
    std::uint64_t carried() const noexcept { return body_ ? body_->carried : 0; }
    std::uint64_t searched() const noexcept { return body_ ? body_->numbers.searched() : 0; }
    std::size_t bytes() const noexcept {
        std::size_t total = queue_.capacity() * sizeof(Place);
        if (body_) total += body_->rows.capacity() * sizeof(std::optional<Row>)
            + body_->free.capacity() * sizeof(std::uint32_t) + body_->numbers.bytes();
        return total;
    }

private:
    std::uint32_t slot_of(std::uint64_t number) const noexcept {
        return body_ ? body_->numbers.find(number) : NumberPages::none;
    }
    // Writes a row to a place of its own, and answers which. The code that makes one stands here
    // once, whether a row had this place before or not.
    template <class From>
    std::uint32_t put(std::uint64_t number, From&& from) noexcept {
        auto& body = *body_;
        if (body.free.empty()) body.add_place();
        const std::uint32_t slot = body.free.back();
        body.free.pop_back();
        auto& row = body.rows[slot];
        // A free place has no row. Told so, the compiler leaves out the code that takes one apart.
        assert(!row && "a free place has a row");
        if (row) __builtin_unreachable();
        row.emplace(std::forward<From>(from));
        ++moved_;
        body.numbers.set(number, slot);
        return slot;
    }

    struct Place {
        std::uint64_t priority;
        std::uint32_t slot;
        // Made where it stays: a copy right behind the two writes would wait for both.
        Place(std::uint64_t number, std::uint32_t row) noexcept : priority(number), slot(row) {}
    };
    struct Body {
        std::vector<std::optional<Row>, Live<std::optional<Row>>> rows;
        std::vector<std::uint32_t, Live<std::uint32_t>> free; // places of rows that have gone
        NumberPages numbers;
        std::size_t held = 0; // there is room for so many rows
        std::uint64_t carried = 0;

        // One more, for which reserve() has made room. A run needs few and uses them again.
        [[gnu::noinline]] void add_place() noexcept {
            free.push_back(static_cast<std::uint32_t>(rows.size()));
            rows.emplace_back();
        }
    };

    std::vector<Place, Live<Place>> queue_;
    std::unique_ptr<Body> body_;
    std::optional<Row>* rows_ = nullptr; // body_->rows, one step nearer
    std::uint64_t moved_ = 0;
};

}  // namespace pineforge::detail

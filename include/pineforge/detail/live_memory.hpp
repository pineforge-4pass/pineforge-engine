#pragma once

#include <pineforge/detail/pinned_bytes.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <new>
#include <string>
#include <type_traits>
#include <vector>

namespace pineforge::detail {

// The memory of what a run keeps alive: its waiting orders, its open lots, their
// exits, and every table with a row for one of them. One number counts the bytes
// that all of it holds on the heap. A block that would lift the number above the
// run's limit lies in the run's work file instead, mapped shared. A pointer to it
// is a pointer like any other.
//
// In front of each block stand its owner and its size. So a block goes back to the
// run it came from, from any thread and also when that run is over. The count ends
// with its last block, and a block in the work file keeps that file.
//
// A name or a comment that does not fit into its string stays on the heap, wherever
// its row lies. A run with a limit adds these texts up when a bar is over. They have
// a share of their own, and what they take above it comes off the room of the tables.
class LiveMemory {
public:
    // For a run without a limit of its own.
    static constexpr std::size_t default_limit = std::size_t{256} << 20;
    // What a run may hold on the heap. Without a share nobody counts its names.
    struct Limits {
        static constexpr std::size_t uncounted = std::numeric_limits<std::size_t>::max();
        Limits(std::size_t table_bytes = default_limit, std::size_t name_bytes = uncounted) noexcept
            : tables(table_bytes), names(name_bytes) {}
        std::size_t tables, names;
    };

private:
    // What other threads gave back. At the end of the run its own sum comes on top:
    // from then on this is what is still out.
    struct Count {
        std::atomic<std::size_t> others{0};
        // Only for the thread that works on the run: the share of the names, what they
        // took at the last count, and the state of the book that it was made of.
        std::size_t share = Limits::uncounted, names = 0;
        std::uint64_t book = std::numeric_limits<std::uint64_t>::max();

        void give(std::size_t bytes) noexcept {
            if (others.fetch_sub(bytes, std::memory_order_acq_rel) == bytes) delete this;
        }
        void close(std::size_t own) noexcept {
            if (others.fetch_add(own, std::memory_order_acq_rel) + own == 0) delete this;
        }
    };
    struct alignas(__STDCPP_DEFAULT_NEW_ALIGNMENT__) Head {
        void* owner; // a Count, null outside a run; in the file, the place it was cut from
        std::size_t bytes; // with the head
    };
    // Set in the size of a block that lies in the work file.
    static constexpr std::size_t in_file = ~(std::numeric_limits<std::size_t>::max() >> 1);

public:
    // No run gets less, so a few orders open no file. As much of the file may stay in
    // memory from one bar to the next.
    static constexpr std::size_t least_limit = std::size_t{1} << 20;
    // A block has the alignment that new gives.
    static constexpr std::size_t alignment = alignof(Head);
    static constexpr std::size_t head_bytes = sizeof(Head);
    static constexpr std::size_t largest_block =
        static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) - sizeof(Head);

    explicit LiveMemory(Limits limits)
        : limit_(limits.tables), room_(static_cast<std::ptrdiff_t>(limits.tables)) {
        if (limits.names == Limits::uncounted) return;
        count_ = new Count;
        count_->share = limits.names;
    }
    LiveMemory(const LiveMemory&) = delete;
    LiveMemory& operator=(const LiveMemory&) = delete;
    ~LiveMemory() {
        if (files_) end_files();
        if (count_) count_->close(blocks());
    }

    // The run that this thread works on, null outside one. Only one thread at a
    // time works on a run.
    static LiveMemory*& current() noexcept { static thread_local LiveMemory* slot = nullptr; return slot; }

    // Whether so many bytes more fit under the limit of the run at work, for a table
    // that has a way of its own when they do not. Each block takes head_bytes more.
    // Live needs no question: its block then lies in the work file.
    static bool fits(std::size_t bytes) noexcept {
        const auto* run = current();
        return !run || run->has(bytes);
    }

    std::size_t limit() const noexcept { return limit_; }
    // Bytes of blocks on the heap now, the heads among them. For the thread that works
    // on the run.
    std::size_t held() const noexcept {
        return blocks() + (count_ ? count_->others.load(std::memory_order_relaxed) : 0);
    }
    // Bytes of the work file that are mapped now.
    std::size_t mapped() const noexcept;
    // A bar is over. Above least_limit all mapped pages go back to the system at once,
    // and come again from the file when they are read. Without a block in the file this
    // is one comparison.
    static void end_bar() noexcept {
        if (auto* run = current(); run && run->files_) run->give_back();
    }
    // The run's thread leaves it. An empty piece of the file stays mapped only until then.
    void leave() noexcept { if (files_) drop_spare(); }

    // What a block of this size takes on the heap. The system's allocator adds 8 bytes to
    // it and gives whole sixteens.
    static constexpr std::size_t block_bytes(std::size_t bytes) noexcept { return (bytes + 8 + 15) / 16 * 16; }
    // What a text takes on the heap, nothing while it fits into its string.
    static std::size_t text_bytes(const std::string& text) noexcept {
        const auto bytes = string_bytes(text);
        return bytes ? block_bytes(bytes) : 0;
    }
    // Whether the names of this run have a share, so that somebody has to count them.
    bool counts_names() const noexcept { return count_ && count_->share != Limits::uncounted; }
    // Whether the last count was made of this state of the book.
    bool counted(std::uint64_t book) const noexcept { return count_ && count_->book == book; }
    // All that the names take in this state of the book, for a run that counts them.
    void names(std::size_t bytes, std::uint64_t book) noexcept {
        take_back();
        room_ += excess() - (bytes > count_->share ? static_cast<std::ptrdiff_t>(bytes - count_->share) : 0);
        count_->names = bytes;
        count_->book = book;
    }
    std::size_t names() const noexcept { return count_ ? count_->names : 0; }
    // As much as the names may take while the tables hold what they hold now.
    std::size_t name_room() const noexcept { return (count_ ? count_->share : 0) + limit_ - blocks(); }
    // The names take more than that, so rows have to leave the heap (make_room).
    bool crowded() const noexcept { return room_ < 0; }
    // A run that ends because its names found no room says so in one sentence with these
    // first words. A program that has a sentence of its own for the end of its memory
    // takes this one out of the engine's text and puts it in front.
    static constexpr const char* names_reason = "names and comments of more than ";
    static std::string names_sentence(const std::string& told) {
        const auto from = told.find(names_reason);
        return from == std::string::npos ? std::string() : told.substr(from, told.find(';', from) - from) + "; ";
    }
    static bool on_heap(const void* block) noexcept {
        return !((static_cast<const Head*>(block) - 1)->bytes & in_file);
    }

    static void* take(std::size_t bytes) {
        auto* run = current();
        bytes += sizeof(Head);
        if (run) {
            if (!run->has(bytes)) return run->take_above(bytes);
            if (!run->count_) run->count_ = new Count;
        }
        auto* head = ::new (::operator new(bytes)) Head{run ? run->count_ : nullptr, bytes};
        if (run) run->room_ -= static_cast<std::ptrdiff_t>(bytes);
        return head + 1;
    }
    static void give(void* block) noexcept {
        auto* head = static_cast<Head*>(block) - 1;
        if (head->bytes & in_file) return give_to_file(head);
        if (auto* count = static_cast<Count*>(head->owner)) {
            auto* run = current();
            // The run's own thread needs no atomic operation.
            if (run && run->count_ == count) run->room_ += static_cast<std::ptrdiff_t>(head->bytes);
            else count->give(head->bytes);
        }
        ::operator delete(head);
    }
    // Does this thread work on the run that this block belongs to? A block in the work file says no.
    static bool works_on(const void* block) noexcept {
        const auto* owner = (static_cast<const Head*>(block) - 1)->owner;
        const auto* run = current();
        return owner && run && run->count_ == owner;
    }

private:
    struct Files; // the blocks in the work file, src/live_memory.cpp
    void* take_above(std::size_t bytes);
    static void give_to_file(Head* head) noexcept;
    void give_back() noexcept;
    void drop_spare() noexcept;
    void end_files() noexcept;

    bool has(std::size_t bytes) const noexcept {
        return room_ >= 0 && bytes <= static_cast<std::size_t>(room_);
    }
    // What other threads gave back makes room as well.
    void take_back() noexcept {
        if (count_)
            room_ -= static_cast<std::ptrdiff_t>(count_->others.exchange(0, std::memory_order_acq_rel));
    }
    // What the names take above their share.
    std::ptrdiff_t excess() const noexcept {
        return count_ && count_->names > count_->share
            ? static_cast<std::ptrdiff_t>(count_->names - count_->share) : 0;
    }
    // What the run's thread took for blocks and did not give back.
    std::size_t blocks() const noexcept {
        return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(limit_) - excess() - room_);
    }

    Count* count_ = nullptr; // made with the first block, or with a share for the names
    Files* files_ = nullptr; // made with the first block that does not fit
    std::size_t limit_;
    // The limit less what the run's thread took and did not give back, and less what the
    // names take above their share.
    std::ptrdiff_t room_;
};

// The allocator of such a table: std::vector<Order, Live<Order>>. It has no
// state. A container is as large as with std::allocator, and any one can take
// over the memory of any other. Outside a run it is plain new and delete.
template<class T>
class Live {
public:
    using value_type = T;
    using propagate_on_container_move_assignment = std::true_type;
    using is_always_equal = std::true_type;

    Live() noexcept = default;
    template<class U>
    Live(const Live<U>&) noexcept {}

    T* allocate(std::size_t count) {
        static_assert(alignof(T) <= LiveMemory::alignment, "a living table holds no type of a wider alignment");
        if (count > LiveMemory::largest_block / sizeof(T)) throw std::bad_array_new_length();
        return static_cast<T*>(LiveMemory::take(count * sizeof(T)));
    }
    void deallocate(T* block, std::size_t) noexcept { LiveMemory::give(block); }
};

template<class T, class U>
bool operator==(const Live<T>&, const Live<U>&) noexcept { return true; }
template<class T, class U>
bool operator!=(const Live<T>&, const Live<U>&) noexcept { return false; }

// While its names crowd the run at work: moves a table from the heap to the work file.
// Only where nobody holds a row of it.
template<class T>
void make_room(std::vector<T, Live<T>>& table) {
    const auto* run = LiveMemory::current();
    if (!run || !run->crowded() || !table.capacity() || !LiveMemory::on_heap(table.data())) return;
    std::vector<T, Live<T>> moved(std::make_move_iterator(table.begin()),
                                  std::make_move_iterator(table.end()));
    table.swap(moved);
}

} // namespace pineforge::detail

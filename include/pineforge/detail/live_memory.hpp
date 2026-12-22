#pragma once

#include <atomic>
#include <cstddef>
#include <limits>
#include <new>
#include <type_traits>

namespace pineforge::detail {

// The memory of what a run keeps alive: its waiting orders, its open lots, their
// exits, and every table with a row for one of them. One number counts the bytes
// that all of it holds on the heap.
//
// In front of each block stand the count it belongs to and its size. So a block
// goes back to the run it came from, from any thread and also when that run is
// over. The count itself ends with its last block.
class LiveMemory {
    struct Count {
        // Taken less given back by the thread that works on the run. No other
        // thread touches it, so counting costs no more than an addition.
        std::size_t own = 0;
        // What other threads give back is taken off here. At the end of the run its
        // own sum comes on top: from then on this is what is still out.
        std::atomic<std::size_t> others{0};

        std::size_t held() const noexcept { return own + others.load(std::memory_order_relaxed); }
        void give_elsewhere(std::size_t bytes) noexcept {
            if (others.fetch_sub(bytes, std::memory_order_acq_rel) == bytes) delete this;
        }
        void close() noexcept {
            const auto sum = own; // once it is added, another thread can end the count
            if (others.fetch_add(sum, std::memory_order_acq_rel) + sum == 0) delete this;
        }
    };
    struct alignas(__STDCPP_DEFAULT_NEW_ALIGNMENT__) Head {
        Count* count; // null: taken outside a run
        std::size_t bytes; // with the head
    };

public:
    // A block has the alignment that new gives.
    static constexpr std::size_t alignment = alignof(Head);
    static constexpr std::size_t head_bytes = sizeof(Head);
    static constexpr std::size_t largest_block =
        static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) - sizeof(Head);

    LiveMemory() = default;
    LiveMemory(const LiveMemory&) = delete;
    LiveMemory& operator=(const LiveMemory&) = delete;
    ~LiveMemory() { if (count_) count_->close(); }

    // The run that this thread works on, null outside one. Only one thread at a
    // time works on a run.
    static LiveMemory*& current() noexcept { static thread_local LiveMemory* slot = nullptr; return slot; }

    // Bytes on the heap now, the heads among them. For the thread that works on the run.
    std::size_t held() const noexcept { return count_ ? count_->held() : 0; }

    static void* take(std::size_t bytes) {
        Count* count = nullptr;
        if (auto* run = current()) {
            if (!run->count_) run->count_ = new Count;
            count = run->count_;
        }
        bytes += sizeof(Head);
        auto* head = ::new (::operator new(bytes)) Head{count, bytes};
        if (count) count->own += bytes;
        return head + 1;
    }
    static void give(void* block) noexcept {
        auto* head = static_cast<Head*>(block) - 1;
        if (auto* count = head->count) {
            const auto* run = current();
            if (run && run->count_ == count) count->own -= head->bytes;
            else count->give_elsewhere(head->bytes);
        }
        ::operator delete(head);
    }

private:
    Count* count_ = nullptr; // made with the first block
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

} // namespace pineforge::detail

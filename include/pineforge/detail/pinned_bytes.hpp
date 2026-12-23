#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <utility>

namespace pineforge::detail {

// Some owners outlive a run (and can be destroyed on another thread). Count
// their outstanding requests once, separately from evictable cache pages.
// A reservation is observational: pressure does not revoke a live borrow.
class PinnedBytes {
    inline static std::atomic<std::uint64_t> live_{0};
    std::size_t bytes_ = 0;
public:
    explicit PinnedBytes(std::size_t bytes = 0) noexcept { set(bytes); }
    PinnedBytes(const PinnedBytes& other) noexcept : PinnedBytes(other.bytes_) {}
    PinnedBytes(PinnedBytes&& other) noexcept : bytes_(std::exchange(other.bytes_,0)) {}
    PinnedBytes& operator=(const PinnedBytes& other) noexcept {
        set(other.bytes_);
        return *this;
    }
    PinnedBytes& operator=(PinnedBytes&& other) noexcept {
        if (this != &other) {
            set(0);
            bytes_ = std::exchange(other.bytes_,0);
        }
        return *this;
    }
    ~PinnedBytes() { set(0); }
    void set(std::size_t bytes) noexcept {
        if (bytes > bytes_) live_.fetch_add(bytes - bytes_,std::memory_order_relaxed);
        if (bytes < bytes_) live_.fetch_sub(bytes_ - bytes,std::memory_order_relaxed);
        bytes_ = bytes;
    }
    void excess(std::size_t used,std::size_t allowance) noexcept {
        set(used > allowance ? used - allowance : 0);
    }
    std::size_t bytes() const noexcept { return bytes_; }
    static std::uint64_t live() noexcept { return live_.load(std::memory_order_relaxed); }
};

// The string object already contains its short buffer. Charge an external
// allocation including the trailing zero, matching owned-storage accounting.
inline std::size_t string_bytes(const std::string& text) noexcept {
    const auto data = reinterpret_cast<std::uintptr_t>(text.data());
    const auto object = reinterpret_cast<std::uintptr_t>(&text);
    return data >= object && data-object < sizeof(text) ? 0 : text.capacity()+1;
}

// Keys belong to storage owners (the lot book, decoded trade slots and
// failure arguments), never to public lots or trades. Only external strings
// need a node. Moving an owner transfers its node without allocating.
class TextOwner {
    inline static std::mutex mutex_;
    inline static std::map<const TextOwner*, PinnedBytes> charges_;
    inline static std::atomic<bool> active_{false};

    void set_locked(std::size_t bytes) noexcept {
        if (!bytes) {
            charges_.erase(this);
        } else {
            // An optional accounting node must not turn a successful fill
            // or an already-constructed failure into an allocation failure.
            try {
                charges_.try_emplace(this).first->second.set(bytes);
            } catch (const std::bad_alloc&) {
                return;
            }
        }
        active_.store(!charges_.empty(), std::memory_order_relaxed);
    }

protected:
    TextOwner() = default;
    void set_text_bytes(std::size_t bytes) noexcept {
        if (!bytes && !active_.load(std::memory_order_relaxed)) return;
        std::lock_guard<std::mutex> lock(mutex_);
        set_locked(bytes);
    }
    void add_text_bytes(std::size_t bytes) noexcept {
        if (!bytes) return;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = charges_.find(this);
        set_locked(bytes + (it == charges_.end() ? 0 : it->second.bytes()));
    }
    void drop_text_bytes(std::size_t bytes) noexcept {
        if (!bytes) return;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = charges_.find(this);
        if (it != charges_.end()) set_locked(it->second.bytes() - std::min(it->second.bytes(), bytes));
    }
    std::size_t text_bytes() const noexcept {
        if (!active_.load(std::memory_order_relaxed)) return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = charges_.find(this);
        return it == charges_.end() ? 0 : it->second.bytes();
    }
    TextOwner(const TextOwner& other) noexcept { *this = other; }
    TextOwner(TextOwner&& other) noexcept { *this = std::move(other); }
    TextOwner& operator=(const TextOwner& other) noexcept {
        if (this != &other && active_.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = charges_.find(&other);
            set_locked(it == charges_.end() ? 0 : it->second.bytes());
        }
        return *this;
    }
    TextOwner& operator=(TextOwner&& other) noexcept {
        if (this != &other && active_.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lock(mutex_);
            charges_.erase(this);
            auto node = charges_.extract(&other);
            if (node) {
                node.key() = this;
                charges_.insert(std::move(node));
            }
            active_.store(!charges_.empty(), std::memory_order_relaxed);
        }
        return *this;
    }
    ~TextOwner() { set_text_bytes(0); }
};

} // namespace pineforge::detail

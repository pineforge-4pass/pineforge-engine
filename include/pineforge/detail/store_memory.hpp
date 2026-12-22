#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace pineforge::detail {

// Indices in the run's private accounting array, not descriptor keys.
enum class Store : unsigned {
    ledger, trade, dependency, exit, book, position, roots, receipts, segments,
    equity, history, calendar, recorded, projection, orders, names, matches,
    output, lots, materialized, fill, opening, report, desk, events, match,
    order, lot, subscriptions, spans, diagnostics, feeds, ticks, snapshots,
    points, requests, instruments, sites, delivery, callers, days,
    notes, definitions, tickets, settlement, inputs, rates, pending, roster,
    intent, partitions, owners, script, pages, descriptors, journal, rows, count
};

class StoreMemory {
public:
    // A journal frame pays for decoded slots and a 32 KiB payload.
    // Two chunks can straddle a commit; readers retain four decoded pages.
    static constexpr std::size_t journal_frame = 65536;
    static constexpr std::size_t journal_minimum = 6 * journal_frame;
    static constexpr std::size_t caller_bytes = 112;
    // Recorded equity, hashes, open and end times, overtaken placements,
    // the live ratio copy, captured equity and a report's two arrays.
    static constexpr std::size_t row_shares = 9;
    static constexpr std::size_t count = static_cast<unsigned>(Store::count);
    using Limits = std::array<std::size_t, count>;
    explicit StoreMemory(const Limits& limits) : limits_(limits), limited_(true) {}
    StoreMemory() { limits_.fill(std::numeric_limits<std::size_t>::max()); }
    bool limited() const noexcept { return limited_; }
    std::size_t limit(Store id) const noexcept { return limits_[static_cast<unsigned>(id)]; }
    std::size_t peak() const noexcept { return peak_.load(std::memory_order_relaxed); }
    std::size_t peak(Store id) const noexcept {
        return peaks_[static_cast<unsigned>(id)].load(std::memory_order_relaxed);
    }
    std::uint64_t written() const noexcept { return written_.load(std::memory_order_relaxed); }
    std::uint64_t read() const noexcept { return read_.load(std::memory_order_relaxed); }
    using Traffic = std::pair<std::uint64_t, std::uint64_t>;
    inline static thread_local Traffic* target = nullptr;
    std::array<Traffic, count> traffic{};
    std::map<std::string, Traffic> transfers;
    Traffic other{};
    void transfer(bool write, std::size_t bytes) noexcept {
        (write ? written_ : read_).fetch_add(bytes, std::memory_order_relaxed);
        if (observe) {
            auto& counters = target ? *target : other;
            (write ? counters.first : counters.second) += bytes;
        }
    }
    // Installation is scoped to a pump. The count itself is retained by
    // every live owner, including a report returned to the caller.
    static std::shared_ptr<StoreMemory>& current() noexcept { static thread_local std::shared_ptr<StoreMemory> slot; return slot; }
    inline static thread_local bool observe = false;

    std::size_t take(Store id, std::size_t wanted, bool partial) noexcept {
        const auto i = static_cast<unsigned>(id);
        auto live = used_[i].load(std::memory_order_relaxed);
        std::size_t bytes;
        do {
            bytes = std::min(wanted, limits_[i] - live);
            if (!bytes || (!partial && bytes != wanted)) return 0;
        } while (!used_[i].compare_exchange_weak(live, live + bytes, std::memory_order_relaxed));
        record(peaks_[i], live + bytes);
        record(peak_, live_.fetch_add(bytes, std::memory_order_relaxed) + bytes);
        return bytes;
    }
    void give(Store id, std::size_t bytes) noexcept {
        live_.fetch_sub(bytes, std::memory_order_relaxed);
        used_[static_cast<unsigned>(id)].fetch_sub(bytes, std::memory_order_relaxed);
    }
    // A single persistent owner in the pump can keep its reservation here.
    // Copies and temporary owners instead carry a movable StoreLease.
    std::size_t hold(Store id, std::size_t bytes) noexcept {
        auto& held = persistent_[static_cast<unsigned>(id)];
        if (bytes > held) held += take(id, bytes - held, true);
        else if (bytes < held) {
            give(id, held - bytes);
            held = bytes;
        }
        return held;
    }
private:
    static void record(std::atomic<std::size_t>& high, std::size_t value) noexcept {
        auto previous = high.load(std::memory_order_relaxed);
        while (previous < value &&
               !high.compare_exchange_weak(previous, value, std::memory_order_relaxed)) {}
    }
    Limits limits_;
    Limits persistent_{};
    bool limited_ = false;
    std::array<std::atomic<std::size_t>, count> used_{}, peaks_{};
    std::atomic<std::size_t> live_{0}, peak_{0};
    std::atomic<std::uint64_t> written_{0}, read_{0};
};

class StoreLease {
public:
    StoreLease() = default;
    StoreLease(const StoreLease&) = delete;
    StoreLease& operator=(const StoreLease&) = delete;
    StoreLease(StoreLease&& other) noexcept { *this = std::move(other); }
    StoreLease& operator=(StoreLease&& other) noexcept {
        if (&other != this) {
            reset();
            run_ = std::move(other.run_);
            id_ = other.id_;
            bytes_ = std::exchange(other.bytes_, 0);
        }
        return *this;
    }
    ~StoreLease() { reset(); }
    void reset() noexcept {
        if (run_) run_->give(id_, bytes_);
        run_.reset();
        bytes_ = 0;
    }
    std::size_t resize(Store id, std::size_t bytes, bool partial = true) noexcept {
        if (!run_) {
            run_ = StoreMemory::current();
            if (!run_) return bytes;
            id_ = id;
        }
        if (bytes > bytes_) bytes_ += run_->take(id_, bytes - bytes_, partial);
        else if (bytes < bytes_) {
            run_->give(id_, bytes_ - bytes);
            bytes_ = bytes;
        }
        return bytes_;
    }
    std::size_t bytes() const noexcept { return bytes_; }
    bool attached() const noexcept { return run_ != nullptr; }
    bool limited() const noexcept { return run_ && run_->limited(); }
private:
    std::shared_ptr<StoreMemory> run_;
    Store id_ = Store::output;
    std::size_t bytes_ = 0;
};

} // namespace pineforge::detail

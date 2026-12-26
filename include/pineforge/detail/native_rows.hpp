#pragma once

#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/native_order.hpp>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <memory>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace pineforge::detail {
// A file prefix followed by the owner's resident tail. Flush before the
// operation that publishes the next row, never between settlement and its
// receipt. Failed writes leave both the old prefix and the tail readable.
struct NativeRowPrefix {
    ScratchFile file{ScratchFile::IoRaiser::auxiliary};
    std::size_t count = 0;
    NativeWindowPeak* peak = nullptr;
    // Pay for the read line from this sequence's own allowance. Small
    // caller-supplied windows keep their single transfer record.
    static constexpr std::size_t line_bytes = 4096;
    static std::size_t tail_bytes(std::size_t bytes) {
        return bytes >= 2 * line_bytes && !ScratchRun::installed() ? bytes - line_bytes : bytes;
    }
    bool grouped = false;
    class Buffer {
    public:
        StoreLease lease;
        Store id = Store::match;
        std::unique_ptr<std::byte[]> data;
    };
    mutable std::unique_ptr<Buffer> buffer;
    mutable std::size_t first = 0, loaded = 0;

    void configure(const std::string& directory, ScratchIoPolicy io, Store id = Store::match) {
        file.set_directory(directory);
        file.set_scratch_io_policy(io);
        file.bound_cache();
        if (StoreMemory::current()) {
            if (!buffer) buffer = std::make_unique<Buffer>();
            buffer->id = id;
            buffer->lease.resize(id, 0);
        }
    }
    void clear() noexcept { count = loaded = 0; }
    void release() noexcept { clear(); buffer.reset(); file.clear(); }

    template<class T>
    std::size_t allowance(std::size_t bytes, std::size_t wanted) {
        const auto limit = tail_bytes(bytes) / sizeof(T);
        if (!buffer && StoreMemory::current()) buffer = std::make_unique<Buffer>();
        if (!buffer || (!buffer->lease.attached() && !StoreMemory::current()))
            return std::max<std::size_t>(1, limit);
        const auto request = std::min(wanted, limit) * sizeof(T);
        auto& lease = buffer->lease;
        const auto granted = lease.resize(buffer->id, std::max(request, lease.bytes()));
        return std::max<std::size_t>(1, lease.limited()
            ? granted / sizeof(T) : limit);
    }
    template<class T>
    std::size_t granted(std::size_t bytes) const noexcept {
        return std::max<std::size_t>(1,
            (buffer && buffer->lease.limited()
                ? buffer->lease.bytes() : tail_bytes(bytes)) / sizeof(T));
    }

    template<class T>
    static std::uint64_t offset(std::size_t index) {
        static_assert(std::is_trivially_copyable_v<T>);
        if (index > std::numeric_limits<std::uint64_t>::max() / sizeof(T))
            throw std::length_error("native sequence offset exhausted");
        return index * static_cast<std::uint64_t>(sizeof(T));
    }
    // Does one more row fit where the tail stands, in memory that its allowance has
    // paid for already? Then there is nothing to prepare, and nothing to write away.
    // A run that keeps no account of its memory has nothing to pay.
    template<class T>
    bool fits(const std::vector<T>& tail, std::size_t bytes) const noexcept {
        const auto held = tail.capacity() * sizeof(T);
        if (tail.size() == tail.capacity() || bytes < held + line_bytes) return false;
        return buffer && buffer->lease.attached() ? buffer->lease.bytes() >= held : !StoreMemory::current();
    }
    // True if a full tail has gone to the file and, with `defer`, still stands in memory: the
    // caller counts it and clears it once it may.
    template<class T>
    bool prepare(std::vector<T>& tail, std::size_t bytes, bool defer = false) {
        return !fits(tail, bytes) && make_room(tail, bytes, defer);
    }
    template<class T>
    [[gnu::noinline]] bool make_room(std::vector<T>& tail, std::size_t bytes, bool defer) {
        if (count >= tail.max_size() - tail.size())
            throw std::length_error("native sequence capacity exhausted");
        const auto grow = tail.size() == tail.capacity();
        const auto limit = allowance<T>(bytes, grow ? std::max<std::size_t>(1, tail.size() * 2)
                                                   : tail.capacity());
        if (tail.size() == limit) {
            file.open("pineforge-native-rows");
            if (buffer) file.attribute(buffer->id);
            grouped = !file.run_owned() && bytes >= 2 * line_bytes;
            file.write_positional(offset<T>(count), tail.data(), tail.size() * sizeof(T));
            if (defer) return true;
            count += tail.size();
            tail.clear();
        }
        if (tail.size() == tail.capacity())
            tail.reserve(std::min(limit, std::max<std::size_t>(1, tail.size() * 2)));
        return false;
    }
    template<class T>
    T read(std::size_t index) const {
        if (index >= count) throw std::out_of_range("native sequence index");
        T row{};
        constexpr auto rows = std::max<std::size_t>(1, line_bytes / sizeof(T));
        if (grouped && rows > 1) {
            if (!buffer) buffer.reset(new (std::nothrow) Buffer);
            if (buffer && !buffer->data)
                buffer->data.reset(new (std::nothrow) std::byte[line_bytes]);
        }
        auto* line = buffer ? buffer->data.get() : nullptr;
        if (!line) {
            file.read(offset<T>(index), &row, sizeof(T));
            return row;
        }
        if (index < first || index - first >= loaded) {
            loaded = 0;
            first = index - index % rows;
            const auto n = std::min(rows, count - first);
            file.read(offset<T>(first), line, n * sizeof(T));
            loaded = n;
        }
        std::memcpy(&row, line + (index - first) * sizeof(T), sizeof(T));
        return row;
    }
    template<class T>
    void replace(std::size_t index, const T& row) {
        // Compaction, insertion and per-series callbacks can edit a row
        // while walking its neighbours. Keep the rest of the line hot.
        const auto n = loaded;
        loaded = 0;
        file.write(offset<T>(index), &row, sizeof(T));
        if (index >= first && index - first < n)
            std::memcpy(buffer->data.get() + (index - first) * sizeof(T), &row, sizeof(T));
        loaded = n;
    }
    template<class T>
    T at(const std::vector<T>& tail, std::size_t index) const {
        return index >= count ? tail.at(index - count) : read<T>(index);
    }
    // The same row in place while the tail holds it, otherwise in `stored`.
    template<class T>
    const T& at(const std::vector<T>& tail, std::size_t index, std::optional<T>& stored) const {
        return index >= count ? tail.at(index - count) : stored.emplace(read<T>(index));
    }
    template<class T, class Ordinal>
    std::size_t after(const std::vector<T>& tail, std::uint64_t cursor, Ordinal ordinal) const {
        std::size_t lo = 0, hi = count + tail.size();
        if (!hi || ordinal(at(tail, hi - 1)) <= cursor) return hi;
        if (!cursor) return 0;
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (ordinal(at(tail, mid)) <= cursor) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }
};

// Indexed working rows, with encounter order independent of the read window.
// Only fixed width values with run-long lifetimes belong in this file.
template<class T>
class NativeRows {
    NativeRowPrefix backing_;
    std::vector<T> cache_;
    NativeRowPrefix& prefix_;
    std::vector<T>& tail_;
    std::size_t bytes_;
public:
    NativeRows(std::size_t bytes, const std::string& directory, ScratchIoPolicy io,
               NativeWindowPeak* peak = nullptr, Store id = Store::match)
        : prefix_(backing_), tail_(cache_), bytes_(bytes) {
        prefix_.configure(directory, io, id);
        prefix_.peak = peak;
    }
    NativeRows(std::size_t bytes, NativeRowPrefix& prefix, std::vector<T>& tail)
        : prefix_(prefix), tail_(tail), bytes_(bytes) {}
    NativeRows(const NativeRows&) = delete;
    NativeRows& operator=(const NativeRows&) = delete;
    std::size_t resident_bytes() const noexcept { return tail_.capacity() * sizeof(T); }
    // A retained directory takes its policy on its first insert. Replacing
    // an empty directory may lower the budget, including to zero.
    void configure_empty(std::size_t bytes, const std::string& directory, ScratchIoPolicy io,
                         Store id = Store::match) {
        if (!empty()) return;
        prefix_.release();
        prefix_.configure(directory, io, id);
        if ((StoreMemory::current() && StoreMemory::current()->limited()) ||
            tail_.capacity() > NativeRowPrefix::tail_bytes(bytes) / sizeof(T)) std::vector<T>().swap(tail_);
        bytes_ = bytes;
    }
    void clear() noexcept { prefix_.clear(); tail_.clear(); }
    std::size_t size() const noexcept { return prefix_.count + tail_.size(); }
    std::size_t capacity() const noexcept { return tail_.capacity(); }
    // Nobody has to count the rows for this.
    bool empty() const noexcept { return !prefix_.count && tail_.empty(); }
    // Retained inputs can predate admission. Reuse their tail if the new
    // run can pay for it. Otherwise rebuild in order before replacing it.
    void admit(Store id, std::size_t bytes, const std::string& directory, ScratchIoPolicy io) {
        if (!StoreMemory::current() || !StoreMemory::current()->limited() || empty()) return;
        const auto held = resident_bytes();
        StoreLease lease;
        if (held <= bytes && !prefix_.file.run_owned() && lease.resize(id, held, false) == held) {
            if (!prefix_.buffer) prefix_.buffer = std::make_unique<NativeRowPrefix::Buffer>();
            prefix_.buffer->id = id;
            prefix_.buffer->lease = std::move(lease);
        } else {
            NativeRows next(bytes, directory, io, nullptr, id);
            for (std::size_t i = 0; i < size(); ++i) next.push_back((*this)[i]);
            prefix_ = std::move(next.backing_);
            tail_ = std::move(next.cache_);
        }
        bytes_ = bytes;
    }
    T operator[](std::size_t index) const { return prefix_.at(tail_, index); }
    T front() const { return (*this)[0]; }
    struct const_iterator {
        using iterator_category = std::input_iterator_tag;
        using difference_type = std::ptrdiff_t;
        using value_type = T;
        using reference = T;
        using pointer = void;
        const NativeRows* rows = nullptr;
        std::size_t index = 0;
        T operator*() const { return (*rows)[index]; }
        const_iterator& operator++() { ++index; return *this; }
        const_iterator operator++(int) { auto old = *this; ++*this; return old; }
        bool operator==(const const_iterator& rhs) const { return rows == rhs.rows && index == rhs.index; }
        bool operator!=(const const_iterator& rhs) const { return !(*this == rhs); }
    };
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    void reserve(std::size_t count) {
        const auto limit = prefix_.allowance<T>(bytes_, count);
        tail_.reserve(std::min(count, limit));
    }
    void prepare_append() { prefix_.prepare(tail_, bytes_); }
    void push_back(const T& row) {
        prefix_.prepare(tail_, bytes_);
        tail_.push_back(row);
        if (prefix_.peak) prefix_.peak->observe(tail_.size(), sizeof(T));
    }
    static void collect(void* context, const T& row) {
        static_cast<NativeRows*>(context)->push_back(row);
    }
    void set(std::size_t index, const T& row) {
        if (index < prefix_.count)
            prefix_.replace(index, row);
        else tail_.at(index - prefix_.count) = row;
    }
    void shrink(std::size_t length) {
        if (length < prefix_.count) {
            prefix_.loaded = 0;
            prefix_.count = length;
        }
        tail_.resize(length - prefix_.count);
    }
    template<class Predicate>
    void erase_if(Predicate remove) {
        std::size_t dest = 0;
        for (std::size_t i = 0; i < size(); ++i) {
            const auto row = (*this)[i];
            if (remove(row)) continue;
            if (dest != i) set(dest, row);
            ++dest;
        }
        shrink(dest);
    }
    template<class Predicate>
    bool any(Predicate matches) const {
        for (std::size_t i = 0; i < size(); ++i)
            if (matches((*this)[i])) return true;
        return false;
    }
    std::size_t lower_bound(const T& key) const {
        std::size_t lo = 0, hi = size();
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if ((*this)[mid] < key) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }
    void insert_sorted(const T& key, bool unique) {
        const auto end = size();
        const auto pos = !end || (*this)[end - 1] < key ? end : lower_bound(key);
        if (unique && pos < end && (*this)[pos] == key) return;
        push_back(key);
        if (pos >= prefix_.count) {
            // The rows behind it stand in memory and move up at once. So thousands of rows can come in any order.
            const auto at = tail_.begin() + static_cast<std::ptrdiff_t>(pos - prefix_.count);
            std::move_backward(at, tail_.end() - 1, tail_.end());
            *at = key;
            return;
        }
        for (auto i = end; i > pos; --i) set(i, (*this)[i - 1]);
        set(pos, key);
    }
};

} // namespace pineforge::detail

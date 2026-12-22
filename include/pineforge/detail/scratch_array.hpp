#pragma once

#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <memory>
#include <new>
#include <type_traits>

namespace pineforge::detail {

// Fixed extent for readers that require contiguous, stable addresses. Just
// like the numeric report array, the backing outlives the entire mapping.
// Only the in-memory alternative consumes the owner's heap allowance.
template<class T>
class ScratchArray {
    static_assert(std::is_trivially_destructible_v<T>);
    static_assert(std::is_nothrow_default_constructible_v<T>);
public:
    ScratchArray() = default;
    ScratchArray(std::size_t count, std::size_t bytes, const std::string& directory = {},
                 ScratchIoPolicy io = {}, Store id = Store::output) : count_(count) {
        if (!count) return;
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T))
            throw std::bad_array_new_length();
        if (StoreMemory::current()) file_ = std::make_unique<Storage>();
        if (count <= bytes / sizeof(T) && (!file_ ||
                file_->lease.resize(id, count * sizeof(T), false) == count * sizeof(T))) {
            data_ = new T[count]();
            return;
        }
        if (!file_) file_ = std::make_unique<Storage>();
        file_->set_directory(directory);
        file_->set_scratch_io_policy(io);
        file_->bound_cache();
        file_->open("pineforge-array");
        file_->attribute(id);
        file_->ensure_size(count * sizeof(T));
        auto* base = file_->map_report_rows(count * sizeof(T));
        // Don't touch an entire sparse extent to initialize numeric rows.
        // Writers fill each row before publication, including null slots.
        data_ = ::new (base) T[count];
    }
    ~ScratchArray() { clear(); }
    ScratchArray(const ScratchArray&) = delete;
    ScratchArray& operator=(const ScratchArray&) = delete;
    ScratchArray(ScratchArray&& other) noexcept { swap(other); }
    ScratchArray& operator=(ScratchArray&& other) noexcept {
        ScratchArray old;
        old.swap(*this);
        swap(other);
        return *this;
    }
    void swap(ScratchArray& other) noexcept {
        file_.swap(other.file_);
        std::swap(data_, other.data_);
        std::swap(count_, other.count_);
    }
    void clear() noexcept {
        if (mapped()) {
            ::munmap(data_, count_ * sizeof(T));
        } else delete[] data_;
        file_.reset();
        data_ = nullptr;
        count_ = 0;
    }
    void discard_pages() const noexcept {
        if (mapped()) give_back_pages(data_, count_ * sizeof(T));
    }
    std::size_t resident_bytes() const noexcept { return mapped() ? 0 : count_ * sizeof(T); }
    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return !count_; }
    T* data() noexcept { return data_; }
    const T* data() const noexcept { return data_; }
    T& operator[](std::size_t i) noexcept { return data_[i]; }
    const T& operator[](std::size_t i) const noexcept { return data_[i]; }
    T* begin() noexcept { return data_; }
    T* end() noexcept { return data_ + count_; }
    const T* begin() const noexcept { return data_; }
    const T* end() const noexcept { return data_ + count_; }
private:
    class Storage : public ScratchFile {
    public:
        Storage() : ScratchFile(ScratchFile::IoRaiser::auxiliary) {}
        StoreLease lease;
    };
    bool mapped() const noexcept { return file_ && file_->opened(); }
    std::unique_ptr<Storage> file_;
    T* data_ = nullptr;
    std::size_t count_ = 0;
};
} // namespace pineforge::detail

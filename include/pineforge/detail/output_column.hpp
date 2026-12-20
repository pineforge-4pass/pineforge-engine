#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace pineforge {
struct ScratchIoPolicy;
namespace detail {
// Fixed-width rows in the native scratch store. A copy shares its snapshot
// until either owner edits a row.
template<class T>
class OutputColumn {
    struct State;
    std::shared_ptr<State> state_;
    std::size_t count_ = 0;
    State& edit();
public:
    void reset(std::size_t bytes, const std::string& directory, const ScratchIoPolicy& io);
    void clear() noexcept;
    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return !count_; }
    std::size_t resident_bytes() const noexcept;
    T operator[](std::size_t index) const;
    void reserve(std::size_t count);
    void push_back(T value);
    void set(std::size_t index, T value);
    void fill(T value);
    void assign(std::size_t count, T value);
    void shrink(std::size_t count);
};
static_assert(sizeof(OutputColumn<double>) == sizeof(std::vector<double>));
} // namespace detail
} // namespace pineforge

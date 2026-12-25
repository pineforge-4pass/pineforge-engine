// What a writer and a reader of saved values do, but for the numbers of each type
// (include/pineforge/save/value.hpp).
#include <pineforge/save/value.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace pineforge::save {

Writer::Writer(Blocks& blocks, std::size_t block) : blocks_(&blocks), block_(block), full_(block) {}

void Writer::add(const char* from, std::size_t count) {
    bytes_.append(from, count);
    if (bytes_.size() >= full_) let_go();
}

void Writer::let_go() {
    std::size_t at = 0;
    for (; bytes_.size() - at >= block_; at += block_) {
        const std::string reason = blocks_->take(std::string_view(bytes_).substr(at, block_));
        if (!reason.empty()) throw Refused(reason);
    }
    bytes_.erase(0, at);
    gone_ += at;
}

std::pair<std::uint64_t, bool> Writer::shared(std::shared_ptr<const void> object, const void* type) {
    const std::pair<const void*, const void*> key(object.get(), type);
    const std::uint64_t next = shared_.size() + 1;
    const auto [found, first] = shared_.emplace(key, next);
    if (first) kept_.push_back(std::move(object));
    return {found->second, first};
}

std::uint64_t Writer::number_of(const void* object, const void* type) const {
    const auto found = shared_.lower_bound({object, type});
    if (found == shared_.end() || found->first.first != object) return 0;
    return !type || found->first.second == type ? found->second : 0;
}

std::string Writer::take_rest() {
    if (blocks_) let_go();
    gone_ = 0;
    return std::exchange(bytes_, std::string());
}

std::string Writer::take() noexcept {
    shared_.clear();
    kept_.clear();
    return std::move(bytes_);
}

Reader::Reader(std::string_view bytes) noexcept : bytes_(bytes) {}

void Reader::next_block() {
    const std::string reason = source_->next_block(bytes_);
    if (!reason.empty()) throw Refused(reason);
    behind_ -= bytes_.size();
}

void Reader::fetch(std::size_t count) {
    if (count > left()) throw Refused("the saved state ends in the middle of a value");
    if (bytes_.empty()) next_block();
    if (count <= bytes_.size()) return;
    std::string joined(bytes_);
    while (joined.size() < count) {
        next_block();
        joined.append(bytes_);
    }
    joined_ = std::move(joined);
    bytes_ = joined_;
}

std::size_t Reader::count() {
    const auto found = number<std::uint64_t>();
    if (found > left())
        throw Refused("the saved state names more values than it holds");
    return static_cast<std::size_t>(found);
}

void Reader::share(std::shared_ptr<void> object, const void* type) {
    shared_.push_back({std::move(object), type});
}

const std::shared_ptr<void>& Reader::shared(std::uint64_t number, const void* type) const {
    if (number > shared_.size())
        throw Refused("the saved state names a shared object that never came");
    const auto& found = shared_[static_cast<std::size_t>(number - 1)];
    if (type && found.type != type)
        throw Refused("the saved state names a shared object of another type");
    return found.object;
}

void Reader::done() {
    if (left()) throw Refused("the saved state holds more than was read");
    shared_.clear();
}

} // namespace pineforge::save

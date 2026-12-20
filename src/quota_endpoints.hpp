#pragma once

#include <pineforge/detail/pinned_bytes.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>

namespace pineforge::detail {

// Serialized by endpoints_mutex. Keep the weak entry while any alias is
// live; two clients of the same socket must serialize on the same endpoint.
using EndpointKey = std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>;
template<class Endpoint>
class QuotaEndpoints {
    using Entries = std::map<EndpointKey,std::weak_ptr<Endpoint>>;
    Entries entries_;
    std::size_t slots_;
    PinnedBytes pins_;
    void account() noexcept {
        const auto extra = entries_.size() - std::min(entries_.size(),slots_);
        pins_.set(extra * (sizeof(typename Entries::value_type) + 4*sizeof(void*)));
    }
public:
    explicit QuotaEndpoints(std::size_t slots) : slots_(slots) {}
    std::size_t size() const noexcept { return entries_.size(); }
    std::shared_ptr<Endpoint> find(const EndpointKey& key) const {
        const auto at = entries_.find(key);
        return at == entries_.end() ? nullptr : at->second.lock();
    }
    void prune() {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->second.expired()) it = entries_.erase(it);
            else ++it;
        }
        account();
    }
    std::weak_ptr<Endpoint>* reserve(const EndpointKey& key) {
        if (entries_.size() >= slots_) prune();
        auto* slot = &entries_[key];
        account();
        return slot;
    }
};

} // namespace pineforge::detail

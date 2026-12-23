#pragma once
#include <cstdint>

namespace pineforge::compat::pine {

class OrderPriority {
public:
    static constexpr uint64_t schema_version = 1;
    void attach() { attached_ = true; }
    bool attached() const { return attached_; }
private:
    bool attached_ = false;
};

} // namespace pineforge::compat::pine

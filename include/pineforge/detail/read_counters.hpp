#pragma once

#ifdef PINEFORGE_READ_COUNTERS
#include <cstddef>
#include <cstdint>
#include <utility>

namespace pineforge::detail::read_counters {

// The observing executable owns all records. The engine exposes only the
// coordinates lost below a window, a cache or a shared scratch extent.
struct Probe;
struct Observer {
    virtual unsigned begin(const char* phase) = 0;
    virtual void open(const void* part, const char* prefix) = 0;
    virtual void access(const void* window, std::size_t offset, bool write) = 0;
    virtual void grow(const void* slots, const void* next, std::size_t flat_bytes) = 0;
    virtual void grown(const void* slots, const void* previous) = 0;
    virtual void resident(const void* window, std::size_t bytes) = 0;
    virtual void cache(const void* owner, std::size_t bytes, std::size_t allowance,
                       std::size_t fixed, const char* kind) = 0;
    virtual void release(const void* owner) = 0;
protected:
    ~Observer() = default;
};

inline thread_local Observer* observer = nullptr;
inline thread_local unsigned scan = 0;
inline thread_local const void* window = nullptr;
inline thread_local const void* part = nullptr;
inline thread_local bool relocating = false;

struct Scan {
    unsigned previous = scan;
    explicit Scan(const char* name) { phase(name); }
    void phase(const char* name) { if (observer) scan = observer->begin(name); }
    ~Scan() { scan = previous; }
};

struct Access {
    const void* previous;
    Access(const void* owner, std::size_t offset, bool write)
        : previous(std::exchange(window, owner)) {
        if (observer) observer->access(owner, offset, write);
    }
    ~Access() { window = previous; }
};

struct Extent {
    const void* previous;
    bool was_moving;
    explicit Extent(const void* owner, bool moving = false)
        : previous(std::exchange(part, owner)), was_moving(std::exchange(relocating, moving)) {}
    ~Extent() { part = previous; relocating = was_moving; }
};
} // namespace pineforge::detail::read_counters
#endif

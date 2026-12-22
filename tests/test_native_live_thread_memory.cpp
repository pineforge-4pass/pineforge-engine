// SPDX-License-Identifier: Apache-2.0
// Under a memory limit a thread of the runner that gets no memory tells the run
// that this was the cause: the writer of the status file and the delivery worker.
#include "delivery.hpp"
#include "out_of_memory.hpp"
#include "service.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <new>
#include <string>
#include <thread>

#include <unistd.h>

namespace {
std::atomic<bool> none_left{false}; // for every thread but the first
thread_local bool first_thread = false;
}

void* operator new(std::size_t size) {
    if (none_left && !first_thread) throw std::bad_alloc();
    if (void* block = std::malloc(size ? size : 1)) return block;
    throw std::bad_alloc();
}
// Every other form takes its memory from the one above. So a thread without
// memory gets none through any of them, and free() fits every block.
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept { return ::operator new(size, tag); }
void operator delete(void* block) noexcept { std::free(block); }
void operator delete[](void* block) noexcept { std::free(block); }
void operator delete(void* block, std::size_t) noexcept { std::free(block); }
void operator delete[](void* block, std::size_t) noexcept { std::free(block); }
void operator delete(void* block, const std::nothrow_t&) noexcept { std::free(block); }
void operator delete[](void* block, const std::nothrow_t&) noexcept { std::free(block); }

namespace {
using namespace pineforge::live;
namespace fs = std::filesystem;

// Asks again until the thread has got to its next allocation.
template<class Ask> bool names_the_cause(Ask ask) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < until) {
        try { ask(); }
        catch (const OutOfMemory&) { return true; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
}

int main() {
    first_thread = true;
    memory_limited = true;
    const auto root = fs::temp_directory_path() / ("pineforge-thread-memory-" + std::to_string(getpid()));
    fs::create_directory(root);
    {
        ServiceFile status((root / "status.json").string(), 1);
        Ledger ledger((root / "ledger.sqlite3").string(), "deployment");
        none_left = true;
        DeliveryWorker worker(ledger, DeliveryOptions{}, {{"main", HttpOptions{}}});
        assert(names_the_cause([&] { status.heartbeat(); }));
        assert(names_the_cause([&] { worker.check(); }));
        none_left = false;
    }
    fs::remove_all(root);
}

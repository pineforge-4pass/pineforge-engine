// SPDX-License-Identifier: Apache-2.0
// The ledger's two writers share one connection: the run stores its inputs, the delivery worker its
// attempts. Here SQLite gets no more memory from one of a write's allocations on, from each of them
// in turn. The write has to say that memory was the cause, and the other writer's next one has to go
// through. A transaction that stayed open made that one fail, and a run that had reached its memory
// limit ended without a word on it.
#include "out_of_memory.hpp"
#include "store.hpp"

#include <sqlite3.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>

#include <unistd.h>

using namespace pineforge::live;

namespace {
int allowed = -1; // How many allocations SQLite may still make. Below zero there is no end.
sqlite3_mem_methods usual{};

bool refused() {
    if (allowed <= 0) return allowed == 0;
    --allowed;
    return false;
}
void* give(int bytes) { return refused() ? nullptr : usual.xMalloc(bytes); }
void* resize(void* block, int bytes) { return refused() ? nullptr : usual.xRealloc(block, bytes); }

// Before SQLite's first use. Without its own store of small blocks it asks for each of them.
bool watch_allocations() {
    if (sqlite3_config(SQLITE_CONFIG_GETMALLOC, &usual) != SQLITE_OK) return false;
    auto methods = usual;
    methods.xMalloc = give;
    methods.xRealloc = resize;
    return sqlite3_config(SQLITE_CONFIG_MALLOC, &methods) == SQLITE_OK &&
           sqlite3_config(SQLITE_CONFIG_LOOKASIDE, 0, 0) == SQLITE_OK;
}

// Lets a write have no allocation, then one, two and so on, until it has enough.
bool runs_out_everywhere(const char* name, const std::function<void()>& write, const std::function<void()>& next) {
    for (int count = 0;; ++count) {
        std::string end = "written";
        allowed = count;
        try { write(); }
        catch (const OutOfMemory&) { end = "out of memory"; }
        catch (const std::exception& error) { end = error.what(); }
        allowed = -1;
        if (end == "written") {
            std::printf("%s: refused at each of %d allocations\n", name, count);
            return count > 10; // Below that SQLite did not ask here.
        }
        if (end != "out of memory") {
            std::fprintf(stderr, "FAIL %s with %d allocations: %s\n", name, count, end.c_str());
            return false;
        }
        try { next(); }
        catch (const std::exception& error) {
            std::fprintf(stderr, "FAIL the write behind %s with %d allocations: %s\n", name, count, error.what());
            return false;
        }
    }
}
}

int main() {
    if (!watch_allocations()) {
        std::fprintf(stderr, "FAIL SQLite was in use before the test began\n");
        return 1;
    }
    auto folder = (std::filesystem::temp_directory_path() / "pineforge-ledger-memory-XXXXXX").string();
    if (!::mkdtemp(folder.data())) return 1;
    bool passed = false;
    try {
        Ledger ledger(folder + "/ledger.sqlite", "memory");
        std::uint64_t inputs = 0;
        const auto input = [&] {
            ledger.commit_input(inputs, "{}", 1, {{"event-" + std::to_string(inputs), "{}"}});
            ++inputs;
        };
        input();
        const auto event = ledger.input(0)->events.front();
        const auto attempt = [&] {
            ledger.finish_attempt(ledger.start_attempt(event, 100), 101, 503, false, "http_status");
        };
        passed = runs_out_everywhere("an attempt", attempt, input) && runs_out_everywhere("an input", input, attempt);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
    return passed ? 0 : 1;
}

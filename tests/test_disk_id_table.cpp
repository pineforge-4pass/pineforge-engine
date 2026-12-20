// The reference owns the old in-memory ordering/fold; no pins.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/detail/disk_id_table.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <fcntl.h>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/resource.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {
void require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}

using Table = pineforge::detail::DiskIdTable<std::int64_t>;

struct Directory {
    std::string path = "/tmp/pineforge-ids-test-XXXXXX";
    Directory() { require(::mkdtemp(path.data()) != nullptr, "create scratch directory"); }
    ~Directory() { ::rmdir(path.c_str()); }
};

std::uint64_t append(std::uint64_t h, const void* data, std::size_t n) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}

std::uint64_t fold(std::uint64_t h, const std::string& id, std::int64_t value) {
    const std::uint64_t n = id.size();
    h = append(h, &n, sizeof n);
    h = append(h, id.data(), id.size());
    return append(h, &value, sizeof value);
}

std::string id_for(std::size_t n) {
    // Include non-SSO strings and embedded NULs; the disk key is length based.
    return "entry-with-a-long-id/" + std::to_string(n) + std::string("\0tail", 5);
}

void insert_find_recur_and_folds() {
    Directory directory;
    Table table;
    table.set_directory(directory.path);
    std::map<std::string, std::int64_t> reference;
    std::vector<std::string> order;
    for (std::size_t i = 0; i < 10000; ++i) {
        const auto id = id_for((i * 7919) % 10000);
        const auto value = static_cast<std::int64_t>(i);
        const auto placed = table.insert(id, value);
        require(placed.second, "new id inserted");
        reference.emplace(id, value);
        order.push_back(id);
        if (i % 97 == 0) {
            require(!table.insert(id, -1).second, "recurring id is not inserted twice");
            require(table.get(placed.first) == value, "recurrence preserves old value");
        }
    }
    require(table.size() == reference.size(), "logical count equals reference");
    require(!table.find("absent"), "absent key stays absent");
    const auto bytes_before_updates = table.file_bytes();
    for (const auto& id : order) {
        const auto found = table.find(id);
        require(found.has_value(), "old id found after many insertions");
        table.set(*found, -reference.at(id) - 1);
        reference.at(id) = -reference.at(id) - 1;
    }
    require(table.file_bytes() == bytes_before_updates, "updates do not append history");
    std::uint64_t expected = 1469598103934665603ULL;
    for (const auto& row : reference) expected = fold(expected, row.first, row.second);
    std::uint64_t actual = 1469598103934665603ULL;
    std::size_t visited = 0;
    table.for_each_sorted([&](const auto& id, auto value) {
        actual = fold(actual, id, value);
        ++visited;
    });
    require(visited == reference.size() && actual == expected, "sorted fold is byte identical");
    expected = actual = 1469598103934665603ULL;
    for (const auto& id : order) expected = fold(expected, id, reference.at(id));
    table.for_each_inserted([&](const auto& id, auto value) {
        actual = fold(actual, id, value);
    });
    require(actual == expected, "first-insertion order and size survive recurrence");
    Table moved(std::move(table));
    require(moved.size() == reference.size() && table.size() == 0, "move transfers ownership");
    require(moved.get(*moved.find(order.front())) == reference.at(order.front()), "move keeps lookup");
    moved.clear();
    require(moved.size() == 0 && !moved.find(order.front()), "reset forgets old ids");
    require(moved.insert("fresh", 7).second, "reset can create a new file");
}

void flat_heap() {
    global_allocation::recording = true;
    {
        Table table;
        for (std::size_t i = 0; i < 10; ++i) table.insert(id_for(i), static_cast<std::int64_t>(i));
        const auto low = global_allocation::live_bytes;
        for (std::size_t i = 10; i < 10000; ++i) table.insert(id_for(i), static_cast<std::int64_t>(i));
        const auto high = global_allocation::live_bytes;
        require(high <= low + 1024, "disk id table retains per-id heap");
    }
    global_allocation::recording = false;
}

// Find this test's unlinked table by its exact length. No production fd seam.
int descriptor(std::uint64_t bytes) {
    const long limit = ::sysconf(_SC_OPEN_MAX);
    const long end = limit > 0 ? std::min(limit, 65536L) : 1024;
    for (int fd = 3; fd < end; ++fd) {
        struct stat status{};
        if (::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) && status.st_nlink == 0
            && status.st_size >= 0 && static_cast<std::uint64_t>(status.st_size) == bytes) {
            return fd;
        }
    }
    throw std::runtime_error("find anonymous table descriptor");
}

void ordered_append_shape() {
    using Offset = Table::Offset;
    // The anonymous file starts with a null byte, then seven link words,
    // the value and the key, packed without padding between records.
    struct Row {
        Offset left, right, parent, next, key_size, height, reserved;
        std::int64_t value;
        char key[8];
    };
    static_assert(sizeof(Row) == 72);
    const auto key = [](std::int64_t i) { return std::to_string(10000000 + i); };
    const auto add = [&](Table& table, int i) {
        require(table.insert(key(i), i).second, "insert distinct shape key");
    };
    const auto shape = [&](const Table& table, int fd) {
        std::vector<Row> rows(table.size());
        const auto bytes = rows.size() * sizeof(Row);
        require(table.file_bytes() == 1 + bytes && ::pread(fd, rows.data(), bytes, 1) == ssize_t(bytes),
                "read complete id tree");
        const auto root = std::find_if(rows.begin(), rows.end(), [](const Row& r) { return !r.parent; });
        require(root != rows.end(), "id tree has a root");
        const Offset start = 1 + (root - rows.begin()) * sizeof(Row);
        // Preorder identifies the root and both subtrees of a strict BST.
        std::vector<std::pair<std::int64_t, Offset>> result;
        std::vector<bool> seen(rows.size());
        const auto walk = [&](auto& self, Offset at, Offset parent,
                              std::int64_t low, std::int64_t high) -> Offset {
            if (!at) return 0;
            const auto i = (at - 1) / sizeof(Row);
            require(i < rows.size() && (at - 1) % sizeof(Row) == 0 && !seen[i],
                    "child link names a distinct record");
            seen[i] = true;
            const auto& row = rows[i];
            require(row.parent == parent, "child points back to its parent");
            require(low < row.value && row.value < high && row.key_size == sizeof row.key
                    && std::string_view(row.key, sizeof row.key) == key(row.value), "ordered id bounds");
            result.emplace_back(row.value, row.height);
            const auto left = self(self, row.left, at, low, row.value);
            const auto right = self(self, row.right, at, row.value, high);
            require(row.height == 1 + std::max(left, right), "height from both child subtrees");
            require(left <= right + 1 && right <= left + 1, "AVL balance");
            return row.height;
        };
        walk(walk, start, 0, -1, 10000);
        require(result.size() == rows.size(), "one root reaches every record");
        require(table.find(key(root->value)) == start, "root key reachable through table search");
        return result;
    };

    Table fast, ordinary;
    // 4,2 drops the increasing stride before the first rebalance. Adding
    // 6 gives the same root 4 and leaves 2,6 as the first ascending turn.
    for (int i : {4, 2, 6}) add(ordinary, i);
    const int reference = descriptor(ordinary.file_bytes());
    int actual = -1;
    for (int i = 1; i <= 1100; ++i) {
        add(fast, 2 * i);
        if (i == 1) actual = descriptor(fast.file_bytes());
        const auto current = shape(fast, actual);
        if (i < 3) continue;
        if (i > 3) add(ordinary, 2 * i);
        require(current == shape(ordinary, reference), "ordered and ordinary tree shape and heights");
    }
    for (int i : {1, 2199, 1023, 3, 1025, 17}) {
        add(fast, i);
        add(ordinary, i);
        require(shape(fast, actual) == shape(ordinary, reference), "mixed insert shape and heights");
    }
}

struct FileLimit {
    struct rlimit previous{};
    using Handler = void (*)(int);
    Handler handler = SIG_ERR;
    FileLimit() {
        require(::getrlimit(RLIMIT_FSIZE, &previous) == 0, "read file-size limit");
        handler = ::signal(SIGXFSZ, SIG_IGN);
        require(handler != SIG_ERR, "ignore file-limit signal");
        auto limit = previous;
        limit.rlim_cur = 0;
        if (::setrlimit(RLIMIT_FSIZE, &limit) != 0) {
            ::signal(SIGXFSZ, handler);
            throw std::runtime_error("set file-size limit");
        }
    }
    ~FileLimit() {
        ::setrlimit(RLIMIT_FSIZE, &previous);
        ::signal(SIGXFSZ, handler);
    }
};

template<class F> void io_failure(F action) {
    bool failed = false;
    try { action(); }
    catch (const std::system_error& error) {
        failed = pineforge::classify_run_failure(error).code
            == pineforge::RunFailureCode::scratch_io_failed
            && !pineforge::classify_run_failure(error).args;
    }
    require(failed, "I/O error must carry scratch_io_failed");
}

void file_ownership_and_failures() {
    Directory directory;
    Table table;
    table.set_directory(directory.path + "/missing");
    io_failure([&] { table.insert("first", 1); });
    require(table.size() == 0, "open failure did not publish an id");
    table.set_directory(directory.path);
    const auto at = table.insert("first", 1).first;
    const int fd = descriptor(table.file_bytes());
    require((::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0, "close on exec");
    require(::lseek(fd, 3, SEEK_SET) == 3, "set unrelated shared cursor");
    require(table.get(at) == 1 && table.find("first") == at, "read exact row");
    require(::lseek(fd, 0, SEEK_CUR) == 3, "reads use pread");
    // A zero file-size limit rejects pwrite on Linux and Darwin, including
    // overwrites in an existing file. Reads remain available for rollback.
    {
        FileLimit limit;
        io_failure([&] { table.set(at, 2); });
    }
    require(table.get(at) == 1, "failed write did not silently alter the value");
    table.clear();
    table.set_directory(directory.path);
    const auto other = table.insert("other", 9).first;
    const int truncated = descriptor(table.file_bytes());
    require(::ftruncate(truncated, 0) == 0, "truncate table to inject short pread");
    io_failure([&] { (void)table.get(other); });
}
} // namespace

int main() {
    try {
        ordered_append_shape();
        insert_find_recur_and_folds();
        flat_heap();
        file_ownership_and_failures();
        std::puts("disk id table: OK");
    } catch (const std::exception& error) {
        global_allocation::recording = false;
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}

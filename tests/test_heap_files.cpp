// SPDX-License-Identifier: Apache-2.0
// A process with a limit for its private memory needs many times as much, and works on: the pages
// of its heap go into files and stay at their addresses. Every value stays right, also beside a
// block of C code that grows afterwards, a byte that changes there makes no more than its own page
// wait for the disk, and a run makes the same trades as without a limit. On a disk with little room
// the heap takes the last of it only when nothing else helps. Where nothing may go, a block that is
// refused ends in std::bad_alloc as before, and never in a signal.
#include <pineforge/detail/heap_files.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <limits>
#include <list>
#include <malloc.h>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>

// A disk with so many bytes for the heap's files, where a scene says a number. Else it is the real one.
std::size_t disk_bytes = 0, disk_used = 0;
extern "C" int statvfs(const char* folder, struct statvfs* disk) noexcept {
    struct statfs found{};
    if (::statfs(folder, &found) != 0) return -1;
    *disk = {};
    disk->f_bsize = static_cast<unsigned long>(found.f_bsize);
    disk->f_blocks = found.f_blocks;
    disk->f_frsize = disk_bytes ? 1 : static_cast<unsigned long>(found.f_frsize);
    disk->f_bavail = disk_bytes ? disk_bytes - disk_used : found.f_bavail;
    return 0;
}
extern "C" int posix_fallocate(int file, off_t from, off_t bytes) {
    const auto more = static_cast<std::size_t>(bytes);
    if (disk_bytes && more > disk_bytes - disk_used) return ENOSPC;
    // A system without that call gives the file its size alone.
    if (::fallocate(file, 0, from, bytes) != 0 && (errno != EOPNOTSUPP || ::ftruncate(file, from + bytes) != 0))
        return errno;
    disk_used += more;
    return 0;
}

namespace {
using namespace pineforge;
using detail::HeapFiles;
constexpr std::size_t mib = std::size_t{1} << 20;
// The room of every limit here.
constexpr std::size_t room = 24 * mib;

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

// The private memory of this process, as the system counts it for the limit.
std::size_t private_bytes() {
    std::ifstream status("/proc/self/status");
    for (std::string word; status >> word;) {
        std::size_t kib = 0;
        if (word == "VmData:" && status >> kib) return kib * 1024;
    }
    throw std::runtime_error("NOT COMPARED: the system does not say what this process has");
}

// One limit of the system, while it stands.
class Limit {
    const int resource_;
    struct rlimit former_{};
public:
    Limit(int resource, std::size_t bytes) : resource_(resource) {
        require(::getrlimit(resource_, &former_) == 0, "NOT COMPARED: no limit of the system");
        auto now = former_;
        now.rlim_cur = bytes;
        require(::setrlimit(resource_, &now) == 0, "NOT COMPARED: the system sets no limit");
    }
    Limit(const Limit&) = delete;
    Limit& operator=(const Limit&) = delete;
    ~Limit() { ::setrlimit(resource_, &former_); }
};

// A variable of the environment, while it stands. The folder is asked for again with it.
class Setting {
    const char* const name_;
public:
    Setting(const char* name, const char* value) : name_(name) {
        ::setenv(name_, value, 1);
        HeapFiles::place("");
    }
    Setting(const Setting&) = delete;
    Setting& operator=(const Setting&) = delete;
    ~Setting() {
        ::unsetenv(name_);
        HeapFiles::place("");
    }
};

// Long arrays, long texts and small blocks between them, and one block that is larger than all
// the room. They are written once more, a part of them is freed, and others take the place.
void values_stay_right() {
    constexpr int count = 160;
    constexpr std::size_t numbers = 50'000, letters = 100'000;
    const Limit limit(RLIMIT_DATA, private_bytes() + room);
    const HeapFiles::Run run("");
    const auto before = HeapFiles::moved().bytes;
    std::vector<std::vector<double>> arrays;
    std::vector<std::string> texts;
    std::list<std::array<int, 6>> small;
    const auto letter = [](int i) { return static_cast<char>('a' + i % 26); };
    const auto make = [&](int i) {
        for (int k = 0; k < 1000; ++k) small.push_back({i, k, i + k, i - k, k - i, -i});
        return std::vector<double>(numbers, i + .5);
    };
    for (int i = 0; i < count; ++i) {
        arrays.push_back(make(i));
        texts.emplace_back(letters, letter(i));
    }
    std::vector<double> large(8 * mib); // 64 MiB
    for (std::size_t i = 0; i < large.size(); ++i) large[i] = static_cast<double>(i);
    for (int i = 0; i < count; i += 2) arrays[i] = {};
    for (int i = 0; i < count; i += 2) arrays[i] = make(i);
    for (auto& array : arrays) for (auto& number : array) number += 1;

    std::size_t wrong = 0;
    for (int i = count; i-- > 0;) {
        wrong += arrays[i].size() != numbers || texts[i].size() != letters;
        for (const double number : arrays[i]) wrong += number != i + 1.5;
        for (const char one : texts[i]) wrong += one != letter(i);
    }
    for (std::size_t i = large.size(); i-- > 0;) wrong += large[i] != static_cast<double>(i);
    for (const auto& [i, k, sum, one, other, minus] : small)
        wrong += sum != i + k || one != i - k || other != k - i || minus != -i;
    const auto gone = HeapFiles::moved().bytes - before;
    std::cout << gone / mib << " MiB went to files, " << wrong << " values are wrong\n";
    require(wrong == 0, "FAIL: a value is not what was written there");
    require(gone >= 100 * mib, "NOT COMPARED: next to nothing went to files");
}

// realloc() stretches the pages of a large block. In a file the next pages are another block's.
void blocks_of_c_code_grow() {
    constexpr int count = 8;
    const Limit limit(RLIMIT_DATA, private_bytes() + room);
    std::array<char*, count> blocks{};
    for (int i = 0; i < count; ++i) {
        blocks[i] = static_cast<char*>(std::malloc(mib));
        require(blocks[i] != nullptr, "NOT COMPARED: no room for a block");
        std::memset(blocks[i], 'a' + i, mib);
    }
    const auto before = HeapFiles::moved().bytes;
    require(HeapFiles::make_room() && HeapFiles::moved().bytes - before >= count * mib,
            "FAIL: the blocks did not go to files");
    for (int i = 0; i < count; ++i) {
        auto* const grown = static_cast<char*>(std::realloc(blocks[i], 2 * mib));
        require(grown != nullptr, "FAIL: a block cannot grow behind the move");
        blocks[i] = grown;
        std::memset(grown + mib, 'A' + i, mib);
    }
    std::size_t wrong = 0;
    for (int i = 0; i < count; ++i) {
        for (std::size_t at = 0; at < 2 * mib; ++at) wrong += blocks[i][at] != (at < mib ? 'a' : 'A') + i;
        std::free(blocks[i]);
    }
    require(wrong == 0, "FAIL: a block that grew has written into another one");
}

// What this process has mapped of the heap's files and the disk doesn't have yet, as the system counts it. A page
// counts there when the larger one that it belongs to in the system's memory waits.
std::size_t waiting_bytes() {
    std::ifstream maps("/proc/self/smaps");
    std::size_t kib = 0;
    bool ours = false;
    for (std::string line; std::getline(maps, line);) {
        // Each mapping begins with its address, and the lines below it begin with a capital letter.
        if (line[0] < 'A' || line[0] > 'Z') ours = line.find("/pineforge-heap-") != line.npos;
        else if (ours && (line.rfind("Shared_Dirty:", 0) == 0 || line.rfind("Private_Dirty:", 0) == 0))
            kib += std::stoul(line.substr(line.find(':') + 1));
    }
    return kib * 1024;
}

// The system can't take back a page that waits for the disk. When all that went there in one step waited behind one
// byte, a few bytes would fill a small container.
void only_changed_pages_wait() {
    constexpr int count = 16;
    const auto page = static_cast<std::size_t>(::getpagesize());
    const Limit limit(RLIMIT_DATA, private_bytes() + room);
    std::vector<std::unique_ptr<char[]>> blocks;
    for (int i = 0; i < count; ++i) {
        blocks.emplace_back(new char[mib]);
        std::memset(blocks.back().get(), 'x', mib);
    }
    require(HeapFiles::make_room() && HeapFiles::moved().bytes >= count * mib,
            "NOT COMPARED: the blocks did not go to files");
    // Only pages that the process has looked at are mapped, and only those are counted.
    std::size_t wrong = 0;
    for (const auto& block : blocks) {
        const volatile char* const bytes = block.get();
        for (std::size_t at = 0; at < mib; at += page) wrong += bytes[at] != 'x';
    }
    require(wrong == 0, "FAIL: a value is not what was written there");
    // Far apart, so in two steps.
    for (char* const block : {blocks.front().get(), blocks.back().get()})
        static_cast<volatile char*>(block)[mib / 2] = 'y';
    const auto waiting = waiting_bytes();
    std::cout << "2 bytes changed in " << HeapFiles::moved().bytes / mib << " MiB of files, " << waiting / 1024
              << " KiB wait for the disk\n";
    require(waiting >= 2 * page, "NOT COMPARED: the system does not count the two pages");
    // Beside them a few pages of the heap that this scene itself writes to.
    require(waiting <= 64 * page, "FAIL: more waits for the disk than what has changed");
}

// From here on the disk has so many bytes. The folder is known already, and looking for it takes none of them.
void on_a_disk_of(std::size_t bytes) {
    require(HeapFiles::possible(""), "NOT COMPARED: no folder for work files lies on a disk here");
    disk_used = 0;
    disk_bytes = bytes;
}
// So many blocks of 1 MiB, each full of one letter.
std::vector<std::unique_ptr<char[]>> filled(int count) {
    std::vector<std::unique_ptr<char[]>> blocks;
    for (int i = 0; i < count; ++i) {
        blocks.emplace_back(new char[mib]);
        std::memset(blocks.back().get(), 'a' + i % 26, mib);
    }
    return blocks;
}

// The work files of a run and its report lie on the same disk, and on a full one the run ends. So a move leaves the
// last 64 MiB alone while it brings enough without them, and then takes only what is wanted. A block that needs more
// gets it: this one is larger than what the disk has left, so the heap has to make way for it.
void the_last_room_of_a_disk_goes_last() {
    on_a_disk_of(80 * mib);
    const Limit limit(RLIMIT_DATA, private_bytes() + 64 * mib);
    const auto blocks = filled(49);
    const auto move = [] {
        const auto before = HeapFiles::moved().bytes;
        require(HeapFiles::make_room(), "NOT COMPARED: the heap does not go to files");
        return HeapFiles::moved().bytes - before;
    };
    const auto first = move();
    std::cout << first / mib << " MiB went to a disk with room for 80\n";
    require(first >= 8 * mib && first <= 20 * mib, "FAIL: the heap takes the last room of a disk that others need");
    const auto second = move();
    std::cout << second / mib << " MiB more went there when they were wanted\n";
    require(second >= 8 * mib && second <= 12 * mib, "FAIL: a move takes more of the last room than it needs");
    std::unique_ptr<char[]> large(new (std::nothrow) char[60 * mib]);
    require(large != nullptr, "FAIL: a block is refused although the heap can still make way for it");
    std::memset(large.get(), 'x', 60 * mib);
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < blocks.size(); ++i)
        for (std::size_t at = 0; at < mib; ++at) wrong += blocks[i][at] != static_cast<char>('a' + i % 26);
    for (std::size_t at = 0; at < 60 * mib; ++at) wrong += large[at] != 'x';
    require(wrong == 0, "FAIL: a value is not what was written there");
}

// The heap can hold more in one piece than the user's number for the work files has left. In small steps it uses that
// number to its end all the same, and no more.
void small_steps_use_up_the_number_for_the_disk() {
    const Setting files("PINEFORGE_WORK_FILE_LIMIT_BYTES", "41943040"); // 40 MiB
    on_a_disk_of(72 * mib);
    const Limit limit(RLIMIT_DATA, private_bytes() + 64 * mib);
    std::list<std::array<char, 1000>> blocks; // each takes 1 KiB of the heap
    try {
        while (blocks.size() < 128 * 1024) blocks.emplace_back().fill('x');
    } catch (const std::bad_alloc&) {}
    const auto found = blocks.size() * 1024;
    const auto gone = HeapFiles::moved().bytes;
    blocks.clear(); // the words below need memory, too
    std::cout << "small blocks have found " << found / mib << " MiB, " << gone / mib << " of them in files\n";
    require(found >= 96 * mib, "FAIL: the heap stops although the user's number has room");
    require(gone <= 40 * mib, "FAIL: the heap takes more than the user's number");
}

// C code asks malloc by itself and never comes here, so all the room that prepare() is asked for has to be there.
void c_code_finds_the_room_that_was_named() {
    const Limit limit(RLIMIT_DATA, private_bytes() + 64 * mib);
    const HeapFiles::Run run("");
    on_a_disk_of(72 * mib);
    const auto blocks = filled(49);
    HeapFiles::prepare(40 * mib);
    void* const volatile block = std::malloc(40 * mib);
    const bool found = block != nullptr;
    std::free(block);
    require(found && blocks.back()[mib - 1] == 'a' + 48 % 26, "FAIL: C code finds less room than was asked for");
}

// Asks for more than twice the room, and says whether that was refused.
bool refused() {
    const Limit limit(RLIMIT_DATA, private_bytes() + room);
    const HeapFiles::Run run("");
    std::vector<std::unique_ptr<char[]>> blocks;
    blocks.reserve(64);
    try {
        while (blocks.size() < 64) {
            blocks.emplace_back(new char[mib]);
            std::memset(blocks.back().get(), 'x', mib);
        }
    } catch (const std::bad_alloc&) {
        return true;
    }
    return false;
}

void only_where_it_may() {
    require(!refused(), "FAIL: the heap does not go to files");
    // While pages move, no other thread may write.
    {
        std::mutex mutex;
        std::condition_variable changed;
        bool done = false;
        std::thread other([&] {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [&] { return done; });
        });
        const bool stopped = refused();
        {
            const std::lock_guard<std::mutex> lock(mutex);
            done = true;
        }
        changed.notify_one();
        other.join();
        require(stopped, "FAIL: the heap moved beside another thread");
    }
    for (const auto& [name, value] : {std::pair{"PINEFORGE_WORK_FILES", "memory"},
                                      std::pair{"PINEFORGE_HEAP_FILES", "off"},
                                      std::pair{"PF_RUN_QUOTA_MODE", "managed"},
                                      std::pair{"PF_SCRATCH_ARENA_FD", "5"}}) {
        const Setting setting(name, value);
        require(refused(), std::string("FAIL: the heap moved with ") + name + "=" + value);
    }
    // The user's limit for work files holds for these files. A number that a program worked out does not.
    {
        const Setting files("PINEFORGE_WORK_FILE_LIMIT_BYTES", "8388608");
        require(refused(), "FAIL: the heap took more than the limit for work files");
        const Setting counted("PINEFORGE_HEAP_FILES", "on");
        require(!refused(), "FAIL: a number that nobody set stops the run");
    }
    // The system refuses each file, with a signal that ends a process which does not expect it.
    {
        const Limit size(RLIMIT_FSIZE, mib / 2);
        HeapFiles::place("");
        require(refused(), "FAIL: the heap went into files that the system refuses");
    }
    HeapFiles::place("");
    require(!refused(), "FAIL: the heap does not go to files again");
}

// Nobody has asked for a limit that the program sets for itself. Where nothing can move, it goes away.
void an_own_limit_ends_nothing() {
    struct rlimit former{}, now{};
    require(::getrlimit(RLIMIT_DATA, &former) == 0, "NOT COMPARED: no limit of the system");
    HeapFiles::own_limit(former.rlim_cur);
    require(!refused() && !HeapFiles::lifted(), "FAIL: the limit goes away though the heap can go to files");
    const Setting setting("PINEFORGE_HEAP_FILES", "off");
    const Limit limit(RLIMIT_DATA, private_bytes() + room);
    const std::vector<char> large(3 * room, 'x');
    // Read, because a compiler may leave out a block that nobody reads.
    const char last = static_cast<const volatile char*>(large.data())[large.size() - 1];
    require(last == 'x', "FAIL: a value is not what was written there");
    require(::getrlimit(RLIMIT_DATA, &now) == 0 && HeapFiles::lifted() && now.rlim_cur == former.rlim_cur,
            "FAIL: the former limit is not back");
}

// The caller of a run gets room for its own code behind it. Under a limit that it has set for itself it needs
// next to none, and what has room stays in memory.
void only_a_limit_of_others_moves_at_the_end() {
    const auto moves = [] {
        const std::vector<char> kept(8 * mib, 'x');
        const Limit limit(RLIMIT_DATA, private_bytes() + 8 * mib);
        const auto before = HeapFiles::moved().times;
        { const HeapFiles::Run run(""); }
        const char last = static_cast<const volatile char*>(kept.data())[kept.size() - 1];
        require(last == 'x', "FAIL: a value is not what was written there");
        return HeapFiles::moved().times - before;
    };
    require(moves() == 1, "NOT COMPARED: a run does not make room for its caller");
    HeapFiles::own_limit(RLIM_INFINITY);
    require(moves() == 0, "FAIL: memory goes to files behind a run that had room");
}

// A host in C or in Python asks and reads the same.
void c_functions_say_the_same() {
    std::uint64_t bytes = 1, moves = 1;
    int lifted = 1;
    require(pf_heap_files_v1("", &bytes, &moves, &lifted) == 1 && !bytes && !moves && !lifted,
            "FAIL: before the first move");
    require(!refused() && pf_heap_files_v1(nullptr, &bytes, &moves, &lifted) == 0 && moves && !lifted
                && bytes == HeapFiles::moved().bytes && moves == HeapFiles::moved().times,
            "FAIL: the numbers behind a move");
    struct rlimit former{};
    require(::getrlimit(RLIMIT_DATA, &former) == 0, "NOT COMPARED: no limit of the system");
    const Setting setting("PINEFORGE_HEAP_FILES", "off");
    require(pf_heap_files_v1("", nullptr, nullptr, nullptr) == 0, "FAIL: nothing may go to files");
    pf_heap_files_own_limit_v1(former.rlim_cur);
    require(!refused() && pf_heap_files_v1(nullptr, nullptr, nullptr, &lifted) == 0 && lifted == 1,
            "FAIL: the program's own limit stays");
}

// Keeps a copy of a long array and texts of many sizes from every bar, and reads the hour in more zones than
// the engine remembers. It trades by a number in an old array and by all hours so far.
struct Keeper final : source::PineStrategyHost {
    static constexpr std::size_t numbers = 4'000;
    static constexpr std::array zones{"Asia/Tokyo", "America/New_York", "Europe/London", "Australia/Sydney",
                                      "Asia/Kolkata", "America/Sao_Paulo", "Africa/Cairo", "Pacific/Auckland",
                                      "America/Chicago", "Europe/Moscow"};
    std::vector<std::vector<double>> past;
    std::list<std::string> texts;
    long hours = 0;

    Keeper() {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(.25);
    }
    void on_source_bar(const Bar& bar) override {
        std::vector<double> now(numbers);
        for (std::size_t i = 0; i < numbers; ++i) now[i] = bar.close + static_cast<double>(i % 7);
        past.push_back(now);
        const auto bars = past.size();
        // The C library reads each zone anew here, and the texts take what it gives back.
        for (std::size_t i = 0; i < zones.size(); ++i) {
            hours += static_cast<long>(i + 1) * pine_hour(bar.timestamp, zones[i]);
            texts.emplace_back(16 + (bars * zones.size() + i) * 16 % 2'000, 'x');
        }
        const auto& old = past[bars * 5 / 7 * (bars % 2) + bars / 3 * (bars % 2 == 0)];
        const double none = std::numeric_limits<double>::quiet_NaN();
        const double quantity = 1 + old[bars % numbers] - 100 + static_cast<double>(hours % 50);
        if (bars % 4 == 1) strategy_entry("L", true, none, none, quantity);
        if (bars % 4 == 3) strategy_close_all();
    }
};

using Row = std::tuple<std::int64_t, std::int64_t, double, double, double, double, bool>;

// The trades of a run over 3,000 bars, whose copies and texts take 120 MiB.
std::vector<Row> trades() {
    constexpr int length = 3'000;
    std::vector<Bar> bars;
    for (int i = 0; i < length; ++i) {
        const double price = 100 + i * 37 % 50;
        bars.push_back({price, price + 1, price - 1, price, 1, INT64_C(1704067200000) + i * INT64_C(60000)});
    }
    Keeper host;
    host.run(bars.data(), length, "1", "1");
    require(!host.last_run_status(), "FAIL: the run ends early: " + host.last_error());
    std::vector<Row> rows;
    for (int i = 0; i < host.trade_count(); ++i) {
        const auto one = host.get_trade(i);
        rows.emplace_back(one.entry_time, one.exit_time, one.entry_price, one.exit_price, one.qty, one.pnl,
                          one.is_long);
    }
    return rows;
}

// The run with the limit goes first. Behind the other one all of it would find room on the heap.
void trades_the_same(std::size_t bytes, std::uint64_t least_moves) {
    std::vector<Row> found;
    {
        const Limit limit(RLIMIT_DATA, private_bytes() + bytes);
        found = trades();
    }
    const auto gone = HeapFiles::moved();
    const auto expected = trades();
    std::cout << expected.size() << " trades with " << bytes / mib << " MiB of room, " << gone.bytes / mib
              << " MiB of the run went to files in " << gone.times << " moves\n";
    require(found == expected, "FAIL: a run with a limit trades in another way");
    require(expected.size() > 500 && gone.bytes >= 32 * mib && gone.times >= least_moves,
            "NOT COMPARED: next to nothing of the run went to files");
}
void a_run_trades_the_same() { trades_the_same(room, 3); }
// Now malloc refuses all the time, also in the middle of what the C library reads.
void a_run_without_room_trades_the_same() { trades_the_same(mib, 20); }

// Each scene has a process of its own. A heap that is in files stays there, and the next scene would find
// room in it.
bool alone(void (*scene)()) {
    const auto child = ::fork();
    if (child == 0) {
        try {
            scene();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            std::exit(1);
        }
        std::exit(0);
    }
    int end = 0;
    require(child > 0 && ::waitpid(child, &end, 0) == child, "NOT COMPARED: no process for a scene");
    if (WIFSIGNALED(end)) std::cerr << "FAIL: a scene ended by signal " << WTERMSIG(end) << '\n';
    return WIFEXITED(end) && WEXITSTATUS(end) == 0;
}
} // namespace

int main() try {
    // As the programs set it that hold a run to a limit.
    ::mallopt(M_ARENA_MAX, 1);
    ::mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    ::mallopt(M_TRIM_THRESHOLD, 128 * 1024);
    require(HeapFiles::possible(""), "NOT COMPARED: no folder for work files lies on a disk here");
    bool good = true;
    for (const auto scene : {values_stay_right, blocks_of_c_code_grow, only_changed_pages_wait,
                             the_last_room_of_a_disk_goes_last, small_steps_use_up_the_number_for_the_disk,
                             c_code_finds_the_room_that_was_named, only_where_it_may, an_own_limit_ends_nothing,
                             only_a_limit_of_others_moves_at_the_end, c_functions_say_the_same,
                             a_run_trades_the_same, a_run_without_room_trades_the_same})
        good &= alone(scene);
    return good ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

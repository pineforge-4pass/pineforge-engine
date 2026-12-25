// SPDX-License-Identifier: Apache-2.0
// In a container with a memory limit the pages that a run adds to its files go to the disk before more than
// an eighth of the room beside the programs waits for it. Pages that it changes again and again stay until
// half of it waits, and in a large room all pages do. Where there is much room, or no limit, nobody is asked.
// But for the first time the memory of the container is looked at only while little waits in the machine,
// because the system would hold the run by what it sees then. This test stands for the system: it writes the
// files in which a machine and a container show their memory, and it takes the calls that send pages to a disk.
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/waiting_pages.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
// The file system that every file is on, the error that each call gives, and the calls.
constexpr long usual_disk = 0xef53, layers = 0x794c7630, memory = 0x01021994;
long place = usual_disk, numbers_from = usual_disk; // the second one for the numbers of the machine
int range_error = 0, file_error = 0;
int ranges = 0, files = 0;
int sums = 0; // questions what the program has made wait
// What has happened in which order: s for pages that go, S when the writer waits for these too, and l
// for a look at the memory of the container.
std::array<char, 4096> order{};
std::size_t happened = 0;
std::function<void()> meanwhile; // is done once while a writer waits for the disk
std::function<void()> written;   // the disk has all that went

void note(char what) {
    if (happened < order.size()) order[happened++] = what;
}
int answer(int error) {
    if (!error) return 0;
    errno = error;
    return -1;
}
} // namespace

extern "C" int __wrap_sync_file_range(int, off64_t, off64_t, unsigned int how) {
    ++ranges;
    constexpr unsigned usual = SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE;
    note(how == usual ? 's' : how == (usual | SYNC_FILE_RANGE_WAIT_AFTER) ? 'S' : '?');
    if (const auto what = std::exchange(meanwhile, nullptr)) what();
    if ((how & SYNC_FILE_RANGE_WAIT_AFTER) && written) written();
    return answer(range_error);
}
extern "C" int __wrap_fdatasync(int) {
    ++files;
    note('S');
    if (written) written();
    return answer(file_error);
}
extern "C" int __wrap_fstatfs(int, struct statfs* out) {
    *out = {};
    out->f_type = place;
    return 0;
}
extern "C" int __real_statfs(const char*, struct statfs*);
extern "C" int __wrap_statfs(const char* path, struct statfs* out) {
    const int result = __real_statfs(path, out);
    if (std::string_view(path).find("/meminfo") != std::string_view::npos) out->f_type = numbers_from;
    return result;
}
extern "C" int __real_open(const char*, int, ...);
extern "C" int __wrap_open(const char* path, int flags, ...) {
    mode_t mode = 0;
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list more;
        va_start(more, flags);
        mode = va_arg(more, mode_t);
        va_end(more);
    }
    const std::string_view name = path;
    const auto ends = [&name](std::string_view end) {
        return name.size() > end.size() && name.substr(name.size() - end.size()) == end;
    };
    if (ends("/memory.stat")) note('l');
    sums += ends("/io");
    return __real_open(path, flags, mode);
}

namespace {
using pineforge::detail::Live;
using pineforge::detail::LiveMemory;
using pineforge::detail::ScratchFile;
using pineforge::detail::ScratchRun;
using pineforge::detail::WaitingPages;

constexpr std::uint64_t mib = std::uint64_t{1} << 20, piece = 64 * 1024;

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

// A folder like the ones in which the system shows a container and a program.
struct System {
    std::string root = "/tmp/pineforge-container-XXXXXX";

    System() {
        require(::mkdtemp(root.data()) && !::mkdir((root + "/memory").c_str(), 0700), "NOT COMPARED: no folder");
        place = usual_disk;
        range_error = file_error = 0;
        forget();
        machine(0);
        written = [this] { machine(0); };
    }
    ~System() {
        written = nullptr;
        for (const char* name : {"/memory.max", "/memory.stat", "/memory/memory.limit_in_bytes", "/memory/memory.stat",
                                 "/io", "/status", "/meminfo"})
            ::unlink((root + name).c_str());
        ::rmdir((root + "/memory").c_str());
        ::rmdir(root.c_str());
    }
    System(const System&) = delete;
    System& operator=(const System&) = delete;

    static void forget() {
        ranges = files = sums = 0;
        happened = 0;
    }
    void write(const char* name, const std::string& text) const {
        std::ofstream file(root + name);
        file << text << std::flush;
        require(bool(file), "NOT COMPARED: cannot write " + root + name);
    }
    void set(std::uint64_t limit, std::uint64_t programs) const {
        write("/memory.max", std::to_string(limit) + "\n");
        write("/memory.stat", "anon " + std::to_string(programs) + "\nfile 1\nkernel 0\nshmem 0\nfile_dirty "
              + std::to_string(limit) + "\nfile_writeback 0\ninactive_anon 1\n");
    }
    // What waits for a disk in the whole machine.
    void machine(std::uint64_t bytes) const {
        write("/meminfo", "MemTotal:       99999999 kB\nDirty:          " + std::to_string(bytes / 2048)
              + " kB\nWriteback:      " + std::to_string(bytes / 2048) + " kB\nWritebackTmp:   99999999 kB\n");
    }
    // What the program has made wait since it began.
    void made(std::uint64_t bytes) const {
        write("/io", "rchar: 1\nwchar: 2\nwrite_bytes: " + std::to_string(bytes) + "\ncancelled_write_bytes: 3\n");
    }
    // What the program has itself.
    void program(std::uint64_t bytes) const {
        write("/status", "Name:\ttest\nVmRSS:\t  999999 kB\nRssAnon:\t" + std::to_string(bytes / 1024)
              + " kB\nRssFile:\t  999999 kB\nRssShmem:\t       0 kB\n");
    }
};

// Another thread does this while the next writer waits for the disk.
struct Meanwhile {
    std::future<void> done;
    bool ready = false; // before the disk was

    explicit Meanwhile(std::function<void()> what) {
        meanwhile = [this, what = std::move(what)] {
            done = std::async(std::launch::async, what);
            ready = done.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        };
    }
    ~Meanwhile() { meanwhile = nullptr; }
    Meanwhile(const Meanwhile&) = delete;
    Meanwhile& operator=(const Meanwhile&) = delete;
};

struct File {
    std::FILE* file = std::tmpfile();
    File() { require(file != nullptr, "NOT COMPARED: no file"); }
    ~File() { std::fclose(file); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    int number() const { return ::fileno(file); }
};

struct Calls {
    int ranges, files;
    bool operator==(const Calls& other) const { return ranges == other.ranges && files == other.files; }
};
// The calls that so many bytes take, written in small pieces.
Calls calls(WaitingPages& pages, const File& file, std::uint64_t bytes) {
    System::forget();
    for (std::uint64_t done = 0; done < bytes; done += piece)
        require(pages.wrote(file.number(), piece) == 0, "FAIL: an error that no call has given");
    return {ranges, files};
}

void compare(const char* name, Calls seen, Calls wanted) {
    const std::string events(order.data(), happened);
    std::cout << name << ": " << seen.ranges << " calls for the pages, " << seen.files << " for the file, " << events
              << '\n';
    require(seen == wanted, std::string("FAIL: ") + name + ": " + std::to_string(wanted.ranges) + " and "
                                + std::to_string(wanted.files) + " expected");
    require(events.find('?') == events.npos,
            std::string("FAIL: ") + name + ": the writer doesn't wait for what went the time before");
    require(events.empty() || events.back() == 'l',
            std::string("FAIL: ") + name + ": nobody looks behind the last pages, so an old sum holds the run");
}

// 64 MiB beside the programs: after the first MiB the file goes to the disk each time that 4 MiB were
// written. The system says all the time that everything waits, and nobody asks for that.
void little_room() {
    const System system;
    system.set(89 * mib, 25 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    require(!happened, "FAIL: a look before the first page");
    const File file;
    compare("little room", calls(pages, file, 40 * mib), {10, 0});
    place = layers; // the first call does nothing there
    compare("a container's own folder", calls(pages, file, 40 * mib), {0, 10});
    place = memory;
    compare("a file in memory", calls(pages, file, 40 * mib), {0, 0});
    place = usual_disk;
    range_error = ENOSYS;
    compare("a system without the first call", calls(pages, file, 40 * mib), {10, 10});
    range_error = 0;
    // A file that is closed by now is left alone.
    {
        const File gone;
        require(pages.wrote(gone.number(), mib - piece) == 0, "FAIL: an error that no call has given");
    }
    compare("beside a file that is closed", calls(pages, file, piece), {1, 0});
}

// The writer waits for what went the time before, also where nobody has written to that file since.
void two_files() {
    const System system;
    system.set(89 * mib, 25 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File one, other;
    compare("one file", calls(pages, one, mib), {1, 0});
    compare("another one behind it", calls(pages, other, 4 * mib), {2, 0});
    compare("the other one alone", calls(pages, other, 4 * mib), {1, 0});
}

// Nobody waits where there is much room, and more files than are known at once are no reason either. Much
// can wait there, so nobody looks at the container a second time.
void much_room() {
    const System system;
    system.set(512 * mib, 24 * mib);
    system.program(24 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    require(pages.limited(), "NOT COMPARED: this machine has less than 512 MiB");
    std::vector<std::unique_ptr<File>> open;
    for (std::size_t i = 0; i <= WaitingPages::most_files; ++i) open.push_back(std::make_unique<File>());
    System::forget();
    for (int round = 0; round < 6; ++round)
        for (const auto& file : open)
            require(pages.wrote(file->number(), mib) == 0, "FAIL: an error that no call has given");
    compare("much room", {ranges, files}, {0, 0});
    require(happened == 1, "FAIL: the container is looked at while much can wait");
}

// The program itself is asked there whether it has grown. Once it has, its room is a small one.
void a_program_that_grows() {
    const System system;
    system.set(512 * mib, 24 * mib);
    system.program(24 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file;
    compare("a small program", calls(pages, file, mib), {0, 0});
    compare("nearly half of its room", calls(pages, file, 243 * mib), {0, 0});
    system.set(512 * mib, 400 * mib);
    system.program(400 * mib);
    compare("the program has grown", calls(pages, file, mib), {1, 0});
    compare("a sixteenth of its room", calls(pages, file, 7 * mib), {1, 0});
}

// The room at the first look decides. A large one holds more than most runs write, so everything stays until half
// of it waits, also when the program has grown: much has gathered by then, and the system would hold the writer
// until most of that is on the disk. In a room of the same size at the first look the pages go in steps from the
// beginning.
void large_room() {
    const System system;
    const auto pages_of = [&](std::uint64_t programs) {
        system.set(512 * mib, programs);
        system.program(programs);
        return std::make_unique<WaitingPages>(system.root.c_str(), system.root.c_str(), system.root.c_str());
    };
    const File file, other;
    const auto large = pages_of(24 * mib);
    compare("100 MiB in a large room", calls(*large, file, 100 * mib), {0, 0});
    system.program(272 * mib); // so 240 are left, and it hears of that when it has slept
    ::usleep(50'000);
    compare("20 MiB more", calls(*large, file, 20 * mib), {0, 0});
    compare("half of what is left", calls(*large, file, 16 * mib), {1, 0});
    require(std::string_view(order.data(), happened).find('S') != std::string_view::npos,
            "FAIL: the run goes on before the disk has these pages");
    const auto smaller = pages_of(272 * mib);
    compare("40 MiB in a room of 240", calls(*smaller, other, 40 * mib), {3, 0});
}

// The rows of a table are changed in its file at every bar, and each time that they go to the disk is one
// more. So they stay while less than half of the room waits. Then they go, and the run waits for them. What
// went without a wait counts until the disk has it.
void changed_rows() {
    const System system;
    system.set(89 * mib, 25 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file;
    system.made(mib);
    compare("the first MiB", calls(pages, file, mib), {1, 0});
    const auto bars = [&](std::uint64_t made) {
        system.made(made);
        System::forget();
        ::usleep(2'000); // the system is asked once in a millisecond
        for (int bar = 0; bar < 50; ++bar) pages.changed(file.number(), 48 * mib);
        require(sums < 25, "FAIL: the system is asked at every bar");
        return Calls{ranges, files};
    };
    compare("30 MiB of changed rows", bars(31 * mib), {0, 0});
    system.machine(40 * mib);
    compare("one MiB more", bars(32 * mib), {1, 0});
    require(std::string_view(order.data(), happened).find('S') != std::string_view::npos,
            "FAIL: the run goes on before the disk has its rows");
    compare("no more of them", bars(32 * mib), {0, 0});
    // What is written would take the rows along, so it stays with them. A few rows don't matter.
    system.made(52 * mib);
    compare("4 MiB written beside 16 MiB of changed rows", calls(pages, file, 4 * mib), {0, 0});
    compare("11 MiB of changed rows", bars(63 * mib), {0, 0});
    system.machine(32 * mib);
    compare("one MiB more, so half of the room", bars(64 * mib), {1, 0});
    pages.changed(file.number(), 2 * mib);
    compare("4 MiB written beside a small table", calls(pages, file, 4 * mib), {1, 0});
}

// A page that the run has written before would go each time that it is changed, so it stays as well. What the
// run only adds goes early. Its stores lie side by side in one file.
void pages_that_are_changed() {
    const System system;
    system.set(89 * mib, 25 * mib);
    system.made(mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file;
    require(::ftruncate(file.number(), off_t{2} << 30) == 0, "NOT COMPARED: no file with a hole");
    const auto write = [&](std::uint64_t bytes) {
        System::forget();
        for (std::uint64_t end = piece; end <= bytes / 2; end += piece)
            for (const auto store : {std::uint64_t{0}, std::uint64_t{1} << 30})
                require(pages.wrote(file.number(), piece, store + end) == 0, "FAIL: an error that no call has given");
        return Calls{ranges, files};
    };
    compare("two stores that grow", write(17 * mib), {5, 0});
    compare("the same pages once more", write(17 * mib), {0, 0});
    // The system has written pages by itself, and changed again they are in the program's own count twice. The
    // container isn't asked for that, because it would hold the run by its answer.
    system.made(33 * mib);
    system.machine(20 * mib);
    compare("32 MiB by that count, and 20 that wait", write(8 * mib), {0, 0});
    require(!happened, "FAIL: the container is asked while much waits");
    system.made(45 * mib);
    system.machine(32 * mib);
    compare("half of the room waits", write(4 * mib), {1, 0});
    require(std::string_view(order.data(), happened).find('S') != std::string_view::npos,
            "FAIL: the run goes on before the disk has these pages");
}

// A run that changes rows goes on while another one waits for the disk.
void beside_one_who_waits() {
    const System system;
    system.set(89 * mib, 25 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file, table;
    Meanwhile other([&] { pages.changed(table.number(), 48 * mib); });
    compare("one file", calls(pages, file, mib), {1, 0});
    require(other.ready, "FAIL: a run waits at the end of its bar for the pages of another one");
}

// The system holds a writer by the last sum that it has made. When the program has slept, somebody looks
// once, so that the sum is a new one, and nothing goes for that.
void a_program_that_was_held() {
    const System system;
    system.set(89 * mib, 25 * mib);
    system.program(25 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file;
    compare("one file", calls(pages, file, mib), {1, 0});
    const auto sleep = [&](std::uint64_t waits) {
        system.machine(waits);
        ::usleep(50'000);
        System::forget();
        require(pages.wrote(file.number(), 1) == 0, "FAIL: an error that no call has given");
        return std::string(order.data(), happened);
    };
    require(sleep(6 * mib) == "l", "FAIL: nobody looks when the program has slept");
    // While more than a tenth of the room can wait, a look would tell the system just that.
    require(sleep(7 * mib).empty(), "FAIL: somebody looks while much can wait, and the system holds the run for it");
    require(sleep(6 * mib) == "l", "FAIL: nobody looks when little waits again");
}

// Only the container knows what the others in it have. So somebody looks once in any case, and while nobody
// looks they count with what they had then, beside what the program has now.
void beside_other_programs() {
    const System system;
    system.set(129 * mib, 60 * mib);
    system.program(25 * mib);
    system.machine(64 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file;
    System::forget();
    require(pages.wrote(file.number(), mib) == 0 && std::string_view(order.data(), happened) == "sl",
            "FAIL: nobody looks the first time, because much waits in the machine");
    system.program(30 * mib); // with 35 of the others, so 64 are left
    require(calls(pages, file, 5 * mib) == Calls{1, 0} && calls(pages, file, 40 * mib) == Calls{10, 0},
            "FAIL: the others in the container are forgotten while nobody looks");
}

// Another kernel or a sandbox can have no number for the machine, or a zero all the time, and some containers
// make it out of their own numbers. Then the program's own count holds.
void a_machine_that_tells_nothing() {
    for (const std::string how : {"a zero", "no file", "a file that a program makes"}) {
        const System system;
        system.set(89 * mib, 25 * mib);
        system.program(25 * mib);
        system.made(mib);
        written = nullptr;
        if (how == "no file") ::unlink((system.root + "/meminfo").c_str());
        if (how == "a file that a program makes") {
            system.machine(64 * mib);
            numbers_from = 0x65735546;
        }
        WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
        numbers_from = usual_disk;
        const File file;
        require(pages.wrote(file.number(), mib) == 0, "FAIL: an error that no call has given");
        const auto bar = [&](std::uint64_t made) {
            system.made(made);
            ::usleep(50'000);
            System::forget();
            pages.changed(file.number(), 48 * mib);
            return Calls{ranges, files};
        };
        compare((how + ", 29 MiB of changed rows").c_str(), bar(30 * mib), {0, 0});
        require(!happened, "FAIL: somebody looks while much can wait, and the system holds the run for it");
        compare((how + ", half of the room").c_str(), bar(32 * mib), {1, 0});
    }
}

// Older systems have other files and other words.
void older_system() {
    const System system;
    system.write("/memory/memory.limit_in_bytes", std::to_string(89 * mib) + "\n");
    system.write("/memory/memory.stat", "cache 1\nrss " + std::to_string(25 * mib) + "\nshmem 0\ndirty 0\nwriteback "
                 + std::to_string(16 * mib) + "\ntotal_rss 1\n");
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file;
    compare("an older system", calls(pages, file, 40 * mib), {10, 0});
}

void no_limit() {
    const System system;
    require(!WaitingPages(system.root.c_str()).limited(), "FAIL: a limit that no file tells");
    system.write("/memory/memory.limit_in_bytes", "9223372036854771712\n");
    require(!WaitingPages(system.root.c_str()).limited(), "FAIL: a limit above all memory of the machine");
    system.write("/memory.max", "max\n");
    require(!WaitingPages(system.root.c_str()).limited(), "FAIL: a limit where the system says max");
    system.set(57 * mib, 25 * mib);
    require(WaitingPages(system.root.c_str()).limited(), "FAIL: no limit where the system tells one");
}

// The writer who finds that a page is lost gets the error, once. One who can't hand it on leaves it to
// the next.
void lost_page() {
    const System system;
    system.set(89 * mib, 25 * mib);
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    const File file;
    range_error = EIO;
    int errors = 0;
    for (std::uint64_t done = 0; done < 4 * mib; done += piece) {
        const int error = pages.wrote(file.number(), piece);
        require(error == 0 || error == EIO, "FAIL: another error than the one of the call");
        errors += error != 0;
    }
    require(errors == 1, "FAIL: a lost page is told " + std::to_string(errors) + " times");
    pages.changed(file.number(), 48 * mib);
    range_error = 0;
    require(pages.wrote(file.number(), 1) == EIO && pages.wrote(file.number(), 1) == 0,
            "FAIL: the next writer does not get the error once");
}

// The writes of a run count here, and so do the rows of its tables that are changed in the file.
void a_run() {
    const System system;
    system.set(33 * mib, 25 * mib); // 8 MiB of room: the pages go after each MiB
    WaitingPages pages(system.root.c_str(), system.root.c_str(), system.root.c_str());
    struct Installed {
        WaitingPages* before;
        explicit Installed(WaitingPages& own) : before(std::exchange(WaitingPages::of_container(), &own)) {}
        ~Installed() { WaitingPages::of_container() = before; }
    } const installed(pages);
    const ScratchRun::Scope scope(std::make_shared<ScratchRun>(
        0, std::string(), std::size_t{0}, nullptr, LiveMemory::Limits(LiveMemory::least_limit)));
    system.made(mib);
    System::forget();
    ScratchFile file;
    file.open("pineforge-test");
    const std::vector<char> rows(piece, 'r');
    for (std::uint64_t at = 0; at < 8 * mib; at += piece) file.write(at, rows.data(), rows.size());
    std::cout << "a run that writes 8 MiB: " << ranges << " calls\n";
    require(ranges >= 8 && files == 0, "FAIL: the writes of a run are not counted");

    System::forget();
    using Rows = std::vector<int, Live<int>>;
    const Rows table(4 * mib / sizeof(int), 1);
    auto old = std::make_unique<Rows>(2 * mib / sizeof(int), 1);
    require(LiveMemory::current()->mapped() > 6 * mib, "NOT COMPARED: a table lies on the heap");
    system.made(5 * mib);
    Meanwhile other([&] { old.reset(); });
    LiveMemory::end_bar();
    std::cout << "a table of 4 MiB in its file: " << ranges << " calls\n";
    require(ranges >= 1, "FAIL: the changed rows of a table are not counted");
    require(other.ready, "FAIL: a thread that gives a table back waits for the disk with the run");
}
} // namespace

int main() try {
    little_room();
    two_files();
    much_room();
    a_program_that_grows();
    large_room();
    changed_rows();
    pages_that_are_changed();
    beside_one_who_waits();
    a_program_that_was_held();
    beside_other_programs();
    a_machine_that_tells_nothing();
    older_system();
    no_limit();
    lost_page();
    a_run();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

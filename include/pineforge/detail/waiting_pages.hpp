#pragma once

#include <pineforge/detail/scratch_directory.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#if defined(__linux__)
#include <sys/vfs.h>
#endif

namespace pineforge::detail {

// What a run writes into its files lies in memory until the system has put it on the disk. In a
// container such pages count like the programs in it, and nobody can take them back while they
// wait. When a run writes faster than its disk takes it, they fill the container. The system then
// ends the program, although that memory would be free a moment later.
//
// So in a container with a limit everybody who writes to a file says here how much it was. What a run
// only adds to its files goes to the disk once. Each time that a sixteenth of the room beside the
// programs was added, the files go on their way, and the writer waits for what went the time before. A
// page that a run changes again and again would go each time. The system writes such pages by itself
// now and then, so they stay until half of the room waits, and then the run waits for all of them. In a
// large room all pages stay until then, because most runs are through before. The first look decides that
// for the whole run, as long as the room doesn't become a small one: a run that sends nothing gathers much,
// and the system holds a writer who hands over that much at once until most of it is on the disk. Where
// there is much room, or no limit, nobody sends anything.
//
// The system has a brake of its own. Where more than about a sixth of the room waits, it lets every
// writer sleep. It goes by the last sum of what waits, and it adds up a container only when somebody
// reads its memory.stat, else every two seconds. With a high sum it holds a writer for that long,
// although the disk has all by then. So but for the first time nobody reads that file while more than a
// tenth of the room can wait. That is no small matter: a run whose own memory lies in files has much that
// waits, and nobody can send it. What can wait is asked of the machine (/proc/meminfo). It knows what waits
// in all of it without adding up a container, and that is never less. Some containers make that file out of
// their own numbers, so there the question would be a look: they are not asked, and the program's own count
// holds. Who calls add_up() reads that file in any case, so he goes on with it until the sum is a low one.
class WaitingPages {
public:
    // The files go when such a part of the room was written, or so much where that is more.
    static constexpr std::uint64_t parts = 16;
    static constexpr std::uint64_t least_step = std::uint64_t{1} << 20;
    // A room is a large one from here on, and a small one below.
    static constexpr std::uint64_t large_room = std::uint64_t{256} << 20;
    static constexpr std::uint64_t small_room = std::uint64_t{128} << 20;
    // With so much room the brake of the system is in time.
    static constexpr std::uint64_t much_room = std::uint64_t{384} << 20;
    // So many files are known at once. A run has two or three, and one for each series that it records.
    static constexpr std::size_t most_files = 128;

    // root: the folder in which the system shows what the container may have and what it uses.
    // process: the one in which it shows this program, and machine: the one for all of them.
    explicit WaitingPages(const char* root, const char* process = "/proc/self", const char* machine = "/proc") noexcept
        : root_(root), process_(process), machine_(machine) {
        char text[64];
        newer_ = read(root_, "/memory.max", text, sizeof text);
        if (!newer_ && !read(root_, "/memory/memory.limit_in_bytes", text, sizeof text)) return;
        const std::uint64_t bytes = std::strtoull(text, nullptr, 10); // 0 for the word max
        const long pages = ::sysconf(_SC_PHYS_PAGES), page = ::sysconf(_SC_PAGESIZE);
        if (pages <= 0 || page <= 0) return;
        // An older system writes a number above all its memory where there is no limit.
        if (bytes / static_cast<std::uint64_t>(page) >= static_cast<std::uint64_t>(pages)) return;
        limit_ = room_ = bytes;
        if (made_by_a_program(machine_)) machine_ = nullptr;
        (void)slept();
    }
    WaitingPages(const WaitingPages&) = delete;
    WaitingPages& operator=(const WaitingPages&) = delete;

    bool limited() const noexcept { return limit_ != 0; }

    // The one of this process, null without a limit. A test puts one of its own there.
    static WaitingPages*& of_container() noexcept {
        static WaitingPages own("/sys/fs/cgroup");
        static WaitingPages* slot = own.limited() ? &own : nullptr;
        return slot;
    }

    // So many bytes more were written to this open file. end: the place behind them. Who names none only
    // adds to the end of his file. Answers with the system's number when one of these files has lost a page
    // on its way to the disk, else with 0.
    int wrote(int fd, std::uint64_t bytes, std::uint64_t end = 0) noexcept {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto file = note(fd);
        since_ += bytes;
        part_ += bytes;
        added_ += added(file, bytes, end);
        if (part_ < step_) {
            if (slept()) look();
        } else {
            // All pages of a file go, so there must be few among them that are changed again.
            const bool sends = !stays_ || room_ < small_room;
            const bool early = sends && 4 * added_ >= 3 * part_ && rows_ <= step_;
            part_ = added_ = 0;
            if (early || half_waits()) settle(!early);
        }
        return std::exchange(lost_, 0);
    }

    // Rows in this file can have been changed through their addresses, and so many bytes of it are mapped.
    // Nobody can end the run there: the next writer gets an error.
    void changed(int fd, std::uint64_t bytes) noexcept {
        // Another one has the lock while he waits for the disk. He looks after all files, so this run goes on.
        const std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
        if (!lock) return;
        (void)note(fd);
        rows_ = bytes;
        const auto now = time_of(CLOCK_MONOTONIC);
        if (now >= again_) {
            // The system is asked once in a millisecond, and once in 20 where it doesn't tell.
            again_ = now + (went_ ? 1'000'000 : 20'000'000);
            if (half_waits()) return settle(true);
        }
        if (slept()) look();
    }

    // Lets the system add up what waits, so its brake has a fresh sum. Some pages change without a word to
    // anybody: a list that is written over, or one block that is larger than the room and is filled at the speed
    // of memory. In the middle of that only the brake can hold the writer, and by an old sum it comes too late.
    // So another thread calls this every few milliseconds then. numbers: from open_numbers(), once for all calls.
    // What an open file takes counts for the container, and there may be nothing left in it now. It takes no lock.
    static void add_up(int numbers) noexcept {
        char first;
        if (::pread(numbers, &first, 1, 0) < 0) {} // the system adds up for the question, whatever it answers
    }
    // -1 where nobody tells the container's numbers.
    int open_numbers() const noexcept {
        return open_in(root_, newer_ ? "/memory.stat" : "/memory/memory.stat");
    }

private:
    // One that was written to, or that has pages on their way. Another file can have its number by now.
    struct Open {
        int fd;
        dev_t device;
        ino_t inode;
        bool written; // since the last time
    };
    // A part of a file that was written from its front to its end. The stores of a run lie side by side
    // in one file.
    struct Store {
        ino_t inode;
        std::uint64_t from, to;
    };

    static int open_in(const char* folder, const char* name) noexcept {
        char path[512];
        const int length = std::snprintf(path, sizeof path, "%s%s", folder, name);
        if (length < 0 || static_cast<std::size_t>(length) >= sizeof path) return -1;
        return ::open(path, O_RDONLY | O_CLOEXEC);
    }
    // The text of one of the system's files, false when it is not there.
    static bool read(const char* folder, const char* name, char* text, std::size_t size) noexcept {
        text[0] = '\0';
        const int file = open_in(folder, name);
        if (file < 0) return false;
        std::size_t used = 0;
        while (used + 1 < size) {
            const auto got = ::read(file, text + used, size - 1 - used);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) break;
            used += static_cast<std::size_t>(got);
        }
        ::close(file);
        text[used] = '\0';
        return used != 0;
    }
    // The number behind this word at the start of a line, 0 where no line begins with it.
    static std::uint64_t number(const char* text, const char* word) noexcept {
        const auto length = std::strlen(word);
        for (const char* line = text; line;) {
            if (std::strncmp(line, word, length) == 0 && (line[length] == ' ' || line[length] == '\t'))
                return std::strtoull(line + length, nullptr, 10);
            line = std::strchr(line, '\n');
            if (line) ++line;
        }
        return 0;
    }

    // The bytes that this program has made wait since it began, 0 where nobody tells.
    std::uint64_t made() const noexcept {
        char text[512];
        return read(process_, "/io", text, sizeof text) ? number(text, "write_bytes:") : 0;
    }
    // Whether the numbers of the machine come from a program that makes them (a FUSE file system) and not from
    // the system.
    static bool made_by_a_program(const char* folder) noexcept {
#if defined(__linux__)
        char path[512];
        struct statfs found{};
        const int length = std::snprintf(path, sizeof path, "%s/meminfo", folder);
        return length > 0 && static_cast<std::size_t>(length) < sizeof path && ::statfs(path, &found) == 0
            && static_cast<std::uint32_t>(found.f_type) == UINT32_C(0x65735546);
#else
        (void)folder;
        return false;
#endif
    }
    // The most that can wait here now: what waits in the whole machine. Another kernel or a sandbox can have no
    // such number, or a zero all the time. Then it is what this program has made wait since the disk had
    // everything, and where nobody tells that either, all that it has written, and all rows.
    std::uint64_t can_wait() noexcept {
        char text[4096];
        if (machine_ && read(machine_, "/meminfo", text, sizeof text)) {
            const auto waits = 1024 * (number(text, "Dirty:") + number(text, "Writeback:"));
            if (waits) told_ = true;
            if (told_) return waits;
        }
        const auto all = made();
        return all ? all - there_ : since_ + rows_;
    }

    static std::int64_t time_of(clockid_t clock) noexcept {
        struct timespec now{};
        (void)::clock_gettime(clock, &now);
        // By place: scripts/check_kernel_residuals.py takes the names of these two for other words.
        const auto [seconds, nanoseconds] = now;
        return std::int64_t{seconds} * 1'000'000'000 + nanoseconds;
    }
    // Whether the program has slept for more than half of the time since the last answer. It gives one
    // after 20 ms at the earliest.
    bool slept() noexcept {
        const auto passed = time_of(CLOCK_MONOTONIC) - time_;
        if (passed < 20'000'000) return false;
        const auto worked = time_of(CLOCK_PROCESS_CPUTIME_ID) - work_;
        time_ += passed;
        work_ += worked;
        return 2 * worked < passed;
    }

    // The room beside the programs. Only the container knows what the others in it have, so the first look goes
    // there in any case: little of this run waits then. After that nobody looks there where nobody sends, and
    // where more than a tenth of the room can wait, because the system would hold the run by what it sees. The
    // others count with what they had the last time, and this program with what it has now. It is a tenth and no
    // more, because the machine's number can be behind by some hundred pages.
    void look() noexcept {
        char text[8192];
        const auto of = [&text](const char* word) { return number(text, word); };
        (void)read(process_, "/status", text, sizeof text);
        const auto own = 1024 * (of("RssAnon:") + of("RssShmem:"));
        const bool first = room_ == limit_;
        if (first || (room_ < much_room && can_wait() <= room_ / 10)) {
            auto held = limit_ / 2; // where nobody tells
            if (read(root_, newer_ ? "/memory.stat" : "/memory/memory.stat", text, sizeof text))
                held = newer_ ? of("anon") + of("shmem") + of("kernel") : of("rss") + of("shmem");
            others_ = held - std::min(held, own);
        }
        room_ = limit_ - std::min(limit_, own + others_);
        step_ = room_ < much_room ? std::max(room_ / parts, least_step) : room_ / 2;
        if (first) stays_ = room_ >= large_room;
    }

    // Whether half of the room waits. The system counts what the program makes wait, and each page once until
    // the disk has it. When it has written one by itself and the run changes it again, that is one more. So
    // where this number is large enough, the machine is asked what can wait now.
    bool half_waits() noexcept {
        if (room_ == limit_) look(); // for the first time
        const auto half = std::max(room_ / 2, 2 * least_step);
        const auto all = made();
        if ((all ? all - there_ : since_ + rows_) < half) return false;
        const auto most = can_wait();
        if (most >= half) return true;
        there_ = std::max(there_, all - std::min(all, most));
        return false;
    }

    // How many of these bytes a run adds to its file. Behind the end of a store is something new, and inside
    // of it something that is changed.
    std::uint64_t added(const struct stat& file, std::uint64_t bytes, std::uint64_t end) noexcept {
        if (!end) return bytes;
        const auto from = end - bytes;
        for (auto& store : stores_) {
            if (store.inode != file.st_ino) continue;
            // This one was in another file, whose number the new one has got.
            if (store.to > static_cast<std::uint64_t>(file.st_size)) store = {};
            if (from < store.from || from > store.to || !store.to) continue;
            const auto more = end > store.to ? end - store.to : 0;
            store.to += more;
            return more;
        }
        stores_[next_++ % stores_.size()] = {file.st_ino, from, end};
        return 0;
    }

    // Sends the files, and looks behind that. all: the writer waits for what goes now, too.
    void settle(bool all) noexcept {
        if (room_ >= much_room) look();
        const bool goes = room_ < much_room;
        const auto now = made(); // other threads go on writing while this one waits
        if (goes) send(all);
        since_ = part_ = added_ = rows_ = 0;
        there_ = all ? now : went_; // what goes now is not there yet
        went_ = now;
        if (goes) look();
        (void)slept(); // what it has waited here is no sleep of the system's
    }

    struct stat note(int fd) noexcept {
        auto at = std::find_if(files_.begin(), files_.begin() + count_,
                               [fd](const Open& file) { return file.fd == fd; });
        struct stat info{};
        if (::fstat(fd, &info) != 0) return info;
        if (at == files_.end()) {
            // No place for one more. The one noted longest ago gives way: the system writes its pages by
            // itself after some seconds.
            std::move(files_.begin() + 1, files_.end(), files_.begin());
            --count_;
            at = files_.begin() + count_;
        }
        if (at == files_.begin() + count_) ++count_;
        *at = {fd, info.st_dev, info.st_ino, true};
        return info;
    }

    void send(bool all) noexcept {
        std::ptrdiff_t kept = 0;
        for (std::ptrdiff_t i = 0; i < count_; ++i) {
            auto file = files_[static_cast<std::size_t>(i)];
            struct stat info{};
            if (::fstat(file.fd, &info) != 0 || info.st_dev != file.device || info.st_ino != file.inode) continue;
            const int error = to_disk(file.fd, all);
            if (!lost_) lost_ = error;
            // What goes now is waited for the next time, also when nobody writes to this file until then.
            if (std::exchange(file.written, false) && !all) files_[static_cast<std::size_t>(kept++)] = file;
        }
        count_ = kept;
    }

    // Only the loss of a page is an error here. A file that can't be sent stays as it is.
    static int to_disk(int fd, bool all) noexcept {
#if defined(__linux__)
        const auto loss = [] { return errno == EIO || errno == ENOSPC || errno == EDQUOT ? errno : 0; };
        struct statfs place{};
        if (::fstatfs(fd, &place) != 0) return 0;
        const auto type = static_cast<std::uint32_t>(place.f_type);
        if (scratch_filesystem_is_memory(type)) return 0;
        int result;
        // Waits for the pages that were sent the last time and sends the others. The folders that belong
        // to a container itself (overlayfs) take this call and do nothing, so there it is the next one.
        if (type != UINT32_C(0x794c7630)) {
            const unsigned how = SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE
                | (all ? SYNC_FILE_RANGE_WAIT_AFTER : 0u);
            do { result = ::sync_file_range(fd, 0, 0, how); } while (result != 0 && errno == EINTR);
            if (result == 0) return 0;
            if (const int lost = loss()) return lost;
        }
        do { result = ::fdatasync(fd); } while (result != 0 && errno == EINTR);
        return result == 0 ? 0 : loss();
#else
        (void)fd;
        (void)all;
        return 0;
#endif
    }

    std::mutex mutex_;
    const char* const root_;
    const char* const process_;
    const char* machine_;  // null where it is not asked
    bool newer_ = false;   // the system has all in one folder, with other words
    bool told_ = false;    // the machine has told a number
    bool stays_ = false;   // the room was a large one at the first look
    std::uint64_t limit_ = 0, room_ = 0, step_ = least_step;
    std::uint64_t others_ = 0;            // what the other programs in the container had at the last look there
    std::uint64_t since_ = 0, rows_ = 0;  // written since the files went the last time, and mapped now
    std::uint64_t part_ = 0, added_ = 0;  // written in this step, and how much of it was new
    std::uint64_t went_ = 0, there_ = 0;  // what made() told then, and how much of it the disk has
    std::int64_t time_ = 0, work_ = 0;    // of the last answer whether the program has slept
    std::int64_t again_ = 0;              // when changed() may ask the system the next time
    std::array<Open, most_files> files_{};
    std::ptrdiff_t count_ = 0;
    std::array<Store, 64> stores_{};
    std::size_t next_ = 0; // of these, the one that gives way next
    int lost_ = 0;
};

// For everybody who writes to a file in a program that can run in a container: call it after each
// write. end: the place behind it, for one who doesn't only add to the end. The answer is 0, or the
// number of an error that ends the run like that of a write.
inline int pages_written(int fd, std::uint64_t bytes, std::uint64_t end = 0) noexcept {
    auto* const pages = WaitingPages::of_container();
    return pages ? pages->wrote(fd, bytes, end) : 0;
}

} // namespace pineforge::detail

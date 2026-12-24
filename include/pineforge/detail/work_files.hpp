#pragma once

#include <pineforge/detail/run_quota.hpp>
#include <pineforge/detail/scratch_arena.hpp>
#include <pineforge/detail/scratch_directory.hpp>
#include <pineforge/detail/waiting_pages.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#if defined(__linux__)
#include <sys/mman.h>
#endif
#include <sys/stat.h>
#include <utility>

namespace pineforge::detail {

// A run keeps its work files on a disk, or in memory where PINEFORGE_WORK_FILES says so.
inline bool work_files_in_memory() {
    const char* place = tz_util::environment_value("PINEFORGE_WORK_FILES");
    if (!place || !*place || std::strcmp(place, "disk") == 0) return false;
    if (std::strcmp(place, "memory") != 0)
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
            {{"input", "work_files"}, {"reason", "invalid_enum_option"}},
            "PINEFORGE_WORK_FILES is neither disk nor memory");
    // Such a file would be missing in the host's count.
    if (mode() == QuotaMode::managed)
        throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
            {{"input", "work_files"}, {"reason", "frozen"}},
            "the host counts the work files of this run on its disk; PINEFORGE_WORK_FILES cannot be memory");
    return true;
}

// The system lists a work file in memory under this name.
inline constexpr char memory_file_name[] = "pineforge-work";

// It is in no folder, and its room is free again when it is closed. Answers -1 with the
// system's reason where there are no such files.
inline int open_memory_file() noexcept {
#if defined(__linux__) && defined(MFD_CLOEXEC)
    return ::memfd_create(memory_file_name, MFD_CLOEXEC);
#else
    errno = ENOTSUP;
    return -1;
#endif
}

// The space that the files of one run take up together, and the limit its host sets for it.
// Blocks in use count, not lengths: a file can have holes, and rows that moved leave their
// old blocks behind.
class WorkFiles {
public:
    // The sum is taken again before more than this could have been added to it. The rest of
    // 1 MiB is for the blocks in which a file system keeps track of the new ones.
    static constexpr std::size_t step = 15 * 64 * 1024;

    // One open file in the sum. Its owner lets go of it before closing the descriptor.
    class File {
    public:
        explicit File(std::shared_ptr<WorkFiles> files) noexcept : files_(std::move(files)) {}
        File(const File&) = delete;
        File& operator=(const File&) = delete;
        ~File() {
            std::lock_guard<std::mutex> lock(files_->mutex_);
            auto** at = &files_->first_;
            while (*at && *at != this) at = &(*at)->next_;
            if (*at) *at = next_;
        }
        void opened(int fd) noexcept {
            std::lock_guard<std::mutex> lock(files_->mutex_);
            fd_ = fd;
            next_ = std::exchange(files_->first_, this);
        }
        // Asked before each write. Answers how much of it may go in one piece.
        std::size_t admit(std::uint64_t offset, std::size_t bytes,
                          QuotaArtifact artifact = QuotaArtifact::table) {
            return files_->admit(offset, bytes, artifact);
        }

    private:
        friend class WorkFiles;
        std::shared_ptr<WorkFiles> files_;
        File* next_ = nullptr;
        int fd_ = -1;
    };

    // Read once for each run, where it starts. Null without a limit, and where a scratch
    // area or a quota of the host keeps count already.
    static std::shared_ptr<WorkFiles> start() {
        auto files = std::exchange(waiting(), nullptr);
        const char* limit = tz_util::environment_value("PINEFORGE_WORK_FILE_LIMIT_BYTES");
        if (!limit || !*limit || ScratchArena::attached() || mode() == QuotaMode::managed)
            return nullptr;
        if (!files) files = std::make_shared<WorkFiles>();
        files->read(limit);
        return files;
    }
    // A file opened outside a run counts with the next run on its thread.
    static std::shared_ptr<WorkFiles> next() {
        if (!waiting()) waiting() = start();
        return waiting();
    }

    // A run asks before it opens its first file, so a malformed limit ends it before a bar.
    void require_limit() const {
        // The catalog has this one stage for a malformed limit in bytes.
        if (fault_)
            throw coded<std::invalid_argument>(RunFailureCode::scratch_configuration_invalid,
                {{"reason", fault_}, {"stage", "command_scratch_byte_cap"}},
                "PINEFORGE_WORK_FILE_LIMIT_BYTES is not positive decimal uint64_t");
    }

    std::string message() const {
        return "the run's work files need more than their limit of " + std::to_string(limit_)
            + " bytes; raise --work-file-limit";
    }
    // The first refusal, or no code. It stays: no later write of the run goes through.
    RunFailureValue refusal() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return refusal_;
    }
    // The last sum taken, and the highest.
    std::uint64_t used() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return used_;
    }
    std::uint64_t peak() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return peak_;
    }

private:
    void read(const char* digits) noexcept {
        constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
        std::lock_guard<std::mutex> lock(mutex_);
        limit_ = maximum;
        fault_ = nullptr;
        refusal_ = {};
        std::uint64_t bytes = 0;
        for (; *digits && !fault_; ++digits) {
            const auto digit = static_cast<std::uint64_t>(*digits - '0');
            if (*digits < '0' || *digits > '9') fault_ = "nondecimal";
            else if (bytes > (maximum - digit) / 10) fault_ = "overflow";
            else bytes = bytes * 10 + digit;
        }
        if (!fault_ && bytes == 0) fault_ = "nonpositive";
        if (!fault_) limit_ = bytes;
    }

    std::size_t admit(std::uint64_t offset, std::size_t bytes, QuotaArtifact artifact) {
        constexpr std::uint64_t block = 4096;
        bytes = std::min(bytes, step);
        // Whole blocks: a few bytes in a hole take up a block of their own.
        const auto blocks = (offset % block + bytes + block - 1) / block * block;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto refused = [&] { return refusal_.code != RunFailureCode::none; };
        if (!refused() && unseen_ + blocks > step) look(bytes, artifact);
        // The same type as a refusal of the host's quota, so it takes the same ways out.
        if (refused()) throw coded<std::runtime_error>(refusal_, message());
        unseen_ += blocks;
        return bytes;
    }

    void look(std::size_t requested, QuotaArtifact artifact) {
        std::uint64_t used = 0;
        for (const auto* file = first_; file; file = file->next_) {
            struct stat info{};
            int result;
            do { result = ::fstat(file->fd_, &info); } while (result != 0 && errno == EINTR);
            if (result != 0) throw ReportScratchIoError(errno, "work file size");
            used += static_cast<std::uint64_t>(info.st_blocks) * 512;
        }
        used_ = used;
        peak_ = std::max(peak_, used);
        unseen_ = 0;
        if (used <= limit_) return;
        refusal_ = make_run_failure(RunFailureCode::run_resource_quota_exceeded,
            {{"resource", "scratch_bytes"}, {"stage", "execution"},
             {"artifact", artifact == QuotaArtifact::sink ? "sink" : "table"},
             {"limit", limit_}, {"used", used}, {"requested", requested}, {"peak", peak_}});
    }

    static std::shared_ptr<WorkFiles>& waiting() noexcept { static thread_local std::shared_ptr<WorkFiles> slot; return slot; }
    mutable std::mutex mutex_;
    File* first_ = nullptr;
    std::uint64_t limit_ = std::numeric_limits<std::uint64_t>::max();
    const char* fault_ = nullptr;
    std::uint64_t unseen_ = 0, used_ = 0, peak_ = 0;
    RunFailureValue refusal_;
};

} // namespace pineforge::detail

#pragma once
// For the engine's own use: these names can change with any version. The file has a
// version of its own, and a file of another build is refused.
//
// The file of a saved state: what it belongs to, where the run stood, and the
// parts of the state one after the other.
//
//     the words "PineForge saved state" and a line break
//     the version of this layout                          4 bytes
//     how many bytes follow                               8 bytes
//     the parts, the head ahead of the others. Each is a row of blocks:
//         how many bytes. The highest bit is set in the
//         last block of a part                            4 bytes
//         the bytes: 64 KB, or fewer in the last block. The
//         first block begins with the name of the part
//         their check number                              8 bytes
//
// Writer and reader hold one block at a time, so the state of a run may be larger
// than the memory that the run may use. The words and the length are written last: a
// file that was never finished is no saved state.
//
// Every byte is covered: one that is lost, added or changed is found before
// anything is loaded. A file is refused with the reason, never repaired.
#include <pineforge/save/value.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::save {

inline constexpr std::string_view kFileBegin = "PineForge saved state\n";
inline constexpr std::uint32_t kFileVersion = 1;
inline constexpr std::size_t kFileFront = kFileBegin.size() + sizeof(std::uint32_t) + sizeof(std::uint64_t);
inline constexpr std::string_view kHeadPart = "head";
inline constexpr std::uint32_t kLastBlock = 0x80000000u;
inline constexpr std::size_t kAroundBlock = sizeof(std::uint32_t) + sizeof(std::uint64_t);

// What a saved state belongs to, and where the run stood.
struct FileHead {
    std::string build;          // the build of the script
    std::string settings;       // the settings of the run
    std::uint64_t inputs = 0;   // how many inputs the run has taken
    std::uint64_t number = 0;   // the run's own check number after the last of them
};
PF_SAVED(FileHead, build, settings, inputs, number);

class FileWriter final : Blocks {
public:
    // Writes these bytes into the file from this place on, and gives back why that
    // failed, or nothing. It throws nothing.
    using Write = std::function<std::string(std::uint64_t at, std::string_view bytes)>;

private:
    Write write_;
    std::string text_;          // the file, if nobody else takes it
    std::uint64_t at_ = 0;      // how many bytes it has
    std::uint64_t blocks_ = 0;  // and how many blocks
    Writer out_;

    std::string put(std::uint64_t at, std::string_view bytes) {
        if (write_) return write_(at, bytes);
        text_.replace(static_cast<std::size_t>(at), bytes.size(), bytes);
        return {};
    }
    std::string put_block(std::string_view bytes, std::uint32_t last) {
        const auto word = static_cast<std::uint32_t>(bytes.size()) | last;
        Writer block;
        block.number(word);
        block.append(bytes);
        block.number(check_number(bytes, blocks_++ << 32 | word));
        return put(std::exchange(at_, at_ + block.size()), block.bytes());
    }
    std::string take(std::string_view bytes) override { return put_block(bytes, 0); }
    static void check(const std::string& reason) {
        if (!reason.empty()) throw Refused(reason);
    }

public:
    // Without `write` the file is a text that `finish` hands over. The state has the
    // same bytes either way. A block has 64 KB; a test may take smaller ones.
    explicit FileWriter(const FileHead& head, Write write = {}, std::size_t block = Blocks::size)
        : write_(std::move(write)), out_(*this, block) {
        check(put(0, std::string(kFileFront, '\0')));
        at_ = kFileFront;
        part(kHeadPart, [&head](Writer& out) { save::write(out, head); });
    }
    FileWriter(const FileWriter&) = delete;
    FileWriter& operator=(const FileWriter&) = delete;
    // `write` is handed the writer and writes the values of this part. An
    // object that several parts share is written in the first of them.
    template<class Act>
    void part(std::string_view name, Act write) {
        out_.text(name);
        write(out_);
        const std::string rest = out_.take_rest();
        check(put_block(rest, kLastBlock));
    }
    std::string finish() {
        out_.take();
        Writer front;
        front.append(kFileBegin);
        front.number(kFileVersion);
        front.number(at_ - kFileFront);
        check(put(0, front.bytes()));
        return std::move(text_);
    }
};

class FileReader final : BlockSource {
public:
    // Reads so many bytes of the file from this place on, and gives back why that
    // failed, or nothing. It throws nothing.
    using Read = std::function<std::string(std::uint64_t at, char* to, std::size_t count)>;

private:
    struct Part {
        std::string name;
        std::uint64_t at;       // where its first block begins
        std::uint64_t blocks;   // how many blocks of the file lie ahead of it
        std::uint64_t size;     // how many bytes, its name among them
    };
    Read read_;
    std::uint64_t end_;         // how many bytes the file has
    std::uint64_t at_ = 0;      // where the next block begins
    std::uint64_t blocks_ = 0;  // how many lie ahead of it
    bool last_ = false;         // whether the block ahead of it ends its part
    std::string bytes_;         // those that were read last
    FileHead head_;
    std::vector<Part> parts_;
    std::size_t next_ = 0;
    Reader in_{std::string_view()};

    static std::string quoted(std::string_view name) { return "\"" + std::string(name) + "\""; }
    static void check(const std::string& reason) {
        if (!reason.empty()) throw Refused(reason);
    }
    std::string fetch(std::uint64_t at, std::uint64_t count) {
        bytes_.resize(static_cast<std::size_t>(count));
        return read_(at, bytes_.data(), bytes_.size());
    }
    std::string next_block(std::string_view& block) override {
        const std::string damaged = "the saved state is damaged in the block at byte " + std::to_string(at_);
        const std::uint64_t left = end_ - at_;
        if (left < kAroundBlock) return damaged;
        std::string reason = fetch(at_, sizeof(std::uint32_t));
        if (!reason.empty()) return reason;
        const auto word = Reader(bytes_).number<std::uint32_t>();
        const std::size_t count = word & ~kLastBlock;
        if (count > Blocks::size || count > left - kAroundBlock) return damaged;
        reason = fetch(at_ + sizeof word, count + sizeof(std::uint64_t));
        if (!reason.empty()) return reason;
        const std::string_view bytes = bytes_;
        block = bytes.substr(0, count);
        if (Reader(bytes.substr(count)).number<std::uint64_t>() != check_number(block, blocks_ << 32 | word))
            return damaged;
        last_ = (word & kLastBlock) != 0;
        at_ += count + kAroundBlock;
        ++blocks_;
        return {};
    }

public:
    // Looks through the whole file and loads nothing yet. The bytes stay with
    // the caller for as long as parts are read.
    explicit FileReader(std::string_view file)
        : FileReader(file.size(), [file](std::uint64_t at, char* to, std::size_t count) {
              file.copy(to, count, static_cast<std::size_t>(at));
              return std::string();
          }) {}
    FileReader(std::uint64_t size, Read read) : read_(std::move(read)), end_(size) {
        check(fetch(0, std::min<std::uint64_t>(size, kFileFront)));
        const std::string front = bytes_;
        if (front.compare(0, kFileBegin.size(), kFileBegin.substr(0, front.size())) != 0)
            throw Refused("this is not a saved state");
        Reader in(std::string_view(front).substr(std::min(front.size(), kFileBegin.size())));
        const auto version = in.number<std::uint32_t>();
        if (version != kFileVersion)
            throw Refused("the saved state has version " + std::to_string(version) +
                          ", and this program reads version " + std::to_string(kFileVersion));
        const auto length = in.number<std::uint64_t>();
        at_ = kFileFront;
        const std::uint64_t there = end_ - at_;
        if (length > there)
            throw Refused("the saved state is cut short: " + std::to_string(there) + " of " +
                          std::to_string(length) + " bytes are there");
        if (length < there)
            throw Refused("the saved state is too long: " + std::to_string(there) + " instead of " +
                          std::to_string(length) + " bytes");
        while (at_ != end_) {
            Part part{{}, at_, blocks_, 0};
            do {
                std::string_view block;
                check(next_block(block));
                if (!part.size) part.name = Reader(block).text();
                part.size += block.size();
            } while (!last_);
            parts_.push_back(std::move(part));
        }
        part(kHeadPart, [this](Reader& head) { save::read(head, head_); });
    }
    const FileHead& head() const noexcept { return head_; }
    // Refuses a state that another build or other settings left behind.
    void require(std::string_view build, std::string_view settings) const {
        if (head_.build != build) throw Refused("the saved state belongs to another build of the script");
        if (head_.settings != settings) throw Refused("the saved state belongs to a run with other settings");
    }
    // Parts are read in the order in which they were written. `read` is handed
    // the reader and has to read the whole part.
    template<class Act>
    void part(std::string_view name, Act read) {
        if (next_ == parts_.size()) throw Refused("the saved state has no part " + quoted(name));
        const auto& part = parts_[next_];
        if (part.name != name)
            throw Refused("the saved state holds the part " + quoted(part.name) + " where " + quoted(name) +
                          " belongs");
        at_ = part.at;
        blocks_ = part.blocks;
        in_.go_on(*this, part.size);
        in_.text(); // its name once more
        read(in_);
        if (in_.left()) throw Refused("the saved state holds more than was read in its part " + quoted(name));
        ++next_;
    }
    // Whoever loads a state asks this at its end, before the run goes on.
    void done() {
        if (next_ != parts_.size())
            throw Refused("the saved state holds the part " + quoted(parts_[next_].name) + " that nobody read");
        in_.done();
    }
};

} // namespace pineforge::save

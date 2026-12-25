#include <cstddef>

// Counts the looks at pages in memory, in this executable only.
namespace page_looks {
std::size_t count = 0;
}
#define PF_SCRATCH_LINE_WORK() ((void)++page_looks::count)
#include <pineforge/detail/scratch_file.hpp>
#undef PF_SCRATCH_LINE_WORK
#include <pineforge/engine.hpp>
#include <pineforge/trade_ledger.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>
#include <vector>

namespace {
using pineforge::detail::ScratchFile;
using pineforge::detail::ScratchRun;
using Bytes = std::vector<unsigned char>;
constexpr auto page = ScratchRun::page_bytes;
constexpr auto frame = page + 32;
constexpr auto budget = 8 * frame * 8;
constexpr auto frames = ScratchRun::share(budget) / frame;

enum class Fault { none, full, short_write, interrupt, short_then_full };
struct Writes {
    int fd = -1;
    Fault fault = Fault::none;
    // A short call sends `cut` bytes, or half of the request when that is zero.
    std::size_t start = 0, cut = 0, calls = 0, pages = 0, bytes = 0;
} writes;

void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

pineforge::OwnedStorageUsage usage() {
    pineforge::OwnedStorage out;
    ScratchRun::current()->observe(out);
    require(out.usage().complete(), "NOT COMPARED storage: complete 0/1");
    return out.usage();
}

void spill(std::size_t allowance) {
    ScratchFile seed;
    seed.open("seed");
    seed.ensure_size((ScratchRun::share(allowance) / frame + 1) * page);
    writes = {seed.descriptor()};
    require(writes.fd >= 0, "NOT COMPARED spill: descriptor -1/expected >=0");
}

void check(const ScratchFile& file, const Bytes& expected) {
    require(file.storage_bytes() == expected.size(), "logical size");
    Bytes actual(expected.size());
    if (!actual.empty()) file.read(0, actual.data(), actual.size());
    require(actual == expected, "logical bytes");
}

void check_file(const ScratchFile& file, const Bytes& expected) {
    const auto base = static_cast<off_t>(file.mapping_offset());
    Bytes actual(expected.size());
    const auto n = ::pread(file.descriptor(), actual.data(), actual.size(), base);
    require(n == static_cast<ssize_t>(expected.size()) && actual == expected, "file bytes");
}

// A piece that a store appends lies behind its end, where no page of it is in memory. So
// nobody looks for one there, although the run holds another page of the store.
void appended_pieces() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    ScratchFile file;
    file.open("appended");
    Bytes image;
    const auto append = [&](std::size_t bytes) {
        const auto at = image.size();
        while (image.size() < at + bytes) image.push_back(static_cast<unsigned char>(image.size() * 31 >> 3));
        file.write_positional(at, image.data() + at, bytes);
    };
    append(page); // this one stays in memory
    spill(budget);
    while (image.size() < 65 * page) append(2 * page); // now it has room for 128 pages
    page_looks::count = 0;
    for (int piece = 0; piece < 16; ++piece) append(2 * page);
    const auto looks = page_looks::count;
    append(page + 100);
    append(2 * page); // begins and ends within a page
    check(file, image);
    std::fprintf(stderr, "appended pieces: %zu looks at pages for 16 of them\n", looks);
    require(looks == 0, "an appended piece looked for its pages in memory");
}

void count_writes() {
    constexpr std::size_t records = 4096, row = 48, field = 8;
    constexpr auto length = records * row;
    constexpr auto pages = 2 * ((length + page - 1) / page);
    constexpr auto retained = std::min(pages, frames);
    constexpr auto evicted = pages - retained;
    // Each file holds `batch` frames. An eviction sends them together with
    // the page still being filled, which goes out again once it is full.
    constexpr auto batch = retained / 2;
    constexpr auto batches = (length / page - batch + batch - 2) / (batch - 1);
    constexpr auto sent = 2 * batches * batch;
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    ScratchFile files[2];
    Bytes expected[2];
    for (auto& file : files) file.open("rows");
    const auto before = usage();
    spill(budget);
    for (auto& file : files)
        file.reserve_from_cache(length, [](auto, auto, auto) { return false; });

    for (std::size_t i = 0; i < records; ++i) {
        for (unsigned j : {0u, 1u}) {
            auto& bytes = expected[j];
            bytes.insert(bytes.end(), row, static_cast<unsigned char>(i + j));
            files[j].write(i * row, bytes.data() + i * row, row);
        }
    }
    for (std::size_t i = 0; i < records; ++i) {
        for (unsigned j : {0u, 1u}) {
            const auto at = length - field * (1 + i % (retained / 2 * page / field));
            auto* data = expected[j].data() + at;
            std::memset(data, static_cast<int>(i + j + 1), field);
            files[j].write(at, data, field);
        }
    }
    const auto during = writes.calls, pages_during = writes.pages;
    const auto held = usage();
    for (unsigned j : {0u, 1u}) check_file(files[j], expected[j]);
    std::fprintf(stderr, "pwrite: before file reads %zu/%zu, total %zu/%zu\n",
                 during, evicted, writes.calls, evicted + retained);
    std::fprintf(stderr, "pages: before file reads %zu/%zu, total %zu/%zu, bytes %zu\n",
                 pages_during, sent, writes.pages, sent + retained, writes.bytes);
    require(writes.calls != 0, "NOT COMPARED wrapper: calls 0/expected >0");
    require(during <= evicted && writes.calls <= evicted + retained, "too many page writes");
    require(pages_during <= sent && writes.pages <= sent + retained, "pages sent too often");
    // Before the first page only the name of the folder for scratch files counts, if it is a long one.
    require(held.resident_payload_bytes == before.resident_payload_bytes + frames * page &&
            held.resident_bytes() == before.resident_bytes() + sizeof(ScratchFile) + frames * frame,
            "resident frame charge");
}
} // namespace

namespace {
// Both calls share one count, one fault and one owner record.
template<class Send>
ssize_t transfer(int fd, std::size_t size, std::size_t pages, Send send) {
    const auto call = ++writes.calls;
    const auto fault = writes.fault;
    writes.pages += pages;
    ssize_t result;
    if ((fault == Fault::full && call >= writes.start) ||
        (fault == Fault::short_then_full && call > writes.start)) {
        errno = ENOSPC;
        result = -1;
    } else if (fault == Fault::interrupt && call == writes.start) {
        errno = EINTR;
        result = -1;
    } else {
        const bool shorten = call == writes.start &&
            (fault == Fault::short_write || fault == Fault::short_then_full);
        result = send(shorten ? (writes.cut ? writes.cut : size / 2) : size);
    }
    if (result > 0) writes.bytes += static_cast<std::size_t>(result);
    if (auto* owner = ScratchRun::IoScope::current(fd)) owner->pwrite.record(size, result);
    return result;
}
} // namespace

extern "C" ssize_t __real_pwrite(int, const void*, std::size_t, off_t);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, std::size_t size, off_t offset) {
    if (fd != writes.fd) return __real_pwrite(fd, data, size, offset);
    return transfer(fd, size, 1, [&](std::size_t n) { return __real_pwrite(fd, data, n, offset); });
}

extern "C" ssize_t __real_pwritev(int, const struct iovec*, int, off_t);
extern "C" ssize_t __wrap_pwritev(int fd, const struct iovec* data, int count, off_t offset) {
    if (fd != writes.fd) return __real_pwritev(fd, data, count, offset);
    std::vector<iovec> spans(data, data + count);
    std::size_t size = 0;
    for (const auto& span : spans) size += span.iov_len;
    return transfer(fd, size, spans.size(), [&](std::size_t n) {
        // Keep the first n bytes, ending inside a span or at its edge.
        std::size_t used = 0;
        for (; n; ++used) {
            spans[used].iov_len = std::min(spans[used].iov_len, n);
            n -= spans[used].iov_len;
        }
        return __real_pwritev(fd, spans.data(), static_cast<int>(used), offset);
    });
}

namespace {
void check_view(ScratchFile& file, const Bytes& expected) {
    void* view = file.map_report_rows(expected.size());
    const bool equal = std::memcmp(view, expected.data(), expected.size()) == 0;
    require(::munmap(view, expected.size()) == 0, "unmap rows");
    require(equal, "mapped bytes");
}

void mixed_bytes(std::size_t allowance) {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(allowance));
    spill(allowance);
    ScratchFile file, neighbour, split;
    file.open("bytes");
    neighbour.open("next");
    split.open("pieces");
    Bytes image, next, pieces;
    const auto compare = [&] {
        check(file, image);
        check(neighbour, next);
        check(split, pieces);
    };
    std::uint32_t state = 1729;
    const auto random = [&] {
        state = 1664525u * state + 1013904223u;
        return state >> 8;
    };
    const auto put = [&](ScratchFile& target, Bytes& expected, std::size_t at, std::size_t n) {
        if (at + n > expected.size()) expected.resize(at + n);
        for (auto i = at; i < at + n; ++i) expected[i] = static_cast<unsigned char>(random());
        if (&target == &split) target.write_positional(at, expected.data() + at, n);
        else target.write(at, expected.data() + at, n);
        compare();
    };
    const auto resize = [&](std::size_t n) {
        file.truncate(n);
        image.resize(n);
        compare();
    };

    constexpr auto boundary = 64 * 1024;
    put(file, image, 0, 51);
    const auto original = file.mapping_offset();
    put(neighbour, next, 0, page);
    const auto recycled = neighbour.mapping_offset();
    put(file, image, 7, 23);
    resize(boundary + 19);
    require(file.mapping_offset() != original, "NOT COMPARED move: same base/expected new base");
    put(split, pieces, 0, 37);
    require(split.mapping_offset() == original, "first gap not reused");
    neighbour.clear();
    next.clear();
    neighbour.open("reuse");
    put(neighbour, next, page - 11, 26);
    require(neighbour.mapping_offset() == recycled, "neighbour gap not reused");
    put(split, pieces, boundary - 13, 51);
    put(split, pieces, boundary - page / 2, page + 7);
    put(split, pieces, boundary + 29, 17);
    check_view(split, pieces);
    compare();

    put(file, image, page - 9, 24);
    resize(page + 3);
    resize(page * 2);
    for (unsigned step = 0; step < 160; ++step) {
        const auto at = random() % (12 * page);
        switch (random() % 5) {
        case 0: resize(at); break;
        case 1: put(file, image, at, page + random() % (2 * page)); break;
        case 2:
            if (image.size() >= page + 13) {
                std::array<unsigned char, 24> edge{};
                file.read(page - 11, edge.data(), edge.size());
                require(std::equal(edge.begin(), edge.end(), image.begin() + page - 11),
                        "read across pages");
                compare();
            } else resize(2 * page);
            break;
        default: put(file, image, at, 1 + random() % (page - 1)); break;
        }
    }
    constexpr auto chunk = pineforge::detail::ScratchArena::kChunkBytes;
    put(file, image, chunk - 5, page + 29);
    file.release_prefix(chunk);
    image.erase(image.begin(), image.begin() + chunk);
    compare();
}

void lend_bytes() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchFile raw, mapped;
    raw.open("raw");
    mapped.open("view");
    Bytes image(page + 23);
    std::fill(image.begin() + page - 9, image.end(), 71);
    for (auto* file : {&raw, &mapped})
        file->write(page - 9, image.data() + page - 9, 32);
    check_file(raw, image);
    auto* view = static_cast<unsigned char*>(mapped.map_report_rows(image.size()));
    require(std::memcmp(view, image.data(), image.size()) == 0, "view after small write");
    image[page] = 19;
    mapped.write(page, &image[page], 1);
    require(view[page] == image[page], "write through live view");
    view[0] = image[0] = 117;
    check(mapped, image);
    require(::munmap(view, image.size()) == 0, "unmap live view");
}

void eviction(Fault fault, std::size_t k) {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchRun::IoCounter owners[] = {{"old"}, {"new"}};
    ScratchRun::IoScope accounting(owners);
    ScratchFile old, next;
    old.open("old");
    next.open("new");
    Bytes previous(frames * page), image(frames * page);
    old.ensure_size(previous.size());
    next.ensure_size(image.size());
    constexpr std::size_t width = 48;
    for (std::size_t i = 0; i < frames; ++i) {
        auto* row = previous.data() + i * page;
        std::memset(row, static_cast<int>(i + 1), width);
        old.write(i * page, row, width);
    }
    for (auto& owner : owners) owner.pwrite = {};
    writes = {next.descriptor(), fault, k};
    std::size_t completed = 0;
    bool failed = false;
    try {
        for (; completed < frames; ++completed) {
            std::array<unsigned char, width> row{};
            row.fill(static_cast<unsigned char>(91 + completed));
            const auto at = completed * page;
            next.write(at, row.data(), width);
            std::copy(row.begin(), row.end(), image.begin() + at);
        }
    } catch (const pineforge::detail::ReportScratchIoError& error) {
        failed = true;
        require(error.code().value() == ENOSPC && std::strstr(error.what(), "scratch write"),
                "eviction must carry scratch write and ENOSPC");
    }
    writes.fault = Fault::none;
    const bool full = fault == Fault::full || fault == Fault::short_then_full;
    require(failed == full && completed == (full ? k - 1 : frames), "wrong eviction failed");
    const auto& calls = owners[0].pwrite;
    require(calls.calls == (full ? k : frames) + (fault != Fault::full) &&
            calls.calls == writes.calls && owners[1].pwrite.calls == 0, "wrong write owner or retry");
    require(calls.short_io == (fault == Fault::short_write || fault == Fault::short_then_full) &&
            calls.errors == (full || fault == Fault::interrupt), "wrong short or failed count");
    check(old, previous);
    check(next, image);
    check_file(old, previous);
    check_file(next, image);
}

// Two halves leave each page changed to its last byte. A whole page would
// go straight to the file and leave nothing to batch.
Bytes change_pages(ScratchFile& file, std::size_t pages) {
    Bytes image(pages * page);
    for (std::size_t i = 0; i < image.size(); ++i)
        image[i] = static_cast<unsigned char>(i % 251 + i / page);
    file.ensure_size(image.size());
    for (std::size_t at = 0; at < image.size(); at += page / 2)
        file.write(at, image.data() + at, page / 2);
    return image;
}

constexpr auto batch_pages =
    static_cast<std::size_t>(pineforge::ScratchIoPolicy{}.write_batch_bytes) / page;

void batch_eviction(Fault fault, std::size_t k, std::size_t cut) {
    constexpr auto rows = 2 * batch_pages;
    constexpr auto allowance = 8 * rows * frame;
    static_assert(ScratchRun::share(allowance) == rows * frame);
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(allowance));
    spill(allowance);
    ScratchRun::IoCounter owners[] = {{"old"}, {"new"}};
    ScratchRun::IoScope accounting(owners);
    ScratchFile old, next;
    old.open("old");
    next.open("new");
    Bytes image(rows * page);
    next.ensure_size(image.size());
    const auto previous = change_pages(old, rows);
    for (auto& owner : owners) owner.pwrite = {};
    writes = {next.descriptor(), fault, k, cut};
    // The first page to go takes its whole batch along, so two calls
    // clear all the frames.
    std::size_t completed = 0;
    bool failed = false;
    try {
        for (; completed < rows; ++completed) {
            std::array<unsigned char, 48> row{};
            row.fill(static_cast<unsigned char>(91 + completed));
            const auto at = completed * page;
            next.write(at, row.data(), row.size());
            std::copy(row.begin(), row.end(), image.begin() + at);
        }
    } catch (const pineforge::detail::ReportScratchIoError& error) {
        failed = true;
        require(error.code().value() == ENOSPC && std::strstr(error.what(), "scratch write"),
                "batch must carry scratch write and ENOSPC");
    }
    writes.fault = Fault::none;
    const bool full = fault == Fault::full || fault == Fault::short_then_full;
    require(failed == full && completed == (full ? (k - 1) * batch_pages : rows),
            "wrong batch failed");
    const auto& calls = owners[0].pwrite;
    require(calls.calls == (full ? k : 2) + (fault != Fault::full) &&
            calls.calls == writes.calls && owners[1].pwrite.calls == 0,
            "wrong batch owner or retry");
    require(calls.short_io == (fault == Fault::short_write || fault == Fault::short_then_full) &&
            calls.errors == (full || fault == Fault::interrupt), "wrong short or failed batch count");
    require(calls.transferred == (full ? (k - 1) * batch_pages * page
                                             + (fault == Fault::short_then_full ? cut : 0)
                                       : previous.size()), "batch bytes lost or repeated");
    check(old, previous);
    check(next, image);
    check_file(old, previous);
    check_file(next, image);
}

// The first page starts at its last nine bytes and the second one ends early.
void short_ends(std::size_t cut) {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchFile file;
    file.open("ends");
    Bytes image(page + 23);
    for (std::size_t i = page - 9; i < image.size(); ++i)
        image[i] = static_cast<unsigned char>(i % 251 + 1);
    file.write(page - 9, image.data() + page - 9, 32);
    writes = {file.descriptor(), Fault::short_write, 1, cut};
    check_file(file, image);
    require(writes.calls == 2 && writes.bytes == 32, "short ends lost or repeated bytes");
}

template<class Error = pineforge::detail::ReportScratchIoError, class Operation>
void refuse_write(Operation operation) {
    writes = {writes.fd, Fault::full, 1};
    try {
        operation();
    } catch (const Error& error) {
        writes.fault = Fault::none;
        require(error.code().value() == ENOSPC && std::strstr(error.what(), "scratch write"),
                "wrong write error");
        return;
    }
    throw std::runtime_error("missing write error");
}

void second_page_failure() {
    constexpr auto small = 2 * frame * 8;
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(small));
    spill(small);
    ScratchFile other, row(ScratchFile::IoRaiser::auxiliary);
    other.open("other");
    row.open("row");
    Bytes previous(47, 83), image(2 * page, 12), replacement(48, 91);
    row.write(0, image.data(), image.size());
    other.write(0, previous.data(), previous.size());
    image[page - 1] = 21;
    row.write(page - 1, &image[page - 1], 1);
    refuse_write<pineforge::detail::AuxiliaryScratchIoError>([&] {
        row.write(page - 24, replacement.data(), replacement.size());
    });
    check(other, previous);
    check(row, image);
}

void keep_failed_pages() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchFile file;
    file.open("ranges");
    Bytes image(3 * page), replacement(2 * page, 85);
    file.ensure_size(image.size());
    for (const auto at : {std::size_t{0}, page + 9, 3 * page - 48}) {
        std::memset(image.data() + at, 73, 48);
        file.write(at, image.data() + at, 48);
    }
    unsigned char byte = 0;
    refuse_write([&] { file.read(87, &byte, 1); });
    refuse_write([&] { file.write(87, &byte, 1); });
    refuse_write([&] { file.write(page, replacement.data(), page); });
    refuse_write([&] { file.write(page / 2, replacement.data(), replacement.size()); });
    refuse_write([&] { (void)file.mapping_offset(); });
    refuse_write([&] { check_view(file, image); });
    writes = {file.descriptor()};
    file.write(page / 2, replacement.data(), replacement.size());
    std::copy(replacement.begin(), replacement.end(), image.begin() + page / 2);
    check_file(file, image);
    require(writes.calls == 3 && writes.bytes == replacement.size() + 2 * 48,
            "write the two ends but not the covered page");
    check(file, image);
}

void discard_dead_bytes() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchFile file;
    file.open("kept");
    Bytes image(48, 57);
    file.ensure_size(2 * page);
    ScratchFile released;
    released.open("released");
    released.ensure_size(2 * page);
    writes = {file.descriptor()};
    for (auto* part : {&released, &file}) {
        part->write(0, image.data(), image.size());
        part->write(page, image.data(), image.size());
    }
    released.clear();
    image.resize(17);
    file.truncate(image.size());
    require(writes.calls == 0, "released pages reached the file");
    check_file(file, image);
    require(writes.calls == 1 && writes.bytes == image.size(), "truncated bytes reached the file");
}

void keep_failed_batch() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchFile file;
    file.open("batch");
    const auto image = change_pages(file, 3);
    refuse_write([&] { (void)file.mapping_offset(); });
    refuse_write([&] { check_view(file, image); });
    writes = {file.descriptor()};
    check_file(file, image);
    require(writes.calls == 1 && writes.pages == 3 && writes.bytes == image.size(),
            "failed batch was not sent again whole");
    check(file, image);
}

void discard_dead_batch() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchFile file, released;
    file.open("kept");
    released.open("released");
    auto image = change_pages(file, 3);
    change_pages(released, 3);
    writes = {file.descriptor()};
    released.clear();
    image.resize(page + 17);
    file.truncate(image.size());
    require(writes.calls == 0, "released batch reached the file");
    check_file(file, image);
    require(writes.calls == 1 && writes.pages == 2 && writes.bytes == image.size(),
            "truncated pages reached the file");
}

// A run that has its file sends closed rows there 64 at a time, in one call.
// The pages in memory stay with its other files.
void closed_rows() {
    constexpr std::size_t blocks = 100;
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    spill(budget);
    ScratchFile other;
    other.open("other");
    const Bytes kept(48, 29);
    other.write(0, kept.data(), kept.size());
    pineforge::TradeLedger ledger{std::size_t{0}};
    // The first row goes alone, and the last one sends the 64 before it.
    const std::size_t count = blocks * pineforge::TradeLedger::kResidentRows + 2;
    for (std::size_t i = 0; i < count; ++i) {
        pineforge::Trade row{};
        row.qty = static_cast<double>(i);
        ledger.push_back(row);
    }
    const auto calls = writes.calls;
    check(other, kept);
    std::fprintf(stderr, "closed rows: %zu blocks in %zu calls, another file read %llu times\n",
                 blocks, calls, static_cast<unsigned long long>(other.backing_reads()));
    require(other.backing_reads() == 0, "closed rows pushed another file's page out of memory");
    require(calls <= blocks + 1, "a block of closed rows took more than one call");
    for (std::size_t i = 0; i < count; ++i)
        require(ledger.at(i).qty == static_cast<double>(i), "closed row");
}
} // namespace

int main() {
    try {
        closed_rows();
        count_writes();
        appended_pieces();
        mixed_bytes(2 * frame * 8);
        mixed_bytes(pineforge::CacheDefaults::default_history_bytes);
        lend_bytes();
        for (const auto fault : {Fault::full, Fault::short_then_full, Fault::short_write, Fault::interrupt})
            for (std::size_t k = 1; k <= frames; k *= 2) eviction(fault, k);
        for (std::size_t k = 1; k <= 2; ++k) {
            batch_eviction(Fault::full, k, 0);
            batch_eviction(Fault::interrupt, k, 0);
            // Inside the first page, at an edge, inside a later page, before the last.
            for (const auto cut : {page / 2, 3 * page, 5 * page + 19, (batch_pages - 1) * page}) {
                batch_eviction(Fault::short_write, k, cut);
                batch_eviction(Fault::short_then_full, k, cut);
            }
        }
        for (const auto cut : {std::size_t{5}, std::size_t{9}, std::size_t{20}}) short_ends(cut);
        second_page_failure();
        keep_failed_pages();
        keep_failed_batch();
        discard_dead_bytes();
        discard_dead_batch();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s: %s\n",
                     std::strncmp(error.what(), "NOT COMPARED", 12) == 0 ? "setup" : "FAIL",
                     error.what());
        return 1;
    }
}

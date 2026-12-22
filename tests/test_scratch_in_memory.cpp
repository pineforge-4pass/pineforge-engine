#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#include <vector>

namespace calls {
thread_local bool refuse_memory = false;
enum class Fault { none, full, interrupt, partial };
thread_local Fault fault = Fault::none;
thread_local std::size_t writes = 0, largest = 0, bytes = 0;

void reset() { writes = largest = bytes = 0; }

ssize_t record(std::size_t size, ssize_t result) {
    ++writes;
    largest = std::max(largest, size);
    if (result > 0) bytes += static_cast<std::size_t>(result);
    return result;
}
} // namespace calls

extern "C" int memfd_create(const char* name, unsigned flags) noexcept {
    if (calls::refuse_memory) {
        calls::refuse_memory = false;
        errno = ENOMEM;
        return -1;
    }
    return static_cast<int>(::syscall(SYS_memfd_create, name, flags));
}

extern "C" ssize_t pwrite(int fd, const void* data, std::size_t size, off_t at) {
    return calls::record(size, ::syscall(SYS_pwrite64, fd, data, size, at));
}

extern "C" ssize_t pwritev(int fd, const iovec* data, int count, off_t at) {
    using calls::Fault;
    std::size_t size = 0;
    for (int i = 0; i < count; ++i) size += data[i].iov_len;
    if (calls::fault == Fault::full || calls::fault == Fault::interrupt) {
        errno = calls::fault == Fault::full ? ENOSPC : EINTR;
        calls::fault = calls::fault == Fault::full ? Fault::none : Fault::partial;
        return calls::record(size, -1);
    }
    if (calls::fault == Fault::partial && count >= 2) {
        calls::fault = Fault::none;
        iovec prefix[]{data[0], data[1]};
        prefix[1].iov_len /= 2;
        return calls::record(size, ::syscall(SYS_pwritev, fd, prefix, 2, at, 0UL));
    }
    return calls::record(size, ::syscall(SYS_pwritev, fd, data, count, at, 0UL));
}

namespace {
using namespace pineforge;
using detail::ScratchFile;
using detail::ScratchRun;
using Bytes = std::vector<unsigned char>;
constexpr auto page = ScratchRun::page_bytes;
constexpr auto budget = CacheDefaults::default_history_bytes;

void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

unsigned char* map(ScratchFile& file, const Bytes& expected) {
    auto* rows = static_cast<unsigned char*>(file.map_report_rows(expected.size()));
    require(std::equal(expected.begin(), expected.end(), rows), "mapped bytes differ");
    return rows;
}

void check(ScratchFile& file, const Bytes& expected) {
    require(file.storage_bytes() == expected.size(), "extent length differs");
    Bytes actual(expected.size());
    file.read(0, actual.data(), actual.size());
    require(actual == expected, "read bytes differ");
}

void two_parts() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    calls::reset();
    ScratchFile first, second;
    first.open("rows");
    second.open("records");
    Bytes rows(2 * page + 19, 37), records(4096 * 17, 1);
    first.write(0, rows.data(), rows.size());
    second.write(0, records.data(), records.size());
    auto* view = map(first, rows);
    require(detail::give_back_pages(view, rows.size()), "discard failed");
    require(std::equal(rows.begin(), rows.end(), view), "discard lost rows");
    view[page] = rows[page] = 92;
    check(first, rows);
    rows.back() = 5;
    first.write(rows.size() - 1, &rows.back(), 1);
    require(view[rows.size() - 1] == 5, "store edit missing from view");
    require(::munmap(view, rows.size()) == 0, "unmap failed");
    for (std::size_t i = 0; i < 4096; ++i) {
        auto* at = records.data() + 17 * i;
        std::memset(at, static_cast<unsigned char>(i), 17);
        second.write(17 * i, at, 17);
    }
    view = map(first, rows);
    check(second, records);
    require(::munmap(view, rows.size()) == 0, "second unmap failed");
    require(first.descriptor() == -1 && second.descriptor() == -1,
            "a view opened a file inside the limit");
    require(!calls::writes, "a view wrote inside the limit");
}

struct Host final : source::PineStrategyHost {
    int bars = 0, requests = 0;
    std::shared_ptr<ScratchRun> store;

    Host() {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "4", input_tf_, false);
    }
    void evaluate_security(int site, const Bar&, bool complete) override {
        if (site == 0 && complete) ++requests;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        if (!bars++) store = ScratchRun::current();
        require(store && store == ScratchRun::current(), "missing or replaced run store");
    }
};

void requested_rows() {
    Host host;
    std::vector<Bar> tape;
    for (int i = 0; i < 4000; ++i)
        tape.push_back({100, 101, 99, 100, 1, 1704067200000LL + i * 60000LL});
    host.run(tape.data(), 4000, "1", "1");
    if (host.last_run_status() || !host.last_error().empty()
        || host.bars != 4000 || host.requests != 1000 || !host.store)
        throw std::runtime_error("NOT COMPARED: status " + std::to_string(host.last_run_status())
            + "/0, bars " + std::to_string(host.bars) + "/4000, completed requests "
            + std::to_string(host.requests) + "/1000, store "
            + std::to_string(bool(host.store)) + "/1: " + host.last_error());
    require(host.store->descriptor(false) == -1, "requested rows opened a file");
}

constexpr auto frame = page + 32;
constexpr auto batch = ScratchIoPolicy{}.write_batch_bytes;
constexpr std::size_t extent = 1024 * 1024;
constexpr auto full = CacheDefaults::default_history_owner_bytes + (extent / page) * frame;
static_assert(ScratchRun::share(full) == (extent / page) * frame);

void check_batches(const char* operation) {
    if (calls::bytes != extent)
        throw std::runtime_error(std::string("NOT COMPARED: ") + operation + " wrote "
            + std::to_string(calls::bytes) + "/" + std::to_string(extent) + " bytes");
    if (calls::writes > extent / batch + 1 || calls::largest > batch)
        throw std::runtime_error(std::string(operation) + ": calls "
            + std::to_string(calls::writes) + "/at most " + std::to_string(extent / batch + 1)
            + ", largest " + std::to_string(calls::largest) + "/at most " + std::to_string(batch));
}

void blocks() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(full));
    ScratchFile file, other;
    file.open("pages");
    other.open("other");
    Bytes expected(extent);
    for (std::size_t i = 0; i < extent; ++i) expected[i] = (i / page) ^ i;
    file.write(0, expected.data(), extent);
    require(file.descriptor() < 0, "first spill came too early");
    calls::reset();
    other.ensure_size(extent);
    check_batches("first spill");

    calls::reset();
    for (std::size_t i = 0; i < extent / page; ++i) {
        // Adjacent pages need not be neighbours in the age queue.
        const auto at = (37 * i * page) % extent + 6;
        expected[at] ^= 255;
        file.write(at, &expected[at], 1);
    }
    require(!calls::writes, "small edits escaped before eviction");
    for (std::size_t i = 0; i < extent; i += page)
        other.write(i, "x", 1);
    check_batches("eviction");
    check(file, expected);
    file.clear();
    file.open("reused");
    calls::reset();
    file.ensure_size(extent);
    check_batches("clear reused space");
    check(file, Bytes(extent));
}

void retries() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(8 * 8 * frame));
    ScratchFile file, other;
    file.open("retry");
    other.open("overflow");
    Bytes expected(8 * page);
    for (std::size_t i = 0; i < expected.size(); ++i) expected[i] = i + i / page;
    file.write(0, expected.data(), expected.size());
    calls::fault = calls::Fault::full;
    try {
        other.ensure_size(1);
        throw std::runtime_error("full disk did not stop the spill");
    } catch (const detail::ReportScratchIoError& error) {
        require(error.code().value() == ENOSPC
                && std::string_view(error.what()).find("scratch write") == 0,
                "wrong full disk error");
    }
    require(file.descriptor() < 0, "failed spill published a file");
    check(file, expected);
    calls::reset();
    calls::fault = calls::Fault::interrupt;
    other.ensure_size(1);
    require(calls::fault == calls::Fault::none && calls::writes == 3
            && calls::bytes == expected.size(), "retry missed or repeated bytes");
    auto* view = map(file, expected);
    require(::munmap(view, expected.size()) == 0, "retry unmap failed");
}

void refused_view() {
    ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
    ScratchFile file;
    file.open("fallback");
    Bytes expected(page + 11, 73);
    file.write(0, expected.data(), expected.size());
    calls::refuse_memory = true;
    auto* rows = map(file, expected);
    require(!calls::refuse_memory && file.descriptor() >= 0, "missing file fallback");
    rows[page] = expected[page] = 13;
    require(::munmap(rows, expected.size()) == 0, "fallback unmap failed");
    check(file, expected);
}

void surviving_view() {
    Bytes expected(page + 83, 31);
    unsigned char* rows;
    std::weak_ptr<ScratchRun> run;
    {
        ScratchRun::Scope scope(std::make_shared<ScratchRun>(budget));
        run = ScratchRun::current();
        ScratchFile file;
        file.open("result");
        file.write(0, expected.data(), expected.size());
        rows = map(file, expected);
        rows[1] = expected[1] = 56;
        require(file.descriptor() < 0, "result opened a file");
    }
    require(run.expired(), "result kept the run alive");
    require(detail::give_back_pages(rows, expected.size()), "result discard failed");
    require(std::equal(expected.begin(), expected.end(), rows), "result lost after release");
    require(::munmap(rows, expected.size()) == 0, "result unmap failed");
}

// A view is shared memory. While it is held, the process's limit on private
// memory is lower by its size.
void data_limit() {
    struct rlimit before{};
    require(::getrlimit(RLIMIT_DATA, &before) == 0, "NOT COMPARED: the data limit cannot be read");
    auto limit = before;
    limit.rlim_cur = std::min<rlim_t>(before.rlim_max, rlim_t{1} << 50);
    require(::setrlimit(RLIMIT_DATA, &limit) == 0, "NOT COMPARED: the data limit cannot be set");
    const auto held = [&](std::size_t bytes, const char* reason) {
        const auto unit = static_cast<std::size_t>(::getpagesize());
        struct rlimit now{};
        require(::getrlimit(RLIMIT_DATA, &now) == 0, "NOT COMPARED: the data limit cannot be read");
        require(now.rlim_cur == limit.rlim_cur - (bytes + unit - 1) / unit * unit, reason);
    };
    detail::StoreMemory::Limits stores;
    stores.fill(budget);
    const auto limited = [&] {
        return std::make_shared<ScratchRun>(budget, std::string(), CacheDefaults::default_spill_bytes,
                                            std::make_shared<detail::StoreMemory>(stores));
    };
    {
        ScratchRun::Scope scope(limited());
        ScratchFile file, other;
        file.open("counted");
        Bytes expected(2 * page + 5, 21);
        file.write(0, expected.data(), expected.size());
        held(0, "rows without a view changed the data limit");
        auto* view = map(file, expected);
        held(expected.size(), "a view is outside the data limit");
        require(::munmap(view, expected.size()) == 0, "counted unmap failed");
        file.write(expected.size(), expected.data(), expected.size());
        held(2 * expected.size(), "a longer view kept its old share");
        file.truncate(page);
        held(page, "a shorter view kept its old share");
        other.open("refused");
        other.write(0, expected.data(), expected.size());
        calls::refuse_memory = true;
        view = map(other, expected);
        require(!calls::refuse_memory && other.descriptor() >= 0, "NOT COMPARED: no view was refused");
        require(::munmap(view, expected.size()) == 0, "refused unmap failed");
        held(page, "a refused view kept a share");
    }
    held(0, "released views still count");
    const auto many = [&] {
        ScratchRun::Scope scope(limited());
        const Bytes expected(page, 7);
        for (int i = 0; i < 1000; ++i) {
            ScratchFile file;
            file.open("beside");
            file.write(0, expected.data(), expected.size());
            require(::munmap(map(file, expected), expected.size()) == 0, "beside unmap failed");
        }
    };
    auto first = std::async(std::launch::async, many);
    auto second = std::async(std::launch::async, many);
    first.get();
    second.get();
    held(0, "two runs side by side lost a share");
    require(::setrlimit(RLIMIT_DATA, &before) == 0, "NOT COMPARED: the data limit cannot be put back");
}

struct Model {
    ScratchFile file;
    Bytes expected;
    unsigned char* view = nullptr;

    Model() { file.open("model"); }
    void unmap() {
        if (view) require(::munmap(view, expected.size()) == 0, "model unmap failed");
        view = nullptr;
    }
    void resize(std::size_t size) {
        unmap();
        file.truncate(size);
        expected.resize(size);
    }
    void write(std::size_t at, const Bytes& data, bool positional) {
        if (at + data.size() > expected.size()) {
            unmap();
            expected.resize(at + data.size());
        }
        if (positional) file.write_positional(at, data.data(), data.size());
        else file.write(at, data.data(), data.size());
        std::copy(data.begin(), data.end(), expected.begin() + at);
    }
    void remap() {
        unmap();
        if (expected.empty()) resize(1);
        view = map(file, expected);
    }
    void compare() {
        check(file, expected);
        if (view) require(std::equal(expected.begin(), expected.end(), view), "live view differs");
    }
};

void mix(std::size_t allowance) {
    auto run = std::make_shared<ScratchRun>(allowance);
    ScratchRun::Scope scope(run);
    std::array<Model, 3> parts;
    const auto resident = [&] {
        OwnedStorage out;
        run->observe(out);
        const auto usage = out.usage();
        require(usage.complete(), "NOT COMPARED: complete observation 0/1");
        return usage.resident_bytes();
    };
    const auto controls = resident();
    const auto verify = [&] {
        for (auto& part : parts) part.compare();
        const auto disk = run->descriptor(false) >= 0;
        const auto charged = resident() - controls - (disk ? sizeof(ScratchFile) : 0);
        require(charged <= ScratchRun::share(allowance), "lines and views exceed the limit");
        if (allowance == budget) require(!disk, "small mix opened a file");
    };

    auto& first = parts[0];
    first.write(7, Bytes(2 * page, 89), false);
    verify();
    const auto before = resident();
    first.remap();
    verify();
    if (allowance == budget) {
        const auto unit = static_cast<std::size_t>(::getpagesize());
        const auto charge = (first.expected.size() + unit - 1) / unit * unit;
        require(resident() == before + charge, "shared rows missing from observation");
    }
    first.view[page] = first.expected[page] = 64;
    verify();
    first.resize(page + 1);
    verify();
    first.write(3 * page + 5, Bytes(17, 93), true);
    verify();
    first.remap();
    verify();
    if (allowance == 8 * 24 * frame) {
        require(run->descriptor(false) < 0, "view did not fit before pressure");
        parts[1].resize(16 * page);
        verify();
        require(run->descriptor(false) < 0, "partial block spilled before the limit");
    }
    parts[1].resize(25 * page);
    verify();
    if (allowance != budget)
        require(run->descriptor(false) >= 0, "pressure missed the limit");
    first.view[0] = first.expected[0] = 147;
    verify();
    if (allowance != budget) {
        const auto base = first.file.mapping_offset();
        Bytes raw(first.expected.size());
        require(::pread(first.file.descriptor(), raw.data(), raw.size(), base)
                    == static_cast<ssize_t>(raw.size()) && raw == first.expected,
                "file offset did not expose the live bytes");
        first.view[0] = first.expected[0] = 148;
        verify();
    }
    first.remap();
    verify();

    // Grow the previously mapped part past both its old reservation and
    // the remaining memory. Then reuse its prefix for a different owner.
    first.write(27 * page, Bytes(1, 54), true);
    verify();
    first.remap();
    verify();
    first.unmap();
    first.file.clear();
    first.file.open("other rows");
    first.expected.clear();
    first.resize(3 * page);
    first.remap();
    verify();

    std::uint32_t seed = 0x31257daa;
    const auto next = [&] {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    };
    for (int step = 0; step < 400; ++step) {
        auto& part = parts[next() % parts.size()];
        const auto at = next() % (13 * page);
        const auto action = next() % 9;
        if (action < 3) {
            Bytes data(1 + next() % (page + 79));
            for (auto& byte : data) byte = static_cast<unsigned char>(next());
            part.write(at, data, action == 1);
        } else if (action == 3) {
            part.resize(at);
        } else if (action == 4) {
            part.unmap();
            part.file.clear();
            part.file.open("reused");
            part.expected.clear();
            part.resize(at);
        } else if (action == 5) {
            part.remap();
        } else if (action == 6) {
            part.unmap();
        } else if (action == 7) {
            if (!part.view) part.remap();
            const auto i = at % part.expected.size();
            part.view[i] = part.expected[i] = static_cast<unsigned char>(next());
        } else if (!part.expected.empty()) {
            const auto i = at % part.expected.size();
            unsigned char byte = 0;
            part.file.read(i, &byte, 1);
            require(byte == part.expected[i], "single read differs");
        }
        verify();
    }
    for (auto& part : parts) part.unmap();
}
} // namespace

int main(int argc, char** argv) {
    try {
        const std::string_view row = argc == 2 ? argv[1] : "";
        const auto run = [&](std::string_view name, void (*test)()) {
            if (argc == 1 || name == row) {
                test();
                return true;
            }
            return false;
        };
        bool ran = run("parts", two_parts);
        ran |= run("run", requested_rows);
        ran |= run("mix", [] {
            mix(8 * 2 * frame);
            mix(8 * 24 * frame);
            mix(budget);
        });
        ran |= run("blocks", blocks);
        ran |= run("retries", retries);
        ran |= run("refusal", refused_view);
        ran |= run("result", surviving_view);
        ran |= run("data_limit", data_limit);
        require(ran, "unknown scratch case");
        return 0;
    } catch (const std::exception& error) {
        if (std::string_view(error.what()).find("NOT COMPARED") != 0)
            std::cerr << "FAIL: ";
        std::cerr << error.what() << '\n';
        return 1;
    }
}

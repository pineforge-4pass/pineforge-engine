#pragma once

// Included only by the counter build of history_mix_mfi_rci_median.cpp.
#include <pineforge/detail/read_counters.hpp>

#include <deque>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>

namespace history_io {
namespace rc = pineforge::detail::read_counters;
using Run = pineforge::detail::ScratchRun;
using Cache = pineforge::detail::ReadThroughCache;
using Size = std::size_t;
using Page = std::pair<Size, std::uint64_t>; // creation number, absolute 8 KiB page

struct Traffic {
    std::uint64_t reads = 0, writes = 0, reloads = 0, syncs = 0;
    std::uint64_t moving_reads = 0, moving_writes = 0;
    std::uint64_t logical_reads = 0, logical_writes = 0;
    std::set<Page> read_pages, written_pages;
    std::set<Size> logical_read_pages, logical_write_pages;

    void merge(const Traffic& other) {
        reads += other.reads;
        writes += other.writes;
        reloads += other.reloads;
        syncs += other.syncs;
        moving_reads += other.moving_reads;
        moving_writes += other.moving_writes;
        logical_reads += other.logical_reads;
        logical_writes += other.logical_writes;
        read_pages.insert(other.read_pages.begin(), other.read_pages.end());
        written_pages.insert(other.written_pages.begin(), other.written_pages.end());
        logical_read_pages.insert(other.logical_read_pages.begin(), other.logical_read_pages.end());
        logical_write_pages.insert(other.logical_write_pages.begin(), other.logical_write_pages.end());
    }
};

struct Water {
    Size live = 0, high = 0;
    void change(Size before, Size after) {
        live = live - before + after;
        high = std::max(high, live);
    }
};

struct Store {
    std::string name, side;
    Size fixed = 0, allowance = 0, width = 0, line_limit = 0;
    Water cache;
    std::map<unsigned, Traffic> traffic;
    // The rank permutation has 1,024-int private lines, two to a pool page.
    std::set<Size> pool_pages, private_pages;
    Store(std::string label, std::string direction)
        : name(std::move(label)), side(std::move(direction)) {}
};

struct Allocation {
    Store* store;
    Size bytes;
};

struct Reference {
    const Store* store;
    Size page;
};

struct Recording;
inline thread_local Recording* active = nullptr;
constexpr Size trace_limit = 4096;

struct Recording final : rc::Observer {
    std::deque<Store> stores; // stable addresses, including after an extent retires
    std::map<std::string, unsigned> instances, passes;
    std::vector<std::string> scans{"run"};
    std::unordered_map<const void*, Store*> windows, parts;
    std::map<const void*, Allocation> allocations;
    std::map<int, Size> files;
    std::map<int, Store*> direct;
    Water total, inputs, outputs, shared;
    std::map<std::string, std::pair<Size, Size>> owners; // fixed, inclusive allowance
    std::vector<Reference> trace, physical;
    std::vector<Size> prices;
    unsigned first_sort = 0, first_init = 0, first_reduce = 0;
    Size frame = 0, budget = 0;
    Size next_flat = 0;

    Recording() { active = this; rc::observer = this; }
    ~Recording() { rc::observer = nullptr; active = nullptr; }

    unsigned begin(const char* phase) override {
        const auto id = static_cast<unsigned>(scans.size());
        const auto ordinal = ++passes[phase];
        scans.push_back(std::string(phase) + "." + std::to_string(ordinal));
        if (ordinal == 1) {
            const std::string_view name(phase);
            if (name == "rci.init") first_init = id;
            if (name == "rci.sort") first_sort = id;
            if (name == "rci.reduce") first_reduce = id;
        }
        return id;
    }

    Store& separate(const std::string& prefix) {
        const bool input = prefix == "pineforge-feed" || prefix == "pineforge-runtime"
                        || prefix == "pineforge-series" || prefix == "pineforge-window-";
        const auto label = prefix + "#" + std::to_string(++instances[prefix]);
        return stores.emplace_back(label, prefix == "pool" ? "shared" : input ? "input" : "output");
    }

    Store* column(const void* key) const {
        const auto found = windows.find(key);
        return found == windows.end() ? nullptr : found->second;
    }

    void open(const void* key, const char* prefix) override {
        auto* known = column(rc::window);
        parts[key] = known ? known : &separate(prefix);
    }

    void access(const void* key, Size offset, bool write) override {
        auto* store = column(key);
        if (!store) return;
        auto& row = store->traffic[rc::scan];
        if (write) ++row.logical_writes;
        else ++row.logical_reads;
        const auto page = offset / Run::page_bytes;
        (write ? row.logical_write_pages : row.logical_read_pages).insert(page);
        if (!first_init || rc::scan < first_init || (first_reduce && rc::scan > first_reduce))
            return;
        store->pool_pages.insert(page);
        store->private_pages.insert(offset / store->width);
        if (rc::scan == first_sort && !write) {
            if (trace.size() < trace_limit) trace.push_back({store, page});
            if (prices.size() < trace_limit && store->name == "rci.price") prices.push_back(page);
        }
    }

    // Allocation deltas are simultaneous. Do not add historical store peaks,
    // or count a command slab again when the read-through core borrows it.
    void change(Store& store, Size before, Size after) {
        store.cache.change(before, after);
        total.change(before, after);
        auto& group = store.side == "input" ? inputs : store.side == "output" ? outputs : shared;
        group.change(before, after);
    }

    void cache(const void* key, Size bytes, Size allowance, Size fixed, const char* kind) override {
        auto& allocation = allocations[key];
        if (!allocation.store) {
            auto* owner = std::string_view(kind) == "read-through" ? column(rc::window) : nullptr;
            if (!owner) {
                owner = &separate(kind);
                owner->fixed = fixed;
                owner->allowance = allowance;
            }
            allocation.store = owner;
        } else if (std::string_view(kind) == "read-through" && bytes <= allocation.bytes) {
            // Only the command slab already owns all the borrowed pieces.
            return;
        }
        change(*allocation.store, allocation.bytes, bytes);
        allocation.bytes = bytes;
    }

    void release(const void* key) override {
        auto found = allocations.find(key);
        if (found == allocations.end()) return;
        change(*found->second.store, found->second.bytes, 0);
        allocations.erase(found);
    }

    void resident(const void* key, Size bytes) override {
        if (auto* store = column(key)) {
            auto& a = allocations[key];
            change(*store, a.bytes, bytes);
            a = {store, bytes};
        }
    }

    void grow(const void* slots, const void* next, Size bytes) override {
        if (auto* store = column(slots)) {
            if (next) windows[next] = store;
            // Both flat allocations are live during this non-recursive copy.
            change(*store, 0, bytes);
            next_flat = bytes;
        }
    }

    void grown(const void* slots, const void* previous) override {
        if (auto* store = column(slots)) {
            if (previous) {
                release(previous);
                windows.erase(previous);
            }
            release(slots);
            allocations[slots] = {store, next_flat};
        }
    }

    Store& origin(int fd) {
        const auto it = parts.find(rc::part);
        if (it != parts.end()) return *it->second;
        auto& fallback = direct[fd];
        if (!fallback) fallback = &separate("fd-" + std::to_string(fd));
        return *fallback;
    }

    void transfer(int fd, off_t at, ssize_t done, bool write) {
        auto& store = origin(fd);
        auto& row = store.traffic[rc::scan];
        if (write) {
            ++row.writes;
            if (rc::relocating) ++row.moving_writes;
        } else {
            ++row.reads;
            if (rc::relocating) ++row.moving_reads;
        }
        // Attempts include EINTR/short transfers. Only returned bytes touch
        // pages; a 64 KiB extent copy can touch eight or nine in one call.
        if (done <= 0) return;
        const auto first = static_cast<std::uint64_t>(at) / Run::page_bytes;
        const auto last = (static_cast<std::uint64_t>(at) + done - 1) / Run::page_bytes;
        auto& pages = write ? row.written_pages : row.read_pages;
        const auto file = files[fd];
        for (auto p = first; p <= last; ++p) {
            const bool fresh = pages.emplace(file, p).second;
            if (!write && !fresh) ++row.reloads;
            if (!write && first_sort && rc::scan == first_sort && physical.size() < trace_limit)
                physical.push_back({&store, p});
        }
    }

    void write(const std::string& dir, int n);
    void counters(std::ofstream& out);
    void stop1(std::ofstream& out, int n) const;
};

inline void created(int fd, Size generation) {
    if (active) {
        active->files[fd] = generation;
        active->direct.erase(fd);
    }
}

inline ssize_t transferred(int fd, off_t at, ssize_t result, bool write) {
    const int saved = errno;
    if (active) active->transfer(fd, at, result, write);
    errno = saved;
    return result;
}

inline int synced(int fd, int result) {
    const int saved = errno;
    if (active) ++active->origin(fd).traffic[rc::scan].syncs;
    errno = saved;
    return result;
}
} // namespace history_io

// Linker wrapping is local to the one executable. On Linux LP64 the large
// file and ordinary entry points have the same offset width; cover both.
extern "C" {
ssize_t __real_pread(int, void*, std::size_t, off_t);
ssize_t __real_pread64(int, void*, std::size_t, off_t);
ssize_t __real_pwrite(int, const void*, std::size_t, off_t);
ssize_t __real_pwrite64(int, const void*, std::size_t, off_t);
int __real_fsync(int);
int __real_fdatasync(int);
int __real_sync_file_range(int, off_t, off_t, unsigned);

ssize_t __wrap_pread(int fd, void* data, std::size_t n, off_t at) {
    return history_io::transferred(fd, at, __real_pread(fd, data, n, at), false);
}
ssize_t __wrap_pread64(int fd, void* data, std::size_t n, off_t at) {
    return history_io::transferred(fd, at, __real_pread64(fd, data, n, at), false);
}
ssize_t __wrap_pwrite(int fd, const void* data, std::size_t n, off_t at) {
    return history_io::transferred(fd, at, __real_pwrite(fd, data, n, at), true);
}
ssize_t __wrap_pwrite64(int fd, const void* data, std::size_t n, off_t at) {
    return history_io::transferred(fd, at, __real_pwrite64(fd, data, n, at), true);
}
int __wrap_fsync(int fd) { return history_io::synced(fd, __real_fsync(fd)); }
int __wrap_fdatasync(int fd) { return history_io::synced(fd, __real_fdatasync(fd)); }
int __wrap_sync_file_range(int fd, off_t at, off_t n, unsigned flags) {
    return history_io::synced(fd, __real_sync_file_range(fd, at, n, flags));
}
}

namespace pineforge::detail::read_counters {
// One binding at admission. Logical identities survive TaSlots::grow and
// relocation; no identifier, callback or counter lives on an engine object.
struct Probe {
    history_io::Recording& out;

    void ring(const char* name, const DynamicRingBuffer<double>& ring) {
        auto& s = out.stores.emplace_back(name, "input");
        out.windows[&ring.buffer_] = &s;
        s.width = WindowValues<double>::kChunk * sizeof(double);
        s.line_limit = ring.cache_capacity().pages;
        s.allowance = ScratchRun::owning_budget(s.line_limit).value_or(out.budget);
        s.fixed = sizeof(ring);
    }

    template<class T>
    void slots(const char* name, const TaSlots<T>& values, const char* side) {
        auto& s = out.stores.emplace_back(name, side);
        out.windows[&values] = &s;
        if (values.backed_) out.windows[values.backed_.get()] = &s;
        s.width = WindowValues<T>::kChunk * sizeof(T);
        s.line_limit = values.cache_.pages;
        s.allowance = s.line_limit * ReadThroughCache::line_bytes(s.width);
        s.fixed = sizeof(values);
        out.resident(&values, values.flat_.capacity() * sizeof(T));
    }

    void bind(const Series<double>& series, const ta::MFI& mfi, const ta::RCI& rci,
              const ta::Median& median, const TradeLedger& ledger) {
        const auto run = ScratchRun::current();
        if (!run) throw std::runtime_error("scratch run observed=absent expected=installed");
        out.frame = sizeof(ScratchRun::Line);
        out.budget = run->budget_;
        const auto owner = out.budget - ScratchRun::share(out.budget);
        out.owners["series"] = {sizeof(series), owner};
        out.owners["mfi"] = {sizeof(mfi), 4 * owner};
        out.owners["rci"] = {sizeof(rci), owner};
        out.owners["median"] = {sizeof(median), owner};
        out.owners["ledger"] = {TradeLedger::resident_cache_bytes(0), ledger.ledger_cache_max_bytes()};
        out.owners["pool"] = {sizeof(ScratchRun), ScratchRun::share(out.budget)};
        ring("series", series.buf);
        ring("mfi.positive", mfi.pos_buffer_);
        ring("mfi.negative", mfi.neg_buffer_);
        ring("mfi.saved_positive", mfi.saved_pos_buffer_);
        ring("mfi.saved_negative", mfi.saved_neg_buffer_);
        slots("rci.price", rci.buffer_.slots_, "input");
        slots("rci.order", rci.order_, "output");
        slots("rci.rank", rci.price_rank_, "output");
        slots("median.price", median.buffer_.slots_, "input");
        slots("median.work", median.scratch_, "output");
    }
};
} // namespace pineforge::detail::read_counters

namespace history_io {
inline void bind(const pineforge::Series<double>& series, const pineforge::ta::MFI& mfi,
                 const pineforge::ta::RCI& rci, const pineforge::ta::Median& median,
                 const pineforge::TradeLedger& ledger) {
    rc::Probe{*active}.bind(series, mfi, rci, median, ledger);
}

inline void Recording::counters(std::ofstream& out) {
    out << "kind\tstore\tside\tscan\tpread64\tpwrite64\tdistinct_pages\tdistinct_write_pages"
           "\treloads\trelocation_pread64\trelocation_pwrite64\tsyncs\tlogical_reads\tlogical_writes"
           "\tlogical_read_pages\tlogical_write_pages\tcache_hw_bytes\tfixed_bytes\tallowance_bytes\n";
    auto row = [&](const char* kind, const Store& s, const std::string& name, const Traffic& t) {
        out << kind << '\t' << s.name << '\t' << s.side << '\t' << name << '\t'
            << t.reads << '\t' << t.writes << '\t' << t.read_pages.size() << '\t'
            << t.written_pages.size() << '\t' << t.reloads << '\t' << t.moving_reads << '\t'
            << t.moving_writes << '\t' << t.syncs << '\t' << t.logical_reads << '\t'
            << t.logical_writes << '\t' << t.logical_read_pages.size() << '\t'
            << t.logical_write_pages.size() << '\t' << s.cache.high << '\t' << s.fixed << '\t'
            << s.allowance << '\n';
    };
    for (const auto& s : stores) {
        Traffic aggregate;
        for (const auto& [id, t] : s.traffic) {
            row("scan", s, scans.at(id), t);
            aggregate.merge(t);
        }
        row("store", s, "all", aggregate);
    }
    // Rollups are separate from syscall rows. An owner limit is not an
    // extra allowance on top of its constituent columns or the pool.
    Size baseline = 0;
    for (const auto& [name, sizes] : owners) {
        Store s(name, "-");
        s.fixed = sizes.first;
        s.allowance = sizes.second;
        baseline += s.fixed;
        row("owner", s, "-", {});
    }
    auto peak = [&](const char* side, Water water, Size fixed) {
        Store s("cache", side);
        s.cache = water;
        s.fixed = fixed;
        row("peak", s, "-", {});
    };
    peak("input", inputs, 0);
    peak("output", outputs, 0);
    peak("shared", shared, 0);
    peak("all", total, baseline);
}

inline void Recording::stop1(std::ofstream& out, int n) const {
    out << "bars=" << n << " window=1 samples=" << n - 1 << " page_bytes=" << Run::page_bytes
        << " frame_bytes=" << frame << " x16_reference_one_bytes=1052672"
           " x16_reference_all_bytes=2631680\n";
    Size all = 0, private_bytes = 0, private_budget = 0;
    bool fits = true;
    for (const auto& s : stores) {
        if (s.name.compare(0, 4, "rci.") != 0) continue;
        const Size bytes = frame * s.pool_pages.size();
        const Size need = Cache::line_bytes(s.width) * s.private_pages.size();
        all += bytes;
        private_bytes += need;
        private_budget += s.allowance;
        fits &= need <= s.allowance;
        out << "store=" << s.name << " pages=" << s.pool_pages.size()
            << " working_set_bytes=" << bytes << " default_budget_bytes=" << budget
            << " fits=" << (bytes <= budget ? 'y' : 'n')
            << " private_lines=" << s.private_pages.size() << " private_line_payload=" << s.width
            << " private_working_set_bytes=" << need << " private_limit_lines=" << s.line_limit
            << " private_budget_bytes=" << s.allowance
            << " private_fits=" << (need <= s.allowance ? 'y' : 'n')
            << " cache_hw_bytes=" << s.cache.high << '\n';
    }
    out << "store=rci.all working_set_bytes=" << all << " default_budget_bytes=" << budget
        << " fits=" << (all <= budget ? 'y' : 'n') << " pool_budget_bytes=" << Run::share(budget)
        << " pool_fits=" << (all <= Run::share(budget) ? 'y' : 'n')
        << " private_working_set_bytes=" << private_bytes << " private_budget_bytes=" << private_budget
        << " private_fits=" << (fits ? 'y' : 'n') << '\n';
}

inline std::ofstream output(const std::string& path) {
    std::ofstream file;
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file.open(path);
    return file;
}

inline void Recording::write(const std::string& dir, int n) {
    if (passes["rci.sort"] != 2)
        throw std::runtime_error("RCI windows observed=" + std::to_string(passes["rci.sort"])
                                 + " expected=2");
    if (n >= 8192 && prices.size() != trace_limit)
        throw std::runtime_error("RCI price trace observed=" + std::to_string(prices.size())
                                 + " expected=" + std::to_string(trace_limit));
    auto counts = output(dir + "/counters.tsv");
    counters(counts);
    counts.close();
    auto stop = output(dir + "/stop1.txt");
    stop1(stop, n);
    stop.close();
    // Three independent ordinal sequences. Dashes mean that the sequence
    // ended, e.g. a fully resident sort has no physical page reads at all.
    auto sequence = output(dir + "/rci-trace.txt");
    sequence << "ordinal\tsort_store\tlogical_page\tprice_only_page\tpread_store\tfile_page\n";
    for (Size i = 0; i < std::max(trace.size(), physical.size()); ++i) {
        sequence << i + 1 << '\t';
        if (i < trace.size()) sequence << trace[i].store->name << '\t' << trace[i].page;
        else sequence << "-\t-";
        sequence << '\t';
        if (i < prices.size()) sequence << prices[i];
        else sequence << '-';
        sequence << '\t';
        if (i < physical.size()) sequence << physical[i].store->name << '\t' << physical[i].page;
        else sequence << "-\t-";
        sequence << '\n';
    }
    sequence.close();
}
} // namespace history_io

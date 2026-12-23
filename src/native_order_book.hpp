#pragma once

// Included within pineforge::native_order::native_order_v9 by native_order.cpp,
// after its file-local archive helpers and WorkingRequestCore::JournalStore.
// The include context preserves the existing helpers' linkage and lookup.

namespace {

// Compare the definition prefix of a just-decoded book record by walking the
// very same field lists as SaveAr/LoadAr. No output buffer or hash is involved:
// strings, vector lengths, tags, optional flags and every leaf must match.
// Raw leaves include padding, so a padding difference conservatively misses.
struct DefinitionMatchAr {
    static constexpr bool saving = true;
    ByteReader& input;
    bool matched = true;

    void raw(const void* value, std::size_t length) {
        if (!matched) return;
        if (length > input.remaining()) { matched = false; return; }
        const auto* bytes = static_cast<const unsigned char*>(value);
        unsigned char block[256];
        while (length) {
            const auto take = std::min(length, sizeof(block));
            input.raw(block, take);
            if (std::memcmp(block, bytes, take)) { matched = false; return; }
            bytes += take;
            length -= take;
        }
    }
    template <class T>
    void operator()(const T& item) {
        if (matched) archive_value(*this, const_cast<T&>(item));
    }
};

// One spilled book row, filed under its priority: where its serialized
// LiveRequest sits in the blob file. state 0: the row is spilled; 1: it came
// back (or ended) and its extent is free until revival or compaction.
struct BookSlot {
    uint64_t offset = 0;
    uint64_t length = 0;
    uint64_t incarnation = 0;
    uint64_t state = 0;
};

// The priority of a spilled row whose handle was re-priced, filed under its
// incarnation (a row that was never re-priced stands at its incarnation).
struct IncarnationSlot {
    uint64_t priority = 0;
    uint64_t state = 0;
};

// Table keys are big endian, so that byte order is numeric order.
std::string book_key(uint64_t value) {
    std::string key(8, '\0');
    for (std::size_t i = 0; i != 8; ++i) {
        key[i] = static_cast<char>((value >> (56 - 8 * i)) & 0xffu);
    }
    return key;
}

uint64_t book_key_value(const std::string& key) {
    uint64_t value = 0;
    for (const char byte : key) value = (value << 8) | static_cast<unsigned char>(byte);
    return value;
}

}  // namespace

// The working book's spilled rows: an ordered table keyed by priority (the
// repository's DiskIdTable, an AVL tree in a scratch file read by position, no
// resident nodes) whose values say where each row's serialized LiveRequest
// sits in a blob file, plus a second table that maps the incarnation of a
// re-priced row to its priority. Returning rows leave dead entries. A spill
// can reuse its own retired bytes, but walks still pay to skip dead entries
// until a rebuild. A small ring keeps copies of the last rows read.
struct WorkingRequestCore::BookSpill {
    static_assert(ResidentRows::book == kBookMax
        && ResidentRows::events == JournalStore::kMaxResident
        && ResidentRows::decoded == JournalStore::kChunk
            * std::tuple_size<decltype(JournalStore::cache)>::value);
    static constexpr std::size_t kSide = 8;
    using Transfer = std::array<unsigned char, 4096>;
    std::size_t transfer_bytes;
    CacheCapacity index_cache;
    mutable std::unique_ptr<Transfer> read_line;
    mutable uint64_t line_first = 0, line_end = 0;
    detail::DiskIdTable<BookSlot> rows;
    detail::DiskIdTable<IncarnationSlot> links;
    ExtFile blobs;
    std::string directory;
    uint64_t alive = 0;     // rows spilled and not yet back: the book's spilled count
    mutable uint64_t dead_work = 0;  // current dead entries plus skips since rebuild
    uint64_t garbage = 0;   // blob bytes no live entry reads
    mutable std::array<std::shared_ptr<LiveRequest>, kSide> side{};
    mutable std::size_t side_next = 0;
    // A read failure a reader that cannot throw handed over
    // (carry_book_read_failure); every later read of these rows throws it.
    std::exception_ptr failure;
    // book_lookup_reads: rows read back and table steps walked by lookups.
    mutable uint64_t lookup_rows = 0;
    mutable uint64_t lookup_steps = 0;
    // While somebody can still ask for the digest of the last report point, the bytes of every
    // row that stood here then stay as they are. No later row is written over them. Before more
    // rows have left than there is room for, or the files are written anew, the point is read.
    struct Gone {
        uint64_t priority;
        BookSlot slot;
    };
    static constexpr std::size_t kMostGone = 512;
    struct ReportPoint {
        PointReader read = nullptr;
        const void* reader = nullptr;
        bool waits = false;
        uint64_t end = 0;   // its rows lie before this place of the blob file, later ones behind
        uint64_t bytes = 0; // of those that have gone
        std::vector<Gone, detail::Live<Gone>> gone; // what has left since, by its priority
    } point;

    // The files stay unopened until the first row is written.
    explicit BookSpill(std::size_t bytes)
        : transfer_bytes(std::clamp<std::size_t>(bytes, 1, sizeof(Transfer))),
          index_cache{detail::ScratchRun::current() ? 0
              : std::min<std::size_t>(bytes / 4, 16 * 1024)},
          rows(index_cache), links(index_cache) {}

    // Which row leaves memory: the newest one that was there before the last print and follows
    // no price. What was sent since, and a trail that has started, are asked for again soon. If
    // there is no other row, the newest of all.
    static std::size_t leaves(const WorkingRequestCore& core) noexcept {
        const auto& live = core.live_;
        const uint64_t last_print = core.instance_->last_print;
        std::size_t from = 0, to = live.size(); // the rows stand in the order of their calls
        while (from != to) {
            const std::size_t middle = from + (to - from) / 2;
            if (live[middle].birth().acceptance_ordinal <= last_print) from = middle + 1;
            else to = middle;
        }
        while (from != 0 && std::holds_alternative<TrailTrack>(live[from - 1].trigger_state)) --from;
        return (from != 0 ? from : live.size()) - 1;
    }

    // Throws the carried failure, if any: an I/O failure as the typed
    // scratch failure (scratch_io_failed), typed allocation failure unchanged.
    void check() const {
        if (!failure) return;
        try {
            std::rethrow_exception(failure);
        } catch (const detail::AuxiliaryScratchIoError&) {
            throw;
        } catch (const std::system_error& error) {
            if (const auto* typed = dynamic_cast<const RunFailureInfo*>(&error))
                if (typed->run_failure_code() == RunFailureCode::out_of_memory) throw;
            throw detail::AuxiliaryScratchIoError(error);
        }
    }

    void set_directory(const std::string& value) {
        directory = value;
        rows.set_directory(value);
        links.set_directory(value);
        blobs.set_directory(value);
    }
    // A decoder owns its transfer buffer. Keep adjacent serialized rows
    // together in a separate line, including across compaction's copy loop.
    void read_blob(uint64_t offset, void* out, std::size_t size) const {
        if (index_cache.capacity_bytes >= sizeof(Transfer) && !read_line)
            read_line.reset(new (std::nothrow) Transfer);
        if (!read_line || size >= sizeof(Transfer) || offset > blobs.size()
            || size > blobs.size() - offset) {
            blobs.read(offset, out, size);
            return;
        }
        auto* dest = static_cast<unsigned char*>(out);
        while (size) {
            if (offset < line_first || offset >= line_end) {
                line_end = 0;
                line_first = offset - offset % read_line->size();
                const auto count = std::min<uint64_t>(read_line->size(), blobs.size() - line_first);
                blobs.read(line_first, read_line->data(), count);
                line_end = line_first + count;
            }
            const auto n = std::min<uint64_t>(size, line_end - offset);
            std::memcpy(dest, read_line->data() + (offset - line_first), n);
            dest += n;
            offset += n;
            size -= n;
        }
    }
    struct BlobInput {
        const BookSpill& book;
        uint64_t offset;
        uint64_t left;
        Transfer bytes;
        static std::size_t refill(void* context) {
            auto& source = *static_cast<BlobInput*>(context);
            const auto n = static_cast<std::size_t>(
                std::min<uint64_t>(source.book.transfer_bytes, source.left));
            source.book.read_blob(source.offset, source.bytes.data(), n);
            source.offset += n;
            source.left -= n;
            return n;
        }
        ByteReader reader(const BookSlot& slot) {
            offset = slot.offset;
            left = slot.length;
            return ByteReader(bytes.data(), left, this, refill);
        }
    };
    // A retired extent can be reused. For a live row stage the entire new
    // value before changing the slot, even when the lengths agree.
    void write_row(const LiveRequest& row, uint64_t offset, uint64_t length) {
        line_end = 0;
        Transfer buffer;
        const auto encode = [&](auto write) {
            auto left = length;
            auto emit = [&](const void* bytes, std::size_t n) {
                if (n > left) throw detail::ScratchIoError(EIO, "native book size changed");
                write(bytes, n);
                left -= n;
            };
            SpanningSaveAr<decltype(emit)> ar{emit, buffer.data(), transfer_bytes};
            ar(row);
            ar.flush();
            if (left) throw detail::ScratchIoError(EIO, "native book size changed");
        };
        if (offset == blobs.size()) blobs.append(encode);
        else encode([&](const void* bytes, std::size_t n) {
            blobs.write(offset, bytes, n);
            offset += n;
        });
    }
    // Writes `row` out and files it under its priority. The caller drops the
    // resident row once this has returned.
    void spill(const LiveRequest& row) {
        JournalSizeAr ar;
        ar(row);
        const uint64_t priority = row.priority();
        const uint64_t incarnation = row.handle().incarnation;
        BookSlot slot;
        slot.length = ar.length;
        slot.incarnation = incarnation;
        // Finish the record and its reverse link before publishing the slot.
        const auto write_slot = [&](uint64_t offset) {
            slot.offset = offset;
            write_row(row, offset, slot.length);
            if (priority != incarnation) {
                IncarnationSlot link;
                link.priority = priority;
                const auto linked = links.insert(book_key(incarnation), link);
                if (!linked.second) links.set(linked.first, link);
            }
            return slot;
        };
        const auto placed = rows.insert_with(book_key(priority), [&] {
            return write_slot(blobs.size());
        });
        if (placed.second) return;

        // Only a retired slot has bytes that no reader can still reach, and while a report
        // point waits its reader can.
        const BookSlot old = rows.get(placed.first);
        const bool reuse = !point.waits && old.state != 0 && old.length == slot.length;
        rows.set(placed.first, write_slot(reuse ? old.offset : blobs.size()));
        if (old.state != 0) {
            --dead_work;
            if (reuse) garbage -= old.length;
        } else {
            garbage += old.length;
        }
    }
    LiveRequest read(const WorkingRequestCore& core, uint64_t at) {
        return read(core, rows.get(at));
    }
    LiveRequest read(const WorkingRequestCore& core, const BookSlot& slot) {
        auto& peak = core.instance_->peaks.book_transfer;
        peak = std::max(peak, static_cast<std::size_t>(std::min<uint64_t>(slot.length, transfer_bytes)));
        BlobInput source{*this, 0, 0, {}};
        auto in = source.reader(slot);
        LoadAr ar{in};
        LiveRequest row;
        archive_io(ar, row);
        if (!row.definition) return row;
        row.traits = native_matching::order_traits(*row.definition);
        if (!core.journal_ || core.journal_->codec) return row;
        JournalStore& journal = *core.journal_;
        if (journal.noted) core.make_events();
        // Restrict the existing ordinal bisection to resident events: no cold
        // journal reads or new index. One O(log kMaxResident) lookup per book
        // decode, then O(definition bytes) equality, never a per-child scan.
        const auto position = journal.find_ordinal(row.birth().acceptance_ordinal, journal.first);
        if (!position) return row;
        const CommandEvent& event = journal.resident_at(*position);
        const DefinitionRef* resident = nullptr;
        if (const auto* accepted = std::get_if<AcceptedEvent>(&event)) {
            resident = &accepted->definition;
        } else if (const auto* replaced = std::get_if<ReplacedEvent>(&event)) {
            // A kept-handle re-price has the same handle but a new birth and
            // priority: only the successor can describe this book version.
            resident = &replaced->successor_definition;
        }
        if (!resident || !*resident || (*resident)->handle != row.handle()
            || (*resident)->birth != row.birth()
            || (*resident)->priority != row.definition->priority) return row;
        // LiveRequest's first field is its definition. Compare that entire
        // serialized prefix, including request (an owner's external openings
        // among it, handle by handle), predecessor, origin, root and
        // kept_binding; the decoded owner survives every mismatch unchanged.
        auto comparison = source.reader(slot);
        DefinitionMatchAr match{comparison};
        match(*resident);
        if (match.matched) row.definition = *resident;
        return row;
    }
    // The row as it was written, for a reader that only goes over it: its lists stay as they are
    // stored, and nothing of the run is made for it.
    LiveRequest read_written(const BookSlot& slot) const {
        BlobInput source{*this, 0, 0, {}};
        auto in = source.reader(slot);
        LoadAr ar{in};
        ar.openings_as_stored = true;
        LiveRequest row;
        archive_io(ar, row);
        return row;
    }
    // The spilled row filed under `priority`.
    bool find(uint64_t priority, BookSlot* slot, uint64_t* at) const {
        const auto found = rows.find(book_key(priority));
        if (!found) return false;
        const BookSlot value = rows.get(*found);
        if (value.state != 0) return false;
        *slot = value;
        *at = *found;
        return true;
    }
    uint64_t priority_of(uint64_t incarnation) const {
        const auto found = links.find(book_key(incarnation));
        if (found) {
            const IncarnationSlot link = links.get(*found);
            if (link.state == 0) return link.priority;
        }
        return incarnation;
    }
    // The entry at `at` stops being a spilled row: it came back, or it ended.
    // Two steps, so the caller can make its own change between them. The row
    // entry is the one that publishes: retire_row writes first and may throw
    // while the caller has changed nothing; retired then counts the dead entry
    // and tombstones the link of a re-priced row. A link left standing by a
    // failed write is harmless: a lookup through it names a priority whose row
    // entry is dead, and BookSpill::find answers no row.
    void retire_row(uint64_t at, BookSlot slot) {
        if (point.gone.size() == kMostGone) read_point();
        if (point.waits) point.gone.reserve(kMostGone); // retired finds room there
        slot.state = 1;
        rows.set(at, slot);
    }
    void retired(const BookSlot& slot, uint64_t priority) noexcept {
        if (point.waits && slot.offset < point.end) {
            const auto behind = std::lower_bound(point.gone.begin(), point.gone.end(), priority,
                [](const Gone& row, uint64_t value) { return row.priority < value; });
            point.gone.insert(behind, Gone{priority, slot});
            point.bytes += slot.length;
        } else {
            garbage += slot.length;
        }
        ++dead_work;
        if (priority == slot.incarnation) return;
        try {
            const auto found = links.find(book_key(slot.incarnation));
            if (found) {
                IncarnationSlot link = links.get(*found);
                link.state = 1;
                links.set(*found, link);
            }
        } catch (...) {
        }
    }
    uint64_t alive_from(uint64_t at) const {
        // Reuse can leave a sparse index indefinitely. Count each skip toward
        // the existing row budget; only a writer may rebuild the table.
        while (at != 0 && rows.get(at).state != 0) {
            ++dead_work;
            at = rows.next_sorted(at);
        }
        return at;
    }
    uint64_t first_alive() const { return alive_from(rows.first_sorted()); }
    uint64_t next_alive(uint64_t at) const { return alive_from(rows.next_sorted(at)); }
    uint64_t priority_at(uint64_t at) const { return book_key_value(rows.key(at)); }
    // The digest of this report point can be asked for as long as no other one is kept.
    void keep_point(PointReader read, const void* reader) noexcept {
        let_point_go();
        point.read = read;
        point.reader = reader;
        point.end = blobs.size();
        point.waits = true;
    }
    void let_point_go() noexcept {
        point.waits = false;
        point.gone.clear();
        garbage += std::exchange(point.bytes, 0);
    }
    // Has the digest made that somebody can still ask for. Behind that no row is held for it.
    void read_point() {
        if (point.waits) point.read(point.reader);
        check();
    }
    // Goes on to the next row that stood here at the report point.
    void find_past(PastCursor& cursor) const {
        constexpr auto none = std::numeric_limits<uint64_t>::max();
        while (cursor.at != 0 && rows.get(cursor.at).offset >= point.end)
            cursor.at = next_alive(cursor.at);
        const uint64_t here = cursor.at != 0 ? priority_at(cursor.at) : none;
        const uint64_t gone = cursor.gone != point.gone.size() ? point.gone[cursor.gone].priority : none;
        cursor.has_left = gone < here;
        cursor.priority = std::min(here, gone);
    }
    // Keeps a copy of a spilled row alive for a reader; the last kSide copies
    // stay valid. keep hands the copy to a reader that holds it itself (the
    // ring and the reader share it, so it lives until both let go); stash
    // answers a bare pointer. The ring is no cache: every read makes a new copy.
    std::shared_ptr<LiveRequest> keep(LiveRequest row) const {
        auto kept = std::make_shared<LiveRequest>(std::move(row));
        side[side_next] = kept;
        side_next = (side_next + 1) % side.size();
        return kept;
    }
    const LiveRequest* stash(LiveRequest row) const { return keep(std::move(row)).get(); }
    bool worth_compacting() const {
        return dead_work > 2 * alive + 64
            || garbage + point.bytes > blobs.size() / 2 + (uint64_t{1} << 20);
    }
    // Rebuilds both tables and the blob file from the entries that still
    // stand. Table offsets taken before are no longer valid.
    void compact() {
        read_point();
        detail::DiskIdTable<BookSlot> fresh_rows(index_cache);
        detail::DiskIdTable<IncarnationSlot> fresh_links(index_cache);
        ExtFile fresh_blobs;
        if (!directory.empty()) {
            fresh_rows.set_directory(directory);
            fresh_links.set_directory(directory);
            fresh_blobs.set_directory(directory);
        }
        Transfer buffer;
        for (uint64_t at = first_alive(); at != 0; at = next_alive(at)) {
            BookSlot slot = rows.get(at);
            slot.offset = fresh_blobs.append([&](auto write) {
                for (uint64_t copied = 0; copied < slot.length;) {
                    const auto n = static_cast<std::size_t>(
                        std::min<uint64_t>(slot.length - copied, transfer_bytes));
                    read_blob(slot.offset + copied, buffer.data(), n);
                    write(buffer.data(), n);
                    copied += n;
                }
            });
            const std::string key = rows.key(at);
            const uint64_t priority = book_key_value(key);
            fresh_rows.insert(key, slot);
            if (priority != slot.incarnation) {
                IncarnationSlot link;
                link.priority = priority;
                fresh_links.insert(book_key(slot.incarnation), link);
            }
        }
        rows = std::move(fresh_rows);
        links = std::move(fresh_links);
        line_end = 0;
        blobs = std::move(fresh_blobs);
        dead_work = 0;
        garbage = 0;
    }
};

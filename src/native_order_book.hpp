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
    uint64_t stamp = 0;
    uint64_t dormancy = 0;  // bit 0: dormant; bit 1: Other rather than Limit; 2, 3: found_alone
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
    // How many times compact rebuilt the tables: a table offset taken before
    // a rebuild names nothing after it (hold_scanned). Storage metadata, like
    // the offsets themselves, so nothing folds it.
    uint64_t generation = 0;
    mutable std::array<std::shared_ptr<LiveRequest>, kSide> side{};
    mutable std::size_t side_next = 0;
    // A read failure a reader that cannot throw handed over
    // (carry_book_read_failure); every later read of these rows throws it.
    std::exception_ptr failure;
    // book_lookup_reads: rows read back and table steps walked by lookups.
    mutable uint64_t lookup_rows = 0;
    mutable uint64_t lookup_steps = 0;

    using Reach = NativeExecutionConsumer::DormantReach;
    struct ResidentMeta {
        uint64_t priority = 0;
        double initial = 0.0;
        unsigned char dormant = 0;
        unsigned char cls = 0;
    };
    struct DormantSpec {
        double level = 0.0;
        double initial = 0.0;
        unsigned char cls = 0;
        bool ge = false;
    };
    struct SweepRegister {
        uint64_t seq = 0;
        uint64_t cur = 0;
        uint64_t prev = 0;
        uint64_t W = 0;
        uint64_t max_acceptance = 0;
        int64_t max_floor = std::numeric_limits<int64_t>::lowest();
        uint64_t spilled_dormant = 0;
        bool in_progress = false;
        bool guarded = false;
    };
    // the core is move-only (copy deleted), so stamps and registers need no snapshot or rollback.
    // Together they define the exact decoded allowance;
    // neither they nor the derived level index add a hashed byte.
    std::vector<ResidentMeta> resident;
    std::array<SweepRegister, 2> reg{};
    detail::CommandScratchStore* level_index = nullptr;  // borrowed run workspace
    uint64_t active_spilled = 0;  // rows in the file for which a price reads the whole book
    uint64_t alone_spilled = 0;   // awake rows in the file that a price finds by themselves
    uint64_t first_alone = 0;     // none of them stands before this place
    uint64_t spilled_book_closes = 0;
    uint64_t resident_dormant = 0;
    bool middle_spill = false;  // only in an explicit candidate-free consumer scope
    bool ever_spilled = false;
    bool poison = false;  // permanent; class/active-spill guards are per point
    uint64_t poison_events = 0;
    mutable uint64_t projected_reads = 0;
    uint64_t class_guard_failures = 0;

    BookSpill(const std::vector<LiveRequest>& live, std::size_t bytes)
        : transfer_bytes(std::clamp<std::size_t>(bytes, 1, sizeof(Transfer))),
          index_cache{detail::ScratchRun::current() ? 0
              : std::min<std::size_t>(bytes / 4, 16 * 1024)},
          rows(index_cache), links(index_cache) {
        // A fixed resident book, not a key/population admission limit. Files
        // remain unopened until the existing spill path first writes them.
        resident.reserve(kBookMax + 1);
        for (const auto& row : live) resident.push_back(active_meta(row.priority()));
    }
    static ResidentMeta active_meta(uint64_t priority) noexcept {
        ResidentMeta meta;
        meta.priority = priority;
        return meta;
    }
    uint64_t sleeping() const noexcept {
        return resident_dormant + reg[0].spilled_dormant + reg[1].spilled_dormant;
    }
    void assert_index_complete() const noexcept {
#ifndef NDEBUG
        if (poison || !level_index) return;
        // Put/erase verify exact keys/incarnations; this independent census
        // closes the membership induction and catches a tolerated stale key
        // after promotion as well as a missing or duplicate admission.
        assert(!level_index->transaction_active());
        assert(level_index->record_count() == sleeping());
#endif
    }
    void assert_aligned(const WorkingRequestCore& core) const noexcept {
        assert(resident.size() == core.live_.size());
#ifndef NDEBUG
        for (std::size_t i = 0; i != resident.size(); ++i)
            assert(resident[i].priority == core.live_[i].priority());
#endif
        assert_index_complete();
        (void)core;
    }
    static BookSpill& ensure(WorkingRequestCore& core) {
        if (!core.book_spill_) {
            auto created = std::make_shared<BookSpill>(core.live_, core.instance_->order_transfer_bytes);
            const auto& directory = core.scratch_directory();
            if (!directory.empty()) created->set_directory(directory);
            core.book_spill_ = std::move(created);
        }
        return *core.book_spill_;
    }

    static bool dormant_class(const WorkingRequestCore& core, const LiveRequest& row,
                              DormantSpec& spec) noexcept {
        if (!row.definition || !std::holds_alternative<BookTransaction>(row.authority)
            || !std::holds_alternative<Independent>(row.request().owner)
            || !std::holds_alternative<NoGroup>(row.request().group)
            || !std::holds_alternative<Absolute>(row.request().anchor)
            || !std::holds_alternative<PendingNone>(row.pending)) return false;
        const auto& request = row.request();
        const auto* sized = as_host_sized(request.intent);
        if (!as_transact(request.intent) && !as_reverse_to(request.intent)
            && !(sized && sized->kind == HostSizedKind::Open && sized->side)) return false;
        const auto* remaining = std::get_if<RemainingUnits>(&row.remaining);
        if (!remaining || !std::isfinite(remaining->q) || !(remaining->q > 0.0)
            || !std::holds_alternative<AllowanceUnits>(row.allowance)) return false;
        const bool buy = core.working_is_buy(row);
        spec.cls = 1;
        if (const auto* limit = std::get_if<Limit>(&request.trigger)) {
            if (!std::holds_alternative<LimitReady>(row.trigger_state)) return false;
            spec.cls = 0;
            spec.level = limit->price;
            spec.ge = buy;
        } else if (const auto* stop = std::get_if<Stop>(&request.trigger)) {
            if (!std::holds_alternative<StopIdle>(row.trigger_state)) return false;
            spec.level = stop->price;
            spec.ge = !buy;
        } else if (const auto* stop_limit = std::get_if<StopLimit>(&request.trigger)) {
            if (std::holds_alternative<StopLimitPending>(row.trigger_state)) {
                spec.level = stop_limit->stop;
                spec.ge = !buy;
            } else if (std::holds_alternative<StopLimitLive>(row.trigger_state)) {
                spec.level = stop_limit->limit;
                spec.ge = buy;
            } else return false;
        } else return false;
        if (!std::isfinite(spec.level)) return false;
        const Allowance eager = core.evaluated_allowance(row, 0);
        spec.initial = std::get<AllowanceUnits>(eager).initial;
        return true;
    }

    // A representative of each equivalence class calls the BASE permission
    // function. Limit is its own class; Stop and both StopLimit legs share
    // every non-market driver permission. CurrentExecution's shape gate also
    // excludes all of them when only the provenance says CurrentExecution.
    static bool class_permitted(const WorkingRequestCore& core,
                                const EvaluationContext& context, unsigned cls) noexcept {
        const Trigger trigger = cls == 0 ? Trigger{Limit{}} : Trigger{Stop{}};
        const TriggerState state = cls == 0 ? TriggerState{LimitReady{}}
                                            : TriggerState{StopIdle{}};
        bool permitted = core.trigger_permits_driver(trigger, state, context.driver_class,
                                                     context.existing_matching_bit);
        if (context.cursor.point.provenance == NativePriceProvenance::CurrentExecution)
            permitted = false;
        return permitted;
    }
    bool fast_path_ok(const WorkingRequestCore& core,
                      const EvaluationContext& context) const noexcept {
        assert_aligned(core);
        // A store made for the rows of a large book gets its index with the
        // first row that falls asleep. Until then nobody has to be woken.
        if (poison || (!level_index && sleeping() != 0) || active_spilled != 0
            || resident.size() != core.live_.size()) return false;
        if (failure) return false;
        return class_guards_ok(core, context);
    }
    bool class_guards_ok(const WorkingRequestCore& core,
                         const EvaluationContext& context) const noexcept {
        for (unsigned cls = 0; cls != reg.size(); ++cls) {
            const auto& r = reg[cls];
            if (r.guarded && class_permitted(core, context, cls)
                && (context.cursor.point.ordinal <= r.max_acceptance
                    || context.cursor.point.effective_time_ms < r.max_floor)) {
                return false;
            }
        }
        return true;
    }
    std::uint64_t watermark_for_test() const noexcept { return reg[0].W; }

    using LevelKey = std::array<std::byte, 17>;
    using IndexValue = std::array<std::byte, 8>;
    static void store_be(std::byte* out, uint64_t word) noexcept {
        for (unsigned i = 0; i != 8; ++i)
            out[i] = static_cast<std::byte>((word >> (56 - 8 * i)) & 0xffu);
    }
    static uint64_t load_be(const std::byte* in) noexcept {
        uint64_t word = 0;
        for (unsigned i = 0; i != 8; ++i)
            word = (word << 8) | std::to_integer<unsigned char>(in[i]);
        return word;
    }
    static LevelKey level_key(const DormantSpec& spec, uint64_t priority) noexcept {
        LevelKey key{};
        key[0] = static_cast<std::byte>(2 * spec.cls + (spec.ge ? 0 : 1));
        const double level = spec.level == 0.0 ? 0.0 : spec.level;
        uint64_t bits = 0;
        std::memcpy(&bits, &level, sizeof(bits));
        uint64_t ordered = bits & (uint64_t{1} << 63) ? ~bits : bits ^ (uint64_t{1} << 63);
        if (spec.ge) ordered = ~ordered;
        store_be(key.data() + 1, ordered);
        store_be(key.data() + 9, priority);
        return key;
    }
    static double key_level(const LevelKey& key) noexcept {
        uint64_t ordered = load_be(key.data() + 1);
        if ((std::to_integer<unsigned char>(key[0]) & 1u) == 0) ordered = ~ordered;
        const uint64_t bits = ordered & (uint64_t{1} << 63)
                ? ordered ^ (uint64_t{1} << 63) : ~ordered;
        double level = 0.0;
        std::memcpy(&level, &bits, sizeof(level));
        return level;
    }
    // Keep the key at the working level. On both admission and wake,
    // include the first print that rounds into the order's region.
    static bool reached(const Reach& reachable, bool ge, double level,
                        const native_matching::GridThreshold& grid) noexcept {
        const double edge = native_matching::grid_region_threshold(level, ge, grid);
        return reachable(ge, ge ? std::max(level, edge) : std::min(level, edge));
    }
    static bool reached_key(const Reach& reachable, const LevelKey& key,
                            const native_matching::GridThreshold& grid = {}) noexcept {
        return reached(reachable, (std::to_integer<unsigned char>(key[0]) & 1u) == 0,
                       key_level(key), grid);
    }
    static detail::ScratchStatus compare_keys(void*, const detail::ScratchByteSource& a,
            const detail::ScratchByteSource& b, int& order) noexcept {
        LevelKey left{}, right{};
        if (a.size() > left.size() || b.size() > right.size())
            return detail::ScratchStatus::programming_error;
        auto status = a.read(0, {left.data(), static_cast<std::size_t>(a.size())});
        if (status != detail::ScratchStatus::ok) return status;
        status = b.read(0, {right.data(), static_cast<std::size_t>(b.size())});
        if (status != detail::ScratchStatus::ok) return status;
        order = std::memcmp(left.data(), right.data(),
                            static_cast<std::size_t>(std::min(a.size(), b.size())));
        if (order == 0) order = a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
        return detail::ScratchStatus::ok;
    }
    static detail::ScratchKeyOrder index_order() noexcept {
        return {UINT64_C(0x5046424f4f4b0001), nullptr, compare_keys};
    }
    void index_failed() noexcept {
        if (!poison) ++poison_events;
        poison = true;
        if (level_index && level_index->transaction_active()) (void)level_index->rollback();
    }
    bool index_ok(detail::ScratchStatus status) noexcept {
        if (status == detail::ScratchStatus::ok) return true;
        index_failed();
        return false;
    }
    // The first record of each list, kept beside the index. A print asks these
    // four; only a list whose first record has left is read again.
    struct FirstLevel {
        bool known = false;
        bool any = false;
        LevelKey key{};
        uint64_t incarnation = 0;
    };
    std::array<FirstLevel, 4> first_levels{};

    void bind_index(detail::CommandScratchStore* store) noexcept {
        level_index = store;
        first_levels = {};
        // Every list of an empty index is known to be empty.
        for (auto& first : first_levels) first.known = store && store->record_count() == 0;
    }
    bool index_put(const LevelKey& key, uint64_t incarnation) noexcept {
        if (poison || !level_index) return false;
        IndexValue value{};
        store_be(value.data(), incarnation);
        const detail::ScratchSpanSource key_source({key.data(), key.size()});
        const detail::ScratchSpanSource value_source({value.data(), value.size()});
        detail::ScratchHandle handle = detail::scratch_no_handle;
        if (!index_ok(level_index->begin())
            || !index_ok(level_index->put(key_source, value_source, handle))
            || !index_ok(level_index->commit(detail::ScratchDurability::buffered))) return false;
        auto& first = first_levels[std::to_integer<unsigned>(key[0])];
        if (first.known && (!first.any || key < first.key)) first = {true, true, key, incarnation};
        return true;
    }
    bool index_record(detail::ScratchHandle handle, LevelKey& key,
                      IndexValue& value) noexcept {
        detail::ScratchRecordInfo info;
        if (!index_ok(level_index->point(handle, info))) return false;
        if (info.key_bytes != key.size() || info.value_bytes != value.size()) {
            index_failed();
            return false;
        }
        return index_ok(level_index->read(handle, detail::ScratchField::key, 0,
                                          {key.data(), key.size()}))
            && index_ok(level_index->read(handle, detail::ScratchField::value, 0,
                                          {value.data(), value.size()}));
    }
    // Makes the first record of a list known. False when the index failed.
    bool read_first(unsigned list) noexcept {
        if (first_levels[list].known) return true;
        const std::byte prefix = static_cast<std::byte>(list);
        const detail::ScratchSpanSource probe({&prefix, 1});
        detail::ScratchHandle handle = detail::scratch_no_handle;
        const auto status = level_index->lower_bound(probe, handle);
        unsigned found = static_cast<unsigned>(first_levels.size());
        if (status != detail::ScratchStatus::end) {
            LevelKey key{};
            IndexValue value{};
            if (!index_ok(status) || !index_record(handle, key, value)) return false;
            found = std::to_integer<unsigned>(key[0]);
            if (found >= first_levels.size()) { index_failed(); return false; }
            first_levels[found] = {true, true, key, load_be(value.data())};
        }
        // List prefixes increase in index order. The lists before the one
        // that was found are empty; past the last key all of them are.
        for (; list < found; ++list) first_levels[list] = {true, false, {}, 0};
        return true;
    }
    void erase_index(const WorkingRequestCore& core, const LiveRequest& row) noexcept {
        if (poison || !level_index) return;
        DormantSpec spec;
        if (!dormant_class(core, row, spec)) { index_failed(); return; }
        const LevelKey key = level_key(spec, row.priority());
        const detail::ScratchSpanSource source({key.data(), key.size()});
        detail::ScratchHandle handle = detail::scratch_no_handle;
        if (!index_ok(level_index->lower_bound(source, handle))) return;
        LevelKey actual{};
        IndexValue value{};
        if (handle == detail::scratch_no_handle) { index_failed(); return; }
        if (!index_record(handle, actual, value)) return;
        if (actual != key || load_be(value.data()) != row.handle().incarnation) {
            index_failed();
            return;
        }
        if (!index_ok(level_index->begin())) return;
        if (!index_ok(level_index->erase(handle))) return;
        if (!index_ok(level_index->commit(detail::ScratchDurability::buffered))) return;
        auto& first = first_levels[std::to_integer<unsigned>(key[0])];
        assert(!first.known || (first.any && !(key < first.key)));
        if (first.key == key) first.known = false;
    }

    static bool join(WorkingRequestCore& core, const RequestHandle& handle,
                     const EvaluationContext& context, const DormantSpec& spec) {
        if (!core.book_spill_ || !names_run(handle, core.identity_)) return false;
        auto& book = *core.book_spill_;
        if (!book.fast_path_ok(core, context)) return false;
        const std::size_t at = core.repriced_.empty()
                ? book_position<false>(core.live_, handle.incarnation)
                : core.repriced_position(handle.incarnation);
        if (at == core.live_.size() || book.resident[at].dormant) return false;
        const auto& row = core.live_[at];
        if (!class_permitted(core, context, spec.cls)
            || !point_eligible(row.birth(), context.cursor.point.ordinal,
                               context.cursor.point.effective_time_ms)) return false;
        const auto& allowance = std::get<AllowanceUnits>(row.allowance);
        if (allowance.point_ordinal != context.cursor.point.ordinal
            || allowance.initial != spec.initial || allowance.left != spec.initial) return false;
        // The first join can create the pimpl after the point's begin bridge.
        // No older dormant row exists then; subsequent begin calls are no-ops.
        book.begin(core, context);
        if (!book.index_put(level_key(spec, row.priority()), handle.incarnation)) return false;
        ResidentMeta meta;
        meta.priority = row.priority();
        meta.initial = spec.initial;
        meta.dormant = 1;
        meta.cls = spec.cls;
        book.resident[at] = meta;
        ++book.resident_dormant;
        auto& r = book.reg[spec.cls];
        r.max_acceptance = std::max(r.max_acceptance, row.birth().acceptance_ordinal);
        r.max_floor = std::max(r.max_floor, row.birth().decision_time_lower_bound);
        r.guarded = true;
        book.assert_aligned(core);
        return true;
    }
    void wake_resident(WorkingRequestCore& core, std::size_t at) noexcept {
        assert_aligned(core);
        if (!resident[at].dormant) return;
        erase_index(core, core.live_[at]);
        resident[at].dormant = 0;
        --resident_dormant;
        assert_index_complete();
    }
    void wake_on_classify(WorkingRequestCore& core, std::size_t at) noexcept {
        wake_resident(core, at);
        assert(!resident[at].dormant);
    }
    uint64_t wake_by_price(WorkingRequestCore& core, const EvaluationContext& context,
                          const Reach& reachable, const native_matching::GridThreshold& grid) {
        if (!level_index || !fast_path_ok(core, context)) return 0;
        uint64_t woken = 0;
        for (unsigned list = 0; list != first_levels.size(); ++list) {
            if (!class_permitted(core, context, list / 2)) continue;
            while (fast_path_ok(core, context) && read_first(list)) {
                const auto& first = first_levels[list];
                if (!first.any || !reached_key(reachable, first.key, grid)) break;
                const uint64_t priority = load_be(first.key.data() + 9);
                const uint64_t incarnation = first.incarnation;
                const std::size_t at = book_position<true>(core.live_, priority);
                if (at != core.live_.size()) {
                    if (core.live_[at].handle().incarnation != incarnation
                        || !resident[at].dormant) { index_failed(); return woken; }
                    wake_resident(core, at);
                } else {
                    std::size_t promoted = 0;
                    try {
                        if (core.promote_book_row(incarnation, &promoted)) {
                            ++woken;
                            continue;
                        }
                    } catch (const std::bad_alloc&) {
                        // Admission/waking is derived work. A failed decode
                        // or reservation leaves eager matching authoritative.
                        index_failed();
                        return woken;
                    }
                    index_failed();
                    return woken;
                }
                ++woken;
            }
        }
        return woken;
    }

    void begin(WorkingRequestCore& core, const EvaluationContext& context) {
        assert_aligned(core);
        for (unsigned cls = 0; cls != reg.size(); ++cls) {
            if (!class_permitted(core, context, cls)) continue;
            auto& r = reg[cls];
            const uint64_t point = context.cursor.point.ordinal;
            if (r.cur == point) continue;
            // Dormant bookkeeping failure poisons only the acceleration index;
            // the valid run stays on eager matching with no recovery pass.
            if (r.seq == std::numeric_limits<uint64_t>::max()) {
                index_failed();
                return;
            }
            if (r.spilled_dormant != 0
                && core.epoch_ > std::numeric_limits<uint64_t>::max() - 2) {
                index_failed();
                return;
            }
            ++r.seq;
            r.prev = r.cur;
            r.cur = point;
            r.W = 0;
            r.in_progress = true;
            if (r.spilled_dormant != 0) core.epoch_ += 2;
        }
    }
    void sweep(WorkingRequestCore& core, uint64_t priority, bool finish) {
        assert_aligned(core);
        uint64_t first_priority = std::numeric_limits<uint64_t>::max();
        bool pending = false;
        for (const auto& r : reg) {
            if (!r.in_progress) continue;
            first_priority = std::min(first_priority, r.W);
            pending = true;
        }
        if (!pending) return;
        const auto first = std::lower_bound(resident.begin(), resident.end(), first_priority,
                [](const ResidentMeta& meta, uint64_t value) { return meta.priority < value; });
        // Only the not-yet-swept interval, in priority order across both
        // classes. Earlier winners' prefixes are never walked again.
        for (std::size_t i = static_cast<std::size_t>(first - resident.begin());
             i != resident.size() && (finish || resident[i].priority < priority); ++i) {
            const auto& meta = resident[i];
            if (!meta.dormant) continue;
            const auto& r = reg[meta.cls];
            if (!r.in_progress || meta.priority < r.W
                || (!finish && meta.priority >= priority)) continue;
            auto& allowance = core.live_[i].allowance;
            const auto* units = std::get_if<AllowanceUnits>(&allowance);
            if (units && units->point_ordinal == r.cur) continue;
            if (core.epoch_ > std::numeric_limits<uint64_t>::max() - 2)
                throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                                  "native working-request epoch exhausted");
            allowance = AllowanceUnits{r.cur, meta.initial, meta.initial};
            core.epoch_ += 2;
        }
        for (auto& r : reg) {
            if (r.in_progress) r.W = finish ? std::numeric_limits<uint64_t>::max()
                                           : std::max(r.W, priority);
        }
    }
    void advance(WorkingRequestCore& core, uint64_t priority) { sweep(core, priority, false); }
    void complete(WorkingRequestCore& core, bool finish_sweep) {
        // A failed or unwinding point keeps partial W; no recovery is intended.
        if (!finish_sweep) return;
        sweep(core, std::numeric_limits<uint64_t>::max(), true);
        for (auto& r : reg) r.in_progress = false;
    }
    void project(const WorkingRequestCore& core, const BookSlot& slot,
                 LiveRequest& row) const noexcept {
        if ((slot.dormancy & 1u) == 0) return;
        const auto& r = reg[(slot.dormancy >> 1) & 1u];
        if (slot.stamp >= r.seq) return;
        uint64_t point = r.cur;
        if (r.in_progress && row.priority() >= r.W) {
            if (slot.stamp >= r.seq - 1) return;
            point = r.prev;
        }
        // The base evaluated_allowance formula is the single allowance calculation.
        const Allowance eager = core.evaluated_allowance(row, point);
        const auto& expected = std::get<AllowanceUnits>(eager);
        const auto* before = std::get_if<AllowanceUnits>(&row.allowance);
        if (!before || before->point_ordinal != expected.point_ordinal
            || before->initial != expected.initial || before->left != expected.left)
            ++projected_reads;
        row.allowance = eager;
    }
    // The side ring is a KEEPALIVE, never a lookup cache. A copy held across
    // a watermark change stays frozen exactly as in base; project only at read.

    std::size_t spill_index(const WorkingRequestCore& core) const noexcept {
        assert_aligned(core);
        // Retained winners and candidates require back-only spills. Middle
        // erasure requires a consumer scope with no retained resident alias;
        // completing an allowance sweep alone never grants that scope.
        const bool may_erase = middle_spill;
        if (may_erase)
            for (std::size_t i = resident.size(); i != 0; --i)
                if (resident[i - 1].dormant) return i - 1;
        return core.live_.size() - 1;
    }
    // An awake row in the file that a walk at a price finds by itself. The order machine
    // has the price of a plain order, so the walk needs its number alone and puts it to
    // sleep. A market order asks for its place there: that one row is read.
    static constexpr uint64_t kPlain = 4, kMarket = 8;
    static uint64_t found_alone(const LiveRequest& row) noexcept {
        const auto& trigger = row.request().trigger;
        if (std::holds_alternative<Market>(trigger)) return kMarket;
        return std::holds_alternative<BookTransaction>(row.authority)
            && std::holds_alternative<NoGroup>(row.request().group)
            && !std::holds_alternative<Trail>(trigger) ? kPlain : 0;
    }
    // Does a walk at a price have a question that takes the whole book? The order machine
    // has the price of a child that waits for its parent, and of a close of one opening.
    // Only a trail still asks for its best price there.
    static bool asked_at_a_price(const LiveRequest& row) noexcept {
        return found_alone(row) == 0
            && (std::holds_alternative<Trail>(row.request().trigger)
                || !(std::holds_alternative<Wait>(row.authority)
                     || std::holds_alternative<OpeningClose>(row.authority)));
    }
    void drop_spilled(WorkingRequestCore& core, std::size_t at) noexcept {
        const ResidentMeta meta = resident[at];
        if (!meta.dormant && found_alone(core.live_[at]) != 0)
            first_alone = alone_spilled++ ? std::min(first_alone, meta.priority) : meta.priority;
        if (meta.dormant) {
            --resident_dormant;
            ++reg[meta.cls].spilled_dormant;
        } else active_spilled += asked_at_a_price(core.live_[at]);
        if (std::holds_alternative<BookClose>(core.live_[at].authority))
            ++spilled_book_closes;
        if (at + 1 == core.live_.size()) {
            core.live_.pop_back();
            resident.pop_back();
        } else {
            assert(middle_spill);
            core.live_.erase(core.live_.begin() + static_cast<std::ptrdiff_t>(at));
            resident.erase(resident.begin() + static_cast<std::ptrdiff_t>(at));
        }
        ever_spilled = true;
        ++alive;
        assert_aligned(core);
    }
    void promoted(WorkingRequestCore& core, const BookSlot& slot, std::size_t at) noexcept {
        if ((slot.dormancy & (kPlain | kMarket)) != 0) --alone_spilled;
        const auto& row = core.live_[at];
        if (std::holds_alternative<BookClose>(row.authority)) --spilled_book_closes;
        if ((slot.dormancy & 1u) != 0) {
            erase_index(core, row);
            --reg[(slot.dormancy >> 1) & 1u].spilled_dormant;
        } else active_spilled -= asked_at_a_price(row);
        resident.insert(resident.begin() + static_cast<std::ptrdiff_t>(at),
                        active_meta(row.priority()));
        assert_aligned(core);
    }
    void pushed(const WorkingRequestCore& core) noexcept {
        resident.push_back(active_meta(core.live_.back().priority()));
        assert_aligned(core);
    }
    void erasing(std::size_t at) noexcept {
        assert(!resident[at].dormant);
        resident.erase(resident.begin() + static_cast<std::ptrdiff_t>(at));
    }
    void replacing(std::size_t at, uint64_t priority) noexcept {
        assert(!resident[at].dormant);
        std::rotate(resident.begin() + static_cast<std::ptrdiff_t>(at),
                    resident.begin() + static_cast<std::ptrdiff_t>(at + 1), resident.end());
        resident.back() = active_meta(priority);
    }
    bool scan_spilled_closes() const noexcept {
        return spilled_book_closes != 0;
    }
    bool carries_read_failure() const noexcept {
        return ever_spilled;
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
    void spill(const LiveRequest& row, const ResidentMeta& meta) {
        JournalSizeAr ar;
        ar(row);
        const uint64_t priority = row.priority();
        const uint64_t incarnation = row.handle().incarnation;
        BookSlot slot;
        slot.length = ar.length;
        slot.incarnation = incarnation;
        if (meta.dormant) {
            const auto& r = reg[meta.cls];
            slot.dormancy = 1u | (uint64_t{meta.cls} << 1);
            slot.stamp = r.seq;
            if (r.in_progress && priority >= r.W && r.seq != 0) {
                slot.stamp = r.seq - 1;
            }
        } else slot.dormancy = found_alone(row);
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

        // Only a retired slot has bytes that no reader can still reach.
        const BookSlot old = rows.get(placed.first);
        const bool reuse = old.state != 0 && old.length == slot.length;
        rows.set(placed.first, write_slot(reuse ? old.offset : blobs.size()));
        if (old.state != 0) {
            --dead_work;
            if (reuse) garbage -= old.length;
        } else {
            garbage += old.length;
        }
    }
    LiveRequest read(const WorkingRequestCore& core, uint64_t at) {
        auto slot = rows.get(at);
        return read(core, at, slot);
    }
    LiveRequest read(const WorkingRequestCore& core, uint64_t at, BookSlot& slot) {
        auto& peak = core.instance_->peaks.book_transfer;
        peak = std::max(peak, static_cast<std::size_t>(std::min<uint64_t>(slot.length, transfer_bytes)));
        ++core.instance_->links->read_back;
        BlobInput source{*this, 0, 0, {}};
        auto in = source.reader(slot);
        LoadAr ar{in};
        LiveRequest row;
        // The request archive restores the destination, if present, before
        // project() applies any pending allowance changes to this row.
        if (archive_io(ar, row) == 0) {
            if (!core.journal_ || !core.journal_->decision_rate)
                throw detail::ScratchIoError(EIO, "missing rate lookup for archived order");
            const auto& run = *core.journal_;
            row.opening_fx = run.decision_rate(row.birth().decision_time_lower_bound);
            // Older records stored the ceiling in account money. Convert
            // it once at the decision rate, before saving the quoted price.
            if (const auto limit = row.opening_price_limit())
                row.sizing_scope = *limit / *row.opening_fx;
            // Publish the new extent before projecting the current allowance.
            rewrite(at, slot, row);
        }
        project(core, slot, row);
        if (!row.definition || !core.journal_ || core.journal_->codec) return row;
        JournalStore& journal = *core.journal_;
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
    // Only a complete single transfer may overwrite a live slot in place.
    void rewrite(uint64_t at, BookSlot& slot, const LiveRequest& row) {
        JournalSizeAr ar;
        ar(row);
        if (ar.length == slot.length && ar.length <= transfer_bytes) {
            write_row(row, slot.offset, slot.length);
            return;
        }
        const uint64_t old_length = slot.length;
        slot.offset = blobs.size();
        slot.length = ar.length;
        write_row(row, slot.offset, slot.length);
        rows.set(at, slot);
        garbage += old_length;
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
        slot.state = 1;
        rows.set(at, slot);
    }
    void retired(const BookSlot& slot, uint64_t priority) noexcept {
        garbage += slot.length;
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
    // Keeps a copy of a spilled row alive for a reader; the last kSide copies
    // stay valid. keep hands the copy to a reader that holds it itself (the
    // ring and the reader share it, so it lives until both let go); stash
    // answers a bare pointer.
    std::shared_ptr<LiveRequest> keep(LiveRequest row) const {
        auto kept = std::make_shared<LiveRequest>(std::move(row));
        side[side_next] = kept;
        side_next = (side_next + 1) % side.size();
        return kept;
    }
    const LiveRequest* stash(LiveRequest row) const { return keep(std::move(row)).get(); }
    bool worth_compacting() const {
        return dead_work > 2 * alive + 64 || garbage > blobs.size() / 2 + (uint64_t{1} << 20);
    }
    // Rebuilds both tables and the blob file from the entries that still
    // stand. Table offsets taken before are no longer valid.
    void compact() {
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
        ++generation;
    }
};

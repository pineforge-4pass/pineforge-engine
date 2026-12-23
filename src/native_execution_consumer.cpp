#include "native_execution_consumer.hpp"
#include "recorded_rows.hpp"
#include "native_feed_period.hpp"
#include "canonical_json.hpp"
#include "engine_internal.hpp"
#include "engine_value_invalid.hpp"
#include "engine_settlement_stage.hpp"
#include "native_matching.hpp"
#include "selected_report_view.hpp"
#include "selected_capture_latches.hpp"
#include "report_sink_writer.hpp"
#include "run_abort.hpp"
#include <pineforge/execution_close_scope.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_run.hpp>
#include <pineforge/timeframe.hpp>
#include <pineforge/detail/scratch_defaults.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/script_store.hpp>
#include "report_scratch.hpp"
#include "command_scratch_production.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cassert> // assert
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <system_error>
#include <sys/mman.h>
#include <unistd.h>
#include <type_traits>
#include <utility>
#include <variant>
#include "native_opening_membership.hpp"
#include "native_rows.hpp"
#include "native_run_spec_views.hpp"

namespace pineforge {
void CacheDefaults::apply_link(BacktestEngine& engine, const LinkWindows& windows) const {
    engine.set_cache_policy(*this);
    NativeExecutionConsumer::bound(engine).set_link_windows(windows);
}

void CacheDefaults::apply_native(BacktestEngine& engine, const NativeWindows& windows) const {
    engine.set_cache_policy(*this);
    NativeExecutionConsumer::bound(engine).request_core().instance_->configured = windows;
}
}

namespace pineforge::engine_script_run_v23 {
// What an input can move, under the names it has in the driver, and the few
// words that the digest takes from the spec and from the order machine.
struct NativeExecutionConsumer::ReportDriver {
    NativeDecisionContext callback_context_;
    ScriptBucket script_;
    Bar forming_;
    NativeDriverStatistics driver_statistics_;
    std::optional<native_calendar::NativeInterval> last_accepted_input_;
    std::optional<int64_t> current_input_open_, told_ms_;
    native_calendar::TimeframeCompatibility pairing_;
    AppendDigest precommit_digest_;
    uint64_t next_timeline_ordinal_ = 0, last_tick_sequence_ = 0;
    int64_t decision_floor_ms_ = 0, last_print_time_ms_ = 0;
    double last_price_ = 0;
    int next_interval_index_ = 0, next_script_index_ = 0;
    CallbackPhase callback_phase_ = CallbackPhase::None;
    InputMode input_mode_ = InputMode::Unselected;
    bool has_floor_ = false, in_callback_ = false, preparing_begin_ = false;
    bool consuming_request_ = false, draining_notifications_ = false, processing_input_ = false;
    bool staged_ingress_fx_ = false, has_forming_ = false;
    bool has_tick_sequence_ = false, has_last_price_ = false, time_said_ = false;

    // What the run was set to, the same at each of its report points.
    bool has_spec = false;
    uint64_t spec = 0;
    double price_step = 0, price_move = 0, price_scale = 0;
    std::optional<uint64_t> past_days; // past_listed_days(), taken by the caller of keep()

    bool has_orders = false;
    double here = 0, gain = 0, loss = 0, fees = 0, best_price = 0;
    uint64_t tail = 0, margin_calls = 0;
    bool holds_lots = false; // only then the best price is one

    // Each bar of a stretch is the last one moved on. So its first point is kept
    // whole, and of the next ones only what the others don't tell.
    bool in_stretch = false; // these are values of a point in a stretch
    bool moved_on = false;   // follow() has still to tell the rest of them

    void keep_settings(const NativeExecutionConsumer& driver) noexcept;
    void keep(const NativeExecutionConsumer& driver) noexcept;
    void keep_moved(const NativeExecutionConsumer& driver) noexcept;
    void follow() noexcept;
};
}  // namespace pineforge::engine_script_run_v23

namespace pineforge::detail {

template<class T>
struct OutputColumn<T>::State {
    std::size_t bytes;
    std::string directory;
    ScratchIoPolicy io;
    NativeRows<T> rows;
    State(std::size_t limit, const std::string& dir, ScratchIoPolicy policy)
        : bytes(limit), directory(dir), io(policy), rows(bytes, directory, io, nullptr,
              std::is_same_v<T, TextExtent> ? Store::names : Store::output) {}
};

template<class T>
void OutputColumn<T>::reset(std::size_t bytes, const std::string& directory,
                            const ScratchIoPolicy& io) {
    state_ = std::make_shared<State>(bytes,directory,io);
    count_ = 0;
}

template<class T>
typename OutputColumn<T>::State& OutputColumn<T>::edit() {
    if (!state_) reset(CacheDefaults::default_order_bytes,{},{});
    if (!state_.unique()) {
        auto copy = std::make_shared<State>(state_->bytes,state_->directory,state_->io);
        for (std::size_t i = 0; i < count_; ++i) copy->rows.push_back(state_->rows[i]);
        state_ = std::move(copy);
    }
    return *state_;
}

template<class T>
void OutputColumn<T>::clear() noexcept {
    if (state_ && state_.unique()) state_->rows.clear();
    count_ = 0;
}
template<class T>
std::size_t OutputColumn<T>::resident_bytes() const noexcept {
    return state_ ? state_->rows.resident_bytes() : 0;
}
template<class T>
T OutputColumn<T>::operator[](std::size_t i) const {
    if (i >= count_) throw std::out_of_range("recorded output slot");
    return state_->rows[i];
}
template<class T>
void OutputColumn<T>::reserve(std::size_t count) {
    edit().rows.reserve(count);
}
template<class T>
void OutputColumn<T>::push_back(T value) {
    auto& rows = edit().rows;
    if (rows.size() != count_) rows.shrink(count_);
    rows.push_back(value);
    ++count_;
}
template<class T>
void OutputColumn<T>::set(std::size_t i, T value) {
    if (i >= count_) throw std::out_of_range("recorded output slot");
    edit().rows.set(i,value);
}
template<class T>
void OutputColumn<T>::fill(T value) {
    assign(count_,value);
}
template<class T>
void OutputColumn<T>::assign(std::size_t count, T value) {
    clear();
    while (count_ < count) push_back(value);
}
template<class T>
void OutputColumn<T>::shrink(std::size_t count) {
    if (count > count_) throw std::out_of_range("recorded output rollback");
    edit().rows.shrink(count);
    count_ = count;
}
template class OutputColumn<TextExtent>;
template class OutputColumn<ActionRow>;
template class OutputColumn<OutputEventRow>;
template class OutputColumn<double>;
template class OutputColumn<std::uint32_t>;
template class OutputColumn<std::uint8_t>;
template class OutputColumn<TraceEntryC>;

using NativeHandles = NativeRows<native_order::RequestHandle>;
// An order that has ended, with the event of its end.
struct EndedOrder {
    native_order::EventId cause;
    native_order::RequestHandle order;
};
// An order that a fill of its group reaches, and what that fill does to it.
struct ReachedOrder {
    native_order::RequestHandle order;
    order_machine::Group::Cut cut;
};

struct ProjectedBucket {
    NativeExecutionConsumer::SubscriptionBar value;
    int first_index;
    std::int64_t first_ms;
    NativeCompletionKind completion;
};

struct ProjectionRange {
    // Only the physical end moves. Count and the series cursor are absolute
    // and are both part of the continuation hash.
    std::size_t end;
    std::size_t count;
};

// Copy surviving spans in order. Truncating a shared part to a nonzero
// size leaves its old reservation in the run. Above one transfer window,
// pack into a smaller part so the run can reuse the old space. Ordinary
// files and arena regions give space back on truncate.
template<class T>
class FileRowPacker {
    NativeRowPrefix& prefix_;
    ScratchFile next_{ScratchFile::IoRaiser::auxiliary};
    std::size_t kept_ = 0;
public:
    explicit FileRowPacker(NativeRowPrefix& prefix) : prefix_(prefix) {}
    std::size_t size() const noexcept { return kept_; }
    void keep(std::size_t first, std::size_t count) {
        static_assert(sizeof(T) <= NativeRowPrefix::line_bytes);
        if (!count) return;
        if (!kept_ && prefix_.file.shared_disk()
                && prefix_.file.storage_bytes() > ScratchFile::kCacheBytes) {
            next_.set_scratch_io_policy(prefix_.file.scratch_io_policy());
            next_.bound_cache();
            next_.open("pineforge-native-rows");
            if (prefix_.buffer) next_.attribute(prefix_.buffer->id);
        }
        auto& output = next_.opened() ? next_ : prefix_.file;
        // Read before writing: the source and destination can overlap.
        std::array<std::byte, NativeRowPrefix::line_bytes> buffer;
        while (count) {
            const auto n = std::min(count, buffer.size() / sizeof(T));
            prefix_.file.read(NativeRowPrefix::offset<T>(first), buffer.data(), n * sizeof(T));
            output.write_positional(NativeRowPrefix::offset<T>(kept_), buffer.data(), n * sizeof(T));
            first += n;
            kept_ += n;
            count -= n;
        }
    }
    void finish() {
        // The resident tail still owns its lease even when the file empties.
        if (!kept_) prefix_.file.clear();
        else if (next_.opened()) prefix_.file = std::move(next_);
        else prefix_.file.truncate(NativeRowPrefix::offset<T>(kept_));
        prefix_.loaded = 0;
        prefix_.count = kept_;
    }
};

// A parsed timeframe has at most the decimal digits of a positive int
// followed by one unit byte. Retain the exact spelling for feed ownership.
struct NativeTimeframeText {
    std::array<char, std::numeric_limits<int>::digits10 + 2> bytes{};
    std::size_t size = 0;
    NativeTimeframeText() = default;
    explicit NativeTimeframeText(std::string_view text) : size(text.size()) {
        if (size > bytes.size()) throw std::logic_error("invalid parsed timeframe");
        std::copy(text.begin(), text.end(), bytes.begin());
    }
    std::string_view view() const noexcept { return {bytes.data(), size}; }
};

struct NativeSeriesRow {
    std::size_t index = 0;
    int sec_id = 0;
    NativeTimeframeText text;
    bool lookahead = false, gaps = false, auxiliary = false, instrument = false;
    std::size_t auxiliary_cursor = 0, instrument_feed = 0, instrument_cursor = 0;
    std::optional<Bar> latest;
    int bucket_first_index = -1;
    std::int64_t bucket_first_ms = 0;
    std::size_t projected_cursor = 0;

    bool same(const NativeSeriesRow& other) const noexcept {
        return index == other.index && sec_id == other.sec_id && text.view() == other.text.view()
            && lookahead == other.lookahead && gaps == other.gaps && auxiliary == other.auxiliary
            && instrument == other.instrument && auxiliary_cursor == other.auxiliary_cursor
            && instrument_feed == other.instrument_feed && instrument_cursor == other.instrument_cursor
            && bucket_first_index == other.bucket_first_index && bucket_first_ms == other.bucket_first_ms
            && projected_cursor == other.projected_cursor && latest.has_value() == other.latest.has_value()
            && (!latest || std::memcmp(&*latest, &*other.latest, sizeof(Bar)) == 0);
    }

    template<class Series>
    static NativeSeriesRow capture(const Series& s) {
        return {s.index, s.sec_id, NativeTimeframeText(s.tf_literal), s.lookahead,
            s.gaps, s.auxiliary, s.instrument, s.auxiliary_cursor, s.instrument_feed,
            s.instrument_cursor, s.latest, s.bucket_first_index, s.bucket_first_ms,
            s.projected_cursor};
    }
    template<class Series>
    void restore(Series& s) const {
        s.index = index;
        s.sec_id = sec_id;
        s.tf_literal = text.view();
        s.tf = native_calendar::parse_timeframe(text.view()).value();
        s.lookahead = lookahead;
        s.gaps = gaps;
        s.auxiliary = auxiliary;
        s.instrument = instrument;
        s.auxiliary_cursor = auxiliary_cursor;
        s.instrument_feed = instrument_feed;
        s.instrument_cursor = instrument_cursor;
        s.latest = latest;
        s.bucket_first_index = bucket_first_index;
        s.bucket_first_ms = bucket_first_ms;
        s.projected_cursor = projected_cursor;
    }
};

// The first arguments for each site and code win, unless a count renews them.
// Keep the key and the rendered object in one byte file; sorting moves only
// fixed width offsets.
class NativeWarnings {
    struct Record {
        int site;
        std::uint64_t key, object, end;
    };
    NativeRowPrefix prefix_;
    std::vector<Record> tail_;
    NativeRows<Record> records_;
    ScratchFile data_;
    std::string directory_;
    std::uint64_t end_ = 0;
    // Fill immutable extents with successive strings. Never resize a mapped
    // file: a shared extent could relocate and invalidate a borrowed text.
    // Doubling needs at most one file slot per address bit, even if the
    // caller reads every revision. The links live in the mappings.
    struct View {
        void* start = nullptr;
        std::size_t length = 0;
    };
    View latest_;
    using Files = std::array<ScratchFile, std::numeric_limits<std::size_t>::digits>;
    std::unique_ptr<Files> files_;
    std::size_t opened_ = 0, next_ = 0, size_ = 3; // brackets and terminator
    const char* published_ = "[]";
    bool pending_ = false;

    int compare(const Record& row, int site, std::string_view code) const {
        if (row.site != site) return row.site < site ? -1 : 1;
        const auto length = row.object - row.key;
        const auto common = std::min<std::uint64_t>(length, code.size());
        char chunk[256];
        for (std::uint64_t i = 0; i < common;) {
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(sizeof(chunk), common - i));
            data_.read(row.key + i, chunk, n);
            if (const auto cmp = std::memcmp(chunk, code.data() + i, n)) return cmp;
            i += n;
        }
        return length == code.size() ? 0 : length < code.size() ? -1 : 1;
    }
    void append(std::string_view text) {
        if (text.empty()) return;
        data_.write(end_, text.data(), text.size());
        end_ += text.size();
    }
public:
    NativeWarnings(std::size_t bytes, const std::string& directory, ScratchIoPolicy io,
                   NativeWindowPeak& peak)
        : records_(bytes, prefix_, tail_), directory_(directory) {
        prefix_.configure(directory, io, Store::diagnostics);
        prefix_.peak = &peak;
        data_.set_directory(directory);
        data_.set_scratch_io_policy(io);
        data_.bound_cache();
    }
    ~NativeWarnings() {
        while (latest_.start) {
            const auto view = latest_;
            std::memcpy(&latest_, view.start, sizeof(View));
            ::munmap(view.start, view.length);
        }
    }
    template<class Arguments> bool add(int site, const std::string& code, const Arguments& arguments,
                                       bool renew = false) {
        std::size_t lo = 0, hi = records_.size();
        std::uint64_t old = 0; // the length of the object that this one renews
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            const auto known = records_[mid];
            const auto cmp = compare(known, site, code);
            if (!cmp) {
                if (!renew) return false;
                old = known.end - known.object;
                lo = hi = mid;
            } else if (cmp < 0) lo = mid + 1;
            else hi = mid;
        }
        data_.open("pineforge-warning-objects");
        Record row{site, end_, 0, 0};
        append(code);
        row.object = end_;
        append("{\"args\":");
        arguments([this](std::string_view piece) { append(piece); });
        append(",\"code\":\"");
        // Never split a multibyte sequence between calls to the escaper.
        std::string escaped;
        for (std::size_t i = 0; i < code.size();) {
            const auto start = i;
            while (i < code.size() && i - start < 256)
                i += std::max<std::size_t>(1, internal::canonical_json::utf8_sequence(code, i));
            escaped.clear();
            internal::canonical_json::append_json_string(escaped, code.substr(start, i - start));
            append(std::string_view(escaped).substr(1, escaped.size() - 2));
        }
        append("\"}");
        row.end = end_;
        const auto extra = row.end - row.object + !records_.empty();
        if (extra > std::numeric_limits<std::size_t>::max() - size_)
            throw std::length_error("native warning text too large");
        if (old) {
            records_.set(lo, row);
            size_ = static_cast<std::size_t>(size_ - old + (row.end - row.object));
            return true;
        }
        records_.push_back(row);
        for (auto i = records_.size() - 1; i > lo; --i) records_.set(i, records_[i - 1]);
        if (lo + 1 < records_.size()) records_.set(lo, row);
        size_ += extra;
        return true;
    }
    // `write` says whether it wants more. False when it didn't.
    template<class Write>
    bool render(Write write) const {
        if (!write("[", 1)) return false;
        char chunk[4096];
        std::uint64_t first = 0, end = 0;
        bool comma = false;
        const auto object = [&](const Record& row) {
            if (comma && !write(",", 1)) return false;
            comma = true;
            for (auto pos = row.object; pos < row.end;) {
                if (pos < first || pos >= end) {
                    first = pos - pos % sizeof(chunk);
                    end = first + std::min<std::uint64_t>(sizeof(chunk), end_ - first);
                    data_.read(first, chunk, end - first);
                }
                const auto n = std::min(end, row.end) - pos;
                if (!write(chunk + (pos - first), n)) return false;
                pos += n;
            }
            return true;
        };
        // A shared file can have no resident read lines. Even then fetch
        // the sorted directory one page at a time, followed by its tail.
        Record page[ScratchRun::page_bytes / sizeof(Record)];
        for (std::size_t i = 0; i < prefix_.count;) {
            const auto n = std::min(std::size(page), prefix_.count - i);
            prefix_.file.read(NativeRowPrefix::offset<Record>(i), page, n * sizeof(Record));
            for (std::size_t j = 0; j < n; ++j)
                if (!object(page[j])) return false;
            i += n;
        }
        for (const auto& row : tail_)
            if (!object(row)) return false;
        return write("]", 1);
    }
    void finish() noexcept { pending_ = !records_.empty(); }
    // What text() returns, in pieces read from the file. It maps no page and
    // keeps no piece.
    template<class Write>
    bool hand_out(Write write) const {
        return pending_ || latest_.start ? render(write) : write("[]", 2);
    }
    const char* text() {
        if (!pending_) return published_;
        if (size_ > latest_.length - next_) {
            if (!files_) files_ = std::make_unique<Files>();
            auto& file = (*files_)[opened_];
            file.set_directory(directory_);
            file.set_scratch_io_policy(data_.scratch_io_policy());
            file.bound_cache();
            file.open("pineforge-warnings");
            std::size_t capacity = latest_.length ? latest_.length :
                (file.arena_backed() ? ScratchArena::kChunkBytes : ::getpagesize());
            while (capacity == latest_.length || capacity - sizeof(View) < size_) {
                if (capacity > std::numeric_limits<std::size_t>::max() / 2)
                    throw std::length_error("native warning text too large");
                capacity *= 2;
            }
            file.ensure_size(capacity);
            file.write(0, &latest_, sizeof(View));
            void* start = file.map_report_rows(capacity);
            if (latest_.start) give_back_pages(latest_.start, latest_.length);
            latest_ = {start, capacity};
            ++opened_;
            next_ = sizeof(View);
        }
        auto& file = (*files_)[opened_ - 1];
        const auto offset = next_;
        // Mapped extents bypass the shared write cache. Send complete pages
        // instead of issuing a positional write for each JSON fragment.
        char page[ScratchRun::page_bytes];
        std::size_t used = 0;
        const auto flush = [&] {
            if (used) file.write(next_, page, used);
            next_ += used;
            used = 0;
        };
        const auto emit = [&](const char* text, std::size_t n) {
            while (n) {
                const auto count = std::min(n, sizeof(page) - used);
                std::memcpy(page + used, text, count);
                used += count;
                if (used == sizeof(page)) flush();
                text += count;
                n -= count;
            }
            return true;
        };
        render(emit);
        emit("", 1);
        flush();
        published_ = static_cast<const char*>(latest_.start) + offset;
        pending_ = false;
        return published_;
    }
};

// Host placements can precede commands that reach the journal first. Only
// out-of-order receipts need a mapping once the calculation has returned.
struct OrderReadback {
    struct Earlier {
        std::uint64_t call, receipt;
        std::size_t index;
    };
    std::deque<Earlier> earlier;
    internal::RowPrefix<Earlier> receipts;
    std::size_t retired_receipts = 0;
    static constexpr std::size_t block_rows = 4096 / sizeof(Earlier);
    // Without a limit too, no more of them stay in memory than events of the journal.
    static constexpr std::size_t most_rows = 2048;

    std::size_t size() const noexcept { return receipts.disk_rows() + earlier.size(); }
    // Without a mark and without a moved receipt it holds no event back.
    bool in_use() const noexcept { return acknowledged || !earlier.empty() || receipts.disk_rows() != 0; }
    void clear() noexcept {
        earlier.clear();
        receipts.clear();
        retired_receipts = 0;
    }
    void remember(Earlier row, std::size_t bytes, const std::string& directory, ScratchIoPolicy io) {
        const auto limit = std::min(bytes / sizeof(Earlier), most_rows);
        if (earlier.size() == limit) {
            if (!limit) {
                receipts.append(&row, 1, directory, io);
                return;
            }
            std::array<Earlier, block_rows> block;
            while (!earlier.empty()) {
                const auto n = std::min(earlier.size(), block.size());
                std::copy_n(earlier.begin(), n, block.begin());
                receipts.append(block.data(), n, directory, io);
                earlier.erase(earlier.begin(), earlier.begin() + n);
            }
        }
        earlier.push_back(row);
    }
    // The next call and its eventual receipt may be many pages apart.
    // Each cursor borrows one transfer block for the duration of a walk.
    struct Cursor {
        const OrderReadback& owner;
        std::array<Earlier, block_rows> block;
        std::size_t first = 0, loaded = 0;
        explicit Cursor(const OrderReadback& source) : owner(source) {}
        Earlier operator[](std::size_t i) {
            const auto end = owner.receipts.disk_rows();
            if (i >= end) return owner.earlier.at(i - end);
            if (i < first || i - first >= loaded) {
                first = i - i % block.size();
                loaded = std::min(end - first, block.size());
                owner.receipts.read(first, block.data(), loaded);
            }
            return block[i - first];
        }
    };
    std::size_t rewind(std::uint64_t& start, Cursor& cursor) const {
        if (!start) return retired_receipts;
        auto i = size();
        while (i > retired_receipts) {
            const auto row = cursor[i - 1];
            if (row.receipt <= start) break;
            start = std::min(start, row.call - 1);
            --i;
        }
        return i;
    }
    void retire(std::uint64_t through) {
        if (!through || retired_receipts == size()) return;
        Cursor cursor(*this);
        if (cursor[size() - 1].receipt <= through) return clear();
        while (retired_receipts < receipts.disk_rows()) {
            if (cursor[retired_receipts].receipt > through) return;
            ++retired_receipts;
        }
        receipts.clear();
        retired_receipts = 0;
        while (!earlier.empty() && earlier.front().receipt <= through) earlier.pop_front();
    }
    struct Placement {
        native_order::Birth call;
        std::shared_ptr<native_order::RequestDefinition> definition;
        NativeExecutionConsumer::OrderSource source;

        // A caller may keep the provisional ordinal beyond publication.
        native_order::AcceptedEvent read() const {
            auto copy = std::make_shared<native_order::RequestDefinition>(*definition);
            copy->birth = call;
            return {call.acceptance_ordinal, std::move(copy)};
        }
    };
    std::deque<Placement, Live<Placement>> pending; // one calculation can place any number of orders
    std::map<std::uint64_t, Placement, std::less<std::uint64_t>, Live<std::pair<const std::uint64_t, Placement>>> published;
    std::optional<std::uint64_t> acknowledged;
    std::uint64_t retired = 0;

    std::uint64_t next(std::uint64_t native) const {
        if (native >= std::numeric_limits<std::uint64_t>::max() - pending.size())
            throw std::overflow_error("order journal ordinal exhausted");
        return native + pending.size();
    }
};

// What the last report point's digest is made of. It is mixed when somebody
// asks for the value. The driver's own values, which every input moves, are
// kept as they are. A part that only its owner's changes move is written down
// in words and stands until the owner's count has moved. A piece that a driver
// seldom has is written at each point that has it.
struct ReportDigest {
    // A writer asks for room at each string and each row. In between it writes
    // no more than the spare words. A part's room can double up to the most:
    // about 4,000 orders, each for a lot of its own. The orders that a larger
    // book has in its file are read there when somebody asks (Filed), and there
    // is room for the machine's rows of about 20,000.
    static constexpr std::size_t spare = 256, most = std::size_t{1} << 18;
    // An order that has ended stays in its groups, so they can grow with the run.
    // With more groups and members than this a point is mixed at once.
    static constexpr std::size_t most_members = 1024;
    using Count = std::array<std::uint64_t, 4>;
    struct Place {
        std::size_t words = 0, marks = 0; // before it
    };
    struct Copy {
        std::vector<std::uint64_t, Live<std::uint64_t>> words;
        std::size_t room = 0;
        // What stands from `half` on the digest folds further down.
        Place half, end;
        Count count{};
        bool stands = false;
        bool sent = false; // a row of Sent for each order, and from `half` on what the journal carries
        // Marks stand from the end of the storage back.
        std::uint64_t mark(std::size_t i) const noexcept { return words[room + spare - 1 - i]; }
        // Keeps the requests alive that stand for their words, in the order of
        // the queue.
        std::vector<native_order::DefinitionRef, Live<native_order::DefinitionRef>> requests;
        std::size_t held = 0;
        [[gnu::always_inline]] void let_go(std::size_t from = 0) noexcept {
            while (held > from)
                if (auto& request = requests[--held]) request.reset(); // else the next point has it
        }
        // An order that has kept its definition since the last point hands it on from there. The
        // place for it is empty, so there is nothing to let go of.
        [[gnu::always_inline]] void hold(std::size_t i, const native_order::DefinitionRef& definition,
                                         Copy& before) noexcept {
            assert(!requests[i]);
            void* const place = &requests[i];
            if (i < before.held && before.requests[i] == definition)
                ::new (place) native_order::DefinitionRef(std::move(before.requests[i]));
            else
                ::new (place) native_order::DefinitionRef(definition);
        }
        // Until this writing stands the last one has to be whole, so it gets back what it gave.
        void give_up(std::size_t rows, Copy& before) noexcept {
            for (std::size_t i = 0; i < rows && i < before.held; ++i)
                if (!before.requests[i]) before.requests[i] = std::move(requests[i]);
            held = rows;
            let_go();
        }
        // Number by number: as one block they would first have to be stored, and
        // a block that was just written so is slow to read.
        [[gnu::always_inline]] void stand_under(const Count& now) noexcept {
            count[0] = now[0];
            count[1] = now[1];
            count[2] = now[2];
            count[3] = now[3];
        }
        [[gnu::always_inline]] bool stands_under(const Count& now) const noexcept {
            return stands && count[0] == now[0] && count[1] == now[1] && count[2] == now[2]
                && count[3] == now[3];
        }
    };
    // Not every word is read as it stands. The number of a name stays a number
    // until a reader needs its digits, and an order of the journal or of the
    // machine stays what it is until a reader folds it. Where orders of the queue
    // can lie in the file stands the priority of the next one that doesn't. A mark
    // is the word's place and what it is.
    enum Mark : std::uint64_t { Named, Ordered, Queued, Filed };
    // An order of the journal. What it may close comes behind it: in words, or
    // as it is if that is the position or the one opening it is bound to.
    enum Binding : std::uint8_t { Unbound, ToPosition, ToOpening };
    struct Order {
        const native_order::RequestDefinition* request; // none: its words stand before
        native_order::Remaining remaining;
        native_order::TriggerState trigger_state;
        std::uint32_t authority; // so many words
        Binding bound;
        // What the next call can write over in the request while it is held here.
        native_matching::CallWords call;
    };
    // An order of the machine that has numbers for names.
    struct Resting {
        std::uint64_t place, key, lot;
        std::int64_t steps;
        double highest;
        order_machine::Passage first_leg;
        bool armed, margin, capped;
        bool closes, no_side; // at a price, and has met none of its lots yet
    };
    // Both in one, for an order to which nothing has happened since its call. All else of it
    // follows from its definition, and both its names are its number.
    struct Sent {
        const native_order::RequestDefinition* request;
        native_order::Remaining remaining;
        std::uint64_t place;
        std::int64_t steps;
        std::uint8_t authority, trigger_state; // which of them: these say nothing more
        order_machine::Passage first_leg;
        bool closes, no_side; // as above
        native_matching::CallWords call; // as in Order
    };
    static_assert(std::is_trivially_copyable_v<Order> && std::is_trivially_copyable_v<Resting>
                  && std::is_trivially_copyable_v<Sent>
                  && std::is_trivially_copyable_v<native_order::BookClose>
                  && std::is_trivially_copyable_v<native_order::OpeningClose>);
    static constexpr std::size_t sent_words = sizeof(Sent) / sizeof(std::uint64_t);
    static constexpr std::size_t order_words = sizeof(Order) / sizeof(std::uint64_t);
    static constexpr std::size_t resting_words = sizeof(Resting) / sizeof(std::uint64_t);
    template <class T> static constexpr std::size_t binding_words = sizeof(T) / sizeof(std::uint64_t);
    // There is a place for a request for every so many words of room. A run's plan counts with it.
    static constexpr std::size_t row_words = 15;
    // So rows of Sent fit if their requests do, and of longer rows the words run out first.
    static_assert(sent_words <= row_words && row_words <= order_words + 3);
    static constexpr std::uint64_t mark_at(std::uint64_t place, Mark kind) noexcept { return place << 2U | kind; }
    static constexpr std::uint64_t place_of(std::uint64_t mark) noexcept { return mark >> 2U; }
    static constexpr Mark kind_of(std::uint64_t mark) noexcept { return static_cast<Mark>(mark & 3U); }
    enum Piece : unsigned {
        Contexts, Frame, Queues, Series, Prints, Timing, Volumes, RunPast, Risk, Tables, pieces
    };
    struct Point {
        bool waits = false;   // to be mixed
        bool filed = false;   // with orders that lie in the file
        // Its first words say what was counted for the run's limits. They come behind the openings.
        bool limits_last = false;
        std::uint64_t h = 0;  // the value of a point that doesn't wait
        std::size_t lots = 0; // behind either come the openings of the book's first lots
        // The pieces that were there, a bit for each, and where the words of
        // each begin. Behind the last one stand openings that were written
        // before their lots were cut.
        std::uint32_t there = 0;
        std::size_t count = 0;
        std::array<const std::uint64_t*, pieces + 1> from{};
        std::uint64_t* end = nullptr;
        std::array<std::uint64_t, 512 + spare> words;
    };
    // A new writing goes into the other copy, and the next point into the
    // other place: a fold that fails halfway leaves the last point whole.
    struct Part {
        std::size_t room;
        std::array<Copy, 2> copies{};
        std::size_t last = 0;
    };
    // Orders: those of the journal, and in the second half the machine's book.
    enum Name : std::size_t { Versions, Zone, Orders };
    std::array<Part, 3> parts{{{64}, {64}, {2048}}};
    std::uint32_t fresh = 0; // the parts written for the next point, a bit for each
    std::uint32_t declared = 0; // the pieces that the run's settings bring
    std::array<Point, 2> points;
    std::size_t last = 0;
    // The openings that the last point has written before their lots were cut, where they are
    // more than its own words have room for.
    std::vector<std::uint64_t, Live<std::uint64_t>> openings;
    // Of the last point that waits. They are taken when all else of it is there,
    // and that can't fail.
    NativeExecutionConsumer::ReportDriver driver;
    std::size_t rest = 0; // points before the next try, once a part has outgrown the most
    std::uint64_t mixed = 0, written = 0, words = 0;

    // Does the last point's writing of this part still stand under its owner's count?
    [[gnu::always_inline]] bool stands(Name name, const Count& count) const noexcept {
        return parts[name].copies[parts[name].last].stands_under(count);
    }
    // The same for the zone, which has no count.
    [[gnu::always_inline]] bool stands(Name name) const noexcept {
        return parts[name].copies[parts[name].last].stands;
    }
    // Something that was to stand for the whole run has changed.
    void write_again(Name name) noexcept {
        for (auto& copy : parts[name].copies) copy.stands = false;
    }
    void complete(std::size_t lots) noexcept {
        for (std::size_t i = 0; fresh != 0; ++i, fresh >>= 1U) {
            if (!(fresh & 1U)) continue;
            // Nobody reads the old words any more. The requests that only they
            // needed go at once: the journal may be waiting to reuse one.
            parts[i].copies[parts[i].last].let_go();
            parts[i].last ^= 1U;
        }
        auto& point = points[last ^= 1U];
        point.waits = true;
        point.lots = lots;
        openings.clear();
    }
    // A point that was mixed at once.
    void take(std::uint64_t h, std::size_t lots) noexcept {
        auto& point = points[last];
        point.waits = point.limits_last = false;
        point.h = h;
        point.lots = lots;
        point.count = 0;
        point.from[0] = point.end = point.words.data();
        openings.clear();
        ++mixed;
    }
};

// Where the program stands, from a fill until that price is left, and whether the running trails
// have seen it. A trail's state is worked out from it when it is read (trail_now). It is none of
// the run's.
struct NativeTurn {
    double price = 0.0;
    bool trails = false;
};

// The days on which a request's bar was still open after the chart's last bar, so that
// it came with the first bar of the next day. Dates count from 1 January 1970.
struct LateEnds {
    std::string timeframe;
    std::int64_t first = 0, last = 0;
    std::int64_t days = 0, told = 0; // `told`: as the list of warnings has it
};

struct NativeExecutionWindows {
    NativeExecutionConsumer::FillWork fill_work;
    std::unique_ptr<ReportDigest> digest; // from a run's first report point that the kernel records
    std::uint64_t opening_calls = 0;
    std::map<int, LateEnds> late_ends; // by the request's site
    // The listed days before one trading day as the hash holds them, empty while
    // none lies there. Kept for the bars of that day (past_listed_days).
    struct PastDays {
        std::int64_t trading_day = 0;
        std::optional<std::uint64_t> digest;
    };
    std::optional<PastDays> past_days;
    OrderReadback order_reader;
    std::shared_ptr<ScratchRun> scratch = ScratchRun::current();
    std::shared_ptr<MapStoreHolder> script = map_store_slot();
    NativeWarnings warnings;
    NativeRowPrefix drivers, accounts, notifications;
    std::uint64_t first_notification = 0;
    std::optional<NativeTurn> turn;
    NativeRows<ReachedOrder> due;
    NativeRowPrefix provenance;
    NativeRows<EndedOrder> seeds;
    NativeRowPrefix projection;
    std::vector<ProjectedBucket> projection_tail;
    std::size_t delivered_file = 0, delivered_tail = 0;
    NativeRows<ProjectionRange> ranges;
    NativeRows<NativeTimeframeText> feeds;
    NativeRowPrefix series;
    NativeRowPrefix auxiliary;
    std::size_t auxiliary_base = 0;
    std::int64_t last_auxiliary_ms = 0;
    bool reads_auxiliary = false;
    std::size_t resident_series = 0;
    // What the calendar has answered for the inputs of the series, and what
    // those answers rest on. Only a run with series has it.
    struct SeriesCalendar {
        internal::EarlyOpenings answers;
        internal::CalendarMark mark;
    };
    std::unique_ptr<SeriesCalendar> series_calendar;
    std::size_t series_count() const noexcept { return resident_series + series.count; }
    std::size_t projection_size() const noexcept { return projection.count + projection_tail.size(); }
    void clear_projection() noexcept {
        std::vector<ProjectedBucket>().swap(projection_tail);
        projection.release();
        delivered_file = delivered_tail = 0;
    }
    template<class Series>
    void add_series(std::vector<Series>& rows, Series&& s, std::size_t bytes) {
        if (rows.size() < series.granted<Series>(bytes)) {
            rows.push_back(std::move(s));
            series.peak->observe(rows.size(), sizeof(Series));
            ++resident_series;
            return;
        }
        const auto row = NativeSeriesRow::capture(s);
        series.file.open("pineforge-series");
        series.grouped = !series.file.run_owned() && bytes >= 2 * NativeRowPrefix::line_bytes;
        series.file.write(NativeRowPrefix::offset<NativeSeriesRow>(series.count), &row, sizeof(row));
        ++series.count;
    }
    template<class Series>
    NativeSeriesRow series_at(const std::vector<Series>& rows, std::size_t index) const {
        if (index < resident_series) return NativeSeriesRow::capture(rows[index]);
        if (rows.size() > resident_series && rows.back().index == index)
            return NativeSeriesRow::capture(rows.back());
        return series.read<NativeSeriesRow>(index - resident_series);
    }
    // All ranges share a file and one resident tail, in declaration order.
    // At each halving copy at most as many file rows as we retire. The pass
    // runs after visit_series has stored even the last spilled cursor.
    template<class Series>
    void retire_periods(const std::vector<Series>& rows) {
        if (!delivered_file && !delivered_tail) return;
        if (delivered_file == projection.count && delivered_tail == projection_tail.size())
            return clear_projection();
        if (!delivered_file || delivered_file < projection.count - delivered_file) return;
        FileRowPacker<ProjectedBucket> disk(projection);
        std::size_t tail = 0;
        for (std::size_t i = 0; i < ranges.size(); ++i) {
            auto range = ranges[i];
            if (!range.count) continue;
            const auto unread = range.count - series_at(rows, i).projected_cursor;
            const auto first = range.end - unread;
            const auto spilled = std::min(range.end, projection.count)
                               - std::min(first, projection.count);
            disk.keep(first, spilled);
            if (unread > spilled) {
                const auto start = first + spilled - projection.count;
                std::memmove(projection_tail.data() + tail, projection_tail.data() + start,
                             (unread - spilled) * sizeof(ProjectedBucket));
                tail += unread - spilled;
            }
            range.end = disk.size() + tail;
            ranges.set(i, range);
        }
        disk.finish();
        projection_tail.resize(tail);
        delivered_file = delivered_tail = 0;
    }
    // Expose the current spilled row to pull accessors and continuation
    // reads throughout every callback. No callback holds it after return.
    template<class Series, class Visit>
    bool visit_series(std::vector<Series>& rows, Visit visit) {
        for (std::size_t i = 0; i < resident_series; ++i)
            if (!visit(rows[i])) return false;
        for (std::size_t i = 0; i < series.count; ++i) {
            const auto stored = series_at(rows, resident_series + i);
            rows.emplace_back();
            struct Active {
                std::vector<Series>& rows;
                ~Active() { rows.pop_back(); }
            } active{rows};
            stored.restore(rows.back());
            const bool ok = visit(rows.back());
            const auto updated = NativeSeriesRow::capture(rows.back());
            if (!stored.same(updated)) series.replace(i, updated);
            if (!ok) return false;
        }
        return true;
    }
    NativeExecutionWindows(const std::string& directory, ScratchIoPolicy io,
                           std::size_t bytes, std::size_t series_bytes, std::size_t diagnostics,
                           NativeWindowStats& peaks)
        : warnings(diagnostics, directory, io, peaks.warnings),
          due(bytes, directory, io, &peaks.due), seeds(bytes, directory, io, &peaks.seeds),
          ranges(series_bytes, directory, io, &peaks.ranges, Store::subscriptions),
          feeds(series_bytes, directory, io, &peaks.feeds, Store::subscriptions) {
        projection.peak = &peaks.projection;
        projection.configure(directory, io, Store::subscriptions);
        series.peak = &peaks.series;
        provenance.peak = &peaks.provenance;
        series.configure(directory, io, Store::subscriptions);
        provenance.configure(directory, io);
        drivers.configure(directory, io, Store::events);
        accounts.configure(directory, io, Store::events);
        notifications.configure(directory, io, Store::events);
    }
};
} // namespace pineforge::detail

namespace pineforge::native_order {
inline namespace native_order_v9 {
bool WorkingRequestCore::due(const RequestHandle& handle) const {
    return instance_->windows && instance_->windows->due.any(
        [&](const auto& row) { return row.order == handle; });
}
}
}

namespace pineforge {
inline namespace engine_script_run_v23 {
namespace {
static_assert(sizeof(NativeCoordinate) == 80
              && offsetof(NativeCoordinate, completion) == 74
              && offsetof(NativeCoordinate, distribution_point) == 75);
static_assert(sizeof(NativeDecisionContext) == 232
              && offsetof(NativeDecisionContext, coordinate) == 0
              && offsetof(NativeDecisionContext, decision_floor_ms) == 80
              && offsetof(NativeDecisionContext, driver_statistics) == 200);

// FNV-1a's prime and its powers p^k for k in [0, 8]. A zero byte leaves the
// accumulator untouched under the XOR (h ^ 0 == h), so a run of k zero bytes
// is exactly one multiplication by p^k: the same digest, folded with fewer
// dependent multiplies.
constexpr uint64_t kFnvPrime = 1099511628211ULL;

constexpr uint64_t fnv_power(unsigned exponent) noexcept {
    uint64_t value = 1;
    for (unsigned step = 0; step < exponent; ++step) value *= kFnvPrime;
    return value;
}

constexpr uint64_t kFnvPowers[9] = {
    fnv_power(0), fnv_power(1), fnv_power(2), fnv_power(3), fnv_power(4),
    fnv_power(5), fnv_power(6), fnv_power(7), fnv_power(8),
};

// A little-endian host can read an eight-byte field's object representation
// out of the value itself, which is what lets the zero runs collapse without
// touching memory. Anywhere else every fold goes through bytes() unchanged.
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) \
    && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define PINEFORGE_FNV_SCALAR_FOLD 1
#endif

// FNV-1a 64 over the canonical bytes of each value: the run-spec digest's fold
// (native_run_spec_digest, the portable spec identity). The continuation no
// longer folds through it since v19 (StateFold below).
struct Fnv {
    uint64_t h = 1469598103934665603ULL;
    // Native run generations (`RunIdentity::run_number`, the consumed
    // high-water) are anti-stale counters that advance on every begin of a
    // reused host.  The continuation digest folds them relative to the run
    // it describes so a reused host's Nth run and a fresh host's first run
    // share one continuation identity while a leaked prior-generation handle
    // or event still folds a non-zero distance (A41(1)).
    uint64_t run_base = 0;
    void bytes(const void* p, size_t n) noexcept {
        const auto* c = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= kFnvPrime; }
    }
    // The eight object bytes of a scalar field, folded as bytes() would fold
    // them: byte zero first, every zero byte a bare multiplication. The runs
    // of zero bytes the kernel's encodings are full of -- the high bytes of
    // ordinals, enum words, millisecond stamps and sizes, the low mantissa
    // bytes of a round double -- collapse into one multiplication by
    // kFnvPowers[run] each, because XOR with zero is the identity and the
    // multiplications are associative. 62 % of the 94.1 MB a 43k-bar replay
    // folds are such zero bytes (lane E24).
    void scalar(uint64_t bits) noexcept {
#ifdef PINEFORGE_FNV_SCALAR_FOLD
        if (bits == 0) { h *= kFnvPowers[8]; return; }
        unsigned folded = static_cast<unsigned>(__builtin_ctzll(bits)) / 8u;
        if (folded != 0) { h *= kFnvPowers[folded]; bits >>= 8u * folded; }
        while (bits != 0) {
            h = (h ^ static_cast<unsigned char>(bits)) * kFnvPrime;
            bits >>= 8u;
            ++folded;
        }
        if (folded != 8) h *= kFnvPowers[8 - folded];
#else
        bytes(&bits, sizeof bits);
#endif
    }
    void u(uint64_t v) noexcept { scalar(v); }
    void i(int64_t v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); scalar(bits);
    }
    // Exact attempted IEEE-754 bits. Does not canonicalize NaN payloads or
    // signed zero; rejected request quantities keep their original encoding.
    void d(double v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); scalar(bits);
    }
    void b(bool v) noexcept { h = (h ^ (v ? 1ULL : 0ULL)) * kFnvPrime; }
    void s(const std::string& v) noexcept { u(v.size()); bytes(v.data(), v.size()); }
};

// The last one to seven bytes of a text as a word, zeros behind them. Two loads
// that overlap: a copy of a length that only the run knows would be a call.
uint64_t short_word(const unsigned char* p, size_t n) noexcept {
    uint64_t w = 0;
#ifdef PINEFORGE_FNV_SCALAR_FOLD
    if (n >= sizeof(uint32_t)) {
        uint32_t first = 0, last = 0;
        std::memcpy(&first, p, sizeof first);
        std::memcpy(&last, p + n - sizeof last, sizeof last);
        w = first | (uint64_t{last} << (8 * (n - sizeof last)));
    } else {
        w = uint64_t{p[0]} | (uint64_t{p[n / 2]} << (8 * (n / 2)))
            | (uint64_t{p[n - 1]} << (8 * (n - 1)));
    }
#ifndef NDEBUG
    uint64_t copied = 0;
    std::memcpy(&copied, p, n);
    assert(w == copied && "a text's last word is not its bytes");
#endif
#else
    std::memcpy(&w, p, n);
#endif
    return w;
}

// The continuation fold (native-consumer/v14) uses one
// multiply-xorshift per 64-bit word, in fold order, where Fnv above takes one
// multiply per byte (the word-at-a-time scalar fold). A scalar is one word; a
// string is its length, then its bytes eight at a time, the last word
// zero-padded. Every step is a bijection of the accumulator for a fixed word,
// and of the word for a fixed accumulator, so two folds of one length that
// differ in a single word never collide. WordSink spells every value as
// words; StateFold mixes them.
template <class Sink>
struct WordSink {
    void bytes(const void* p, size_t n) noexcept {
        const auto* c = static_cast<const unsigned char*>(p);
        size_t at = 0;
        for (; at + sizeof(uint64_t) <= n; at += sizeof(uint64_t)) {
            uint64_t w = 0;
            std::memcpy(&w, c + at, sizeof w);
            sink().word(w);
        }
        if (at < n) sink().word(short_word(c + at, n - at));
    }
    void u(uint64_t v) noexcept { sink().word(v); }
    void i(int64_t v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); sink().word(bits);
    }
    // Exact attempted IEEE-754 bits, as Fnv::d.
    void d(double v) noexcept {
        uint64_t bits = 0; std::memcpy(&bits, &v, sizeof bits); sink().word(bits);
    }
    void b(bool v) noexcept { sink().word(v ? 1U : 0U); }
    void s(const std::string& v) noexcept { u(v.size()); sink().bytes(v.data(), v.size()); }
    void s(const char* value) noexcept {
        const std::size_t size = std::strlen(value);
        u(size); sink().bytes(value, size);
    }
    // What an order goes by, as a text: of a number, its digits.
    void name(const order_machine::Name& name) noexcept {
        name.spell([this](std::string_view text) {
            u(text.size()); sink().bytes(text.data(), text.size());
        });
    }

private:
    Sink& sink() noexcept { return static_cast<Sink&>(*this); }
};

constexpr uint64_t kStateFoldSeed = 1469598103934665603ULL;

// The answer to a question that is nearly always the same. What hangs on the other answer
// then lies behind the usual way of the function and not in the middle of it. A bar comes by
// more code than the processor keeps at hand, so a line that this way doesn't need costs time.
#if defined(__GNUC__) || defined(__clang__)
constexpr bool usually(bool yes) noexcept { return __builtin_expect(yes, true) != 0; }
constexpr bool rarely(bool yes) noexcept { return __builtin_expect(yes, false) != 0; }
#else
constexpr bool usually(bool yes) noexcept { return yes; }
constexpr bool rarely(bool yes) noexcept { return yes; }
#endif
// True if each of them is. All of them are worked out and then asked at once, for a row of
// questions that nearly always get the same answer: one after the other each is a jump.
template <class... Answers>
[[gnu::always_inline]] constexpr bool all_at_once(Answers... yes) noexcept {
    static_assert((std::is_same_v<Answers, bool> && ...));
    return (yes & ...);
}

struct StateFold : WordSink<StateFold> {
    uint64_t h = kStateFoldSeed;
    // As Fnv's: run generations fold relative to the run the digest describes.
    uint64_t run_base = 0;
    uint32_t there = 0; // the pieces, a bit for each
    void word(uint64_t w) noexcept {
        h ^= w;
        h *= 0x9E3779B97F4A7C15ULL;
        h ^= h >> 32;
    }
    // Every word is mixed as it comes, whoever moves it. A piece that isn't
    // there has its words nevertheless: zeros.
    void row() noexcept {}
    bool part(detail::ReportDigest::Name, const detail::ReportDigest::Count&) noexcept { return true; }
    void end_part(bool = true) noexcept {}
    bool piece(detail::ReportDigest::Piece name, unsigned zeros = 0) noexcept {
        if (there >> name & 1U) return true;
        for (; zeros != 0; --zeros) word(0);
        return false;
    }
    StateFold& driver() noexcept { return *this; }
};

// What the host's latch holds under a report that the kernel records. It is no
// digest: script_hash() answers it from the last report point.
constexpr uint64_t kDigestWaits = 0x4449474553545f57ULL;  // "DIGEST_W"

// Mixes the last report point as it was kept: its parts and its pieces from
// their words, the rest from the driver's values.
struct KeptFold : StateFold {
    using Digest = detail::ReportDigest;
    const Digest* digest = nullptr;
    // Folds the orders that lay in the file at that point, up to this priority.
    detail::Borrowed<void(uint64_t)> filed;

    void open(const Digest& kept) noexcept {
        digest = &kept;
        there = point().there;
    }
    const Digest::Point& point() const noexcept { return digest->points[digest->last]; }
    void words(const uint64_t* at, const uint64_t* to) noexcept {
        for (; at != to; ++at) word(*at);
    }
    bool part(Digest::Name which, const Digest::Count&) noexcept {
        const auto& copy = kept(which);
        if (which == Digest::Orders) half(copy, false);
        else words(copy, {}, copy.end);
        return false;
    }
    void second_half(Digest::Name which) noexcept { half(kept(which), true); }
    // One of the two halves of the orders.
    void half(const Digest::Copy& copy, bool second) noexcept {
        if (copy.sent) return second ? sent_to_machine(copy) : sent_to_journal(copy);
        if (second) words(copy, copy.half, copy.end);
        else words(copy, {}, copy.half);
    }
    void words(const Digest::Copy& copy, Digest::Place from, Digest::Place to) noexcept {
        const auto* first = copy.words.data();
        const auto* at = first + from.words;
        for (std::size_t i = from.marks; i < to.marks; ++i) {
            const auto mark = copy.mark(i);
            const auto* place = first + Digest::place_of(mark);
            words(at, place);
            switch (Digest::kind_of(mark)) {
            case Digest::Named:
                name(order_machine::Name(*place));
                at = place + 1;
                break;
            case Digest::Ordered: at = order(place); break;
            case Digest::Queued: at = resting(place); break;
            case Digest::Filed:
                if (filed) filed(*place);
                at = place + 1;
                break;
            }
        }
        words(at, first + to.words);
    }
    bool piece(Digest::Piece name, unsigned zeros = 0) noexcept {
        if (StateFold::piece(name, zeros)) {
            words(point().from[next_], point().from[next_ + 1]);
            ++next_;
        }
        return false;
    }

private:
    const Digest::Copy& kept(Digest::Name which) const noexcept {
        const auto& part = digest->parts[which];
        return part.copies[part.last];
    }
    // Both halves of the same rows (Digest::Sent).
    void sent_to_journal(const Digest::Copy& copy) noexcept;
    void sent_to_machine(const Digest::Copy& copy) noexcept {
        const auto* at = copy.words.data();
        const auto* const behind = at + copy.half.words;
        u(copy.half.words / Digest::sent_words);
        for (Digest::Sent row; at != behind; at += Digest::sent_words) {
            std::memcpy(&row, at, sizeof row);
            const order_machine::Name number(native_matching::handle_number(*row.request, row.call));
            u(row.place); name(number); name(number);
            i(row.steps); b(false); b(false);
            u(static_cast<unsigned>(row.first_leg));
            if (row.closes) b(!row.no_side);
        }
    }
    // Folds an order of the journal and answers where the words go on.
    const uint64_t* order(const uint64_t* at) noexcept;
    // The same for one of the machine.
    const uint64_t* resting(const uint64_t* at) noexcept {
        Digest::Resting order;
        std::memcpy(&order, at, sizeof order);
        u(order.place); name(order_machine::Name(order.key)); name(order_machine::Name(order.lot));
        i(order.steps); b(order.armed); b(order.margin);
        u(static_cast<unsigned>(order.first_leg));
        if (order.capped) d(order.highest);
        if (order.closes) b(!order.no_side);
        return at + Digest::resting_words;
    }
    std::size_t next_ = 0;
};

// Keeps the next report point. The driver's values need no words: they are the
// caller's to keep. A part that stands isn't written either.
struct StateWords : WordSink<StateWords> {
    using Digest = detail::ReportDigest;
    struct Nothing : WordSink<Nothing> {
        void word(uint64_t) noexcept {}
    };
    uint64_t run_base = 0;

    void open(Digest& digest) noexcept {
        digest.fresh = 0;
        auto& point = digest.points[digest.last ^ 1U];
        point.count = 0;
        point.end = point.words.data();
        resume(digest, point);
    }
    void resume(Digest& digest, Digest::Point& point) noexcept {
        digest_ = &digest;
        point_ = &point;
        at_ = point.end;
        write_point();
    }

    Nothing& driver() noexcept { return nothing_; }
    [[gnu::always_inline]] void word(uint64_t w) noexcept { *at_++ = w; }
    // Asks for room for so many words and the spare ones.
    bool row(std::size_t words = 0) noexcept {
        return usually(fits(words)) || start_over(words);
    }
    void bytes(const void* p, size_t n) noexcept {
        if (row(n / sizeof(uint64_t) + 1)) WordSink::bytes(p, n);
    }

    // The words from here to end_part() stand until this count moves. True if
    // they have to be written. A debug build writes them always.
    [[gnu::always_inline]] bool part(Digest::Name name, const Digest::Count& count) noexcept {
        auto& part = digest_->parts[name];
        const bool stands = digest_->stands(name, count);
#ifdef NDEBUG
        // From one point to the next only the orders change.
        if (name == Digest::Orders ? stands : usually(stands)) return false;
#endif
        if (!begin_part(name, stands)) return false;
        part.copies[part.last ^ 1U].stand_under(count);
        return true;
    }
    // The digest folds the words of this part from here on further down.
    void half() noexcept {
        auto& next = part_->copies[part_->last ^ 1U];
        next.half = place(next);
    }
    void name(const order_machine::Name& name) noexcept {
        const auto number = part_ ? name.number() : 0;
        if (!number) return WordSink::name(name);
        if (!row()) return;
        mark(Digest::Named);
        word(number);
    }
    // Orders in the file can stand here, all before this priority.
    void filed(uint64_t priority) noexcept {
        if (!row()) return;
        mark(Digest::Filed);
        word(priority);
    }
    // Notes what stands here.
    void mark(Digest::Mark kind) noexcept {
        *--marks_ = Digest::mark_at(static_cast<uint64_t>(at_ - start_), kind);
        --end_;
    }
    // Where the next words go, and past so many that the caller writes there.
    uint64_t* here() const noexcept { return at_; }
    uint64_t* skip(std::size_t words) noexcept { return std::exchange(at_, at_ + words); }
    // The request itself stands for its words, which only a reader needs. The
    // journal never changes one that somebody holds. False if it has to be
    // written: a list of openings that lies elsewhere is read at each point.
    bool holds(const native_order::DefinitionRef& definition) noexcept {
        auto& next = part_->copies[part_->last ^ 1U];
        if (rarely(!definition || held_ == next.room / Digest::row_words)) return false;
        if (writes_) {
            // Both writings go through the queue in its order, so what the last
            // one holds comes along. A new request is always behind them.
            auto& last = part_->copies[part_->last];
            while (seen_ != last.held && last.requests[seen_] != definition) ++seen_;
            if (seen_ != last.held) {
                next.requests[held_] = std::move(last.requests[seen_++]);
            } else {
                const auto* bind = std::get_if<native_order::BindOpenings>(&definition->request.owner);
                if (bind && bind->external_openings) return false;
                next.requests[held_] = definition;
            }
        }
        ++held_;
        return true;
    }
    // The part's words can stand, unless something else than its owner can
    // change them.
    [[gnu::always_inline]] void end_part(bool stands = true) noexcept {
        auto& next = part_->copies[part_->last ^ 1U];
        next.end = place(next);
        next.stands = stands;
        if (writes_) {
            digest_->words += next.end.words;
            if (rarely(next.held > held_)) next.let_go(held_);
            next.held = held_;
        } else {
            check_standing(next);
        }
        part_ = nullptr;
        at_ = own_;
        write_point();
    }
    // The words from here to the next piece are this one's, if it is there.
    [[gnu::always_inline]] bool piece(Digest::Piece name, unsigned = 0) noexcept {
        if (usually(!(point_->there >> name & 1U))) return false;
        row();
        point_->from[point_->count++] = at_;
        return true;
    }
    // This point is mixed at once, and so are those after it for a while.
    void give_up() noexcept {
        whole_ = false;
        digest_->rest = 64;
    }
    // The pieces end here. Is the point whole?
    bool close() noexcept {
        point_->from[point_->count] = at_;
        finish();
        return whole_;
    }
    void finish() noexcept {
        digest_->words += static_cast<std::size_t>(at_ - point_->end);
        point_->end = at_;
    }

private:
    Digest::Place place(const Digest::Copy& next) const noexcept {
        return {static_cast<std::size_t>(at_ - start_),
                static_cast<std::size_t>(start_ + next.room + Digest::spare - marks_)};
    }
    [[gnu::always_inline]] bool begin_part(Digest::Name name, bool stands) noexcept {
        auto& part = digest_->parts[name];
        auto& next = part.copies[part.last ^ 1U];
        if (rarely(next.room < part.room) && !make_room(name, part.room, next)) return false;
        next.sent = false;
        writes_ = !stands;
        if (writes_) {
            digest_->fresh |= 1U << name;
            ++digest_->written;
        }
        held_ = seen_ = 0;
        part_ = &part;
        own_ = at_;
        start_ = at_ = next.words.data();
        end_ = start_ + next.room;
        marks_ = end_ + Digest::spare;
        return true;
    }
    // At a part's first writing, and when it has outgrown its room.
    [[gnu::noinline]] bool make_room(Digest::Name name, std::size_t room, Digest::Copy& next) noexcept {
        next.let_go();
        next.room = 0;
        try {
            // What it held is over, and goes before the larger room comes.
            decltype(next.words)().swap(next.words);
            decltype(next.requests)().swap(next.requests);
            next.words.resize(room + Digest::spare);
            if (name == Digest::Orders) next.requests.resize(room / Digest::row_words);
        } catch (const std::bad_alloc&) {
            return whole_ = false;
        }
        next.room = room;
        return true;
    }
    bool fits(std::size_t words) const noexcept {
        return end_ - at_ >= static_cast<std::ptrdiff_t>(words);
    }
    // Without room the point has to be mixed at once. The rest of its words
    // may lie over the first.
    [[gnu::noinline]] bool start_over(std::size_t words) noexcept {
        if (std::exchange(whole_, false)) {
            if (part_ && part_->room < Digest::most) part_->room *= 2;
            else give_up();
        }
        at_ = start_;
        return fits(words);
    }
    // A change that its owner did not count would leave old words standing.
    void check_standing([[maybe_unused]] const Digest::Copy& now) const noexcept {
#ifndef NDEBUG
        const auto& last = part_->copies[part_->last];
        if (!whole_ || (last.end.words == now.end.words
            && std::equal(now.words.data(), now.words.data() + now.end.words, last.words.data()))) return;
        assert(part_ == &digest_->parts[Digest::Orders] && "a constant of the run changed");
        const auto same = [&](bool second) {
            const auto read = [&](const Digest::Copy& copy) {
                KeptFold f;
                f.run_base = run_base;
                f.half(copy, second);
                return f.h;
            };
            return read(last) == read(now);
        };
        assert(same(false) && "the journal changed without its count");
        assert(same(true) && "the book changed without its count");
#endif
    }
    void write_point() noexcept {
        start_ = point_->words.data();
        end_ = start_ + point_->words.size() - Digest::spare;
    }
    Digest* digest_ = nullptr;
    Digest::Point* point_ = nullptr;
    Digest::Part* part_ = nullptr; // that is being written
    uint64_t *at_ = nullptr, *start_ = nullptr, *end_ = nullptr;
    uint64_t* marks_ = nullptr; // the part's last mark
    uint64_t* own_ = nullptr; // where the point's own words go on behind a part
    std::size_t held_ = 0, seen_ = 0; // requests of this writing, and of the last one those passed
    bool writes_ = false; // false: a debug build writes a part that stands
    bool whole_ = true;
    Nothing nothing_;
};

// Writes a part's words into a copy that has its room. It never starts over: who writes
// asks at each row if another one fits. Nothing else gets hold of it, so its places can
// stay in registers.
struct PlainWords : WordSink<PlainWords> {
    using Digest = detail::ReportDigest;
    uint64_t* const start;
    uint64_t* const top;
    uint64_t* at = start;
    uint64_t* marks = top;

    explicit PlainWords(Digest::Copy& copy) noexcept
        : start(copy.words.data()), top(start + copy.room + Digest::spare) {}
    [[gnu::always_inline]] void word(uint64_t w) noexcept { *at++ = w; }
    [[gnu::always_inline]] bool fits() const noexcept {
        return marks - at >= static_cast<std::ptrdiff_t>(Digest::spare);
    }
    [[gnu::always_inline]] bool row() const noexcept { return true; }
    [[gnu::always_inline]] void mark(Digest::Mark kind) noexcept {
        *--marks = Digest::mark_at(static_cast<uint64_t>(at - start), kind);
    }
    [[gnu::always_inline]] uint64_t* skip(std::size_t words) noexcept {
        return std::exchange(at, at + words);
    }
    Digest::Place place() const noexcept {
        return {static_cast<std::size_t>(at - start), static_cast<std::size_t>(top - marks)};
    }
};
// Writes a few words of a point, which has room for them.
struct PointWords : WordSink<PointWords> {
    uint64_t* at;
    explicit PointWords(uint64_t* to) noexcept : at(to) {}
    [[gnu::always_inline]] void word(uint64_t w) noexcept { *at++ = w; }
};

template <class F>
void hash_coordinate(F& f, const NativeCoordinate& c) noexcept;
template <class F>
void hash_birth(F& f, const native_order::Birth& birth) noexcept;
template <class F>
void hash_optional_handle(F& f, const std::optional<native_order::RequestHandle>& handle) noexcept;

// The core re-checks what the machine met, on the grid on which the run counts its levels.
native_order::ActivationGrid activation_grid(const NativeRunSpec& spec) noexcept {
    const auto counted = native_matching::trigger_grid(spec);
    return {counted.tick, counted.half_up, spec.price_tick};
}

// The best price of a trail that has started, as the journal wrote it down last.
std::optional<double> trail_best(const native_order::LiveRequest& live) noexcept {
    if (const auto* tracking = std::get_if<native_order::TrailTrack>(&live.trigger_state))
        return tracking->best;
    if (const auto* active = std::get_if<native_order::TrailActive>(&live.trigger_state))
        return active->best_at_trigger;
    return std::nullopt;
}

// The level that an order waits for, as it was written: a grid says from which price it
// counts, never what it is, unless the counts of the run wrap (Machine::level_counts). A
// trail's stop is counted from its best price and never wraps. `best` is that price where the
// order machine names it.
std::optional<double> level_for(const native_order::LiveRequest& live, bool buy, double ladder_tick,
                                const internal::PriceGrid& counts, std::optional<double> best = {}) {
    const auto& trigger = live.request().trigger;
    const auto& state = live.trigger_state;
    if (std::holds_alternative<native_order::LimitReady>(state)
        || std::holds_alternative<native_order::StopLimitLive>(state)) {
        if (const auto* limit = std::get_if<native_order::Limit>(&trigger))
            return counts.wrapped(limit->price, !buy);
        if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&trigger)) {
            return counts.wrapped(stop_limit->limit, !buy);
        }
    }
    if (std::holds_alternative<native_order::StopIdle>(state)
        || std::holds_alternative<native_order::StopActive>(state)) {
        if (const auto* stop = std::get_if<native_order::Stop>(&trigger))
            return counts.wrapped(stop->price, buy);
    }
    if (std::holds_alternative<native_order::StopLimitPending>(state)) {
        if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&trigger)) {
            return counts.wrapped(stop_limit->stop, buy);
        }
    }
    const auto* trail = std::get_if<native_order::Trail>(&trigger);
    if (!trail) return std::nullopt;
    if (std::holds_alternative<native_order::TrailWaitArm>(state))
        return trail->arm_price ? std::optional(counts.wrapped(*trail->arm_price, !buy)) : std::nullopt;
    if (!best) best = trail_best(live);
    double stop = 0.0;
    if (best && native_matching::checked_trail_stop(*best, trail->offset, buy, &stop, ladder_tick))
        return stop;
    return std::nullopt;
}

// The price a size converts at when it is sent: the price of the moment, or
// what a market order sent there expects to pay. What the order itself waits
// for plays no part.
double sizing_point_price(const NativeRunSpec& spec, const native_order::Sized& sized,
                          double price) noexcept {
    if (sized.price == native_order::SizePrice::Resolved) return price;
    const bool buy = sized.side == native_order::Side::Long;
    const double ticks = buy ? double(spec.slippage_ticks) : -double(spec.slippage_ticks);
    if (sized.price == native_order::SizePrice::SignalOnTick)
        return order_action::nearest_tick(price, spec.price_tick, ticks).slipped;
    // Here the slippage comes before the grid.
    return NativeOrderLink::fill_grid(spec).on_tick(price + ticks * spec.price_tick,
        buy ? order_machine::Side::Buy : order_machine::Side::Sell, /*limit=*/false);
}

// A stop-limit has its bound once its stop is met.
bool bounded_by_limit(const native_order::LiveRequest& live) noexcept {
    return native_matching::has_trait(live, native_order::order_trait::limited)
        && !std::holds_alternative<native_order::StopLimitPending>(live.trigger_state);
}

// The price that a level has for a fill: as it was written, with fills on the grid the next
// tick up or down, and with levels on the grid the tick on which it stands.
double level_price(const NativeRunSpec& spec, double level, bool up) noexcept {
    if (spec.price_grid == NativePriceGrid::None) return level;
    return spec.price_grid == NativePriceGrid::QuantizeFills
        ? native_matching::grid_round_directional(level, spec.price_tick, up)
        : native_matching::grid_level_tick(level, spec.price_tick, up);
}

// The bound of a limit, for the default quote and for the host's terms. A fill-through order
// has no price bound.
std::optional<double> grid_limit_cap(const NativeRunSpec& spec, const native_order::LiveRequest& live,
                                     std::optional<double> level, bool buy) noexcept {
    if (!level || !bounded_by_limit(live)) return std::nullopt;
    const double cap = level_price(spec, *level, !buy);
    if (!spec.order_rules.limit_without_slippage) return cap;
    // Without slippage a limit trades on its tick as the grid counts it: 408 ticks of 0.2 are
    // 81.600000000000009 and lie past a level of 81.6. Both are its bound.
    const double tick = NativeOrderLink::fill_grid(spec).on_tick(
        cap, buy ? order_machine::Side::Buy : order_machine::Side::Sell, /*limit=*/true);
    return native_matching::protect_limit(cap, tick, !buy);
}

// L5 calculation timing. A spec that leaves both the trigger and the
// open-bar view at their defaults is exactly the pre-lane surface: no
// recalculation is driven, no bar is masked, and nothing of this block is
// folded into the continuation digest.
bool calc_timing_on(const NativeRunSpec& spec) noexcept {
    return spec.calculation != NativeCalculationTrigger::BarClose
        || spec.open_bar_view != NativeOpenBarView::Complete;
}

// Folds only off its default, so every spec at the default keeps its digest;
// a tag word keeps it distinct from every other optional fold.
template <class F>
void hash_quiet_interval_bars(F& f, const NativeRunSpec& spec) noexcept {
    if (!spec.quiet_interval_bars) f.u(0x5155494554424152ULL);  // "QUIETBAR"
}

// A bit for each order rule that is on. free_side_shut counts only where one side alone has a margin.
std::uint64_t order_rules_on(const NativeRunSpec& spec) noexcept {
    const auto& [zero_level_unseen, levels_wrap, limit_without_slippage, limit_distance_at_opening,
                 limit_distance_with_smaller_bars, limit_level_at_start, trail_counts_call,
                 zero_start_is_none, trail_meets_at_best, group_ends_other_side, free_side_shut,
                 looks_after_each_lot, account_closes_wait, margin_call_without_level,
                 margin_call_whole_unit, day_loss_needs_equity, risk_limits_stop_calls,
                 money_at_call, limit_distance_behind_stop, day_loss_at_each_price,
                 drawdown_behind_closes, loss_days_count_open, market_trades_on_the_way,
                 chart_open_and_close_trade, priced_orders_on_close, way_on_from_distance] = spec.order_rules;
    const auto& margin = spec.margin;
    const bool one_side = margin && (margin->initial_long == 0) != (margin->initial_short == 0);
    std::uint64_t bits = one_side && free_side_shut;
    for (const bool word : {zero_level_unseen, levels_wrap, limit_without_slippage, limit_distance_at_opening,
                            limit_distance_with_smaller_bars, limit_level_at_start, trail_counts_call,
                            zero_start_is_none, trail_meets_at_best, group_ends_other_side,
                            looks_after_each_lot, account_closes_wait, margin_call_without_level,
                            margin_call_whole_unit, day_loss_needs_equity, risk_limits_stop_calls,
                            money_at_call, limit_distance_behind_stop, day_loss_at_each_price,
                            drawdown_behind_closes, loss_days_count_open, market_trades_on_the_way,
                            chart_open_and_close_trade, priced_orders_on_close, way_on_from_distance})
        bits = 2 * bits + word;
    return bits;
}

// When available, use the bar-array digests already computed for this spec
// by NativeExecutionConsumer::spec_bar_digests. The cache changes neither
// the order of the fields nor their contribution to the hash. Without
// `whole` the digest leaves out what the continuation adds itself: the listed
// days that count (past_listed_days), for a run fed by prints its quiet
// intervals, and for a run with a curve the moment whose rate counts.
template <class F>
void hash_spec(F& f, const NativeRunSpec& spec,
               const NativeExecutionConsumer::SpecBarDigests* cached = nullptr,
               bool whole = true) noexcept {
    const auto native_intrabar_path_digest = [cached](const IntrabarPath& path) noexcept {
        return cached ? cached->intrabar : pineforge::native_intrabar_path_digest(path);
    };
    const auto native_timeframe_subscriptions_digest =
        [cached](const std::vector<NativeTimeframeSubscription>& series) noexcept {
            return cached ? cached->subscriptions
                          : pineforge::native_timeframe_subscriptions_digest(series);
        };
    const auto native_auxiliary_feed_digest =
        [cached](const NativeAuxiliaryFeed& feed) noexcept {
            return cached ? cached->auxiliary : pineforge::native_auxiliary_feed_digest(feed);
        };
    const auto native_instrument_feeds_digest =
        [cached](const std::vector<NativeInstrumentFeed>& feeds) noexcept {
            return cached ? cached->instruments
                          : pineforge::native_instrument_feeds_digest(feeds);
        };
    f.s(spec.identity.session_key); f.u(spec.identity.run_number - f.run_base);
    f.s(spec.input_tf); f.s(spec.script_tf);
    f.b(spec.timeframe_undetected);
    f.u(static_cast<uint64_t>(spec.slot_label_policy));
    f.u(static_cast<uint64_t>(spec.legacy_tolerance));
    f.u(static_cast<uint64_t>(spec.path_order));
    f.s(spec.ticker); f.s(spec.tickerid); f.s(spec.type);
    f.s(spec.currency); f.s(spec.basecurrency); f.s(spec.description); f.s(spec.volumetype);
    hash_symbol_metadata(f, spec, whole);
    f.s(spec.timezone); f.s(spec.session); f.s(spec.chart_timezone);
    // A run without the word, and one with every rule off, adds nothing.
    if (!spec.session_kind.empty()) f.s(spec.session_kind);
    if (const auto rules = order_rules_on(spec)) {
        f.u(0x4f5244455252554cULL);  // "ORDERRUL"
        f.u(rules);
    }
    f.d(spec.initial_capital); f.d(spec.point_value); f.d(spec.account_fx); f.d(spec.price_tick);
    f.u(spec.slippage_ticks); f.u(static_cast<uint64_t>(spec.fee_kind)); f.d(spec.fee_value);
    f.b(spec.quantity_grid.has_value()); if (spec.quantity_grid) f.d(*spec.quantity_grid);
    f.u(static_cast<uint64_t>(spec.close_execution));
    f.u(static_cast<uint64_t>(spec.abort_reporting));
    f.b(spec.max_abs_units.has_value()); if (spec.max_abs_units) f.d(*spec.max_abs_units);
    f.b(spec.max_open_lots.has_value()); if (spec.max_open_lots) f.u(*spec.max_open_lots);
    f.u(static_cast<uint64_t>(spec.allowed_open_directions));
    f.b(spec.initial_margin_fraction.has_value());
    if (spec.initial_margin_fraction) f.d(*spec.initial_margin_fraction);
    f.u(native_intrabar_path_digest(spec.intrabar));
    // Report recording folds only when the consumer records of its own
    // initiative: a spec that leaves the kernel out of its report keeps the
    // continuation identity it had before the policy existed (same
    // conditional shape as the precommit digest below).  A host-marked report
    // (KernelRecordedAtHostMarks) is the same case: the consumer decides
    // nothing and does nothing between two points of the run, so it folds
    // nothing, exactly as HostRecorded folds nothing.
    if (spec.report_policy == NativeReportPolicy::KernelRecorded) {
        f.u(static_cast<uint64_t>(spec.report_policy));
        f.b(spec.report_open_position_at_end);
    }
    // What the report measures folds only off its default, and for a
    // host-marked report not at all, like its policy.
    if (spec.report_policy != NativeReportPolicy::KernelRecordedAtHostMarks) {
        if (spec.report_every_look) f.u(0x414c4c2d4c4f4f4bULL);           // "ALL-LOOK"
        if (spec.report_entry_fee_when_paid) f.u(0x4645452d50414944ULL);  // "FEE-PAID"
    }
    // The grid of the series' bars folds only off its default.
    if (spec.series_on_chart_grid) f.u(0x4752494442415253ULL);  // "GRIDBARS"
    // The price grid folds only where a host asked for one, so a spec that
    // leaves prices raw keeps its continuation identity.
    if (spec.price_grid != NativePriceGrid::None) {
        f.u(static_cast<uint64_t>(spec.price_grid));
        f.u(static_cast<uint64_t>(spec.grid_rounding));
    }
    // Declared higher-timeframe series fold only when there are any, so a
    // spec that declares none keeps its pre-subscription continuation
    // identity byte for byte (the precommit_digest_ precedent).
    if (!spec.subscriptions.empty()) {
        f.u(native_timeframe_subscriptions_digest(spec.subscriptions));
    }
    // The auxiliary finer feed folds only where a host declared one, so a
    // spec that declares none keeps its pre-feed continuation identity.
    if (spec.auxiliary_feed) {
        f.u(native_auxiliary_feed_digest(*spec.auxiliary_feed));
    }
    // XSYM-D: other instruments' feeds fold only where a host installed one,
    // so every spec that installs none keeps its digest; a tag word first, so
    // the digest's bits can never read as another optional fold's word.
    if (!spec.instrument_feeds.empty()) {
        f.u(0x5853594d46454544ULL);  // "XSYMFEED"
        f.u(native_instrument_feeds_digest(spec.instrument_feeds));
    }
    // L4: the generic margin model folds only where a host declared one. An
    // absent model folds nothing, so every continuation hash established
    // before it existed survives this spec extension unchanged.
    if (spec.margin) {
        f.u(native_margin_model_digest(*spec.margin));
    }
    // L9: the generic risk limits fold only where a host declared them. An
    // absent block folds nothing, so every continuation hash established
    // before it existed survives this spec extension unchanged.
    if (spec.risk) {
        f.u(native_risk_limits_digest(*spec.risk));
    }
    // L5: the calculation cadence folds only where a host actually moved it
    // off BarClose/Complete. A defaulted cadence folds nothing, including its
    // inert recalculation bound, so every established continuation hash
    // survives this spec extension unchanged.
    if (calc_timing_on(spec)) {
        f.u(static_cast<uint64_t>(spec.calculation));
        f.u(spec.max_recalculations_per_point);
        f.u(static_cast<uint64_t>(spec.open_bar_view));
    }
    // V19-B: event retention folds only where a host moved it off the
    // Window default, so every spec that leaves it keeps its digest.
    if (spec.event_retention != NativeEventRetention::Window) {
        f.u(static_cast<uint64_t>(spec.event_retention));
    }
    // K-ULP4: the quantity tolerance folds only where a host declared one, so
    // every spec that declares none keeps its digest; a tag word first, so the
    // value's bits can never read as another optional fold's word.
    if (spec.quantity_tolerance) {
        f.u(0x4b554c5034544f4cULL);  // "KULP4TOL"
        f.d(*spec.quantity_tolerance);
    }
    // Limit fill penetration folds only when nonzero, so every spec at the
    // default 0 keeps its digest; a tag word first keeps it distinct from
    // every other optional fold.
    if (spec.limit_fill_penetration_ticks != 0u) {
        f.u(0x4c494d495450454eULL);  // "LIMITPEN"
        f.u(spec.limit_fill_penetration_ticks);
    }
    if (spec.exact_waypoint_execution) f.u(0x574159504f494e54ULL);  // "WAYPOINT"
    if (spec.walk_still_sub_bars) f.u(0x5354494c4c424152ULL);       // "STILLBAR"
    // A host-marked report leaves this one out, as it does the grid of the series' bars.
    if (spec.series_wait_for_close && spec.report_policy != NativeReportPolicy::KernelRecordedAtHostMarks)
        f.u(0x57414954434c4f53ULL);  // "WAITCLOS"
    if (spec.restart_periods_each_year) f.u(0x594541525745454bULL);  // "YEARWEEK"
    if (spec.closing_prints) f.u(0x434c4f5345505254ULL);            // "CLOSEPRT"
    // The unfilled order cap folds only off its default, so every spec at
    // the default keeps its digest; a tag word first keeps it distinct from
    // every other optional fold.
    if (spec.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.u(0x554e46494c4c4544ULL);  // "UNFILLED"
        f.u(spec.max_unfilled_orders);
    }
    if (spec.ten_digit_money) f.u(0x54454e4449474954ULL);  // "TENDIGIT"
    if (!whole) return;
    hash_quiet_interval_bars(f, spec);
    if (spec.account_fx_at_bar_open) f.u(0x46584241524f504eULL);  // "FXBAROPN"
}

template <class F>
void hash_handle(F& f, const native_order::RequestHandle& handle) noexcept {
    f.s(handle.run.session_key);
    f.u(handle.run.run_number - f.run_base);
    f.u(handle.incarnation);
}

template <class F>
void hash_cohort_handle(F& f, native_order::CohortHandle handle) noexcept {
    f.u(handle.value);
}

template <class F>
void hash_event_id(F& f, const native_order::EventId& id) noexcept {
    f.s(id.run.session_key);
    f.u(id.run.run_number - f.run_base);
    f.u(id.ordinal);
}

template <class F>
void hash_cursor(F& f, const native_order::MatchCursor& cursor) noexcept {
    hash_coordinate(f, cursor.point);
    f.d(cursor.t);
}

template <class F>
void hash_surface(F& f, native_order::CommandSurface surface) noexcept {
    f.u(static_cast<uint64_t>(surface));
}

template <class F>
void hash_intent(F& f, const native_order::OrderIntent& intent) noexcept {
    f.u(intent.index());
    std::visit([&](const auto& payload) {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, native_order::Flatten>) {
        } else if constexpr (std::is_same_v<T, native_order::Reduce>) {
            f.u(payload.size.index());
            if (const auto* units = std::get_if<native_order::ExplicitUnits>(&payload.size)) {
                f.d(units->units);
            } else if (const auto* fraction =
                           std::get_if<native_order::ScopeFraction>(&payload.size)) {
                f.d(fraction->fraction);
                f.u(static_cast<uint64_t>(fraction->claim));
                // L3b: the scope basis folds only where a caller moved it off
                // AtMatch, so every established fraction hash survives.
                if (fraction->basis != native_order::ScopeBasis::AtMatch) {
                    f.u(static_cast<uint64_t>(fraction->basis));
                }
            }
        } else if constexpr (std::is_same_v<T, native_order::Transact>) {
            f.d(payload.signed_units);
            if (payload.roundoff != 0.0) {
                f.s("quantity remainder");
                f.d(payload.roundoff);
            }
        } else if constexpr (std::is_same_v<T, native_order::ReverseTo>) {
            f.d(payload.signed_units);
        } else if constexpr (std::is_same_v<T, native_order::HostSized>) {
            f.u(static_cast<uint64_t>(payload.kind));
            f.b(payload.side.has_value());
            if (payload.side) f.u(static_cast<uint64_t>(*payload.side));
        } else if constexpr (std::is_same_v<T, native_order::Sized>) {
            f.u(static_cast<uint64_t>(payload.side));
            f.u(payload.basis.index());
            if (const auto* cash = std::get_if<native_order::CashValue>(&payload.basis)) {
                f.d(cash->cash);
            } else {
                f.d(std::get<native_order::EquityFraction>(payload.basis).fraction);
            }
            f.u(static_cast<uint64_t>(payload.time));
            f.u(static_cast<uint64_t>(payload.grid_policy));
            f.b(payload.reserve_percent_fee);
            // Include the sizing price in the hash only when it differs
            // from the default resolved price.
            if (payload.price != native_order::SizePrice::Resolved) {
                f.u(static_cast<uint64_t>(payload.price));
            }
        } else {
            static_assert(!sizeof(T), "unhashed native order intent");
        }
    }, intent);
}

template <class F>
void hash_execution_terms(F& f, const native_order::ExecutionTerms& terms) noexcept {
    f.d(terms.resolved_price);
    f.b(terms.units.has_value());
    if (terms.units) f.d(*terms.units);
    f.u(static_cast<uint64_t>(terms.shape));
    f.u(static_cast<uint64_t>(terms.grid_policy));
}

template <class F>
void hash_optional_execution_terms(F& f,
                                   const std::optional<native_order::ExecutionTerms>& terms) noexcept {
    f.b(terms.has_value());
    if (terms) hash_execution_terms(f, *terms);
}

bool same_double_bits(double left, double right) noexcept {
    return native_matching::double_bits(left) == native_matching::double_bits(right);
}

bool identity_terms(const native_order::ExecutionTerms& terms, double default_price) noexcept {
    return same_double_bits(terms.resolved_price, default_price)
        && !terms.units.has_value()
        && terms.shape == native_order::OpeningShape::Transact
        && terms.grid_policy == native_order::ExecutionGridPolicy::SnapToGrid;
}

// A copied engine quote is still the engine's value. Only a replacement
// supplied by the resolver must pass price admission.
bool invalid_price_override(double resolved, double quoted) noexcept {
    return !internal::same_quote(resolved, quoted) && !std::isfinite(resolved);
}

bool valid_execution_grid_policy(native_order::ExecutionGridPolicy policy) noexcept {
    switch (policy) {
    case native_order::ExecutionGridPolicy::SnapToGrid:
    case native_order::ExecutionGridPolicy::ExplicitUnits:
        return true;
    }
    return false;
}

// What the cut of its group leaves of an open size. A cut that is no number ends the run.
internal::QuantityBalance open_balance(double units, double lowered, const order_action::SizeStep& step) {
    const auto open = internal::balance_after(units, lowered, step);
    if (open) return *open;
    engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                         EngineValueReason::numeric_overflow);
    throw std::overflow_error("native host-sized deduction is not representable");
}

// The units that this order can open at its fill. A close opens none. Without `terms` it fills
// as it was sent.
double opening_units(const native_order::LiveRequest& live, const native_order::ExecutionTerms* terms) noexcept {
    if (native_matching::closes_only(live)
        || (terms && terms->shape == native_order::OpeningShape::CloseOpposite)) return 0.0;
    if (terms && terms->units) return *terms->units;
    const auto* left = std::get_if<native_order::RemainingUnits>(&live.remaining);
    return left ? left->q : 0.0;
}

// May the order trade on these terms? The machine answers for the size, of which its group
// has `taken` some. A close under the policy for literal units takes any part of its scope.
// A CloseOpposite closes lots of the `other_side`. `own_sum` says of a size whether it is the
// program's own sum of the lots that the order can take.
template<class IsOwnSum>
std::optional<native_order::MatchRejectReason> execution_terms_refusal(
        const native_order::ExecutionTerms& terms, const native_order::LiveRequest& live,
        const detail::LotTotals::Balance& scope, const detail::LotTotals::Balance& other_side,
        double taken, const order_action::SizeStep& step, const order_action::SizeStep& unit, IsOwnSum own_sum) {
    using Reason = native_order::MatchRejectReason;
    if (!valid_execution_grid_policy(terms.grid_policy)) return Reason::InvalidTerms;
    const bool literal = terms.grid_policy == native_order::ExecutionGridPolicy::ExplicitUnits;
    const bool opposite = terms.shape == native_order::OpeningShape::CloseOpposite;
    // A size that was known before its turn is asked only about the other side.
    if (!terms.units && !literal && !opposite) return {};
    // Count the request in the same units as the lots it will trade. A close takes what is held,
    // however many it names.
    const bool closes = native_matching::closes_only(live.request().intent);
    if (terms.units && !closes && !order_action::whole_steps(*terms.units, unit))
        return Reason::UnrepresentableQuantity;
    const auto* known = std::get_if<native_order::RemainingUnits>(&live.remaining);
    const double units = terms.units.value_or(known ? known->q : 0.0);
    const auto lots = opposite ? other_side : closes ? scope : detail::LotTotals::Balance{};
    const double held = lots.units(unit);
    if (literal) {
        const auto* sized = std::get_if<native_order::HostSized>(&live.request().intent);
        if (!terms.units || !sized || sized->kind != native_order::HostSizedKind::Close
            || terms.shape != native_order::OpeningShape::Transact || !(held - units < held))
            return Reason::InvalidTerms;
    }
    // A close can name more steps than a double tells apart.
    const bool stepped = terms.units && !literal && !(closes && order_action::whole_in(units, step));
    const auto fits = [&](int beside) {
        const order_machine::TurnSize size{units, beside, taken, stepped, literal || (opposite && held > 0.0)};
        return size.check(step) == execution::Status::Applied;
    };
    // A long sum can stand beside what these lots hold and still means all of it.
    if (fits(lots.compare(units, unit)) || ((closes || opposite) && own_sum(units) && fits(0))) return {};
    return Reason::InvalidTerms;
}

bool path_uses_high_first(const Bar& bar, NativePathOrder order) noexcept {
    switch (order) {
    case NativePathOrder::HighFirst:
        return true;
    case NativePathOrder::LowFirst:
        return false;
    case NativePathOrder::Auto:
        return internal::bar_path_uses_high_first(bar);
    }
    return false;
}

// The live Remaining alternatives map one-to-one onto their projection
// spelling, which is what leaves the engine in a receipt or a snapshot.
native_order::RemainingProjection project_live_remaining(
        const native_order::Remaining& remaining) noexcept {
    if (std::holds_alternative<native_order::RemainingFlattenAll>(remaining)) {
        return native_order::RemainingProjectionFlattenAll{};
    }
    if (const auto* units = std::get_if<native_order::RemainingUnits>(&remaining)) {
        return native_order::RemainingProjectionUnits{units->q, units->roundoff};
    }
    if (std::holds_alternative<native_order::RemainingDeferred>(remaining)) {
        return native_order::RemainingProjectionDeferred{};
    }
    if (std::holds_alternative<native_order::NoTarget>(remaining)) {
        return native_order::RemainingProjectionNoTarget{};
    }
    return native_order::RemainingProjectionUnbound{};
}

const native_order::Sized* sized_intent(const native_order::LiveRequest& live) noexcept {
    return std::get_if<native_order::Sized>(&live.request().intent);
}

const native_order::ScopeFraction* scope_fraction_intent(
        const native_order::LiveRequest& live) noexcept {
    const auto* reduce = std::get_if<native_order::Reduce>(&live.request().intent);
    return reduce ? std::get_if<native_order::ScopeFraction>(&reduce->size) : nullptr;
}

// Two reduces share a scope when their authorities name the same physical
// target. An unbound close names the position at this match. Like a
// bound close it cannot reserve units across a flat or a turn.
bool same_reduction_scope(const native_order::Authority& left,
                          const native_order::Authority& right,
                          const native_order::PositionIdentity& position) {
    const auto book = [&](const native_order::Authority& value)
            -> std::optional<native_order::PositionNonflat> {
        if (const auto* bound = std::get_if<native_order::BookClose>(&value))
            return native_order::PositionNonflat{bound->cycle, bound->side};
        if (std::holds_alternative<native_order::UnboundBookClose>(value)) {
            if (const auto* current = std::get_if<native_order::PositionNonflat>(&position))
                return *current;
        }
        return std::nullopt;
    };
    if (const auto a = book(left)) {
        const auto b = book(right);
        return b && a->cycle == b->cycle && a->side == b->side;
    }
    if (left.index() != right.index()) return false;
    if (const auto* a = std::get_if<native_order::OpeningClose>(&left)) {
        const auto& b = std::get<native_order::OpeningClose>(right);
        return a->opening == b.opening && a->cycle == b.cycle;
    }
    if (const auto* a = std::get_if<native_order::OpeningsClose>(&left)) {
        const auto& b = std::get<native_order::OpeningsClose>(right);
        if (a->cycle != b.cycle) return false;
        const native_order::OpeningMembership left_members(*a);
        const native_order::OpeningMembership right_members(b);
        if (left_members.is_inline() && right_members.is_inline())
            return a->openings == b.openings;
        const auto count = left_members.size();
        if (count != right_members.size()) return false;
        // Both spellings are canonical at enrollment; an unreadable handle is an error.
        for (std::uint64_t i = 0; i < count; ++i) {
            if (left_members[i] != right_members[i]) return false;
        }
        return true;
    }
    if (const auto* a = std::get_if<native_order::CohortClose>(&left)) {
        return a->cohort == std::get<native_order::CohortClose>(right).cohort;
    }
    return false;
}

const native_order::HostSized* host_sized_intent(
        const native_order::LiveRequest& live) noexcept {
    return std::get_if<native_order::HostSized>(&live.request().intent);
}

// Does the book decide the size or the shape of this order when it fills?
bool sized_by_book(const native_order::LiveRequest& live) noexcept {
    return native_matching::has_trait(live, native_order::order_trait::sized_at_fill);
}

// Is its size still open? An order that names units never leaves it open.
bool size_is_open(const native_order::LiveRequest& live) noexcept {
    return (host_sized_intent(live) || sized_intent(live) || scope_fraction_intent(live))
        && (std::holds_alternative<native_order::RemainingDeferred>(live.remaining)
            || std::holds_alternative<native_order::NoTarget>(live.remaining));
}

// An opening that leaves its size to its fill. The others that do so are closes.
bool sized_opening(const native_order::LiveRequest& live) noexcept {
    const auto* host = host_sized_intent(live);
    return sized_intent(live) || (host && host->kind == native_order::HostSizedKind::Open);
}

template <class F>
void hash_terms_input(F& f, const native_order::TermsResolvedInput& input) noexcept {
    f.u(static_cast<uint64_t>(input.price_kind));
    f.b(input.shared_cursor_collision);
    f.d(input.raw_price);
    f.d(input.default_resolved_price);
    hash_execution_terms(f, input.terms);
}

template <class F>
void hash_trigger(F& f, const native_order::Trigger& trigger) noexcept {
    f.u(trigger.index());
    if (const auto* limit = std::get_if<native_order::Limit>(&trigger)) {
        f.d(limit->price);
        // Folded only when set, so every bounded limit keeps its prior digest.
        if (limit->fill_through) f.b(true);
        // Folded only when set, under its own tag so it cannot collide with
        // fill_through and default limits keep their prior digest.
        if (limit->ignore_penetration) {
            f.s("ignore_penetration");
            f.b(true);
        }
    }
    if (const auto* stop = std::get_if<native_order::Stop>(&trigger)) f.d(stop->price);
    if (const auto* sl = std::get_if<native_order::StopLimit>(&trigger)) {
        f.d(sl->stop);
        f.d(sl->limit);
    }
    if (const auto* trail = std::get_if<native_order::Trail>(&trigger)) {
        f.d(trail->offset);
        f.b(trail->arm_price.has_value());
        if (trail->arm_price) f.d(*trail->arm_price);
        // Folded only when the tick spelling is still present, so every
        // price-spelled trail keeps its prior digest. Acceptance resolves the
        // spelling away, so only an attempted request can carry one.
        if (trail->ticks) f.d(trail->ticks->ticks);
        // Likewise the seeded start of the running best, under its own tag so
        // it can never read as an arm price: every trail without a seed keeps
        // the digest it had before the field existed.
        if (trail->best_seed) {
            f.s("best_seed");
            f.d(*trail->best_seed);
        }
    }
}

template <class F>
void hash_capacity(F& f, const native_order::Capacity& capacity) noexcept {
    f.u(capacity.index());
}

template <class F>
void hash_owner(F& f, const native_order::Owner& owner) noexcept {
    f.u(owner.index());
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, native_order::Independent>) {
        } else if constexpr (std::is_same_v<T, native_order::WaitForApplied>) {
            hash_handle(f, value.parent);
            // Default visibility, first match and scope contribute no words.
            if (value.visibility != native_order::NativeArmVisibility::Working) {
                f.u(static_cast<uint64_t>(value.visibility));
            }
            if (value.first_match != native_order::NativeArmFirstMatch::AtArmPrint) {
                f.s("first_match");
                f.u(static_cast<uint64_t>(value.first_match));
            }
            if (value.scope != native_order::NativeArmScope::OwnerLot) {
                f.s("scope");
                f.u(static_cast<uint64_t>(value.scope));
            }
        } else if constexpr (std::is_same_v<T, native_order::BindOpening>) {
            hash_handle(f, value.opening);
            f.i(value.cycle);
        } else if constexpr (std::is_same_v<T, native_order::BindOpenings>) {
            f.i(value.cycle);
            if (value.external_openings) {
                f.hash_external(*value.external_openings,
                    [&](const auto& member) noexcept { hash_handle(f, member); });
            } else {
                f.u(value.openings.size());
                for (const auto& handle : value.openings) hash_handle(f, handle);
            }
        } else if constexpr (std::is_same_v<T, native_order::BindCohort>) {
            hash_cohort_handle(f, value.cohort);
        } else {
            static_assert(!sizeof(T), "unhashed native owner");
        }
    }, owner);
}

template <class F>
void hash_group(F& f, const native_order::Group& group) noexcept {
    f.u(group.index());
    if (const auto* member = std::get_if<native_order::Member>(&group)) {
        f.u(member->group);
        f.i(member->cohort);
        f.u(static_cast<uint64_t>(member->effect));
    }
}

// The words of a request that came with this call number and this trigger.
template <class F>
void hash_request(F& f, const native_order::Request& request, uint64_t call_ordinal,
                  const native_order::Trigger& trigger) noexcept {
    hash_intent(f, request.intent);
    f.s(request.label);
    f.s(request.comment);
    if (request.fill_priority.open || request.fill_priority.path) {
        f.s("fill priority");
        f.u(request.fill_priority.open);
        f.u(request.fill_priority.path);
    }
    if (call_ordinal) f.u(call_ordinal);
    hash_trigger(f, trigger);
    hash_capacity(f, request.capacity);
    hash_owner(f, request.owner);
    hash_group(f, request.group);
    if (request.batch) {
        f.s("batch");
        f.u(request.batch);
    }
    // Absolute requests contribute no anchor; Raw rounding contributes no word.
    if (const auto* anchor = std::get_if<native_order::FromOwnerFill>(&request.anchor)) {
        f.d(anchor->offset);
        f.b(anchor->ticks);
        if (anchor->rounding != native_order::NativeAnchorRounding::Raw) {
            f.u(static_cast<uint64_t>(anchor->rounding));
        }
    }
}

template <class F>
void hash_request(F& f, const native_order::Request& request) noexcept {
    hash_request(f, request, request.call_ordinal, request.trigger);
}

template <class F>
void hash_remaining(F& f, const native_order::Remaining& remaining) noexcept {
    f.u(remaining.index());
    if (const auto* units = std::get_if<native_order::RemainingUnits>(&remaining)) {
        f.d(units->q);
        if (units->roundoff != 0.0) f.d(units->roundoff);
    }
}

template <class F>
void hash_remaining_projection(F& f, const native_order::RemainingProjection& remaining) noexcept {
    f.u(remaining.index());
    if (const auto* units = std::get_if<native_order::RemainingProjectionUnits>(&remaining)) {
        f.d(units->q);
        if (units->roundoff != 0.0) f.d(units->roundoff);
    }
}

template <class F>
void hash_authority(F& f, const native_order::Authority& authority) noexcept {
    f.u(authority.index());
    const auto hash_enrollment = [&](const native_order::Enrollment& enrollment) {
        f.u(enrollment.index());
        std::visit([&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, native_order::EnrollmentFromCommand>) {
                hash_event_id(f, value.accepted);
            } else if constexpr (std::is_same_v<T, native_order::EnrollmentFromApplied>) {
                hash_event_id(f, value.cause);
                hash_cursor(f, value.cursor);
            } else {
                static_assert(!sizeof(T), "unhashed native enrollment");
            }
        }, enrollment);
    };
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, native_order::BookTransaction>) {
        } else if constexpr (std::is_same_v<T, native_order::Wait>) {
            hash_handle(f, value.parent);
        } else if constexpr (std::is_same_v<T, native_order::ArmedTransaction>) {
            hash_handle(f, value.parent);
            hash_event_id(f, value.cause);
            hash_cursor(f, value.cause_cursor);
        } else if constexpr (std::is_same_v<T, native_order::UnboundBookClose>) {
        } else if constexpr (std::is_same_v<T, native_order::BookClose>) {
            f.i(value.cycle);
            f.u(static_cast<uint64_t>(value.side));
            hash_event_id(f, value.binding_event);
            hash_cursor(f, value.binding_cursor);
        } else if constexpr (std::is_same_v<T, native_order::OpeningClose>) {
            hash_handle(f, value.opening);
            f.i(value.cycle);
            f.u(static_cast<uint64_t>(value.side));
            hash_enrollment(value.enrollment);
        } else if constexpr (std::is_same_v<T, native_order::OpeningsClose>) {
            f.i(value.cycle); f.u(static_cast<uint64_t>(value.side));
            if (value.external_openings) {
                f.hash_external(*value.external_openings,
                    [&](const auto& member) noexcept { hash_handle(f, member); });
            } else {
                f.u(value.openings.size());
                for (const auto& handle : value.openings) hash_handle(f, handle);
            }
            hash_enrollment(value.enrollment);
        } else if constexpr (std::is_same_v<T, native_order::CohortClose>) {
            hash_cohort_handle(f, value.cohort);
        } else {
            static_assert(!sizeof(T), "unhashed native authority");
        }
    }, authority);
}

// Rosters are live matching authority, walked at each read. Their append-only
// receipts fold separately, once per commit.
template <class F>
void hash_cohorts(F& f, const native_order::WorkingRequestCore& requests) {
    const auto cohorts = requests.cohort_lookup();
    f.u(cohorts.size());
    [[maybe_unused]] std::size_t members = 0;
    for (const auto& roster : cohorts) {
        if constexpr (std::is_base_of_v<StateWords, F>) {
            members += 1 + roster.origins.size();
            if (members > detail::ReportDigest::most_members) return f.give_up();
        }
        f.row();
        hash_cohort_handle(f, roster.handle);
        f.u(roster.origins.size());
        for (const auto& origin : roster.origins) hash_handle(f, origin);
    }
}

template <class F>
void hash_cohort_receipt(F& f, const native_order::CohortReceipt& receipt) noexcept {
    f.u(static_cast<std::uint64_t>(receipt.operation));
    f.u(static_cast<std::uint64_t>(receipt.status));
    hash_cohort_handle(f, receipt.cohort);
    hash_handle(f, receipt.origin);
}

// One group-effect receipt, as the running digest folds it at its commit.
template <class F>
void hash_group_effect_receipt(F& f, const native_order::GroupEffectReceipt& receipt) noexcept {
    hash_event_id(f, receipt.cause);
    hash_handle(f, receipt.recipient);
    f.u(static_cast<std::uint64_t>(receipt.effect));
    f.u(receipt.outcome_ordinal);
}

template <class F>
void hash_trigger_state(F& f, const native_order::TriggerState& state) noexcept {
    f.u(state.index());
    // v19-B: a trail's arm ordinal is state now (it outlives the journal
    // window that holds its TrailArm event). It folds only where a trail
    // armed itself; a retaining successor's 0 folds nothing.
    if (const auto* track = std::get_if<native_order::TrailTrack>(&state)) {
        f.d(track->best);
        if (track->activation_ordinal != 0) {
            f.u(1);
            f.u(track->activation_ordinal);
        }
    }
    if (const auto* active = std::get_if<native_order::TrailActive>(&state)) {
        f.d(active->best_at_trigger);
        if (active->activation_ordinal != 0) {
            f.u(1);
            f.u(active->activation_ordinal);
        }
    }
}

template <class F>
void hash_pending(F& f, const native_order::PendingAdjustments& pending) noexcept {
    f.u(pending.index());
    if (const auto* deferred = std::get_if<native_order::PendingDeferred>(&pending)) {
        f.d(deferred->total);
        f.u(deferred->count);
        hash_event_id(f, deferred->tail_receipt);
    }
}

// The words of a definition as it stood under this call, whose trigger comes with it.
template <class F>
void hash_definition(F& f, const native_order::RequestDefinition& definition,
                     const native_matching::CallWords& call, const native_order::Trigger& trigger) noexcept {
    // Both orders are of the same run.
    const auto& run = definition.handle.run;
    assert(!definition.predecessor || definition.predecessor->run == run);
    f.b(true);
    hash_handle(f, {run, native_matching::handle_number(definition, call)});
    hash_request(f, definition.request, call.call_ordinal, trigger);
    hash_birth(f, call.birth);
    f.b(call.predecessor != 0);
    if (call.predecessor) hash_handle(f, {run, call.predecessor});
    // Every host request is RequestOrigin::Host, so the authorship of the
    // established population folds nothing. Only a kernel-originated request
    // moves the digest, and only a run with a margin model has one.
    if (definition.origin != native_order::RequestOrigin::Host) {
        f.u(static_cast<uint64_t>(definition.origin));
    }
    // V19-D: a re-price's place in the queue and a carried binding fold where
    // a definition has them, each behind its own tag, so every definition a
    // replace without those options made keeps the digest it had.
    if (definition.priority != 0) {
        f.u(0xD1D0'0001ULL);
        f.u(call.number);
    }
    if (definition.kept_binding) {
        f.u(0xD1D0'0002ULL);
        f.i(definition.kept_binding->cycle);
        f.u(static_cast<uint64_t>(definition.kept_binding->side));
    }
}
// One that is held for a report point. The next call can have written over it since.
template <class F>
void hash_definition(F& f, const native_order::RequestDefinition& definition,
                     const native_matching::CallWords& call) noexcept {
    auto trigger = definition.request.trigger;
    if (double* const own = native_matching::own_price(trigger)) *own = call.price;
    hash_definition(f, definition, call, trigger);
}
template <class F>
void hash_definition(F& f, const native_order::DefinitionRef& definition) noexcept {
    if (!definition) return f.b(false);
    hash_definition(f, *definition, native_matching::call_words(*definition), definition->request.trigger);
}

// The units of an order in the digest. A close at market that takes the lots it finds at
// its turn has none here before that.
order_machine::Steps digest_units(const order_machine::Order& order) noexcept {
    const bool at_turn = order.close && order.close->complete && !order.closes_at_price();
    return at_turn ? 0 : order.steps;
}
order_machine::Steps digest_units(const order_machine::State::AtMarket& row) noexcept {
    return row.target == order_machine::State::AtMarket::All ? 0 : row.steps;
}

// The measurements of the call that sent an order are durable decision state only for one
// that has them. Folding them conditionally adds no word to any other.
template <class F>
[[gnu::always_inline]] inline void hash_measures(F& f, const native_order::LiveRequest& live) noexcept {
    if (usually(!live.sizing_units && !live.sizing_scope && !live.sizing_price
                && live.asked_units == 0.0)) return;
    if (live.sizing_units) { f.u(1); f.d(*live.sizing_units); }
    if (live.sizing_scope) { f.u(2); f.d(*live.sizing_scope); }
    if (live.sizing_price) { f.u(3); f.d(*live.sizing_price); }
    if (live.asked_units != 0.0) { f.u(4); f.d(live.asked_units); }
}

// An order of the journal as the digest reads it. False if a list that it names lies elsewhere
// and could not be read back.
template <class F>
bool hash_order(F& f, const native_order::LiveRequest& live) noexcept {
    hash_definition(f, live.definition);
    if (rarely(static_cast<bool>(f.read_failure))) return false;
    hash_remaining(f, live.remaining);
    hash_authority(f, live.authority);
    if (rarely(static_cast<bool>(f.read_failure))) return false;
    hash_trigger_state(f, live.trigger_state);
    hash_pending(f, live.pending);
    hash_measures(f, live);
    return true;
}

// An order that takes the whole book, or a close that has yet to meet its lots.
bool says_only_its_kind(const native_order::Authority& authority) noexcept {
    return std::holds_alternative<native_order::UnboundBookClose>(authority)
        || std::holds_alternative<native_order::BookTransaction>(authority);
}

// Keeps an order of the journal as it is. It is made where it stays: a copy
// would first have to be stored. What its authority says beyond its kind is the
// caller's to write, unless that is the position or the one opening it is bound to.
template <class F>
[[gnu::always_inline]] inline detail::ReportDigest::Order& keep_order(
        F& f, const native_order::LiveRequest& live, bool held) noexcept {
    using Digest = detail::ReportDigest;
    const auto* position = std::get_if<native_order::BookClose>(&live.authority);
    const auto* opening = std::get_if<native_order::OpeningClose>(&live.authority);
    const bool only_kind = says_only_its_kind(live.authority);
    if (f.row()) f.mark(Digest::Ordered);
    auto& order = *::new (static_cast<void*>(f.skip(Digest::order_words))) Digest::Order{
        held ? live.definition.get() : nullptr, live.remaining, live.trigger_state,
        only_kind ? 1U : 0U,
        position ? Digest::ToPosition : opening ? Digest::ToOpening : Digest::Unbound,
        native_matching::call_words(*live.definition)};
    if (position)
        ::new (static_cast<void*>(f.skip(Digest::binding_words<native_order::BookClose>)))
            native_order::BookClose(*position);
    else if (opening)
        ::new (static_cast<void*>(f.skip(Digest::binding_words<native_order::OpeningClose>)))
            native_order::OpeningClose(*opening);
    else if (only_kind) f.u(live.authority.index());
    return order;
}

// The same for an order of the machine. False if a name of it is a text, and for a trail
// that has started: its best price is one word more.
template <class F>
bool keep_resting(F& f, const order_machine::Order& order) noexcept {
    using Digest = detail::ReportDigest;
    const auto key = order.terms.key.number(), lot = order.terms.lot_id.number();
    if (!key || !lot || order.trailing()) return false;
    if (f.row()) f.mark(Digest::Queued);
    ::new (static_cast<void*>(f.skip(Digest::resting_words))) Digest::Resting{
        order.place, key, lot, digest_units(order), order.terms.highest.value_or(0.0), order.first_leg,
        order.armed, order.margin, order.terms.highest.has_value(), order.closes_at_price(), order.no_side};
    return true;
}

// The same for an order in a short row.
template <class F>
void keep_resting(F& f, const order_machine::State::AtMarket& row) noexcept {
    using Digest = detail::ReportDigest;
    if (f.row()) f.mark(Digest::Queued);
    ::new (static_cast<void*>(f.skip(Digest::resting_words))) Digest::Resting{
        row.place, row.number, row.number, digest_units(row), 0.0, row.first_leg,
        false, false, false, false, false};
}

// Keeps an order as both books have it, if nothing has happened to it since its call: it has
// no binding and no best price. Otherwise false, and nothing is written.
// `untouched`: the machine says so of its own row.
[[gnu::always_inline]] inline bool keep_sent(
        PlainWords& f, const native_order::LiveRequest& live, bool untouched, std::uint64_t number,
        std::uint64_t place, std::int64_t steps, order_machine::Passage first_leg, bool closes,
        bool no_side) noexcept {
    using Digest = detail::ReportDigest;
    if (rarely(!all_at_once(untouched, live.handle().incarnation == number,
                            says_only_its_kind(live.authority),
                            std::holds_alternative<native_order::PendingNone>(live.pending),
                            !std::holds_alternative<native_order::TrailTrack>(live.trigger_state),
                            !std::holds_alternative<native_order::TrailActive>(live.trigger_state),
                            !live.sizing_units, !live.sizing_scope, !live.sizing_price,
                            live.asked_units == 0.0))) return false;
    ::new (static_cast<void*>(f.skip(Digest::sent_words))) Digest::Sent{
        live.definition.get(), live.remaining, place, steps,
        static_cast<std::uint8_t>(live.authority.index()),
        static_cast<std::uint8_t>(live.trigger_state.index()), first_leg, closes, no_side,
        native_matching::call_words(*live.definition)};
    return true;
}
// With its whole row in the machine, and with a short one.
[[gnu::always_inline]] inline bool keep_sent(
        PlainWords& f, const native_order::LiveRequest& live, const order_machine::Order& order) noexcept {
    const auto number = order.terms.key.number();
    const bool untouched = all_at_once(number == order.terms.lot_id.number(), !order.armed,
                                       !order.margin, !order.terms.highest);
    return keep_sent(f, live, untouched, number, order.place, digest_units(order), order.first_leg,
                     order.closes_at_price(), order.no_side);
}
[[gnu::always_inline]] inline bool keep_sent(
        PlainWords& f, const native_order::LiveRequest& live,
        const order_machine::State::AtMarket& row) noexcept {
    return keep_sent(f, live, true, row.number, row.place, digest_units(row), row.first_leg, false, false);
}

void KeptFold::sent_to_journal(const Digest::Copy& copy) noexcept {
    const auto* at = copy.words.data();
    const auto* const behind = at + copy.half.words;
    OpeningMembershipFold<StateFold> f;
    static_cast<StateFold&>(f) = *this;
    f.u(copy.half.words / Digest::sent_words);
    for (Digest::Sent row; at != behind; at += Digest::sent_words) {
        std::memcpy(&row, at, sizeof row);
        hash_definition(f, *row.request, row.call);
        hash_remaining(f, row.remaining);
        f.u(row.authority);
        f.u(row.trigger_state);
        hash_pending(f, native_order::PendingNone{});
    }
    f.u(0); // no cohort
    h = f.h;
    words(behind, copy.words.data() + copy.end.words);
}

const uint64_t* KeptFold::order(const uint64_t* at) noexcept {
    Digest::Order kept;
    std::memcpy(&kept, at, sizeof kept);
    at += Digest::order_words;
    OpeningMembershipFold<StateFold> f;
    static_cast<StateFold&>(f) = *this;
    if (kept.request) hash_definition(f, *kept.request, kept.call);
    hash_remaining(f, kept.remaining);
    const auto bound_to = [&](auto binding) {
        std::memcpy(&binding, at, sizeof binding);
        at += Digest::binding_words<decltype(binding)>;
        hash_authority(f, native_order::Authority(binding));
    };
    if (kept.bound == Digest::ToPosition) bound_to(native_order::BookClose{});
    if (kept.bound == Digest::ToOpening) bound_to(native_order::OpeningClose{});
    for (; kept.authority != 0; --kept.authority) f.word(*at++);
    hash_trigger_state(f, kept.trigger_state);
    h = f.h;
    return at;
}

template <class F>
void hash_scope(F& f, const native_order::ExecutionScope& scope) noexcept {
    f.u(scope.index());
    if (const auto* opening = std::get_if<execution::OpeningExposure>(&scope)) {
        f.u(opening->incarnation);
        f.i(opening->cycle);
    }
    if (const auto* selected = std::get_if<native_order::SelectedExposure>(&scope)) {
        f.i(selected->cycle); f.u(selected->incarnations.size());
        for (auto incarnation : selected->incarnations) f.u(incarnation);
    }
}

template <class F>
void hash_birth(F& f, const native_order::Birth& birth) noexcept {
    f.u(birth.acceptance_ordinal);
    f.i(birth.decision_time_lower_bound);
}

template <class F>
void hash_optional_request(F& f, const std::optional<native_order::Request>& request) noexcept {
    f.b(request.has_value());
    if (request) hash_request(f, *request);
}

template <class F>
void hash_optional_handle(F& f, const std::optional<native_order::RequestHandle>& handle) noexcept {
    f.b(handle.has_value());
    if (handle) hash_handle(f, *handle);
}

template <class F>
void hash_failure(F& f, const NativeFailure& failure) noexcept {
    f.u(static_cast<uint64_t>(failure.code));
    f.u(static_cast<uint64_t>(failure.operation));
    f.u(failure.ordinal);
    f.u(failure.discriminator);
    f.u(static_cast<uint64_t>(failure.context.kind));
    f.u(failure.context.cause.ordinal);
    f.u(failure.context.recipient.incarnation);
    hash_coordinate(f, failure.context.cursor.point);
    f.d(failure.context.cursor.t);
}

template <class F>
void hash_coordinate(F& f, const NativeCoordinate& c) noexcept {
    f.u(c.ordinal);
    f.i(c.interval_index);
    f.i(c.input_interval_index);
    f.i(c.open_ms);
    f.i(c.eligible_open_ms);
    f.i(c.last_traded_close_ms);
    f.i(c.next_period_open_ms);
    f.i(c.next_input_open_ms);
    f.i(c.effective_time_ms);
    f.i(c.source_price_time_ms);
    f.u(static_cast<uint64_t>(c.provenance));
    f.u(static_cast<uint64_t>(c.path_phase));
    f.u(static_cast<uint64_t>(c.completion));
}

template <class F>
[[gnu::always_inline]] inline void hash_interval(
        F& f, const native_calendar::NativeInterval& interval) noexcept {
    f.i(interval.open_ms);
    f.i(interval.eligible_open_ms);
    f.i(interval.last_traded_close_ms);
    f.i(interval.next_period_open_ms);
    f.i(interval.next_input_open_ms);
}

template <class F>
[[gnu::always_inline]] inline void hash_driver_statistics(
        F& f, const NativeDriverStatistics& statistics) noexcept {
    f.b(statistics.intrabar_path_enabled);
    f.i(statistics.sub_bars_per_script_bar);
    f.i(statistics.samples_per_sub_bar);
    f.u(statistics.sub_bars_processed);
    f.u(statistics.sample_ticks_processed);
}

template <class F>
void hash_current_point(F& f, const NativeCurrentPointView& point) noexcept {
    hash_coordinate(f, point.decision.coordinate);
    f.i(point.decision.decision_floor_ms);
    hash_interval(f, point.decision.input_interval);
    hash_interval(f, point.decision.script_interval);
    f.i(point.decision.sub_index);
    f.i(point.decision.sub_count);
    f.b(point.decision.is_terminal_sub_bar);
    f.i(point.decision.sub_bar_open_ms);
    f.i(point.decision.script_bar_open_ms);
    hash_driver_statistics(f, point.decision.driver_statistics);
    f.d(point.price);
    f.u(static_cast<uint64_t>(point.quote_kind));
    f.u(point.quote_origin_ordinal);
}

template <class F>
void hash_input_context(F& f, const NativeInputContext& context) noexcept {
    hash_interval(f, context.input_interval);
    hash_interval(f, context.script_interval);
    f.i(context.input_index);
    f.b(context.completes_script_interval);
}

template <class F>
void hash_tick_context(F& f, const NativeTickContext& context) noexcept {
    hash_coordinate(f, context.decision.coordinate);
    f.i(context.decision.decision_floor_ms);
    hash_interval(f, context.decision.input_interval);
    hash_interval(f, context.decision.script_interval);
    f.i(context.decision.sub_index);
    f.i(context.decision.sub_count);
    f.b(context.decision.is_terminal_sub_bar);
    f.i(context.decision.sub_bar_open_ms);
    f.i(context.decision.script_bar_open_ms);
    hash_driver_statistics(f, context.decision.driver_statistics);
    f.u(context.sequence);
}

template <class F>
[[gnu::always_inline]] inline void hash_bar(F& f, const Bar& bar) noexcept {
    f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close); f.d(bar.volume);
    f.i(bar.timestamp);
}

// The digest names the run's INPUTS, and where a zone file lives
// on this machine is not one of them. What the run read is: the kind of source
// the zone is, the definition it resolved to, and the CONTENT of the resources
// the resolver opened (`resource_digest`, folded at identity time). The
// descriptor keeps `zoneinfo_root` and `resource_paths` as diagnostics and
// this fold ignores both, so one run digests the same value on every host
// carrying the same tzdata release -- while a tzdata update that rewrites the
// zone's rules still moves it, because then the run read different rules.
template <class F>
void hash_tz_identity(
        F& f, const std::optional<native_calendar::TimezoneIdentityDescriptor>& id) noexcept {
    f.b(id.has_value());
    if (!id) return;
    f.u(id->semantics_version);
    f.u(static_cast<uint64_t>(id->kind));
    f.s(id->input);
    f.s(id->effective_definition);
    f.u(id->resource_digest);
}

CommissionType fee_to_commission(NativeFeeKind kind) {
    switch (kind) {
    case NativeFeeKind::Percent: return CommissionType::PERCENT;
    case NativeFeeKind::CashPerUnit: return CommissionType::CASH_PER_CONTRACT;
    case NativeFeeKind::CashPerExecution: return CommissionType::CASH_PER_ORDER;
    }
    return CommissionType::PERCENT;
}

// The account tests the limits and looks at the calculation's price. The
// ordinary orders get their own matching round only when requested.
NativeDriverPoint closing_halt(const NativeCoordinate& calculation, double price) {
    NativeDriverPoint point{calculation, price, std::nullopt};
    point.coordinate.provenance = NativePriceProvenance::AfterCalculationClose;
    point.coordinate.path_phase = NativePathPhase::Close;
    return point;
}

// The place of whoever trades on the close, at `time` and at a price seen at `price_time`.
NativeDriverPoint closing_round(const NativeCoordinate& calculation, double price, std::int64_t time,
                                std::int64_t price_time, NativePathPhase phase = NativePathPhase::Close) {
    NativeDriverPoint point{calculation, price, std::nullopt, true};
    point.coordinate.effective_time_ms = time;
    point.coordinate.source_price_time_ms = price_time;
    point.coordinate.provenance = NativePriceProvenance::AfterCalculationClose;
    point.coordinate.path_phase = phase;
    return point;
}

// A print of a live bar, or the opening of an interval without one.
bool live_price(const NativeCoordinate& at) noexcept {
    return at.provenance == NativePriceProvenance::ObservedPrint
        || at.provenance == NativePriceProvenance::CarriedOpen;
}

// Gives a member the value it was made with. An empty struct of this size is
// cleared by a string instruction, which takes longer to start than this copy
// out of a constant takes as a whole.
template <class T>
void make_new(T& member) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    static constexpr T made{};
    std::memcpy(&member, &made, sizeof made);
}

// The driver's numbers for a context, one by one: a copy of the whole would
// wait for those that were written just before it.
void copy_statistics(const NativeDriverStatistics& from, NativeDriverStatistics& to) noexcept {
    to.intrabar_path_enabled = from.intrabar_path_enabled;
    to.sub_bars_per_script_bar = from.sub_bars_per_script_bar;
    to.samples_per_sub_bar = from.samples_per_sub_bar;
    to.sub_bars_processed = from.sub_bars_processed;
    to.sample_ticks_processed = from.sample_ticks_processed;
}

// The kernel/source boundary extraction (2.ii l): the settling row records why it closed. Authorship is
// the generic fact — a host request never carries a kernel cause, and a host
// that runs its own forced-close policy records its own cause afterwards.
// So is the parent relation. A host request its parent's fill armed
// (WaitForApplied, the one relation that arms: what native_toolkit's bracket
// builds and what an anchored FromOwnerFill level requires) and whose intent
// only closes is a bracket leg. An armed OPENING transaction that reverses the
// book is not one, and neither is a close with no owner relation; both leave
// the row to the generic classification (closed_trade_close_cause).
execution::CloseCause close_cause_for(const native_order::RequestDefinition& definition) {
    switch (definition.origin) {
        case native_order::RequestOrigin::KernelLiquidation:
            return execution::CloseCause::Liquidation;
        case native_order::RequestOrigin::KernelRisk:
            return execution::CloseCause::RiskLimit;
        case native_order::RequestOrigin::Host:
            break;
    }
    const auto& request = definition.request;
    if (!std::holds_alternative<native_order::WaitForApplied>(request.owner))
        return execution::CloseCause::Unspecified;
    return native_matching::closes_only(request) ? execution::CloseCause::Bracket
                                       : execution::CloseCause::Unspecified;
}

uint64_t command_ordinal(const native_order::CommandEvent& event) {
    return std::visit([](const auto& payload) { return payload.ordinal; }, event);
}

// The table of functions that a host's virtual calls go through. The first
// word of the object points to it, in the C++ ABI of GCC and Clang.
using HostFunctions = const unsigned char*;

HostFunctions functions_of(const NativeStrategyHost& host) noexcept {
    HostFunctions table = nullptr;
    std::memcpy(&table, static_cast<const void*>(&host), sizeof table);
    return table;
}

// The table of NativeStrategyHost itself, one for all hosts.
std::atomic<HostFunctions> base_functions{nullptr};

// Would a virtual call of this function run the version of NativeStrategyHost?
// It does if both tables hold the same address for it. A pointer to a virtual
// member function gives the offset of that entry and is marked by a low bit,
// in its first word or, on ARM, in its second. Any doubt answers no.
template <class Function>
bool runs_base_version(const NativeStrategyHost& host, Function function) noexcept {
    struct Place { std::ptrdiff_t entry, adjust; };
    if constexpr (sizeof(Place) == sizeof(Function)) {
        Place place;
        std::memcpy(&place, &function, sizeof place);
        const auto base = base_functions.load(std::memory_order_relaxed);
        if (!base || ((place.entry | place.adjust) & 1) == 0) return false;
        const auto at = place.entry & ~std::ptrdiff_t{1};
        return std::memcmp(functions_of(host) + at, base + at, sizeof(void (*)())) == 0;
    }
    return false;
}
}  // namespace

void NativeExecutionConsumer::note_base_host(const NativeStrategyHost& host) noexcept {
    base_functions.store(functions_of(host), std::memory_order_relaxed);
}

void NativeExecutionConsumer::note_hooks(const NativeStrategyHost& host) noexcept {
    unsigned found = kLookedAt;
    for (unsigned hook = 0; hook <= static_cast<unsigned>(HostHook::Halt); ++hook)
        if (has_own(host, static_cast<HostHook>(hook))) found |= 1U << hook;
    own_hooks_ = static_cast<std::uint16_t>(found);
}

bool NativeExecutionConsumer::has_own(const NativeStrategyHost& host, HostHook hook) noexcept {
    using Base = NativeStrategyHost;
    const auto own = [&](auto function) { return !runs_base_version(host, function); };
    switch (hook) {
    case HostHook::RunBegin: return own(&Base::on_native_run_begin);
    case HostHook::Input: return own(&Base::on_native_input);
    case HostHook::Tick: return own(&Base::on_native_tick);
    case HostHook::TimeframeBar: return own(&Base::on_native_timeframe_bar);
    case HostHook::BarOpen: return own(&Base::on_native_bar_open);
    case HostHook::Recalculate: return own(&Base::on_native_recalculate);
    case HostHook::SubBar: return own(&Base::on_native_sub_bar);
    case HostHook::Applied: return own(&Base::on_native_applied);
    case HostHook::PrintEnd: return own(&Base::on_native_print_end);
    case HostHook::Terms: return own(&Base::resolve_execution_terms);
    // A host can ask for its attempts with their closing rows instead.
    case HostHook::Precommit:
        return own(&Base::validate_execution_precommit)
            || dynamic_cast<const NativePrecommitRows*>(&host) != nullptr;
    case HostHook::MarginCall: return own(&Base::on_native_margin_call);
    case HostHook::AnchoredLevel: return own(&Base::resolve_anchored_level);
    case HostHook::Halt: return own(&Base::observe_native_halt);
    }
    return true;
}

std::uint64_t NativeExecutionConsumer::opening_calls() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return windows ? windows->opening_calls : 0;
}

std::unique_ptr<IExecutionConsumer> make_native_execution_consumer() {
    return std::make_unique<NativeExecutionConsumer>();
}

bool NativeExecutionConsumer::failed() const noexcept {
    return std::holds_alternative<NativeFailed>(state_);
}

bool NativeExecutionConsumer::recoverable_abort() const noexcept {
    const auto* failed_state = std::get_if<NativeFailed>(&state_);
    return failed_state != nullptr && failed_state->failure.code == NativeFailureCode::Aborted;
}

void NativeExecutionConsumer::latch_failure(NativeFailure failure) noexcept {
    if (std::holds_alternative<NativeFailed>(state_)) return;
    leave_running();
    std::optional<NativeRunSpec> spec;
    if (auto* r = std::get_if<NativeReady>(&state_)) spec = std::move(r->spec);
    else if (auto* n = std::get_if<NativeRunning>(&state_)) spec = std::move(n->spec);
    else if (auto* c = std::get_if<NativeCompleted>(&state_)) spec = std::move(c->spec);
    NativeFailed failed;
    failed.spec = std::move(spec);
    failed.failure = failure;
    state_.emplace<NativeFailed>(std::move(failed));
}

void NativeExecutionConsumer::fail(NativeStrategyHost& engine, NativeFailure failure) noexcept {
    latch_failure(failure);
    engine.last_run_status_ = 1;
}

void NativeExecutionConsumer::store_rendered(NativeStrategyHost& engine, const char* text,
                                             RunFailureValue value) const {
    cabi_run_results_release_refused_ = false;
    if (setup_failure_pending_) return;
    engine.last_error_ = detail::work_file_reason(text ? text : "", value, scratch_run());
    run_failure_.code = value.code;
    run_failure_.args = std::move(value.args);
    run_failure_.remember(engine.last_error_);
}

void NativeExecutionConsumer::render(NativeStrategyHost& engine, const char* text,
                                     RunFailureCode code, const RunFailureArgs& args) const {
    store_rendered(engine, text, make_run_failure(code, args));
}

void NativeExecutionConsumer::render_exception(NativeStrategyHost& engine, const std::exception& error) const {
    const auto names = names_failure(engine, error);
    store_rendered(engine, names.empty() ? error.what() : names.c_str(), classify_run_failure(error));
}

void NativeExecutionConsumer::render_unclassified(NativeStrategyHost& engine,
                                                  const char* text) const {
    store_rendered(engine, text,
                   RunFailureValue{RunFailureCode::engine_unclassified_error, nullptr});
}

void NativeExecutionConsumer::clear_rendered(BacktestEngine& engine) const noexcept {
    cabi_run_results_release_refused_ = false;
    if (setup_failure_pending_) return;
    std::string().swap(engine.last_error_);
    run_failure_.code = RunFailureCode::none;
    run_failure_.args.reset();
    run_failure_.release_text();
}

void NativeExecutionConsumer::note_failure_record(BacktestEngine& engine, std::string text,
                                                  RunFailureValue value) {
    NativeExecutionConsumer& consumer = bound(engine);
    consumer.cabi_run_results_release_refused_ = false;
    if (consumer.setup_failure_pending_) return;
    engine.last_error_ = detail::work_file_reason(std::move(text), value, consumer.scratch_run());
    consumer.run_failure_.code = value.code;
    consumer.run_failure_.args = std::move(value.args);
    consumer.run_failure_.remember(engine.last_error_);
}

void NativeExecutionConsumer::latch_void_setter_refusal(
        BacktestEngine& engine, const std::exception* error) noexcept {
    try {
        NativeExecutionConsumer& consumer = bound(engine);
        // Preserve a durable/in-flight run's cause or an unconsumed setup cause.
        // A prior admission refusal or consumed setup record is replaceable.
        if (consumer.failed() || consumer.in_attempt_call_
            || std::holds_alternative<NativeRunning>(consumer.state_)
            || consumer.setup_failure_pending_) return;
        consumer.cabi_run_results_release_refused_ = false;
        const auto value = error ? classify_run_failure(*error)
            : RunFailureValue{RunFailureCode::engine_unclassified_error, nullptr};
        engine.last_run_status_ = 1;
        consumer.setup_failure_pending_ = true;
        auto& record = consumer.run_failure_;
        record.code = value.code;
        record.args = value.args;
        try {
            engine.last_error_ = run_error_bar_prefix()
                + (error ? error->what() : "unknown C++ exception");
            record.remember(engine.last_error_);
        } catch (...) {
            // Prefix rendering can be the allocation that failed. Keep this
            // fallback unprefixed so its short text fits the small-string buffer.
            std::string().swap(engine.last_error_);
            record.release_text();
            engine.last_error_ = "setter failed";
            record.remember(engine.last_error_);
        }
    } catch (...) {
        engine.last_run_status_ = 1;
    }
}

void NativeExecutionConsumer::clear_failure_record(BacktestEngine& engine) noexcept {
    if (auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        static_cast<NativeExecutionConsumer*>(consumer)->clear_rendered(engine);
    } else {
        std::string().swap(engine.last_error_);
    }
}

bool NativeExecutionConsumer::cabi_run_results_release_refused(
        const BacktestEngine& engine) noexcept {
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
    return consumer && consumer->cabi_run_results_release_refused_;
}

void NativeExecutionConsumer::note_cabi_run_results_release_refusal(
        BacktestEngine& engine) noexcept {
    try {
        bound(engine).cabi_run_results_release_refused_ = true;
    } catch (...) {
    }
}

void NativeExecutionConsumer::clear_cabi_run_results_release_refusal(
        const BacktestEngine& engine) noexcept {
    if (auto* consumer =
            static_cast<NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get()))
        consumer->cabi_run_results_release_refused_ = false;
}

const char* NativeExecutionConsumer::failure_code_of(const BacktestEngine& engine) noexcept {
    if (const auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        const RunFailureRecord& record =
            static_cast<const NativeExecutionConsumer*>(consumer)->run_failure_;
        if (record.code != RunFailureCode::none && record.text == engine.last_error_) {
            return run_failure_code_name(record.code);
        }
    }
    return engine.last_error_.empty()
        ? "" : run_failure_code_name(RunFailureCode::engine_unclassified_error);
}

const char* NativeExecutionConsumer::failure_args_of(const BacktestEngine& engine) noexcept {
    if (const auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        const RunFailureRecord& record =
            static_cast<const NativeExecutionConsumer*>(consumer)->run_failure_;
        if (record.code != RunFailureCode::none && record.text == engine.last_error_) {
            return record.args ? record.args->c_str() : "{}";
        }
    }
    return engine.last_error_.empty() ? "" : "{}";
}

const char* NativeExecutionConsumer::run_warnings_of(const BacktestEngine& engine) noexcept {
    auto* consumer = static_cast<NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (consumer == nullptr || !consumer->rows_current_) return "[]";
    if (!consumer->run_warnings_unavailable_) {
        const auto& binding = consumer->requests_.instance_;
        if (!binding || !binding->windows) return "[]";
        try {
            const detail::ScratchRun::Scope scratch(binding->windows->scratch);
            consumer->tell_late_ends();
            return binding->windows->warnings.text();
        } catch (...) {
            consumer->run_warnings_unavailable_ = true;
        }
    }
    return "[{\"args\":{},\"code\":\"run_warnings_unavailable\"}]";
}

int NativeExecutionConsumer::write_run_warnings_of(const BacktestEngine& engine,
        int (*write)(void*, const char*, std::uint64_t), void* context) noexcept {
    const auto whole = [&](std::string_view text) { return write(context, text.data(), text.size()); };
    auto* consumer = static_cast<NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (consumer == nullptr || !consumer->rows_current_) return whole("[]");
    if (consumer->run_warnings_unavailable_)
        return whole("[{\"args\":{},\"code\":\"run_warnings_unavailable\"}]");
    const auto& binding = consumer->requests_.instance_;
    if (!binding || !binding->windows) return whole("[]");
    int answer = 0;
    try {
        const detail::ScratchRun::Scope scratch(binding->windows->scratch);
        consumer->tell_late_ends();
        binding->windows->warnings.hand_out([&](const char* text, std::uint64_t size) {
            answer = write(context, text, size);
            return answer == 0;
        });
    } catch (...) {
        // The first pieces are out already. The next reader gets the fixed text.
        consumer->run_warnings_unavailable_ = true;
        return -1;
    }
    return answer;
}

void NativeExecutionConsumer::mark_run_warnings_unavailable(BacktestEngine& engine) noexcept {
    if (auto* consumer = engine.execution_consumer_slot_.ptr.get())
        static_cast<NativeExecutionConsumer*>(consumer)->run_warnings_unavailable_ = true;
}

void NativeExecutionConsumer::record_run_warning(
        int sec_id, std::string code, std::string args_json) {
    requests_.instance_->windows->warnings.add(sec_id, code, [&](const auto& write) { write(args_json); });
}

void NativeExecutionConsumer::finish_run_warnings() {
    requests_.instance_->windows->warnings.finish();
}

RunFailureValue NativeExecutionConsumer::failure_value_of(const BacktestEngine& engine) noexcept {
    if (const auto* consumer = engine.execution_consumer_slot_.ptr.get()) {
        const RunFailureRecord& record =
            static_cast<const NativeExecutionConsumer*>(consumer)->run_failure_;
        if (record.code != RunFailureCode::none && record.text == engine.last_error_) {
            return RunFailureValue{record.code, record.args};
        }
    }
    if (engine.last_error_.empty()) return RunFailureValue{};
    return RunFailureValue{RunFailureCode::engine_unclassified_error, nullptr};
}

NativeExecutionConsumer::AttemptScope::AttemptScope(NativeExecutionConsumer& c) noexcept
    : c_(c), nested_(c.in_attempt_call_), over_live_(!nested_ && (c.running_spec_
          || c.in_callback_ || c.processing_input_ || c.preparing_begin_)) {
    if (!nested_) c_.in_attempt_call_ = true;
    if (!nested_ && !over_live_) c_.rows_current_ = c_.batch_current_ = false;
}

NativeExecutionConsumer::AttemptScope::~AttemptScope() {
    if (!nested_) c_.in_attempt_call_ = false;
    c_.batch_current_ = !nested_ && !over_live_ && c_.rows_current_;
}

namespace {

// Holds the epoch's dispatch barrier for the length of one host call the kernel
// itself makes -- the capture's present_report and the observer -- and releases
// it on every exit, normal or unwinding, before anything is validated or
// rendered.
class EpochDispatchScope {
public:
    explicit EpochDispatchScope(NativeSelectedEpoch& epoch) noexcept : epoch_(epoch) {
        epoch_.dispatching = true;
    }
    ~EpochDispatchScope() { epoch_.dispatching = false; }
    EpochDispatchScope(const EpochDispatchScope&) = delete;
    EpochDispatchScope& operator=(const EpochDispatchScope&) = delete;

private:
    NativeSelectedEpoch& epoch_;
};

// The frozen receipt contract (execution_observer.h), judged after the
// callback returned 0 without an exception: the boundary and the receipt keep
// the size, version and generation the kernel gave them (and the boundary its
// owner serial), reserved is 0, export_requested is exactly 0 or 1, the
// callback overwrote the UINT32_MAX frame_bytes sentinel, a request for nothing
// leaves both byte counts 0, and a request for a frame is a whole frame of
// 1..1024 bytes all of which was handed over.
bool observer_receipt_accepted(const pf_execution_boundary_v1& issued,
                               const pf_execution_boundary_v1& boundary,
                               const pf_boundary_receipt_v1& receipt) noexcept {
    if (boundary.struct_size != issued.struct_size || boundary.version != issued.version
        || boundary.run_generation != issued.run_generation
        || boundary.attempt_serial != issued.attempt_serial) {
        return false;
    }
    if (receipt.struct_size != sizeof(pf_boundary_receipt_v1) || receipt.version != 1
        || receipt.run_generation != issued.run_generation || receipt.reserved != 0) {
        return false;
    }
    if (receipt.export_requested == 0) {
        return receipt.frame_bytes == 0 && receipt.handed_bytes == 0;
    }
    if (receipt.export_requested != 1) return false;
    return receipt.frame_bytes >= 1 && receipt.frame_bytes <= 1024
        && receipt.handed_bytes == receipt.frame_bytes;
}

}  // namespace

// The selected epoch's lifecycle (declared after selected_epoch_ in the header,
// with EntryExitGuard). Everything here is gated on selected_epoch_tracked(), so
// a handle that never opted in takes none of it.

bool NativeExecutionConsumer::mint_attempt(NativeStrategyHost& engine, bool nested) {
    if (nested || !selected_epoch_tracked()) return true;
    NativeSelectedEpoch& epoch = selected_epoch_;
    if (epoch.attempt_counter == std::numeric_limits<std::uint64_t>::max()) {
        present_refusal(engine, "native attempt serial counter exhausted");
        return false;
    }
    pf_execution_observation_v1& seen = epoch.observation;
    seen.attempt_serial = ++epoch.attempt_counter;
    seen.attempt_generation = 0;
    seen.attempt_outcome = kEpochOutcomeRefused;
    return true;
}

void NativeExecutionConsumer::admit_selected_generation(NativeStrategyHost& engine) noexcept {
    if (!selected_epoch_tracked()) return;
    NativeSelectedEpoch& epoch = selected_epoch_;
    // A new generation never inherits the capture, the latch or the counts of
    // an older one.
    drop_presentation();
    epoch.admitted_selected = epoch.window_configured;
    epoch.admitted_window = epoch.admitted_selected ? epoch.pending_window
                                                    : pf_selected_window_config_v1{};
    epoch.phase_observed = epoch.observer_registered;
    epoch.dispatch_reentry_refused = false;
    pf_execution_observation_v1& seen = epoch.observation;
    epoch.owner_serial = seen.attempt_serial;
    seen.run_generation = ++epoch.generation_counter;
    seen.attempt_generation = seen.run_generation;
    seen.phase = kEpochExecuting;
    seen.fault_stage = kEpochFaultNone;
    seen.attempt_outcome = kEpochOutcomeLive;
    seen.boundary_delivered = 0;
    epoch.counts = pf_selected_window_counts_v1{};
    epoch.counts.struct_size = static_cast<std::uint32_t>(sizeof epoch.counts);
    epoch.counts.version = 1;
    // The selected-only buy-and-hold facts start empty with the counts.
    selected_has_window_input_ = false;
    selected_first_open_ = std::numeric_limits<double>::quiet_NaN();
    selected_last_close_ = std::numeric_limits<double>::quiet_NaN();
    selected_query_begin_admitted(engine, epoch.admitted_selected);
}

void NativeExecutionConsumer::close_epoch_failed(std::uint32_t fault_stage) noexcept {
    pf_execution_observation_v1& seen = selected_epoch_.observation;
    selected_query_seal();
    drop_presentation();
    seen.phase = kEpochSealed;
    seen.fault_stage = fault_stage;
    seen.boundary_delivered = 0;
    // The observation's outcome row is the LATEST attempt's: a later refused
    // attempt keeps its own Refused, and only the generation's phase, fault and
    // boundary move.
    if (seen.attempt_serial == selected_epoch_.owner_serial) {
        seen.attempt_outcome = recoverable_abort() ? kEpochOutcomeAborted : kEpochOutcomeFailed;
    }
}

void NativeExecutionConsumer::close_open_epoch_at_exit(NativeStrategyHost& engine, bool unwinding,
                                                       bool allow_live) noexcept {
    // Keyed on the generation's own open phase, never on state_: a refused
    // attempt can latch NativeFailed before any admission, and must leave an
    // earlier Sealed or Results generation as it was.
    const std::uint32_t phase = selected_epoch_.observation.phase;
    if (phase != kEpochExecuting && phase != kEpochCapturing) return;
    // The one open exit: an admitted stream that returned normally still Running.
    if (!unwinding && allow_live && std::holds_alternative<NativeRunning>(state_)) return;
    close_epoch_failed(kEpochFaultExecution);
    engine.last_run_status_ = 1;
    // A close with no failure latched and no text (nothing reached fail() or
    // render) still must not read as success: an empty-text record with a code
    // is what failure_code_of answers as engine_unclassified_error. A failure
    // that is already there -- a latched NativeFailed (an abort included), a
    // code or any text -- keeps its code and text.
    if (!failed() && run_failure_.code == RunFailureCode::none && engine.last_error_.empty()) {
        run_failure_.code = RunFailureCode::engine_unclassified_error;
        run_failure_.args.reset();
        run_failure_.release_text();
    }
}

void NativeExecutionConsumer::terminal_success(NativeStrategyHost& engine,
                                               NativeFailureOperation operation) {
    orders_->release_workspace();
    NativeSelectedEpoch& epoch = selected_epoch_;
    pf_execution_observation_v1& seen = epoch.observation;
    if (seen.phase == kEpochSealed && seen.fault_stage != kEpochFaultNone) {
        // The generation closed failed before its run completed: a stream_end
        // that was refused without failing the run left the stream Running and
        // its epoch closed (the exit guard), and a retry lands here. It can open
        // no results, and the call must not acknowledge success.
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, operation});
            render(engine, "native generation was closed before its run completed");
        }
        return;
    }
    // No callback has a borrowed element here. Escaped references have a
    // native pin and surviving collections have registered graph roots.
    if (auto holder = script_store(); holder && holder->run_shape && holder->objects)
        holder->objects->graph.collect();
    if (seen.phase != kEpochExecuting) return;
    // Only a generation with a window or an observer is captured; any other
    // tracked generation just seals and its original report path remains.
    const bool capture = epoch.admitted_selected || epoch.phase_observed;
    if (capture) {
        seen.phase = kEpochCapturing;
        {
            const EpochDispatchScope dispatch(epoch);
            if (!capture_selected_sink(engine)) capture_presentation(engine);
        }
        // The barrier is released. Abort and first cause first (check_abort
        // answers false for either), then the reentry latch, which is consumed
        // here whatever the answer.
        const bool proceed = check_abort(engine, operation);
        const bool reentered = epoch.dispatch_reentry_refused;
        epoch.dispatch_reentry_refused = false;
        if (!proceed) {
            close_epoch_failed(kEpochFaultExecution);
            return;
        }
        if (reentered) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, operation});
            close_epoch_failed(kEpochFaultExecution);
            render(engine, "native entry refused during the results dispatch");
            return;
        }
    }
    selected_query_seal();
    seen.phase = kEpochSealed;
    if (epoch.phase_observed && !call_execution_observer(engine, operation)) return;
    seen.phase = kEpochResults;
    if (seen.attempt_serial == epoch.owner_serial) seen.attempt_outcome = kEpochOutcomeResultsOpen;
    if (capture) selected_results_open_ = true;
}

bool NativeExecutionConsumer::call_execution_observer(NativeStrategyHost& engine,
                                                      NativeFailureOperation operation) {
    NativeSelectedEpoch& epoch = selected_epoch_;
    pf_execution_observation_v1& seen = epoch.observation;
    const pf_before_results_fn_v1 callback = epoch.observer.before_results;
    void* const context = epoch.observer.context;

    // The exact frozen initialisation: the boundary carries the serial that
    // OWNS the epoch (never a later refused attempt's), and the receipt starts
    // with the sentinel the callback must overwrite.
    pf_execution_boundary_v1 boundary{};
    boundary.struct_size = static_cast<std::uint32_t>(sizeof boundary);
    boundary.version = 1;
    boundary.run_generation = seen.run_generation;
    boundary.attempt_serial = epoch.owner_serial;
    const pf_execution_boundary_v1 issued = boundary;
    pf_boundary_receipt_v1 receipt{};
    receipt.struct_size = static_cast<std::uint32_t>(sizeof receipt);
    receipt.version = 1;
    receipt.run_generation = seen.run_generation;
    receipt.frame_bytes = std::numeric_limits<std::uint32_t>::max();
    receipt.handed_bytes = 0;
    receipt.export_requested = 0;
    receipt.reserved = 0;

    int rc = -1;
    std::exception_ptr thrown;
    if (callback != nullptr) {
        const EpochDispatchScope dispatch(epoch);
        try {
            rc = callback(context, &boundary, &receipt);
        } catch (...) {
            thrown = std::current_exception();
        }
    }
    // The barrier is released; nothing below runs host code.
    const bool reentered = epoch.dispatch_reentry_refused;
    epoch.dispatch_reentry_refused = false;

    // The first cause wins, in the order it happened: a failure already latched,
    // then a reentry the barrier refused during the call, then what the call
    // itself did. `refusal` is the English of an engine_invariant refusal;
    // `render_thrown` renders the callback's own exception, classified.
    const char* refusal = nullptr;
    bool render_thrown = false;
    NativeFailure failure{NativeFailureCode::Contract, operation};
    if (failed()) {
        // An earlier cause is latched: its code and text stay.
    } else if (reentered) {
        refusal = "native entry refused during the results dispatch";
    } else if (thrown) {
        failure = NativeFailure{NativeFailureCode::CallbackException,
                                NativeFailureOperation::Callback};
        render_thrown = true;
    } else if (rc != 0) {
        failure = NativeFailure{NativeFailureCode::CallbackException,
                                NativeFailureOperation::Callback};
        refusal = "native execution observer returned non-zero";
    } else if (!observer_receipt_accepted(issued, boundary, receipt)) {
        refusal = "native execution observer receipt rejected";
    } else {
        seen.boundary_delivered = 1;
        return true;
    }
    // Latch and close first (neither can throw), render last: a render that
    // throws leaves the epoch already Sealed, faulted and without a capture.
    fail(engine, failure);
    close_epoch_failed(kEpochFaultAfterExecution);
    if (refusal != nullptr) {
        render(engine, refusal);
    } else if (render_thrown) {
        try {
            std::rethrow_exception(thrown);
        } catch (const std::exception& e) {
            render_exception(engine, e);
        } catch (...) {
            render_unclassified(engine, "native execution observer exception");
        }
    }
    return false;
}

void NativeExecutionConsumer::fail_from_exception(NativeStrategyHost& engine,
                                                  NativeFailureOperation operation,
                                                  const std::exception& error) {
    // Every public try enters with no input in flight, and so does the next entry.
    processing_input_ = false;
    // Keep the first cause for a tracked run. An abort also owns its
    // diagnostic in every run, including the empty text of a quiet abort.
    if (failed() && (selected_epoch_tracked() || recoverable_abort())) {
        engine.last_run_status_ = 1;
        return;
    }
    const bool memory = dynamic_cast<const std::bad_alloc*>(&error) != nullptr;
    fail(engine, NativeFailure{memory ? NativeFailureCode::Allocation
                                      : NativeFailureCode::Unexpected, operation});
    render_exception(engine, error);
}

void NativeExecutionConsumer::fail_unclassified(NativeStrategyHost& engine,
                                                NativeFailureOperation operation) {
    processing_input_ = false;
    if (failed()) {
        engine.last_run_status_ = 1;
        return;
    }
    fail(engine, NativeFailure{NativeFailureCode::Unexpected, operation});
    render_unclassified(engine, "native non-standard exception");
}

void NativeExecutionConsumer::present_refusal(NativeStrategyHost& engine, const char* text,
                                              RunFailureCode code,
                                              const RunFailureArgs& args) {
    render(engine, text, code, args);
    engine.last_run_status_ = 1;
}

bool NativeExecutionConsumer::refuse_mixed_input_mode(NativeStrategyHost& engine, InputMode requested) {
    if (input_mode_ != InputMode::Unselected && input_mode_ != requested) {
        present_refusal(engine, "native stream cannot mix confirmed bars and ticks",
                        RunFailureCode::stream_input_rejected);
        return true;
    }
    return false;
}

void NativeExecutionConsumer::select_input_mode(InputMode requested) {
    if (input_mode_ == InputMode::Unselected) input_mode_ = requested;
    time_said_ = false;
    told_ms_.reset();
}

bool NativeExecutionConsumer::admit_public_begin(NativeStrategyHost& engine, const char* not_ready_text) {
    if (failed()) {
        render(engine, "native host already failed");
        return false;
    }
    // Outside Ready, begin refuses without consuming identity or history.
    // Unconfigured/Completed stay put. A begin while Running is a contract
    // failure, including reentry from on_native_run_begin / on_native_bar.
    if (preparing_begin_ || in_callback_ || processing_input_
        || std::holds_alternative<NativeRunning>(state_)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native begin is forbidden while running");
        return false;
    }
    if (!std::holds_alternative<NativeReady>(state_)) {
        present_refusal(engine, not_ready_text);
        return false;
    }
    if (detached_bar_views_) {
        present_refusal(engine, "native Ready bar binding was detached",
                        RunFailureCode::engine_invariant);
        return false;
    }
    return true;
}

bool NativeExecutionConsumer::apply_staged_ingress(NativeStrategyHost& engine) {
    if (!std::holds_alternative<NativeReady>(state_)) return true;
    // Keep the installed inputs on the handle. Only the curve in use belongs
    // in the execution clock; the next provider begin can use the inputs again.
    if (engine.account_fx_identity_) {
        staged_fx_curve_.reset();
        return true;
    }
    if (engine.account_currency_fx_timestamps_.empty() && engine.account_currency_fx_rates_.empty())
        return true;
    NativeFxCurve curve;
    curve.effective_from_ms = engine.account_currency_fx_timestamps_;
    curve.account_per_quote = engine.account_currency_fx_rates_;
    const auto result = configure_fx_curve(curve);
    if (result.status == NativeSetupStatus::Applied) return true;
    fail(engine, NativeFailure{NativeFailureCode::InvalidSpecification,
                               NativeFailureOperation::Configure,
                               0, static_cast<std::uint32_t>(result.validation.error)});
    render(engine, "native staged account-currency FX was rejected");
    return false;
}

bool NativeExecutionConsumer::prepare_public_begin(
        NativeStrategyHost& engine, const NativeBeginArgs& args) {
    if (preparing_begin_ || in_callback_ || processing_input_
        || std::holds_alternative<NativeRunning>(state_)) {
        const char* text = preparing_begin_ ? "native prepare_native_begin cannot reenter"
                                            : "native begin is forbidden while running";
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, text);
        return false;
    }
    if (setup_failure_pending_) {
        setup_failure_pending_ = false;
        engine.last_run_status_ = 1;
        return false;
    }
    attempt_->cache = cache_policy_config_;
    const auto& plan = link_config_->plan;
    attempt_->trade = plan ? plan->trade : trade_cache_config_;
    attempt_->link = plan ? plan->link : static_cast<const CacheDefaults::LinkWindows&>(*link_config_);
    // When rows stream out, the order and matching pools must spill too.
    // Keep at most one scratch window in each, respecting smaller budgets.
    if (engine.report_sink_state_.enabled) {
        for (auto* bytes : {&attempt_->cache.order_cache_bytes, &attempt_->cache.match_cache_bytes,
                            &attempt_->link.order_window_bytes})
            *bytes = std::min(*bytes, report_sink::kScratchWindowBytes);
    }
    scratch_io_policy_attempt_ = scratch_io_policy_config_;
    struct RestorePolicyPreparation {
        bool& flag;
        bool previous;
        ~RestorePolicyPreparation() { flag = previous; }
    } restore_policy{cache_policy_preparing_, cache_policy_preparing_};
    cache_policy_preparing_ = true;
    const auto setup_error = [&](const std::exception& error) {
        // Resource exhaustion fails this attempt even before the first
        // callback. An ordinary setup refusal can still be corrected.
        if (dynamic_cast<const std::bad_alloc*>(&error))
            fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Begin});
        render_exception(engine, error);
    };
    try {
        auto config = engine.scratch_table_config_;
        const auto& m = config.manifest;
        if (config.backend == detail::ScratchTableBackend::bounded_memory
            && m.K_q == 0 && m.B_q == 0 && m.K_e == 0 && m.B_e == 0
            && m.K_c == 0 && m.B_c == 0 && m.U == 0 && m.B_U == 0
            && m.V == 0 && m.B_V == 0 && m.R == 0) {
            // Stream n is warmup, not a declared lifetime input-bar count.
            if (args.is_stream)
                config.manifest = detail::default_scratch_manifest();
            else if (args.n >= 0)
                config.manifest = detail::default_scratch_manifest(
                    static_cast<std::uint64_t>(args.n));
            // Invalid negative batch n keeps its existing input-validation path.
        }
        engine.prepare_scratch_table_run(config, scratch_live_order_ids_limit_);
    } catch (const std::exception& e) {
        setup_error(e);
        return false;
    }
    clock_.clear();
    day_labels_.clear();
    script_period_ = {};
    batch_script_tail_ = false;
    batch_inputs_ = -1;
    begin_bars_ = args.bars;
    begin_n_ = args.n;
    begin_is_stream_ = run_is_stream_ = args.is_stream;
    downcast_host_ = &engine;
    note_hooks(engine);
    preparing_begin_ = true;
    try {
        detail::ListLimitsScope list_policy(*list_limits_);
        const int before_first_bar = -1;
        detail::MapBarContextScope map_bar(&before_first_bar);
        engine.prepare_native_begin(args);
    } catch (const std::exception& e) {
        pending_bar_views_ = {};
        preparing_begin_ = false;
        setup_error(e);
        return false;
    } catch (...) {
        pending_bar_views_ = {};
        preparing_begin_ = false;
        render_unclassified(engine, "native pre-begin provider exception");
        return false;
    }
    preparing_begin_ = false;
    if (failed() || !apply_staged_ingress(engine)) return false;
    return validate_undetected_begin(engine, args);
}

bool NativeExecutionConsumer::admit_public_stream_input(NativeStrategyHost& engine,
                                                        NativeFailureOperation operation) {
    if (failed()) {
        render(engine, "native host already failed");
        return false;
    }
    // Public stream/run inputs are serialized. Nested calls from a native
    // callback or an in-flight input are a Running contract failure, not a
    // second pump and not a Completed downgrade. Internal pump_batch and
    // deliver_tick are not public entry points.
    if (in_callback_ || processing_input_) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, operation});
        render(engine, "native public input cannot reenter an active callback or input");
        return false;
    }
    return true;
}

void NativeExecutionConsumer::latch_abort(NativeStrategyHost& engine,
                                          NativeFailureOperation operation,
                                          uint64_t ordinal) {
    fail(engine, NativeFailure{NativeFailureCode::Aborted, operation, ordinal});
    const auto* spec = spec_ptr();
    if (!spec || spec->abort_reporting == NativeAbortReporting::Error) {
        render(engine, "native run aborted", RunFailureCode::run_aborted);
    } else {
        clear_rendered(engine);
    }
}

bool NativeExecutionConsumer::check_sigterm_abort(NativeStrategyHost& engine,
                                                 bool strategy_started) {
    return !failed() && (!run_sigterm_requested() || heed_sigterm(engine, strategy_started));
}

bool NativeExecutionConsumer::heed_sigterm(NativeStrategyHost& engine, bool strategy_started) {
    const auto* running = std::get_if<NativeRunning>(&state_);
    const auto* finished = std::get_if<NativeCompleted>(&state_);
    if ((!running || running->phase != NativeRunPhase::Batch)
        && (!finished || finished->completion != NativeCompletion::BatchComplete)) return true;
    // The existing runner's bars_processed population is input bars. This
    // counter advances at the end of contribute_input, after all work that
    // this input drove, including any completed script calculation/matching.
    const std::int64_t completed = engine.diag_input_bars_processed_;
    auto& sink = engine.report_sink_state_;
    if (sink.writer) sink.writer->abandon();
    latch_abort(engine, NativeFailureOperation::Input, 0);
    // SIGTERM is a typed invocation outcome even for a Quiet native host.
    render(engine, "native run aborted", RunFailureCode::run_aborted,
           {{"bars_count", completed}, {"strategy_started", strategy_started}});
    return false;
}

bool NativeExecutionConsumer::abort_before_sink_trailer(BacktestEngine& engine) {
    return !bound(engine).check_sigterm_abort(dynamic_cast<NativeStrategyHost&>(engine), true);
}

void NativeExecutionConsumer::latch_projection_mismatch(NativeStrategyHost& engine,
                                                        NativeFailureOperation operation,
                                                        uint64_t ordinal) {
    fail(engine, NativeFailure{NativeFailureCode::ProjectionMismatch, operation, ordinal});
    render(engine, "native projection mismatch");
}

const NativeRunSpec* NativeExecutionConsumer::lifecycle_spec() const {
    if (requests_.instance_ && requests_.instance_->shared_spec)
        return requests_.instance_->shared_spec.get();
    if (const auto* n = std::get_if<NativeRunning>(&state_)) return &n->spec;
    if (const auto* r = std::get_if<NativeReady>(&state_)) return &r->spec;
    if (const auto* c = std::get_if<NativeCompleted>(&state_)) return &c->spec;
    if (const auto* f = std::get_if<NativeFailed>(&state_)) {
        if (f->spec) return &*f->spec;
    }
    return nullptr;
}

bool NativeExecutionConsumer::path_high_first(const Bar& bar) const {
    const auto* spec = spec_ptr();
    return path_uses_high_first(bar, spec ? spec->path_order : NativePathOrder::Auto);
}

bool NativeExecutionConsumer::commands_allowed() const {
    // A command asked for from inside a capture or an observer call is refused
    // and latched, so the terminal helper rejects that generation; every
    // ordinary admission below is unchanged.
    if (refuse_dispatch_reentry()) return false;
    if (failed() || consuming_request_) return false;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running) return false;
    if (in_callback_) return true;
    if (processing_input_) return false;
    return running->phase == NativeRunPhase::Realtime;
}

void NativeExecutionConsumer::probe_lifecycle(NativeStateView& v) const {
    v.spec = spec_ptr();
    if (std::holds_alternative<NativeUnconfigured>(state_)) {
        v.kind = NativeLifecycleKind::Unconfigured;
    } else if (std::holds_alternative<NativeReady>(state_)) {
        v.kind = NativeLifecycleKind::Ready;
    } else if (auto* n = std::get_if<NativeRunning>(&state_)) {
        v.kind = NativeLifecycleKind::Running;
        v.phase = n->phase;
    } else if (auto* c = std::get_if<NativeCompleted>(&state_)) {
        v.kind = NativeLifecycleKind::Completed;
        v.completion = c->completion;
    } else if (auto* f = std::get_if<NativeFailed>(&state_)) {
        v.kind = NativeLifecycleKind::Failed;
        v.failure = f->failure;
    }
}

void NativeExecutionConsumer::refuse_source_mutation(const char* operation) {
    // Source-free ingress is staging while no run is active: before a first
    // begin, between completed runs, and after a cooperative abort. The
    // existing in-run refusal stays fail-closed.
    if (recoverable_abort()
        || (!failed() && (std::holds_alternative<NativeUnconfigured>(state_)
                          || std::holds_alternative<NativeReady>(state_)
                          || std::holds_alternative<NativeCompleted>(state_)
                          || preparing_begin_
                          // The kernel's own registration of the declared
                          // higher-timeframe series, which runs after the run
                          // is Running and calls no host callback inside its
                          // scope. It is the consumer writing the engine's
                          // feed store, never a source host mutating a run.
                          || wiring_subscriptions_))) {
        return;
    }
    NativeFailure failure;
    failure.code = NativeFailureCode::UnsupportedSource;
    failure.operation = NativeFailureOperation::Mutation;
    latch_failure(failure);
    throw std::runtime_error(std::string("native host refuses source mutation: ") +
                             (operation ? operation : ""));
}

void NativeExecutionConsumer::stage_instrument_feed_views(
        const NativeInstrumentFeedView* const* views, std::size_t count) {
    if (count != 0 && views == nullptr)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "nonempty feed view table is null");
    stage_instrument_feed_rows(count, [views](std::size_t i) -> std::optional<NativeInstrumentFeedView> {
        if (!views[i]) return std::nullopt;
        return *views[i];
    });
}

void NativeExecutionConsumer::stage_lower_path_source(
        std::unique_ptr<NativeLowerPathSource> source) noexcept {
    pending_bar_views_.lower_path = std::move(source);
}

NativeBarViews NativeExecutionConsumer::bar_views() const noexcept {
    if (!std::holds_alternative<NativeReady>(state_) && !running()) return {};
    return active_bar_views_.context();
}

void NativeExecutionConsumer::detach_bar_views() noexcept {
    detached_bar_views_ = detached_bar_views_ || active_bar_views_.borrowed();
    // Keep only borrowed row counts in the copied descriptors. Their data
    // pointers and table are inaccessible after detachment; owned counts stay
    // in the retained spec. Component digests already include these counts.
    for (auto& descriptor : active_bar_views_.descriptors) {
        if (!descriptor) continue;
        descriptor->bars.data = nullptr;
        descriptor->close_ms = nullptr;
    }
    active_bar_views_.slots.clear();
    active_bar_views_.descriptors.discard_pages();
    active_bar_views_.chart_labels.clear();
    active_bar_views_.chart_only.clear();
    active_bar_views_.lower_path.reset();
    active_bar_views_.lower_segment = {nullptr, 0};
    pending_bar_views_ = {};
}

bool NativeExecutionConsumer::stage_account_currency_fx_series(
        const std::vector<std::int64_t>& timestamps, const std::vector<double>& rates) {
    if (timestamps.size() != rates.size()) return false;
    NativeFxCurve candidate;
    try {
        candidate.effective_from_ms = timestamps;
        candidate.account_per_quote = rates;
    } catch (...) {
        return false;
    }
    if (validate_native_fx_curve(candidate).error != NativeFxCurveError::None) return false;
    if (auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
        windows && windows->digest) windows->digest->write_again(detail::ReportDigest::Zone);
    if (candidate.effective_from_ms.empty()) {
        staged_fx_curve_.reset();
        staged_ingress_fx_ = false;
        return true;
    }
    try {
        std::optional<NativeFxCurve> replacement;
        replacement.emplace(std::move(candidate));
        staged_fx_curve_.swap(replacement);
        staged_ingress_fx_ = true;
        return true;
    } catch (...) {
        return false;
    }
}

// The spec's bar arrays are fixed from the configure that stages them to the
// next one, except where a run-begin declaration rewrites the series or the
// feed; each of those clears the cache, so the digests are always this spec's.
const NativeExecutionConsumer::SpecBarDigests& NativeExecutionConsumer::spec_bar_digests(
        const NativeRunSpec& spec) const noexcept {
    if (!spec_bar_digests_) {
        SpecBarDigests digests = bound_bar_components_.value_or(SpecBarDigests{});
        if (!bound_bar_components_)
            digests.intrabar = native_intrabar_path_digest(spec.intrabar);
        if (!spec.subscriptions.empty())
            digests.subscriptions = native_timeframe_subscriptions_digest(spec.subscriptions);
        if (spec.auxiliary_feed)
            digests.auxiliary = native_auxiliary_feed_digest(*spec.auxiliary_feed);
        if (!bound_bar_components_ && !spec.instrument_feeds.empty())
            digests.instruments = native_instrument_feeds_digest(spec.instrument_feeds);
        spec_bar_digests_ = digests;
    }
    return *spec_bar_digests_;
}

template <class F>
static void hash_opening(F& f, const order_machine::Lot& lot) noexcept {
    f.u(lot.number); f.i(lot.steps); f.d(lot.opened_at);
}

// What has been counted for the run's limits.
template <class F>
static void hash_limits(F& f, const order_machine::Limits& limits) noexcept {
    using Kind = order_machine::Limits::Kind;
    const auto& counted = limits.state();
    // It names one stop for the run and the last one of a day.
    const auto last = [&](Kind a, Kind b) { return counted.stop(b) > counted.stop(a) ? b : a; };
    const Kind stop = last(Kind::Drawdown, Kind::LossDays), day_stop = last(Kind::DayLoss, Kind::DayFills);
    f.b(counted.day.has_value());
    if (counted.day) f.i(*counted.day);
    f.u(counted.fills);
    f.u(counted.losses.count());
    f.b(counted.peak.has_value());
    if (counted.peak) f.d(*counted.peak);
    f.b(counted.day_open.has_value());
    if (counted.day_open) f.d(*counted.day_open);
    f.d(counted.losses.previous_close());
    f.b(counted.stop(stop).has_value());
    if (counted.stop(stop)) f.u(static_cast<uint64_t>(stop));
    f.b(counted.stop(day_stop).has_value());
    if (const auto& day = counted.stop(day_stop)) {
        f.u(static_cast<uint64_t>(day_stop));
        f.i(*day);
    }
    // Where a stop only binds the calls, each limit can have one of its own.
    if (limits.terms().left_to_calls)
        for (const auto& day : counted.stops) f.i(day.value_or(std::numeric_limits<int64_t>::min()));
    // Reached, but not told yet.
    for (const auto& reached : limits.due()) {
        f.s("limit-due/v1");
        f.u(static_cast<uint64_t>(reached.kind));
    }
}

std::uint64_t NativeExecutionConsumer::last_point() const noexcept {
    const auto& digest = *requests_.instance_->windows->digest;
    const auto& point = digest.points[digest.last];
    StateFold f;
    f.h = point.waits ? continuation_prefix<Fold::Kept>(0) : point.h;
    for (const auto* at = point.from[point.count]; at != point.end; ++at) f.word(*at);
    for (const auto word : digest.openings) f.word(word);
    for (std::size_t i = 0; i < point.lots; ++i) hash_opening(f, orders_->state().lots[i]);
    if (point.limits_last)
        for (const auto* at = point.from[0]; at != point.from[1]; ++at) f.word(*at);
    return f.h;
}

// The digest a latch stands for: its own value, or the last report point's.
// Appending preserves the earlier opening words, even if their storage
// moves. Only the recorder's own point can borrow those words.
std::uint64_t NativeExecutionConsumer::script_hash(std::uint64_t latch) const noexcept {
    auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!windows || !windows->digest || latch != kDigestWaits) return latch;
    auto& digest = *windows->digest;
    const auto& point = digest.points[digest.last];
    if (point.waits || point.lots || point.from[point.count] != point.end || !digest.openings.empty()) {
        const auto value = last_point();
        // An order of the file could not be read back. The point goes on waiting, and whoever
        // asks is told why (digest_unread).
        if (rarely(digest_unread())) return latch;
        digest.take(value, 0);
        if (rarely(point.filed)) requests_.let_spilled_rows_go();
    }
    return point.h;
}

bool NativeExecutionConsumer::digest_unread() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!windows || !windows->digest) return false;
    const auto& point = windows->digest->points[windows->digest->last];
    return point.waits && point.filed && requests_.book_failed();
}

// Behind the loop over the bars others can ask as well: for the report, for a save, for the
// digest. Nothing is handed over that rests on an order which can't be read back, so all of them
// are read here, and a read that fails ends the run.
void NativeExecutionConsumer::settle_report_digest() const {
    const auto* digest = requests_.instance_->windows->digest.get();
    if (!digest || !digest->points[digest->last].waits || !digest->points[digest->last].filed) return;
    script_hash(kDigestWaits);
    requests_.rethrow_book_read_failure();
}

void NativeExecutionConsumer::finish_script_hash() const noexcept {
    auto* digest = requests_.instance_->windows->digest.get();
    if (!digest || !digest->points[digest->last].lots) return;
    auto& point = digest->points[digest->last];
    const auto& lots = orders_->state().lots;
    // Three words a lot. More than there is room for have a place of their own.
    const auto room = static_cast<std::size_t>(point.words.data() + point.words.size() - point.end);
    if (point.lots > room / 3) {
        using Openings = decltype(detail::ReportDigest::openings);
        struct Words : WordSink<Words> {
            Openings& to;
            explicit Words(Openings& place) noexcept : to(place) {}
            void word(uint64_t w) noexcept { to.push_back(w); } // there is room
        } f(digest->openings);
        try {
            // What it held is over, and goes before the larger room comes.
            if (f.to.capacity() < 3 * point.lots) Openings().swap(f.to);
            f.to.reserve(3 * point.lots);
        } catch (const std::bad_alloc&) {
            script_hash(kDigestWaits);
            return;
        }
        for (std::size_t i = 0; i < point.lots; ++i) hash_opening(f, lots[i]);
        point.lots = 0;
        return;
    }
    StateWords f;
    f.resume(*digest, point);
    for (std::size_t i = 0; i < point.lots; ++i) hash_opening(f, lots[i]);
    f.finish();
    point.lots = 0;
}

std::uint64_t NativeExecutionConsumer::mixed_digests() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return windows && windows->digest ? windows->digest->mixed : 0;
}

std::uint64_t NativeExecutionConsumer::written_digest_parts() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return windows && windows->digest ? windows->digest->written : 0;
}

std::uint64_t NativeExecutionConsumer::written_digest_words() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return windows && windows->digest ? windows->digest->words : 0;
}

std::uint64_t NativeExecutionConsumer::waiting_digest_names() const noexcept {
    using Digest = detail::ReportDigest;
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!windows || !windows->digest) return 0;
    const auto& orders = windows->digest->parts[Digest::Orders];
    const auto& copy = orders.copies[orders.last];
    if (copy.sent) return 2 * copy.half.words / Digest::sent_words;
    std::uint64_t names = 0;
    for (std::size_t i = copy.half.marks; i < copy.end.marks; ++i)
        names += Digest::kind_of(copy.mark(i)) == Digest::Queued ? 2U : 1U;
    return names;
}

std::uint64_t NativeExecutionConsumer::held_digest_requests() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!windows || !windows->digest) return 0;
    const auto& copies = windows->digest->parts[detail::ReportDigest::Orders].copies;
    return copies[0].held + copies[1].held;
}

// Two copies of the orders at their largest, and two of each part that stands
// for the whole run. Beside them the orders that have left the file since.
std::uint64_t NativeExecutionConsumer::report_digest_bytes() noexcept {
    using Digest = detail::ReportDigest;
    constexpr std::uint64_t word = sizeof(std::uint64_t);
    constexpr auto orders = (Digest::most + Digest::spare) * word
        + Digest::most / Digest::row_words * sizeof(native_order::DefinitionRef);
    return sizeof(Digest) + 2 * orders + 4 * (Digest::spare + 64) * word
        + native_order::WorkingRequestCore::left_rows_bytes();
}

// What was kept ends with the next begin, so the run leaves its host the value.
void NativeExecutionConsumer::leave_running() noexcept {
    running_spec_ = nullptr;
    if (!downcast_host_) return;
    auto& latch = downcast_host_->last_script_continuation_hash_;
    latch = script_hash(latch);
    // Without a value of the last point whoever asks reads the book itself, and is told why that
    // can't be done.
    if (rarely(digest_unread())) downcast_host_->last_script_continuation_valid_ = false;
}

uint64_t NativeExecutionConsumer::continuation_hash() const noexcept {
    return continuation_prefix(0);
}

void NativeExecutionConsumer::ReportDriver::keep_settings(
        const NativeExecutionConsumer& driver) noexcept {
    const auto* applied = driver.spec_ptr();
    has_spec = applied != nullptr;
    if (!has_spec) return;
    spec = driver.spec_digest(*applied, driver.requests_.identity().run_number);
    const auto& prices = driver.requests_.instance_->prices;
    price_step = prices.active() ? prices.tick : prices.unit;
    price_move = prices.declared_move;
    price_scale = prices.declared_scale;
}

// What one bar of a stretch has and no other tells.
[[gnu::always_inline]] inline void NativeExecutionConsumer::ReportDriver::keep_moved(
        const NativeExecutionConsumer& driver) noexcept {
    const auto& context = driver.current_frame_.context();
    callback_context_.coordinate = context.coordinate;
    callback_context_.decision_floor_ms = context.decision_floor_ms;
    script_.agg = driver.script_.agg;
    precommit_digest_ = driver.precommit_digest_;
    next_timeline_ordinal_ = driver.next_timeline_ordinal_;
    decision_floor_ms_ = driver.decision_floor_ms_;
    staged_ingress_fx_ = driver.staged_ingress_fx_;
    has_orders = driver.orders_ != nullptr;
    if (has_orders) {
        const auto& machine = driver.orders_->state();
        const auto& account = driver.orders_->balances();
        tail = machine.tail;
        margin_calls = machine.margin_calls;
        here = machine.here;
        gain = account.gain;
        loss = account.loss;
        fees = account.fees.value_or(0);
        best_price = account.best_price;
        holds_lots = !account.lots.empty();
    }
}

// The rest of it, from the bar's place and its prices: as take_in() and
// Stretch::stand() move the driver on.
void NativeExecutionConsumer::ReportDriver::follow() noexcept {
    auto& context = callback_context_;
    const auto& place = context.coordinate;
    const native_calendar::NativeInterval slot{place.open_ms, place.eligible_open_ms,
        place.last_traded_close_ms, place.next_period_open_ms, place.next_input_open_ms};
    context.input_interval = context.script_interval = slot;
    context.sub_bar_open_ms = context.script_bar_open_ms = slot.open_ms;
    last_accepted_input_ = slot;
    current_input_open_ = slot.open_ms;
    script_.key = script_.first_open_ms = script_.first_source_time_ms = slot.open_ms;
    script_.interval = slot;
    script_.latest_close_ms = slot.next_period_open_ms;
    script_.script_index = next_script_index_ = place.interval_index;
    script_.first_index = script_.last_index = next_interval_index_ = place.input_interval_index;
    last_price_ = script_.agg.close;
    moved_on = false;
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::ReportDriver::keep(
        const NativeExecutionConsumer& driver) noexcept {
    keep_moved(driver);
    // The context field by field: nobody folds its session-day facts.
    const auto& context = driver.current_frame_.context();
    callback_context_.input_interval = context.input_interval;
    callback_context_.script_interval = context.script_interval;
    callback_context_.sub_index = context.sub_index;
    callback_context_.sub_count = context.sub_count;
    callback_context_.is_terminal_sub_bar = context.is_terminal_sub_bar;
    callback_context_.sub_bar_open_ms = context.sub_bar_open_ms;
    callback_context_.script_bar_open_ms = context.script_bar_open_ms;
    callback_context_.driver_statistics = context.driver_statistics;
    script_ = driver.script_;
    forming_ = driver.forming_;
    driver_statistics_ = driver.driver_statistics_;
    last_accepted_input_ = driver.last_accepted_input_;
    current_input_open_ = driver.current_input_open_;
    pairing_ = driver.pairing_;
    last_tick_sequence_ = driver.last_tick_sequence_;
    last_print_time_ms_ = driver.last_print_time_ms_;
    last_price_ = driver.last_price_;
    next_interval_index_ = driver.next_interval_index_;
    next_script_index_ = driver.next_script_index_;
    callback_phase_ = driver.callback_phase_;
    input_mode_ = driver.input_mode_;
    time_said_ = driver.time_said_;
    told_ms_ = driver.told_ms_;
    has_floor_ = driver.has_floor_;
    in_callback_ = driver.in_callback_;
    preparing_begin_ = driver.preparing_begin_;
    consuming_request_ = driver.consuming_request_;
    draining_notifications_ = driver.draining_notifications_;
    processing_input_ = driver.processing_input_;
    has_forming_ = driver.has_forming_;
    has_tick_sequence_ = driver.has_tick_sequence_;
    has_last_price_ = driver.has_last_price_;
}

// The pieces that the run's settings bring. Nothing changes them behind its
// begin.
std::uint32_t NativeExecutionConsumer::declared_pieces() const noexcept {
    using Digest = detail::ReportDigest;
    const auto bit = [](Digest::Piece name, bool there) { return std::uint32_t{there} << name; };
    const auto* spec = spec_ptr();
    return bit(Digest::Series, !subscriptions_.empty() || auxiliary_tf_)
        | bit(Digest::Timing, spec && calc_timing_on(*spec))
        | bit(Digest::Risk, risk_limits() != nullptr);
}

// These, and what else the driver has only now and then.
[[gnu::always_inline]] inline std::uint32_t NativeExecutionConsumer::seldom_pieces(
        std::uint32_t declared) const noexcept {
    using Digest = detail::ReportDigest;
    auto there = declared;
    const auto has = [&there](Digest::Piece name) { there |= std::uint32_t{1} << name; };
    if (rarely(input_callback_context_ || input_callback_bar_
               || tick_callback_context_ || tick_callback_bar_)) has(Digest::Contexts);
    if (rarely(current_frame_.has_value())) has(Digest::Frame);
    if (rarely(notification_count() != notification_head_)) has(Digest::Queues);
    if (rarely(downcast_host_ && !(downcast_host_->price_tick_table().empty()
                                   && downcast_host_->security_eval_states_.empty()))) has(Digest::Tables);
    if (rarely(input_mode_ == InputMode::ObservedTicks)) {
        const auto extended = [](const TickVolume& volume, double published_volume) {
            return volume.units != 0 || (volume.sum != 0.0 && volume.sum != published_volume)
                || volume.compensation != 0.0 || volume.divisor != 1.0
                || volume.decimal_places != 0 || volume.exact;
        };
        if (spec_ptr()) has(Digest::Prints);
        if (extended(forming_tick_volume_, has_forming_ ? forming_.volume : 0.0)
            || extended(partial_tick_volume_, partial_has_ ? partial_.volume : 0.0)) has(Digest::Volumes);
    }
    if (rarely(orders_ && !orders_->state().run_past.empty())) has(Digest::RunPast);
    return there;
}

// What the order core carries forward beyond its tables: the counters that a later command
// must exceed, the group-effect receipts that a later drain consults, and the sums of its
// events. The live table, the counters and the receipts already fold whatever an event
// changed. The sum of the events keeps the one difference that leaves no other trace, why an
// order ended or a call was refused, and nothing of an event's figures or time: two histories
// that reach one state through the same outcomes share a continuation. The journal adds both
// sums up as it writes.
template <class F, class Sums>
[[gnu::always_inline]] inline void NativeExecutionConsumer::fold_carried(
        F& f, const Sums& sums) const noexcept {
    f.u(cohort_receipts_.count);
    f.u(cohort_receipts_.h);
    f.u(requests_.last_ordinal());
    f.u(requests_.last_incarnation());
    f.u(group_receipts_.count);
    f.u(group_receipts_.h);
    f.u(sums.count);
    f.u(sums.events);
    // The cohort state that the journal's window no longer carries: one pair for each order
    // that took another's place under a number of its own, with the first of its chain. A run
    // that never replaced folds nothing. The counter above already covers a dense range
    // starting at one. With gaps, fold the completed ranges' digest and the open range.
    if (sums.chained != 0) {
        f.u(sums.chained);
        f.u(sums.roots);
    }
    if (const auto issued = requests_.issued_incarnations(); !issued.empty()) {
        const auto open = issued.back();
        const bool dense = all_at_once(issued.size() == 1, open.first == 1,
                                       open.second == requests_.last_incarnation());
        if (!dense) {
            f.u(issued.size());
            f.u(issued_ranges_.h);
            f.u(open.first);
            f.u(open.second);
        }
    }
}

// The value. Later keeps what it is made of instead, for the next report
// point, and answers one if all of it is there. Kept is the value of the last
// report point, whatever has happened to the driver since then.
template <NativeExecutionConsumer::Fold form>
std::uint64_t NativeExecutionConsumer::continuation_prefix(std::size_t deferred) const noexcept {
    // The continuation (native-consumer/v14) folds what a
    // resume continues from -- the consumer's live state -- and nothing that
    // only records how the run got there: the command history, the driver log
    // and the account log are readbacks, never inputs, so a read costs the
    // live state, whatever the run's length, and two runs that reach one
    // state share one continuation. What the order core carries forward
    // beyond its live table and rosters folds as its two counters and three
    // running digests, each row folded once, at its commit: the group-effect
    // receipts, the cohort receipts, and the compact record of every
    // committed event, which the journal adds up as it writes and which keeps
    // visible a difference that leaves no other trace, such as a Cancelled
    // receipt's reason. The spec folds as a digest taken once per applied spec
    // and run (spec_digest).
#ifndef NDEBUG
    // Debug builds hold the running digests to the rows they cover: every
    // committed event, group-effect receipt and cohort receipt is folded.
    if (form != Fold::Kept && (requests_.event_digest().count != requests_.history_end()
        || group_receipts_.count != requests_.group_effect_receipt_count()
        || cohort_receipts_.count != requests_.cohort_receipt_count())) {
        std::abort();
    }
#endif
    // Three kinds of words. What every input can move is the driver's own (d,
    // from `at`): a point that waits takes those values when all else of it is
    // there. A part stands until its owner's count moves. A piece is seldom
    // there at all.
    using Digest = detail::ReportDigest;
    OpeningMembershipFold<std::conditional_t<form == Fold::Now, StateFold,
        std::conditional_t<form == Fold::Kept, KeptFold, StateWords>>> f;
    const auto& at = [&]() -> std::conditional_t<form == Fold::Later, const ReportDriver&, ReportDriver> {
        if constexpr (form == Fold::Now) {
            f.there = seldom_pieces(declared_pieces());
            ReportDriver now;
            now.keep_settings(*this);
            now.keep(*this);
            return now;
        } else {
            auto& digest = *requests_.instance_->windows->digest;
            f.open(digest);
            if constexpr (form == Fold::Later) {
                return digest.driver;
            } else {
                auto kept = digest.driver;
                if (kept.moved_on) kept.follow();
                return kept;
            }
        }
    }();
    auto& d = f.driver();
    f.run_base = requests_.identity().run_number;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (f.part(Digest::Versions, {state_.index(), running ? static_cast<uint64_t>(running->phase) : 0,
                                  batch_script_tail_, static_cast<uint64_t>(batch_inputs_)})) {
        f.s(kNativeConsumerSemanticVersion);
        f.s(kNativeDriverSemanticVersion);
        f.s(kNativeCalendarSemanticVersion);
        if (script_period_.source) {
            f.s("script-period-partition/v1");
            f.i(script_period_.first_ms);
            f.i(script_period_.last_ms);
            f.u(script_period_.digest);
        }
        if (batch_script_tail_) {
            f.s("batch-script-tail/v1");
            f.b(batch_script_tail_);
        }
        if (batch_inputs_ >= 0) {
            f.s("batch-inputs/v1");
            f.i(batch_inputs_);
        }
        // Only creation policies that aren't the default add fields to the continuation fold.
        list_limits_->fold(f);
        if (ta_lookback_limit_ != 0) {
            f.s("ta-lookback-limit/v1");
            f.i(ta_lookback_limit_);
        }
        if (run_live_order_ids_limit_ != 0) {
            f.s("live-order-ids-limit/v1");
            f.u(run_live_order_ids_limit_);
        }
        f.u(static_cast<uint64_t>(state_.index()));
        if (running) f.u(static_cast<uint64_t>(running->phase));
        if (const auto* completed = std::get_if<NativeCompleted>(&state_)) {
            f.u(static_cast<uint64_t>(completed->completion));
        }
        if (const auto* failed_state = std::get_if<NativeFailed>(&state_)) {
            hash_failure(f, failed_state->failure);
        }
        f.s(bound_session_key_);
        f.end_part();
    }
    d.i(at.decision_floor_ms_);
    d.b(at.has_floor_);
    d.u(at.next_timeline_ordinal_);
    d.b(at.in_callback_);
    d.u(static_cast<uint64_t>(at.callback_phase_));
    d.b(at.preparing_begin_);
    if (f.piece(Digest::Contexts, 4)) {
        f.b(input_callback_context_.has_value());
        if (input_callback_context_) hash_input_context(f, *input_callback_context_);
        f.b(input_callback_bar_.has_value());
        if (input_callback_bar_) hash_bar(f, *input_callback_bar_);
        f.b(tick_callback_context_.has_value());
        if (tick_callback_context_) hash_tick_context(f, *tick_callback_context_);
        f.b(tick_callback_bar_.has_value());
        if (tick_callback_bar_) hash_bar(f, *tick_callback_bar_);
    }
    hash_coordinate(d, at.callback_context_.coordinate);
    d.i(at.callback_context_.decision_floor_ms);
    hash_interval(d, at.callback_context_.input_interval);
    hash_interval(d, at.callback_context_.script_interval);
    d.i(at.callback_context_.sub_index);
    d.i(at.callback_context_.sub_count);
    d.b(at.callback_context_.is_terminal_sub_bar);
    d.i(at.callback_context_.sub_bar_open_ms);
    d.i(at.callback_context_.script_bar_open_ms);
    hash_driver_statistics(d, at.callback_context_.driver_statistics);
    // The four session-day facts are not folded, here or in the frames and
    // notifications below: each is a function of the label and calendar this
    // digest already folds and of the run's input around the bar (the kernel session-day integration,
    // present_session_day), so folding them would move every established
    // continuation value for nothing it does not already identify.
    d.b(at.consuming_request_);
    d.b(at.draining_notifications_);
    if (f.piece(Digest::Frame, 1)) {
        f.b(current_frame_.has_value());
        hash_current_point(f, current_frame_->point);
        f.u(current_frame_->acceptance_cutoff);
    }
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (f.piece(Digest::Queues, 1)) try {
        const auto queued = notification_count();
        f.u(queued - notification_head_);
        for (std::size_t i = notification_head_; i < queued; ++i) {
            const auto notification = windows ? windows->notifications.at(applied_notifications_, i)
                                              : applied_notifications_[i];
            f.row();
            f.u(notification.history_index);
            f.u(notification.ordinal);
            const auto* own = std::get_if<NativeCurrentPointView>(&notification.point);
            hash_current_point(f, own ? *own : shown_point(notification));
            if (notification.margin_call_index) {
                f.u(1);
                f.u(*notification.margin_call_index);
            }
        }
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
        return 0;
    }
    d.b(at.processing_input_);
    d.u(static_cast<uint64_t>(at.input_mode_));
    if (at.time_said_) d.b(at.time_said_);
    if (at.told_ms_) d.i(*at.told_ms_);
    d.i(at.next_interval_index_);
    d.i(at.next_script_index_);
    const bool series = f.piece(Digest::Series);
    // Declared higher-timeframe series carry their own delivery cursors, and
    // a stream's warmup boundary is where its live phase starts -- neither is
    // recoverable from the input count alone. Folded only for a run that
    // declares a series, so every spec without one keeps the pre-subscription
    // continuation identity (the same rule hash_spec's digest follows).
    if (series && !subscriptions_.empty()) {
        f.i(subscription_warmup_inputs_);
        for (std::size_t i = 0; i < windows->series_count(); ++i) {
            detail::NativeSeriesRow subscription;
            std::size_t projected = 0;
            try {
                subscription = windows->series_at(subscriptions_, i);
                if (i < windows->ranges.size()) projected = windows->ranges[i].count;
            } catch (...) {
                requests_.carry_live_read_failure(std::current_exception());
                return 0;
            }
            f.row();
            f.u(subscription.index);
            f.b(subscription.lookahead);
            f.b(subscription.latest.has_value());
            if (subscription.latest) hash_bar(f, *subscription.latest);
            f.i(subscription.bucket_first_index);
            f.i(subscription.bucket_first_ms);
            f.u(projected);
            f.u(subscription.projected_cursor);
            // Only a series built from the auxiliary feed has a feed cursor;
            // a series built from the input folds exactly what it did.
            if (subscription.auxiliary) f.u(subscription.auxiliary_cursor);
            // Likewise only an instrument series has its feed cursor.
            if (subscription.instrument) f.u(subscription.instrument_cursor);
        }
    }
    // Bars a realtime stream appended to its declared auxiliary feed are
    // durable input no spec digest covers. Folded only for a run that
    // declares a feed.
    if (series && auxiliary_tf_) {
        f.u(auxiliary_appended_.size()
            + (windows ? windows->auxiliary_base + windows->auxiliary.count : 0));
        f.u(auxiliary_appended_digest_);
    }
    const auto* spec = spec_ptr();
    if (at.has_spec) try {
        d.u(at.spec);
        if (const auto days = form == Fold::Now ? past_listed_days(*spec) : at.past_days) {
            d.s("listed-days/v1");
            d.u(*days);
        }
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
        return 0;
    }
    if (f.piece(Digest::Prints)) hash_quiet_interval_bars(f, *spec);
    if (at.has_spec) {
        d.d(at.price_step);
        d.d(at.price_move);
        d.d(at.price_scale);
    }
    // L5: the recalculation cadence is durable decision state only for a
    // spec that opted into it. Folding it conditionally keeps a default
    // run's continuation identity byte-identical to the pre-lane tree.
    if (f.piece(Digest::Timing)) {
        f.u(recalc_epoch_);
        f.u(recalc_epoch_count_);
        f.u(recalculations_);
        f.u(recalculations_skipped_);
        f.b(partial_has_);
        if (partial_has_) {
            hash_bar(f, partial_);
            f.i(partial_script_open_ms_);
        }
    }
    d.b(at.staged_ingress_fx_);
    // The digest of a rate curve reads every rate, and the run keeps its curve.
    if (f.part(Digest::Zone, {})) {
        f.b(staged_fx_curve_.has_value());
        if (staged_fx_curve_) {
            f.u(native_fx_curve_digest(*staged_fx_curve_));
            // With a curve the moment whose rate counts is a part of the run. A
            // bar that keeps the rate of its opening adds no word.
            if (spec && !spec->account_fx_at_bar_open) f.u(0x46584d4f4d454e54ULL);  // "FXMOMENT"
        }
        hash_tz_identity(f, tz_identity_);
        f.s(requests_.identity().session_key);
        f.end_part();
    }
    [[maybe_unused]] const auto fold_book = [&] {
        const auto& machine = orders_->state();
        f.u(machine.orders.size() + machine.at_market.size());
        // A short row has the words of the whole one that it stands for.
        for (const auto& row : machine.at_market) {
            if constexpr (form == Fold::Later) {
                keep_resting(f, row);
            } else {
                const order_machine::Name name(row.number);
                f.u(row.place); f.name(name); f.name(name);
                f.i(digest_units(row)); f.b(false); f.b(false);
                f.u(static_cast<unsigned>(row.first_leg));
            }
        }
        for (const auto& order : machine.orders) {
            if constexpr (form == Fold::Later) {
                if (usually(keep_resting(f, order))) continue;
            }
            f.u(order.place); f.name(order.terms.key); f.name(order.terms.lot_id);
            f.i(digest_units(order)); f.b(order.armed); f.b(order.margin);
            f.u(static_cast<unsigned>(order.first_leg));
            if (order.terms.highest) f.d(*order.terms.highest);
            if (order.closes_at_price()) f.b(!order.no_side);
            if (order.trailing()) f.d(order.price.level); // its best price
            // An order of the account keeps its turn beside the one that was the newest when it was
            // made, also when that one is gone. No request says which one it was.
            if (order.margin && order.terms.batch) f.u(order.terms.batch);
        }
        // A program has no exit on a lot. Each of its closes is an order above.
        const auto written = machine.lots.size() - deferred;
        if (rarely(written != 0)) for (std::size_t i = 0; i < written; ++i) {
            f.row();
            hash_opening(f, machine.lots[i]);
        }
    };
    // The journal and the machine's book are one part: what moves the one mostly
    // moves the other, too. The digest folds the book near its end.
    // The journal counts every change of its orders. Only an opening list and a
    // roster can come from elsewhere. The book counts every change of its own,
    // but not the start of a calculation, from which on the orders sent before
    // it are resting ones.
    const auto* queue = orders_ ? &orders_->machine_ : nullptr;
    // A kept point reads the orders that lay in the file at their places in the queue, as they
    // stood when it was kept.
    [[maybe_unused]] native_order::WorkingRequestCore::PastCursor past;
    [[maybe_unused]] bool reads_past = false;
    [[maybe_unused]] const auto filed = [&](auto before) noexcept {
        if (f.read_failure) return;
        try {
            if (!std::exchange(reads_past, true)) past = requests_.past_rows();
            while (past.priority < before)
                if (!hash_order(f, requests_.next_past_row(past))) return;
        } catch (...) {
            f.read_failure = std::current_exception();
        }
    };
    if constexpr (form == Fold::Kept) f.filed = filed;
    if (f.part(Digest::Orders, {requests_.epoch_, queue ? queue->book_revision() : 0,
                                queue ? queue->resting_orders() : 0, deferred})) {
        f.u(requests_.live().size());
        // A resident opening list can require scratch I/O just like a spilled row.
        // Stop at the first failure, even if the authority shares the owner's reader.
        try {
            const auto order = [&](const native_order::LiveRequest& live) {
                if constexpr (form == Fold::Later) {
                    const bool held = f.holds(live.definition);
                    if (rarely(!held)) hash_definition(f, live.definition);
                    if (rarely(static_cast<bool>(f.read_failure))) return false;
                    auto& kept = keep_order(f, live, held);
                    if (rarely(!kept.bound && !kept.authority)) {
                        const auto* from = f.here();
                        hash_authority(f, live.authority);
                        kept.authority = static_cast<std::uint32_t>(f.here() - from);
                        if (f.read_failure) return false;
                    }
                    hash_pending(f, live.pending);
                    hash_measures(f, live);
                    return true;
                } else {
                    return hash_order(f, live);
                }
            };
            // The view asks at each step for a row on disk, and a reader has it from there.
            // Where no row is on disk they are read as they stand, and nobody is shown one. A
            // point that is kept leaves the rows on disk to its reader and says where they can
            // stand.
            if (form == Fold::Later || !requests_.book_spill_) {
                const auto rows = requests_.live_.size();
                [[maybe_unused]] const bool some_filed = rarely(requests_.spilled_count() != 0);
                for (std::size_t i = 0; i < rows; ++i) {
                    if constexpr (form == Fold::Later)
                        if (some_filed) f.filed(requests_.live_.priority(i));
                    if (!order(requests_.live_[i])) break;
                }
                if constexpr (form == Fold::Later)
                    if (some_filed) f.filed(std::numeric_limits<std::uint64_t>::max());
            } else {
                requests_.live().visit(order);
            }
            if (usually(!f.read_failure)) hash_cohorts(f, requests_);
        } catch (...) {
            f.read_failure = std::current_exception();
        }
        if (rarely(static_cast<bool>(f.read_failure))) {
            requests_.carry_live_read_failure(std::move(f.read_failure));
            return 0;
        }
        fold_carried(f, requests_.event_digest());
        if constexpr (form == Fold::Later) {
            f.half();
            if (orders_) fold_book();
        }
        f.end_part(!f.external && !requests_.cohort_lookup().size());
    }
    if constexpr (form == Fold::Kept) {
        if (rarely(static_cast<bool>(f.read_failure))) {
            requests_.carry_live_read_failure(std::move(f.read_failure));
            return 0;
        }
    }
    d.b(at.current_input_open_.has_value());
    if (at.current_input_open_) d.i(*at.current_input_open_);
    d.b(at.last_accepted_input_.has_value());
    if (at.last_accepted_input_) hash_interval(d, *at.last_accepted_input_);
    d.b(at.has_tick_sequence_);
    d.u(at.last_tick_sequence_);
    d.i(at.script_.key);
    d.b(at.script_.has_data);
    d.b(at.script_.sealed);
    hash_interval(d, at.script_.interval);
    hash_bar(d, at.script_.agg);
    d.i(at.script_.first_open_ms);
    d.i(at.script_.first_source_time_ms);
    d.i(at.script_.latest_close_ms);
    d.i(at.script_.script_index);
    d.i(at.script_.first_index);
    d.i(at.script_.last_index);
    d.b(at.script_.modeled_ohlc);
    d.b(at.has_forming_);
    if (at.has_forming_) hash_bar(d, at.forming_);
    if (f.piece(Digest::Volumes)) {
        const auto hash_volume = [&f](const TickVolume& volume) {
            f.i(volume.units);
            f.d(volume.sum);
            f.d(volume.compensation);
            f.d(volume.divisor);
            f.i(volume.decimal_places);
            f.b(volume.exact);
        };
        hash_volume(forming_tick_volume_);
        hash_volume(partial_tick_volume_);
        f.b(partial_has_);
        if (partial_has_) {
            hash_bar(f, partial_);
            f.i(partial_script_open_ms_);
        }
    }
    d.b(at.has_last_price_);
    d.d(at.last_price_);
    d.i(at.last_print_time_ms_);
    hash_driver_statistics(d, at.driver_statistics_);
    d.u(static_cast<uint64_t>(at.pairing_.pairing));
    d.i(at.pairing_.group_factor);
    if (at.precommit_digest_.count != 0) {
        d.u(at.precommit_digest_.count);
        d.u(at.precommit_digest_.h);
    }
    if (at.has_orders) {
        d.u(at.tail); d.u(at.margin_calls); d.d(at.here);
        d.d(at.gain); d.d(at.loss);
        // Only an account whose losses hold its open lots' fees has such a sum.
        if (at.fees != 0) d.d(at.fees);
        if (at.holds_lots) d.d(at.best_price);
        if constexpr (form == Fold::Now) fold_book();
        if constexpr (form == Fold::Kept) f.second_half(Digest::Orders);
    }
    // The orders that the way has run past unseen and whose turn there is still to come. Only
    // NativeOrderRules::zero_level_unseen has any.
    if (f.piece(Digest::RunPast)) {
        const auto& machine = orders_->state();
        f.s("run-past/v1");
        for (const auto& order : machine.orders) {
            if (!machine.run_past.count(order.place)) continue;
            f.row();
            f.u(order.place);
        }
    }
    // It folds only under declared risk limits.
    if (f.piece(Digest::Risk)) {
        if (orders_) hash_limits(f, limits());
        else hash_limits(f, order_machine::Limits{order_machine::Limits::Terms{}});
    }
    if (f.piece(Digest::Tables)) {
        downcast_host_->price_tick_table().hash_into(f);
        BrokerStateHashSink clocks;
        if (downcast_host_->hash_fixed_security_clocks(clocks)) {
            f.s("native-fixed-security-clocks/v1");
            f.u(clocks.h);
        }
    }
    if constexpr (form == Fold::Later) return f.close();
    else return f.h;
}

// The spec folds as one word: its digest, taken once per applied spec and run
// generation (the fold folds a run number relative to the run it describes).
// A pure cache of values the continuation folds; forget_spec_digests clears it
// wherever the applied spec changes. What only a run fed by prints reads folds
// beside it, in such a run.
uint64_t NativeExecutionConsumer::spec_digest(const NativeRunSpec& spec,
                                              uint64_t run_base) const noexcept {
    if (!spec_digest_ || spec_digest_run_base_ != run_base) {
        StateFold f;
        f.run_base = run_base;
        hash_spec(f, spec, &spec_bar_digests(spec), false);
        spec_digest_ = f.h;
        spec_digest_run_base_ = run_base;
    }
    return *spec_digest_;
}

// The listed days that count in the run's state: those before the trading day of
// its last bar. A live run can hear of a day off or of a short day only when bars
// stay away. With that day on its list it goes on as the run that it was, so the
// day counts from the first bar of a later trading day on. The usual hours date the
// bar, because a list may not move the day that it is measured with. A bar of days
// has its own date, whenever that one opens.
std::optional<std::uint64_t> NativeExecutionConsumer::past_listed_days(const NativeRunSpec& spec) const {
    auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!windows || !last_accepted_input_
        || (spec.session_corrections.empty() && spec.session_holidays.empty())) return std::nullopt;
    const internal::TradingCalendarScope usual_hours(nullptr, nullptr, nullptr);
    const auto at = last_accepted_input_->eligible_open_ms;
    const auto today = input_tf_.is_fixed() && calendar_memo_.has_own_hours()
        ? native_calendar::session_day_ordinal(calendar_, at)
        : native_calendar::session_day_ordinal(calendar_, input_tf_.is_fixed() ? at : day_label_origin(at),
                                               calendar_memo_);
    if (!today) return std::nullopt;
    auto& kept = windows->past_days;
    if (!kept || kept->trading_day != *today) {
        kept.emplace();
        kept->trading_day = *today;
        StateFold f;
        bool any = false;
        hash_listed_days(f, spec, [&](std::int32_t date) {
            const bool past = native_calendar::native_civil_days(
                date / 10000, date / 100 % 100, date % 100) < *today;
            any |= past;
            return past;
        });
        if (any) kept->digest = f.h;
    }
    return kept->digest;
}

void NativeExecutionConsumer::forget_spec_digests() const noexcept {
    spec_bar_digests_.reset();
    spec_digest_.reset();
    if (requests_.instance_ && requests_.instance_->windows)
        requests_.instance_->windows->past_days.reset();
}

bool NativeExecutionConsumer::timeframe_args_ok(const std::string& input_tf,
                                                const std::string& script_tf) const {
    const auto* spec = spec_ptr();
    if (!spec) return false;
    if (spec->timeframe_undetected) return input_tf.empty() && script_tf.empty();
    if (!input_tf.empty() && !internal::same_timeframe(input_tf, spec->input_tf)) return false;
    if (!script_tf.empty() && !internal::same_timeframe(script_tf, spec->script_tf)) return false;
    return true;
}

bool NativeExecutionConsumer::spec_undetected_timeframe() const noexcept {
    const auto* spec = spec_ptr();
    return spec && spec->timeframe_undetected;
}

bool NativeExecutionConsumer::spec_tolerant_slot_labels() const noexcept {
    const auto* spec = spec_ptr();
    return spec && spec->slot_label_policy == NativeSlotLabelPolicy::FeedTolerant;
}

bool NativeExecutionConsumer::spec_raw_label_partition() const noexcept {
    return has_undetected_timeframe()
        || (legacy_tolerant_slot_labels()
            && pairing_.pairing == native_calendar::TimeframePairing::Passthrough);
}

void NativeExecutionConsumer::cache_running_policy() noexcept {
    // Derived by the probing path, with the cache still empty.
    running_spec_ = nullptr;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running) return;
    running_undetected_ = has_undetected_timeframe();
    running_tolerant_labels_ = legacy_tolerant_slot_labels();
    running_raw_labels_ = uses_raw_label_partition();
    running_spec_ = lifecycle_spec();
}

std::optional<native_calendar::NativeInterval>
NativeExecutionConsumer::script_calendar_interval(std::int64_t stamp) const {
    if (!spec_ptr() || has_undetected_timeframe() || !script_tf_.valid())
        return std::nullopt;
    if (uses_raw_label_partition() && !script_period_.source)
        return native_calendar::interval_containing(
            calendar_, script_tf_, input_tf_, day_label_origin(stamp), calendar_memo_);
    return script_interval_at(stamp);
}

namespace {
// An answer that is good for one instant only.
native_calendar::IntervalStretch single_answer(std::int64_t timestamp,
                                               const native_calendar::NativeInterval& interval) {
    return {interval, timestamp, timestamp, 0};
}
}  // namespace

bool NativeExecutionConsumer::open_input_slot(
        std::int64_t at, native_calendar::NativeInterval& slot) const {
    if (!input_tf_.is_calendar() || series_on_chart_grid()) return false;
    // The first print of the forming bar says it for all of them.
    if (has_forming_ && slot.open_ms <= forming_.timestamp && forming_.timestamp < slot.next_period_open_ms)
        at = forming_.timestamp;
    return native_calendar::open_with_input(
        calendar_, last_accepted_input_ ? &*last_accepted_input_ : nullptr, at, slot, calendar_memo_);
}

// A question that went past the clock's answers. The whole stretch goes into
// the clock where every instant of it has the calendar's own answer. A run on
// raw labels asks for single instants, and so does one whose daily bars are
// labelled by a feed, or whose bars of days can have the usual opening of a date
// with hours of its own. Which evening opens a program's bar on a Monday, its first
// input says: the clock keeps no answer from before it.
std::optional<native_calendar::NativeInterval>
NativeExecutionConsumer::input_interval_resolved(std::int64_t timestamp) const {
    ++clock_.asked;
    auto answer = native_calendar::interval_stretch(
        calendar_, input_tf_, input_tf_, day_label_origin(timestamp), calendar_memo_);
    if (!answer && legacy_tolerant_slot_labels())
        answer = single_answer(timestamp, timestamp_partition(timestamp));
    if (!answer) return std::nullopt;
    if (open_input_slot(timestamp, answer->interval)) return answer->interval;
    if (uses_raw_label_partition() || !day_labels_.empty()
        || (input_tf_.is_calendar() && calendar_memo_.has_own_hours()))
        answer = single_answer(timestamp, answer->interval);
    clock_.input = *answer;
    return answer->interval;
}

std::optional<native_calendar::NativeInterval>
NativeExecutionConsumer::script_interval_resolved(std::int64_t timestamp) const {
    if (clock_.script_before.holds(timestamp)) {
        std::swap(clock_.script, clock_.script_before);
        return clock_.script.at(timestamp);
    }
    ++clock_.asked;
    std::optional<native_calendar::IntervalStretch> answer;
    if (script_period_.source || !day_labels_.empty()
        || native_calendar::can_straddle(input_tf_, script_tf_)) {
        std::optional<native_calendar::NativeInterval> interval;
        if (script_period_.source) {
            native_calendar::PeriodBounds bounds;
            if (script_period_.source->period_bounds(
                    timestamp, bounds.open_ms, bounds.next_open_ms))
                interval = native_calendar::interval_containing(
                    calendar_, script_tf_, input_tf_, timestamp, bounds, calendar_memo_);
        } else {
            interval = native_calendar::chart_for_input(
                calendar_, script_tf_, input_tf_, day_label_origin(timestamp), calendar_memo_);
        }
        if (interval) answer = single_answer(timestamp, *interval);
    } else {
        // What chart_for_input asks when the clocks divide.
        answer = native_calendar::interval_stretch(
            calendar_, script_tf_, script_tf_, timestamp, calendar_memo_);
    }
    if (!answer && !script_period_.source && legacy_tolerant_slot_labels())
        answer = single_answer(timestamp, timestamp_partition(timestamp));
    if (!answer) return std::nullopt;
    // A D bar the installed daily feed dates is labelled by its stamp
    // (prepare_day_labels), and a lookup by that label is the bar's own
    // (day_label_origin); its span, closes and successors stay the
    // calendar's. Any other bar's first input says which evening opens it.
    const auto label = chart_label(day_labels_, answer->interval.open_ms);
    if (label != answer->interval.open_ms) {
        answer->interval.open_ms = label;
    } else if (script_tf_.is_calendar() && !series_on_chart_grid() && !script_period_.source
               && native_calendar::open_with_input(calendar_, script_.has_data ? &script_.interval : nullptr,
                                                   timestamp, answer->interval, calendar_memo_)) {
        return answer->interval;
    }
    clock_.script_before = clock_.script;
    clock_.script = *answer;
    return answer->interval;
}

// A venue dates its own daily bars. When an intraday input aggregates into
// "D" script bars and the run installs the venue's daily feed (the feed store,
// engine_aux_security.cpp), each of the feed's stamps labels the D bar holding
// the session instant it covers: the stamp itself inside a session, else the
// next session's open -- a stamp in a session break covers the session about
// to open, the instant the store keys the feed's bars by
// (session_covered_instant_ms). OANDA stamps its XAUUSD daily bars at 17:00 ET,
// in the break of the 1800-1700 session, so that D bar is labelled 17:00 ET,
// not the session's 18:00 open; a stamp at the calendar's own open (09:30 ET,
// 17:00 CT, 00:00 UTC) changes nothing. Only the label moves: the bar's span,
// its closes and its successor stay the calendar's, a bar no stamp covers keeps
// the calendar's label, and a bar two stamps cover takes the earlier. A label
// never passes an input bar the run holds: a stamp with an input between it
// and its bar's calendar open labels nothing -- a later stamp would follow the
// bar's own first input (a day that opened late, NSE's 13:45 Muhurat stamp, is
// labelled by it: no input of that day comes before it), an earlier one would
// take an input of another bar. A lookup by a moved label is the bar's own
// (day_label_origin): its intervals, its sub-bars and its session day are the
// calendar's. No daily feed, a calendar or raw-label input, or a script
// timeframe other than one day: the feed moves no label, and no calendar lookup
// is made for it.
// The chart's own bars, where the host gives them, date their days before the
// feed. They date the weeks and months of a chart in the same way. A bar of
// several days without either opens with its first day that trades
// (first_day_labels).
NativeExecutionConsumer::DayLabels NativeExecutionConsumer::run_day_labels(
        const BacktestEngine& engine, const Bar* input_bars, int n_input) const {
    if (!script_tf_.valid() || uses_raw_label_partition()) return {};
    const auto feed = input_tf_.is_fixed()
            && internal::native_feed_period(script_tf_) == internal::daily_feed_period
        ? resolve_day_labels(engine, calendar_, script_tf_, input_bars, n_input) : DayLabels{};
    // The bars of a period source open with their first trading date already.
    const auto joined = script_period_.source ? DayLabels{}
        : first_day_labels(calendar_, input_tf_, script_tf_, listed_symbol(), input_bars, n_input,
                           calendar_memo_);
    const bool ranged = selected_epoch_.admitted_selected && !run_is_stream_;
    return merge_day_labels(active_bar_views_.chart_labels, feed, joined,
                            ranged ? &selected_epoch_.admitted_window : nullptr);
}

NativeExecutionConsumer::DayLabels NativeExecutionConsumer::merge_day_labels(
        const DayLabels& own, const DayLabels& feed, const DayLabels& joined,
        const pf_selected_window_config_v1* range) {
    const auto both = [](const DayLabels& leading, const DayLabels& other) {
        DayLabels all;
        std::set_union(leading.begin(), leading.end(), other.begin(), other.end(), std::back_inserter(all),
                       [](const auto& a, const auto& b) { return a.first < b.first; });
        return all;
    };
    auto labels = both(own, feed);
    const auto side = [range](std::int64_t at) { return at < range->start_ms ? 0 : at < range->end_ms ? 1 : 2; };
    if (range) labels.erase(std::remove_if(labels.begin(), labels.end(), [&](const auto& entry) {
        return side(chart_label(joined, entry.first)) != side(entry.second); }), labels.end());
    labels = both(labels, joined);
    labels.erase(std::remove_if(labels.begin(), labels.end(),
        [](const auto& entry) { return entry.first == entry.second; }), labels.end());
    return labels;
}

NativeExecutionConsumer::DayLabels NativeExecutionConsumer::first_day_labels(
        const native_calendar::SessionCalendar& calendar, const native_calendar::Timeframe& input_tf,
        const native_calendar::Timeframe& chart, const SymInfo* symbol, const Bar* input, int count,
        native_calendar::SessionDayMemo& memo) {
    DayLabels labels;
    if (!input || count <= 0 || !native_calendar::joins_days(input_tf, chart)) return labels;
    const auto* const end = input + count;
    for (const auto* bar = input; bar != end;) {
        const auto at = native_calendar::named_opening(calendar, input_tf, bar->timestamp, memo);
        const auto period = native_calendar::interval_containing(calendar, chart, at, memo);
        if (!period) {
            ++bar;
            continue;
        }
        const auto label = native_calendar::first_day_open(calendar, symbol, *period, at);
        if (label != period->open_ms && (labels.empty() || labels.back().first < period->open_ms))
            labels.emplace_back(period->open_ms, label);
        bar = std::lower_bound(bar + 1, end, period->next_period_open_ms,
            [](const Bar& row, std::int64_t at) { return row.timestamp < at; });
    }
    return labels;
}

void NativeExecutionConsumer::label_live_bar(std::int64_t input_ms) {
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Realtime || has_forming_) return;
    // Trading on a date that the hours or a list leave out can open the next period early.
    if (script_period_.source) {
        if (script_period_.source->note_live(input_ms)) clock_.clear();
        return;
    }
    if (uses_raw_label_partition() || !native_calendar::joins_days(input_tf_, script_tf_)) return;
    input_ms = day_label_origin(input_ms);
    const auto bar = native_calendar::interval_containing(calendar_, script_tf_, input_ms, calendar_memo_);
    if (!bar || (last_accepted_input_ && last_accepted_input_->open_ms >= bar->open_ms)
        || (!day_labels_.empty() && day_labels_.back().first >= bar->open_ms)) return;
    const auto label = native_calendar::first_day_open(calendar_, listed_symbol(), *bar, input_ms);
    if (label == bar->open_ms) return;
    day_labels_.emplace_back(bar->open_ms, label);
    clock_.clear();
}

void NativeExecutionConsumer::prepare_day_labels(const NativeStrategyHost& engine,
                                                 const Bar* input_bars, int n_input) {
    day_labels_ = run_day_labels(engine, input_bars, n_input);
    if (!day_labels_.empty()) clock_.clear();
}

NativeExecutionConsumer::DayLabels NativeExecutionConsumer::resolve_day_labels(
        const BacktestEngine& engine, const native_calendar::SessionCalendar& calendar,
        const native_calendar::Timeframe& timeframe, const Bar* input_bars, int n_input) {
    const std::vector<Bar>* daily = nullptr;
    for (const auto& feed : engine.native_security_feeds_) {
        if (feed.seconds == kSecPerDay && !feed.bars.empty()) {
            if (internal::native_feed_period(feed.tf) != internal::daily_feed_period) continue;
            daily = &feed.bars;
            break;
        }
    }
    if (daily == nullptr) return {};
    return resolve_day_labels(calendar, engine.syminfo_.session_corrections, timeframe, input_bars, n_input,
                              daily->size(), [daily](std::size_t i) { return (*daily)[i].timestamp; });
}

NativeExecutionConsumer::DayLabels NativeExecutionConsumer::resolve_day_labels(
        const native_calendar::SessionCalendar& calendar, const SessionCorrections& own_hours,
        const native_calendar::Timeframe& timeframe,
        const Bar* input_bars, int n_input, std::size_t days,
        const std::function<std::int64_t(std::size_t)>& stamp) {
    DayLabels labels;
    native_calendar::SessionDayMemo memo;
    memo.own_hours(calendar, own_hours);
    // The first in-session instant at or after `ms`, walking at most a
    // fortnight of session days.
    const auto covered_instant = [&](std::int64_t ms) -> std::optional<std::int64_t> {
        std::int64_t at = ms;
        for (int guard = 0; guard < 16; ++guard) {
            const auto day = native_calendar::session_day_at(calendar, at, memo);
            if (!day) return std::nullopt;
            for (const auto& span : day->spans) {
                if (span.second > ms) return std::max(ms, span.first);
            }
            if (day->next_origin_ms <= at) return std::nullopt;
            at = day->next_origin_ms;
        }
        return std::nullopt;
    };
    std::int64_t last_open = std::numeric_limits<std::int64_t>::min();
    for (std::size_t i = 0; i < days; ++i) {
        const auto label = stamp(i);
        const auto covered = covered_instant(label);
        if (!covered) continue;
        const auto interval = native_calendar::interval_containing(
            calendar, timeframe, *covered, memo);
        if (!interval || interval->open_ms <= last_open) continue;
        last_open = interval->open_ms;
        // A stamp at the period's opening is a label too: the tables that follow in
        // merge_day_labels don't move its bar.
        if (input_bars != nullptr && n_input > 0) {
            const std::int64_t from = std::min(label, interval->open_ms);
            const std::int64_t to = std::max(label, interval->open_ms);
            const Bar* first = std::lower_bound(
                input_bars, input_bars + n_input, from,
                [](const Bar& input, std::int64_t at) { return input.timestamp < at; });
            if (first != input_bars + n_input && first->timestamp < to) continue;
        }
        labels.emplace_back(interval->open_ms, label);
    }
    return labels;
}

std::int64_t NativeExecutionConsumer::chart_label(const DayLabels& labels, std::int64_t open) {
    const auto found = std::lower_bound(labels.begin(), labels.end(), open,
        [](const auto& entry, std::int64_t stamp) { return entry.first < stamp; });
    return found != labels.end() && found->first == open ? found->second : open;
}

std::int64_t NativeExecutionConsumer::calendar_open_for(std::int64_t timestamp) const {
    if (day_labels_.empty()) return timestamp;
    const auto found = std::lower_bound(
        day_labels_.begin(), day_labels_.end(), timestamp,
        [](const std::pair<std::int64_t, std::int64_t>& entry, std::int64_t label) {
            return entry.second < label;
        });
    return found != day_labels_.end() && found->second == timestamp ? found->first : timestamp;
}

std::int64_t NativeExecutionConsumer::day_label_origin(std::int64_t timestamp) const {
    if (input_tf_.is_calendar() && input_mode_ != InputMode::ObservedTicks)
        return native_calendar::named_opening(calendar_, input_tf_, timestamp, calendar_memo_);
    return std::max(timestamp, calendar_open_for(timestamp));
}

std::int64_t NativeExecutionConsumer::chart_open_for(std::int64_t script_open) const {
    return chart_label(active_bar_views_.chart_labels, calendar_open_for(script_open));
}

bool NativeExecutionConsumer::validate_undetected_begin(
        NativeStrategyHost& engine, const NativeBeginArgs& args) {
    if (!has_undetected_timeframe()) return true;
    if (!args.input_tf.empty() || !args.script_tf.empty()) {
        present_refusal(engine, "native undetected timeframe requires empty timeframe arguments",
                        RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
        return false;
    }
    if (args.n >= 2) {
        present_refusal(engine, "native undetected timeframe requires fewer than two bars",
                        RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
        return false;
    }
    if (args.is_stream) {
        present_refusal(engine, "native stream requires a detected timeframe",
                        RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
        return false;
    }
    return true;
}

bool NativeExecutionConsumer::apply_spec(NativeStrategyHost& engine, const NativeRunSpec& spec) {
    engine.initial_capital_ = spec.initial_capital;
    engine.syminfo_.pointvalue = spec.point_value;
    if (!engine.account_fx_identity_) {
        engine.account_currency_fx_ = spec.account_fx;
        if (staged_fx_curve_) {
            engine.account_currency_fx_timestamps_ = staged_fx_curve_->effective_from_ms;
            engine.account_currency_fx_rates_ = staged_fx_curve_->account_per_quote;
        } else {
            engine.account_currency_fx_timestamps_.clear();
            engine.account_currency_fx_rates_.clear();
        }
    }
    engine.syminfo_.mintick = spec.price_tick;
    engine.commission_type_ = fee_to_commission(spec.fee_kind);
    engine.commission_value_ = spec.fee_value;
    engine.native_quantity_tolerance_ = spec.quantity_tolerance ? *spec.quantity_tolerance : 0.0;
    engine.syminfo_.ticker = spec.ticker;
    engine.syminfo_.tickerid = spec.tickerid;
    engine.syminfo_.type = spec.type;
    engine.syminfo_.currency = spec.currency;
    engine.syminfo_.basecurrency = spec.basecurrency;
    engine.syminfo_.description = spec.description;
    engine.syminfo_.country = spec.country;
    engine.syminfo_.session_corrections = spec.session_corrections;
    engine.syminfo_.session_holidays = spec.session_holidays;
    engine.syminfo_.volumetype = spec.volumetype;
    engine.syminfo_.timezone = spec.timezone;
    engine.syminfo_.session = spec.session;
    engine.syminfo_.session_kind = spec.session_kind;
    engine.syminfo_.regular_hours = spec.regular_hours;
    engine.syminfo_.extended_hours = spec.extended_hours;
    engine.chart_timezone_ = spec.chart_timezone;
    auto parsed_session = run_calendar(spec);
    if (!parsed_session) return false;
    intrabar_tf_.reset();
    if (!spec.timeframe_undetected) {
        auto parsed_input = native_calendar::parse_timeframe(spec.input_tf);
        auto parsed_script = native_calendar::parse_timeframe(spec.script_tf);
        if (!parsed_input || !parsed_script) return false;
        input_tf_ = std::move(*parsed_input);
        script_tf_ = std::move(*parsed_script);
    } else {
        input_tf_ = native_calendar::Timeframe{};
        script_tf_ = native_calendar::Timeframe{};
    }
    if (const auto* lower = spec.intrabar.lower()) {
        auto parsed_intrabar = native_calendar::parse_timeframe(lower->tf);
        if (!parsed_intrabar) return false;
        intrabar_tf_ = std::move(*parsed_intrabar);
    }
    calendar_ = std::move(*parsed_session);
    reset_calendar_memos(spec.session_corrections);
    // L9: a CalendarDayInTimezone risk day keys on the plain civil date of the
    // spec's scheduling timezone, which is the trading date of an all-day
    // session there. Built once per run, and only for the basis that needs it.
    risk_day_calendar_.reset();
    if (spec.risk && spec.risk->day_basis == NativeRiskDay::CalendarDayInTimezone) {
        auto plain_day = native_calendar::parse_session("", spec.timezone);
        if (!plain_day) return false;
        risk_day_calendar_ = std::move(*plain_day);
    }
    pairing_ = spec.timeframe_undetected ? native_calendar::TimeframeCompatibility{}
                                         : native_calendar::compatibility(input_tf_, script_tf_);
    tz_identity_ = native_calendar::timezone_identity_descriptor(spec.timezone);
    return true;
}

using internal::same_text;

bool NativeExecutionConsumer::same_bytes(const std::string& a, const std::string& b) noexcept {
    return same_text(a, b);
}

bool NativeExecutionConsumer::projection_ok(const NativeStrategyHost& engine) const {
    const auto* spec = spec_ptr();
    if (!spec) return false;
    if (engine.initial_capital_ != spec->initial_capital) return false;
    if (engine.syminfo_.pointvalue != spec->point_value) return false;
    if (engine.account_fx_identity_) {
        if (spec->account_fx != 1.0 || staged_fx_curve_) return false;
    } else if (engine.account_currency_fx_ != spec->account_fx) return false;
    else if (staged_fx_curve_) {
        if (engine.account_currency_fx_timestamps_ != staged_fx_curve_->effective_from_ms ||
            engine.account_currency_fx_rates_ != staged_fx_curve_->account_per_quote) return false;
    } else if (!engine.account_currency_fx_timestamps_.empty() || !engine.account_currency_fx_rates_.empty()) {
        return false;
    }

    if (engine.syminfo_.mintick != spec->price_tick) return false;
    if (engine.commission_type_ != fee_to_commission(spec->fee_kind)) return false;
    if (engine.commission_value_ != spec->fee_value) return false;
    if (engine.syminfo_.session_corrections != spec->session_corrections
        || engine.syminfo_.session_holidays != spec->session_holidays) return false;
    using Text = std::pair<std::string SymInfo::*, std::string NativeRunSpec::*>;
    static constexpr Text kSymbolTexts[] = {
        {&SymInfo::ticker, &NativeRunSpec::ticker},
        {&SymInfo::tickerid, &NativeRunSpec::tickerid},
        {&SymInfo::type, &NativeRunSpec::type},
        {&SymInfo::currency, &NativeRunSpec::currency},
        {&SymInfo::basecurrency, &NativeRunSpec::basecurrency},
        {&SymInfo::description, &NativeRunSpec::description},
        {&SymInfo::country, &NativeRunSpec::country},
        {&SymInfo::volumetype, &NativeRunSpec::volumetype},
        {&SymInfo::timezone, &NativeRunSpec::timezone},
        {&SymInfo::session, &NativeRunSpec::session},
        {&SymInfo::session_kind, &NativeRunSpec::session_kind},
        {&SymInfo::regular_hours, &NativeRunSpec::regular_hours},
        {&SymInfo::extended_hours, &NativeRunSpec::extended_hours},
    };
    for (const Text& text : kSymbolTexts) {
        if (!same_text(engine.syminfo_.*text.first, spec->*text.second)) return false;
    }
    return same_text(engine.chart_timezone_, spec->chart_timezone);
}

NativeSetupResult NativeExecutionConsumer::configure(NativeStrategyHost& engine,
                                                     const NativeRunSpec& spec) {
    return configure_spec(engine, &spec, nullptr);
}

NativeSetupResult NativeExecutionConsumer::configure(NativeStrategyHost& engine,
                                                     NativeRunSpec&& spec) {
    return configure_spec(engine, nullptr, &spec);
}

NativeSetupResult NativeExecutionConsumer::configure_shared(
        NativeStrategyHost& engine, std::shared_ptr<NativeRunSpec> spec) {
    if (!spec) throw std::invalid_argument("null shared native specification");
    return configure_spec(engine, nullptr, nullptr, std::move(spec));
}

// Borrowed input is copied; owned or explicitly shared input is normalized in place.
NativeSetupResult NativeExecutionConsumer::configure_spec(NativeStrategyHost& engine,
                                                          const NativeRunSpec* borrowed,
                                                          NativeRunSpec* owned,
                                                          std::shared_ptr<NativeRunSpec> shared) {
    // Every exit consumes pending, including a phase refusal or a digest
    // exception. The active binding is changed only at the Applied commit.
    struct DiscardPending {
        BarViewBinding& pending;
        ~DiscardPending() { pending = {}; }
    } discard{pending_bar_views_};
    const NativeBarViews views = pending_bar_views_.context();
    NativeSetupResult result;
    const NativeRunSpec* prior_spec = nullptr;
    // A refusal for the host's phase judges no field: it is WrongPhase at
    // None, the same word configure_native_fx_curve answers for its phase.
    const NativeRunSpecValidation wrong_phase{NativeRunSpecError::WrongPhase,
                                              NativeRunSpecField::None};
    if (failed() && !recoverable_abort()) {
        result.validation = wrong_phase;
        render(engine, "native host already failed");
        return result;
    }
    if (recoverable_abort()) {
        const auto* aborted = std::get_if<NativeFailed>(&state_);
        if (!aborted || !aborted->spec) {
            result.validation = {NativeRunSpecError::AbortedHostNoReusableRunSpec,
                                 NativeRunSpecField::None};
            render(engine, "native aborted host has no reusable run spec");
            return result;
        }
        prior_spec = lifecycle_spec();
    }
    if (std::holds_alternative<NativeRunning>(state_)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
        render(engine, "configure refused while running");
        result.validation = wrong_phase;
        return result;
    }
    if (std::holds_alternative<NativeReady>(state_)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
        render(engine, "configure refused while ready; use a fresh host");
        result.validation = wrong_phase;
        return result;
    }
    std::optional<NativeRunSpec> copied;
    NativeRunSpec& candidate = shared ? *shared : owned ? *owned : copied.emplace(*borrowed);
    const auto validation = native_bar_views_v1::normalize_native_run_spec(candidate, views);
    result.validation = validation;
    if (!validation) {
        fail(engine, NativeFailure{NativeFailureCode::InvalidSpecification,
                                   NativeFailureOperation::Configure});
        render(engine, validation.error == NativeRunSpecError::UnknownCalculationTrigger
            ? "native run spec rejected: calculation takes BarClose, EveryModeledPoint, "
              "or EachFill, EachStopWithFills, EachPoint and EachPointBeforeClose joined with |"
            : "native run spec rejected");
        return result;
    }
    if (std::holds_alternative<NativeCompleted>(state_)) {
        prior_spec = lifecycle_spec();
    }
    if (prior_spec) {
        if (candidate.identity.session_key != prior_spec->identity.session_key
            && candidate.identity.session_key != bound_session_key_) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
            result.validation = {NativeRunSpecError::SessionKeyChangedOnReuse,
                                 NativeRunSpecField::SessionKey};
            render(engine, "native session key cannot change on a reused host");
            return result;
        }
        if (candidate.identity.run_number <= consumed_high_water_) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Configure});
            result.validation = {NativeRunSpecError::RunNumberNotAboveConsumedHighWater,
                                 NativeRunSpecField::RunNumber};
            render(engine, "native run number must exceed consumed high-water");
            return result;
        }
    }
    SpecBarDigests components;
    components.intrabar = native_bar_views_v1::native_intrabar_path_digest(
        candidate.intrabar, views.lower_path);
    if (!candidate.instrument_feeds.empty())
        components.instruments = native_bar_views_v1::native_instrument_feeds_digest(
            candidate.instrument_feeds, views);
    const std::size_t lower_count = views.lower_path == nullptr ? 0 : views.lower_path->count();
    auto parsed_session = run_calendar(candidate);
    if (!parsed_session) {
        fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Configure});
        render(engine, "native calendar parse failed at configure",
               RunFailureCode::symbol_metadata_rejected, {{"field", "session"}});
        return result;
    }
    if (!candidate.timeframe_undetected) {
        auto parsed_input = native_calendar::parse_timeframe(candidate.input_tf);
        auto parsed_script = native_calendar::parse_timeframe(candidate.script_tf);
        if (!parsed_input || !parsed_script) {
            fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Configure});
            render(engine, "native calendar parse failed at configure",
                   RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return result;
        }
        input_tf_ = std::move(*parsed_input);
        script_tf_ = std::move(*parsed_script);
    } else {
        input_tf_ = native_calendar::Timeframe{};
        script_tf_ = native_calendar::Timeframe{};
    }
    intrabar_tf_.reset();
    if (const auto* lower = candidate.intrabar.lower()) {
        auto parsed_intrabar = native_calendar::parse_timeframe(lower->tf);
        if (!parsed_intrabar) {
            fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Configure});
            render(engine, "native intrabar timeframe parse failed at configure",
                   RunFailureCode::run_options_rejected, {{"option", "intrabar_timeframe"}});
            return result;
        }
        intrabar_tf_ = std::move(*parsed_intrabar);
    }
    calendar_ = std::move(*parsed_session);
    reset_calendar_memos(candidate.session_corrections);
    pairing_ = candidate.timeframe_undetected ? native_calendar::TimeframeCompatibility{}
                                              : native_calendar::compatibility(input_tf_, script_tf_);
    // Direct native FX setup is per-ready-spec as before. C/C++ staged ingress
    // persists across a completed/aborted handle and is reapplied by the next
    // provider begin, so it must survive that provider's configure call.
    if (!staged_ingress_fx_) staged_fx_curve_.reset();
    active_bar_views_ = std::move(pending_bar_views_);
    active_bar_views_.lower_count = lower_count;
    bound_bar_components_ = components;
    detached_bar_views_ = false;
    forget_spec_digests();
    leave_running();
    requests_.instance_->shared_spec = std::move(shared);
    state_ = requests_.instance_->shared_spec ? NativeReady{} : NativeReady{std::move(candidate)};
    result.status = NativeSetupStatus::Applied;
    clear_rendered(engine);
    return result;
}

NativeFxCurveSetupResult NativeExecutionConsumer::configure_fx_curve(
        const NativeFxCurve& curve) {
    return configure_fx_pairs(curve.effective_from_ms.data(), curve.effective_from_ms.size(),
                              curve.account_per_quote.data(), curve.account_per_quote.size());
}

NativeFxCurveSetupResult NativeExecutionConsumer::configure_fx_pairs(
        const std::int64_t* timestamps, std::size_t count, const double* rates, std::size_t rate_count) {
    NativeFxCurveSetupResult result;
    if (!std::holds_alternative<NativeReady>(state_)) {
        result.validation = {NativeFxCurveError::WrongPhase, 0};
        return result;
    }

    result.validation = count == rate_count ? validate_native_fx_pairs(timestamps, rates, count)
        : NativeFxCurveValidation{NativeFxCurveError::LengthMismatch, 0};
    if (result.validation.error != NativeFxCurveError::None) return result;

    if (count == 0) {
        staged_fx_curve_.reset();
        result.status = NativeSetupStatus::Applied;
        return result;
    }

    try {
        std::optional<NativeFxCurve> replacement;
        auto& destination = replacement.emplace();
        destination.effective_from_ms.assign(timestamps, timestamps + count);
        destination.account_per_quote.assign(rates, rates + count);
        staged_fx_curve_.swap(replacement);
    } catch (...) {
        result.validation = {NativeFxCurveError::AllocationFailure, 0};
        return result;
    }
    result.status = NativeSetupStatus::Applied;
    return result;
}

bool NativeExecutionConsumer::begin_ready(NativeStrategyHost& engine, NativeRunPhase phase,
                                          int64_t initial_floor_ms) {
    auto* ready = std::get_if<NativeReady>(&state_);
    if (!ready) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native begin requires Ready");
        return false;
    }
    const NativeRunSpec& spec = *lifecycle_spec();
    // Without levels on the grid the digest tells the steps that the symbol declares.
    const bool levels = spec.price_grid == NativePriceGrid::QuantizeFillsAndTriggers;
    // A finite tick count can still overflow the market's price distance.
    // Validate the effective symbol grid before consuming the run number.
    const auto symbol = levels ? order_machine::fill_run_grid(spec.price_tick, engine.qty_step_)
                               : engine.symbol_grid(spec.price_tick, engine.qty_step_);
    if (!std::isfinite(symbol.tick) || !std::isfinite(symbol.prices.unit)
        || !std::isfinite(spec.limit_fill_penetration_ticks * symbol.tick)) {
        present_refusal(engine, "native market price or distance is not finite",
                        RunFailureCode::strategy_settings_rejected, {{"field", "price_grid"}});
        return false;
    }
    if (bound_session_key_.empty()) bound_session_key_ = spec.identity.session_key;
    else if (spec.identity.session_key != bound_session_key_) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native session key already bound");
        return false;
    }
    if (spec.identity.run_number <= consumed_high_water_) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "native run number does not exceed high-water");
        return false;
    }
    // The matcher needs a finite distance past a limit before it can queue any prices.
    auto grid = order_machine::fill_run_grid(symbol.tick,
        spec.quantity_grid.value_or(order_action::quantity_unit), symbol.prices.scale, symbol.prices.move);
    if (!std::isfinite(spec.limit_fill_penetration_ticks * std::max(grid.tick, spec.price_tick))) {
        present_refusal(engine, "native limit distance is not finite",
                        RunFailureCode::strategy_settings_rejected, {{"field", "price_grid"}});
        return false;
    }
    // The machine compares raw prices and counts distances in price_tick alone, whatever steps
    // the symbol declares. Where levels count on the tick, it works out the raw price from
    // which each one counts.
    auto prices = symbol.prices.grid(symbol.tick);
    prices.unit = std::exchange(prices.tick, 0.0);
    grid = {0.0, grid.step, {spec.price_tick}};
    consumed_high_water_ = spec.identity.run_number;
    if (!apply_spec(engine, spec)) {
        fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Begin});
        render(engine, "native calendar apply failed");
        return false;
    }
    // The continuation names the zone by its identity, and a
    // zone whose resources cannot be read back -- one past any zone file's
    // size, or a POSIX default-DST rule with no posixrules to read -- has none
    // to name. Such a run is refused, never run under an identity-less hash
    // that a run over different zone data would share.
    if (!tz_identity_) {
        fail(engine, NativeFailure{NativeFailureCode::Calendar, NativeFailureOperation::Begin});
        render(engine, "native timezone identity cannot be derived from its zone data",
               RunFailureCode::symbol_metadata_rejected, {{"field", "timezone"}});
        return false;
    }
    // Capture needs full trade/equity rows or a sink. Check both mode settings
    // before reset/admission and the first host callback.
    if ((engine.report_mode_ == ReportMode::SUMMARY_ONLY
         || engine.pending_equity_report_mode() == ReportMode::SUMMARY_ONLY)
        && !engine.report_sink_state_.enabled
        && (selected_epoch_.observer_registered || selected_epoch_.window_configured)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Begin});
        render(engine, "unsupported report mode: SUMMARY_ONLY "
                       "(a selected window or execution observer cannot be captured exactly "
                       "under pineforge-report/v1 in this mode: drop it or select FULL; "
                       "bounded capture uses STREAMED with a sink)",
               RunFailureCode::report_mode_unsupported,
               {{"mode", "SUMMARY_ONLY"}, {"contract", "pineforge-report/v1"}});
        return false;
    }
    // The selected epoch's last refusal, before anything is reset: a tracked
    // handle whose generation counter is spent admits no run, so the counter
    // never wraps and the previous closure stays as it was.
    if (selected_epoch_tracked()
        && selected_epoch_.generation_counter == std::numeric_limits<std::uint64_t>::max()) {
        fail(engine,
             NativeFailure{NativeFailureCode::CounterExhausted, NativeFailureOperation::Begin});
        render(engine, "native run generation counter exhausted");
        return false;
    }
    cache_policy_run_ = attempt_->cache;
    const auto native_windows = requests_.instance_->configured;
    const auto span_rows = native_windows.calendar_cache_bytes
        / certified_cycles_.size() / sizeof(std::pair<int64_t, int64_t>);
    for (auto& slot : certified_cycles_) {
        if (slot.spans.capacity() > span_rows) slot = CertifiedCycle{};
    }
    if (const auto& memory = detail::StoreMemory::current(); memory && memory->limited()) {
        for (auto& slot : certified_cycles_) slot = CertifiedCycle{};
    }
    trade_cache_run_ = attempt_->trade;
    *link_run_ = attempt_->link;
    scratch_io_policy_run_ = scratch_io_policy_attempt_;
    run_cache_diagnostics_.begin_run();
    run_warnings_unavailable_ = false;
    row_stores().bytes = attempt_->row_store_bytes;
    if (const auto& memory = detail::StoreMemory::current(); memory && memory->limited()) {
        // Returned arrays can outlive the pump. Reserve every row owner's
        // share for the whole run, including those a report has yet to make.
        constexpr auto shares = detail::StoreMemory::row_shares;
        const auto share = memory->limit(detail::Store::rows) / shares;
        row_stores().bytes = std::min(row_stores().bytes, share);
        memory->hold(detail::Store::rows, share * shares);
    }
    engine.reset_run_state();
    engine.runtime_contexts().reset();
    closed_trade_prefix_ = {};
    closed_trade_seal_bar_ = std::numeric_limits<std::int64_t>::min();
    closed_rows_searched_ = 0;
    closed_trade_report_.reset();
    // The rows are this attempt's from here on, whether it completes or fails.
    rows_current_ = batch_current_ = true;
    // The generation is admitted here: after the reset and the last refusal,
    // before the first host callback of the run.
    admit_selected_generation(engine);
    // All existing option/bar/calendar refusals precede this read. PLAIN's
    // external declaration is necessary but cannot override the actual
    // admitted cadence, selection, path, or stream family.
    const bool metrics_shape = phase == NativeRunPhase::Batch && !begin_is_stream_
        && !spec.timeframe_undetected && !spec.input_tf.empty()
        && spec.input_tf == spec.script_tf
        && pairing_.pairing == native_calendar::TimeframePairing::Passthrough
        && spec.slot_label_policy == NativeSlotLabelPolicy::FeedTolerant
        && spec.report_policy != NativeReportPolicy::HostRecorded
        && !native_calculates_on_points(spec.calculation)
        && spec.intrabar.is_none() && spec.subscriptions.empty()
        && !selected_epoch_.window_configured && !selected_epoch_.admitted_selected;
    engine.begin_metrics_streaming_v1(metrics_shape);
    if (phase != NativeRunPhase::Batch)
        engine.metrics_streaming_.receipt.route_reason =
            metrics::MetricsRouteReasonV1::LiveSnapshot;
    engine.begin_report_sink();
    // A host that keeps the best and the worst of a lot itself is wired once
    // per run; the kernel then keeps no excursion model of its own.
    if (engine.owns_lot_excursions())
        engine.lot_excursion_hook_ = [host = &engine](const ClosedLotExcursionFacts& facts) {
            return host->closed_lot_excursion(facts);
        };
    engine.input_tf_ = input_tf_.literal();
    engine.diag_input_bars_processed_ = 0;
    engine.diag_script_bars_processed_ = 0;
    // The magnifier counters are kernel report facts. The Pine adapter may still mirror them from
    // its callback context, but a bare host gets the same values from this generic driver.
    engine.diag_magnifier_sub_bars_processed_ = 0;
    engine.diag_magnifier_sample_ticks_processed_ = 0;
    // Report-only: did this spec declare an intrabar path? The consumer walks
    // that path (driver_statistics_.intrabar_path_enabled below) for any host.
    engine.bar_magnifier_enabled_ = !spec.intrabar.is_none();
    // The preceding run's feed names and evaluator identities live in its
    // own scratch files. Retire them before releasing that binding.
    clear_timeframe_subscriptions(engine);
    auto shared_spec = requests_.instance_->shared_spec;
    requests_ = native_order::WorkingRequestCore(spec.identity,
        cache_policy_run_.successor_root_pages,
        cache_policy_run_.receipt_tail_pages,
        cache_policy_run_.chain_segment_pages);
    requests_.instance_->shared_spec = std::move(shared_spec);
    requests_.instance_->configured = requests_.instance_->policy = native_windows;
    requests_.instance_->windows = std::make_shared<detail::NativeExecutionWindows>(
        engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
        native_windows.match_cache_bytes, native_windows.subscription_cache_bytes,
        native_windows.diagnostic_cache_bytes, requests_.instance_->peaks);
    requests_.instance_->execution_checks = 0;
    requests_.instance_->execution_moves = 0;
    begin_run_warnings();
    requests_.instance_->order_transfer_bytes = native_windows.order_cache_bytes;
    requests_.configure_cohort_storage(engine.report_sink_state_.scratch_dir, scratch_io_policy_run_);
    requests_.set_journal_cache_bytes(native_windows.event_cache_bytes);
    requests_.instance_->quantity_step = {spec.quantity_grid.value_or(0.0), NativeOrderLink::arithmetic(spec)};
    requests_.instance_->prices = prices;
    const auto& slab = engine.scratch_table_run_.slab;
    run_live_order_ids_limit_ = slab ? slab->live_order_ids_limit() : 0;
    requests_.bind_scratch_slab(slab);
    host_cache_.reset();
    events_acknowledged_ = false;
    acknowledged_through_ = 0;
    dropped_commands_ = 0;
    dropped_drivers_ = 0;
    dropped_accounts_ = 0;
    next_timeline_ordinal_ = 1;
    decision_floor_ms_ = initial_floor_ms;
    if (!active_bar_views_.chart_only.empty())
        decision_floor_ms_ = std::min(initial_floor_ms, active_bar_views_.chart_only.front().timestamp);
    has_floor_ = true;
    input_mode_ = InputMode::Unselected;
    time_said_ = false;
    told_ms_.reset();
    current_frame_.reset();
    callback_phase_ = CallbackPhase::None;
    decltype(applied_notifications_){}.swap(applied_notifications_);
    notification_head_ = 0;
    consuming_request_ = false;
    draining_notifications_ = false;
    next_interval_index_ = 0;
    next_script_index_ = 0;
    current_input_open_.reset();
    last_accepted_input_.reset();
    last_tick_sequence_ = 0;
    has_tick_sequence_ = false;
    uneven_lots_ = false;
    script_ = ScriptBucket{};
    has_forming_ = false;
    forming_tick_volume_ = TickVolume{};
    partial_tick_volume_ = TickVolume{};
    has_last_price_ = false;
    // Stream print state is run-scoped: a reused host must not carry the
    // previous run's last print into the next run's decision coordinates
    // (source_price_time/effective_time fallbacks) or its continuation digest.
    last_price_ = 0.0;
    last_print_time_ms_ = 0;
    stream_marks_ = NativeStreamMarks::Ignored;
    has_stream_marks_ = false;
    driver_log_.clear();
    account_log_.clear();
    // v19-B: a log the run's retention does not keep holds no storage either
    // (a reservation made before this begin, for another retention, is
    // returned here).
    const NativeEventRetention kept = retention_override_.value_or(spec.event_retention);
    const auto event_tail = detail::StoreMemory::current() && detail::StoreMemory::current()->limited() ? 0 :
        detail::NativeRowPrefix::tail_bytes(native_windows.event_cache_bytes);
    if (kept != NativeEventRetention::Full
        || driver_log_.capacity() > event_tail / sizeof(NativeDriverPoint)) {
        std::vector<NativeDriverPoint>().swap(driver_log_);
    }
    if (kept == NativeEventRetention::Window
        || account_log_.capacity() > event_tail / sizeof(NativeAccountObservation)) {
        std::vector<NativeAccountObservation>().swap(account_log_);
    }
    last_driver_ordinal_ = 0;
    last_account_ordinal_ = 0;
    driver_mark_count_ = 0;
    // The running digests restart with the request core they cover and
    // with the closed rows reset_run_state cleared above.
    group_receipts_.reset();
    cohort_receipts_.reset();
    issued_ranges_.reset();
    closed_rows_digest_ = BrokerStateHashSink{}.h;
    closed_rows_digested_ = 0;
    closed_rows_final_ = 0;
    if (streams_closed_rows(engine)) {
        closed_row_prefix_.clear();
        // The account of this run is made further down.
        closed_trade_report_ = std::make_unique<ClosedTradeReport>(
            engine.initial_capital_, NativeOrderLink::arithmetic(spec));
    } else {
        closed_row_prefix_.clear();
    }
    engine.trades_.set_scratch_directory(engine.report_sink_state_.scratch_dir);
    // Reset above closed the previous generation before its new allowance is
    // applied. Sink and array runs share the same internal default.
    cache_policy_run_.apply_ledger_cache(engine.trades_);
    precommit_digest_.reset();
    orders_ = std::make_unique<NativeOrderLink>(requests_, spec, grid, spec.intrabar.synthesized_path()
        || (spec.intrabar.lower() && active_bar_views_.lower_count > 0));
    engine.bind_trade_account(orders_->account_, orders_->machine_);
    orders_->set_order_cache_policy(cache_policy_run_, engine.report_sink_state_.scratch_dir, scratch_io_policy_run_);
    driver_statistics_ = NativeDriverStatistics{};
    driver_statistics_.intrabar_path_enabled = !spec.intrabar.is_none();
    clear_partial();
    calculating_bar_ = Bar{};
    calculating_bar_has_ = false;
    point_epoch_ = 0;
    recalc_epoch_ = 0;
    recalc_epoch_count_ = 0;
    recalculations_ = 0;
    recalculations_skipped_ = 0;
    quiet_points_ = 0;
    ambient_installs_ = 0;
    carried_settlements_ = 0;
    callback_context_ = NativeDecisionContext{};
    callback_context_.driver_statistics = driver_statistics_;
    input_callback_context_.reset();
    input_callback_bar_.reset();
    tick_callback_context_.reset();
    tick_callback_bar_.reset();
    // The begin input, borrowed for the length of this call, is consumed once
    // by the series registration at the end of this function.
    const Bar* const begin_bars = begin_bars_;
    const int begin_n = begin_n_;
    const bool begin_is_stream = begin_is_stream_;
    begin_bars_ = nullptr;
    begin_n_ = 0;
    begin_is_stream_ = false;
    state_ = NativeRunning{std::move(ready->spec), phase};
    cache_running_policy();
    if (!check_abort_or_projection(engine, NativeFailureOperation::Begin)) return false;
    if (phase == NativeRunPhase::Batch && !check_sigterm_abort(engine, false)) return false;
    // The host's opaque state is dropped here: after the final pre-host check has
    // passed and before the run-begin callback, so state the host adopts from
    // on_native_run_begin or later survives this run. A begin that returns before
    // this line never reaches it. Not hashed; no switch.
    host_state_.reset();
    // A begin that ends above keeps the last run's settings, for its report.
    report_every_look_ = spec_ptr()->report_every_look;
    report_entry_fee_when_paid_ = spec_ptr()->report_entry_fee_when_paid;
    fills_raise_position_peaks_ = report_every_look_
        || spec_ptr()->report_policy != NativeReportPolicy::KernelRecordedAtHostMarks;
    // The host's begin asks how many chart bars run and when the last one opens.
    // No feed that it hands in dates a week or a month.
    const bool weeks = script_tf_.is_calendar() && script_tf_.unit() != native_calendar::TimeframeUnit::Day;
    if (weeks) prepare_day_labels(engine, begin_bars, begin_n);
    if (spec_ptr()->calculate_unfinished_period && begin_n > 0)
        (void)include_batch_script_tail(begin_bars[begin_n - 1].timestamp);
    // Where this run's work files go, and whether there is such a place,
    // is settled before the first bar.
    (void)detail::make_command_scratch_backing(512, CacheCapacity{0});
    in_callback_ = true;
    in_run_begin_ = true;
    try {
        detail::ListLimitsScope list_policy(*list_limits_);
        const int before_first_bar = -1;
        detail::MapBarContextScope map_bar(&before_first_bar);
        engine.on_native_run_begin();
    } catch (const std::exception& e) {
        in_callback_ = false;
        in_run_begin_ = false;
        fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                   NativeFailureOperation::Callback});
        render_exception(engine, e);
        return false;
    } catch (...) {
        in_callback_ = false;
        in_run_begin_ = false;
        fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                   NativeFailureOperation::Callback});
        render_unclassified(engine, "native callback exception");
        return false;
    }
    in_callback_ = false;
    in_run_begin_ = false;
    if (!check_abort_or_projection(engine, NativeFailureOperation::Callback)) return false;
    // Declared higher-timeframe series are wired LAST, after the host's own
    // run-begin work. A host that registers its evaluators there (a generated
    // configure_security_evaluators() opens with security_eval_states_.clear())
    // would otherwise erase the kernel's registration, and a host that names
    // its series through declare_timeframe_subscriptions() has only just named
    // them -- the staged spec the registration reads back is the list that
    // call left. Installing their authoritative bars still goes through the
    // ordinary public feed setter, whose in-run mutation refusal is inert for
    // exactly this kernel-owned wiring (refuse_source_mutation).
    if (const auto* running = spec_ptr()) {
        if (!begin_timeframe_subscriptions(engine, *running, begin_bars, batch_inputs(begin_n),
                                           begin_is_stream)) {
            return false;
        }
    }
    // Every feed this run reads is installed by now, the host's and the
    // declared series' alike: the daily feed's stamps label the D bars.
    if (!weeks) prepare_day_labels(engine, begin_bars, begin_n);
    return true;
}

namespace {

// The price to name where a bar is well formed and only its price of zero or
// below is refused; null where something else is wrong with it.
const char* price_not_above_zero(const Bar& bar) noexcept {
    if (!native_signed_bar_structurally_valid(bar) || bar.low > 0.0) return nullptr;
    return bar.open <= 0.0 ? "open" : "low";
}

// Such a refusal names the bar by its row and the price; any other one is `otherwise`.
std::string bar_refusal_text(const char* bars, int row, const Bar& bar, const char* otherwise) {
    const char* price = price_not_above_zero(bar);
    if (price == nullptr) return otherwise;
    return std::string(bars) + "[" + std::to_string(row) + "]." + price + " must be positive";
}

}  // namespace

bool NativeExecutionConsumer::preflight_bars(NativeStrategyHost& engine, const Bar* bars, int n,
                                             bool stream, bool preserve_status) {
    const auto* spec = spec_ptr();
    if (!spec) {
        present_refusal(engine, "native preflight requires a staged spec");
        return false;
    }
    const auto result = preflight_native_inputs(
        *spec, bars, n,
        stream ? NativeInputPolicy::StreamWarmup : NativeInputPolicy::Batch);
    if (result) return true;
    const int status_before = engine.last_run_status_;
    const auto refuse = [&](const char* text,
                            RunFailureCode code = RunFailureCode::engine_invariant,
                            const RunFailureArgs& args = {}) {
        present_refusal(engine, text, code, args);
        if (preserve_status) engine.last_run_status_ = status_before;
    };
    // A refused bar is chart_bars_rejected: its row in the caller's array
    // (the request's own bars), the field the text names and the closed
    // reason its detail states.
    const auto indexed = [&](const char* field, const char* detail, const char* reason) {
        std::string message = "bar[" + std::to_string(result.index) + "]." + field;
        if (detail) message += detail;
        refuse(message.c_str(), RunFailureCode::chart_bars_rejected,
               {{"index", result.index}, {"field", field}, {"reason", reason}});
    };
    const auto timestamped = [&](const char* detail, const char* reason) {
        indexed("timestamp", detail, reason);
    };
    switch (result.error) {
    case NativeInputPreflightError::NullArray:
        // The warmup stage names itself so an invalid warmup request still
        // carries the warmup word through the generic field/index renderer.
        refuse(stream ? "native warmup bars require a non-null array"
                      : "native bars require a non-null array");
        break;
    case NativeInputPreflightError::InvalidCount:
        refuse(stream ? "native warmup bar count is invalid"
                      : "native bar count is invalid");
        break;
    case NativeInputPreflightError::StructuralInvalid:
        if (bars != nullptr && result.index >= 0 && result.index < n) {
            const Bar& bar = bars[result.index];
            const bool reject_negative = stream
                && !native_feed_accepts_signed_prices(spec->legacy_tolerance);
            if (!std::isfinite(bar.open)) {
                indexed("open", " must be finite", "not_finite");
            } else if (!std::isfinite(bar.high)) {
                indexed("high", " must be finite", "not_finite");
            } else if (!std::isfinite(bar.low)) {
                indexed("low", " must be finite", "not_finite");
            } else if (!std::isfinite(bar.close)) {
                indexed("close", " must be finite", "not_finite");
            } else if (reject_negative && bar.open < 0.0) {
                indexed("open", " must be non-negative", "negative");
            } else if (reject_negative && bar.high < 0.0) {
                indexed("high", " must be non-negative", "negative");
            } else if (reject_negative && bar.low < 0.0) {
                indexed("low", " must be non-negative", "negative");
            } else if (reject_negative && bar.close < 0.0) {
                indexed("close", " must be non-negative", "negative");
            } else if (bar.low > std::min(bar.open, bar.close)) {
                indexed("low", " must not exceed open or close", "low_above_body");
            } else if (bar.high < std::max(bar.open, bar.close)) {
                indexed("high", " must not be below open or close", "high_below_body");
            } else if (const char* price = price_not_above_zero(bar)) {
                indexed(price, " must be positive", "structural");
            } else if (std::isnan(bar.volume)) {
                // Only BatchStructuralBars takes a volume that is not
                // available; the text keeps its wording.
                std::string message = "bar[" + std::to_string(result.index)
                    + "].volume must be non-negative finite or NaN (unavailable)";
                refuse(message.c_str(), RunFailureCode::chart_bars_rejected,
                       {{"index", result.index}, {"reason", "structural"}});
            } else {
                indexed("volume", " must be non-negative finite or NaN (unavailable)",
                        "volume_invalid");
            }
        } else {
            refuse("native bar failed structural validation",
                   RunFailureCode::chart_bars_rejected, {{"reason", "structural"}});
        }
        break;
    case NativeInputPreflightError::Unaligned:
        timestamped(" is not aligned to the configured calendar", "not_aligned");
        break;
    case NativeInputPreflightError::OffGridLabel:
        if (spec->slot_label_policy == NativeSlotLabelPolicy::Canonical) {
            refuse(
                "native confirmed bar timestamp is not a canonical slot label",
                RunFailureCode::chart_bars_rejected,
                {{"index", result.index}, {"field", "timestamp"},
                 {"reason", "not_canonical_slot"}});
        } else {
            timestamped(" is not a canonical slot label", "not_canonical_slot");
        }
        break;
    case NativeInputPreflightError::NotStrictlyIncreasing:
        timestamped(" must be strictly increasing", "not_increasing");
        break;
    case NativeInputPreflightError::OverlappingSlot:
        timestamped(" overlaps the previous input slot", "overlaps_previous_slot");
        break;
    case NativeInputPreflightError::InSessionGap: {
        const auto hours = native_calendar::parse_session(spec->session, spec->timezone);
        const auto at = bars[result.index].timestamp;
        const bool at_close = hours && native_calendar::in_session(*hours, at - 1)
            && !native_calendar::in_session(*hours, at);
        timestamped(at_close && !spec->closing_prints
                        ? " lies at the close itself. If the feed sends closing prints, set closing_prints in "
                          "the run's settings"
                        : warmup_gap_text(" follows an in-session gap", *spec, bars[result.index - 1].timestamp,
                                          at).c_str(), "in_session_gap");
        break;
    }
    case NativeInputPreflightError::CalendarFailure:
        refuse("native calendar parse failed during input preflight");
        break;
    case NativeInputPreflightError::TimestampDeltaOverflow:
        timestamped(" delta exceeds int64 range", "delta_overflow");
        break;
    case NativeInputPreflightError::None:
        break;
    }
    return false;
}

bool NativeExecutionConsumer::preflight_intrabar_path(NativeStrategyHost& engine) {
    const auto* spec = spec_ptr();
    if (!spec || spec->intrabar.is_none() || spec->intrabar.synthesized_path()) return true;
    const auto& lower = *spec->intrabar.lower();
    const auto* source = active_bar_views_.lower_path.get();
    const auto count = source ? active_bar_views_.lower_count : lower.bars.size();
    if (!intrabar_tf_ || count > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        present_refusal(engine, "native intrabar path timeframe or bar count is invalid",
                        RunFailureCode::run_options_rejected, {{"option", "intrabar_path"}});
        return false;
    }
    // preflight_native_inputs reads the calendar and tolerance facts alone, so
    // the copy it is handed is taken with the Ready spec's other-instrument
    // feeds swapped out (and back) rather than duplicated.
    NativeRunSpec path_spec = [&] {
        auto* ready = std::get_if<NativeReady>(&state_);
        if (ready == nullptr) return *spec;
        auto& input = requests_.instance_->shared_spec ? *requests_.instance_->shared_spec : ready->spec;
        struct Aside {
            std::vector<NativeInstrumentFeed>& home;
            std::vector<NativeInstrumentFeed> held;
            ~Aside() { home.swap(held); }
        } aside{input.instrument_feeds, {}};
        aside.home.swap(aside.held);
        return input;
    }();
    path_spec.input_tf = lower.tf;
    path_spec.script_tf = lower.tf;
    if (source != nullptr) {
        // Each batch repeats its predecessor's final row. Every structural,
        // calendar and adjacent-pair judgement is therefore the vector's.
        // The noexcept visitor transports exceptions back out of the walk.
        struct Chunks {
            const NativeRunSpec& spec;
            std::array<Bar, 256> buffer{};
            int used = 0;
            std::size_t seen = 0, expected;
            bool valid = true;
            std::exception_ptr exception;
            bool judge() noexcept {
                try {
                    valid = static_cast<bool>(preflight_native_inputs(
                        spec, used == 0 ? nullptr : buffer.data(), used, NativeInputPolicy::Batch));
                } catch (...) { exception = std::current_exception(); return false; }
                return valid;
            }
        } chunks{path_spec, {}, 0, 0, count, true, {}};
        const bool complete = source->for_each([](void* context, const Bar& bar) noexcept {
            auto& chunk = *static_cast<Chunks*>(context);
            if (chunk.seen == chunk.expected) return false;
            ++chunk.seen;
            chunk.buffer[static_cast<std::size_t>(chunk.used++)] = bar;
            if (chunk.used != static_cast<int>(chunk.buffer.size())) return true;
            if (!chunk.judge()) return false;
            chunk.buffer[0] = chunk.buffer.back();
            chunk.used = 1;
            return true;
        }, &chunks);
        if (chunks.exception) std::rethrow_exception(chunks.exception);
        if (chunks.valid && (!complete || chunks.seen != count))
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                          "lower source count and preflight walk disagree");
        if (chunks.valid) (void)chunks.judge();
        if (chunks.exception) std::rethrow_exception(chunks.exception);
        if (chunks.valid) return true;
        present_refusal(engine, "native intrabar path failed validation",
                        RunFailureCode::run_options_rejected, {{"option", "intrabar_path"}});
        return false;
    }
    const auto result = preflight_native_inputs(
        path_spec, lower.bars.empty() ? nullptr : lower.bars.data(),
        static_cast<int>(lower.bars.size()), NativeInputPolicy::Batch);
    if (result) {
        active_bar_views_.lower_count = count;
        return true;
    }
    std::string text = "native intrabar path failed validation";
    if (result.error == NativeInputPreflightError::StructuralInvalid)
        text = bar_refusal_text("native intrabar path bar", result.index,
                                lower.bars[static_cast<std::size_t>(result.index)], text.c_str());
    present_refusal(engine, text.c_str(),
                    RunFailureCode::run_options_rejected, {{"option", "intrabar_path"}});
    return false;
}

void NativeExecutionConsumer::exhaust_ordinals() {
    // An exhausted counter is an engine invariant (run-failure codes).
    throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                     "native timeline ordinal exhausted");
}

void NativeExecutionConsumer::raise_floor(int64_t t) {
    if (!has_floor_ || t > decision_floor_ms_) {
        decision_floor_ms_ = t;
        has_floor_ = true;
    }
}

NativeCoordinate NativeExecutionConsumer::coordinate_from(
        const native_calendar::NativeInterval& interval,
        int script_index, int input_index, int64_t effective,
        NativePriceProvenance provenance,
        NativePathPhase phase) const {
    NativeCoordinate c;
    c.interval_index = script_index;
    c.input_interval_index = input_index;
    c.open_ms = interval.open_ms;
    c.eligible_open_ms = interval.eligible_open_ms;
    c.last_traded_close_ms = interval.last_traded_close_ms;
    c.next_period_open_ms = interval.next_period_open_ms;
    c.next_input_open_ms = interval.next_input_open_ms;
    c.effective_time_ms = effective;
    c.source_price_time_ms = effective;
    c.provenance = provenance;
    c.path_phase = phase;
    return c;
}

int NativeExecutionConsumer::script_index_for_input(
        const native_calendar::NativeInterval& interval) const noexcept {
    const auto script = script_interval_at(interval.open_ms);
    if (script && script_.has_data && script_.key == script->open_ms)
        return script_.script_index;
    // A new input slot can still map to the chart slot just sealed. Only
    // the seal advances next_script_index_; the print cannot advance it again.
    if (script && !script_.has_data && next_script_index_ > 0 && last_accepted_input_
        && !partial_has_) {
        const auto previous = script_interval_at(last_accepted_input_->open_ms);
        if (previous && previous->open_ms == script->open_ms) return next_script_index_ - 1;
    }
    return next_script_index_;
}

void NativeExecutionConsumer::record_driver(const NativeDriverPoint& point) {
    // Every driver point is a point the journal window may close at under the
    // stress switch (set_retire_every_point); by default it closes at
    // script-bar boundaries only.
    if (retire_every_point_) retire_journal();
    // A synchronous current execution has its own cursor (sometimes at the
    // decision floor ahead of this path point), so it is no point of the path.
    if (point.coordinate.provenance != NativePriceProvenance::CurrentExecution
        && driver_mark_count_ < 2) ++driver_mark_count_;
    last_driver_ordinal_ = point.coordinate.ordinal;
    // The driver log is an owning readback surface (native_events), kept only
    // under NativeEventRetention::Full; since v19 no hash folds it.
    if (retention() == NativeEventRetention::Full) {
        requests_.instance_->windows->drivers.prepare(driver_log_, requests_.instance_->policy.event_cache_bytes);
        driver_log_.push_back(point);
        requests_.instance_->peaks.drivers.observe(driver_log_.size(), sizeof(NativeDriverPoint));
    }
    else ++dropped_drivers_;
}

void NativeExecutionConsumer::reserve_driver_log(std::size_t expected_points) {
    // The driver log alone. The command history is sized by pump_batch from
    // what the batch records; a reservation made here before begin_ready
    // never reached a run anyway, since begin_ready resets the request core.
    // A run that keeps no driver points reserves none.
    if (retention() != NativeEventRetention::Full) return;
    if (expected_points > driver_log_.max_size()) {
        throw std::length_error("native driver-log capacity exhausted");
    }
    if (detail::StoreMemory::current() && detail::StoreMemory::current()->limited()) return;
    expected_points = std::min(expected_points,
        detail::NativeRowPrefix::tail_bytes(requests_.instance_->configured.event_cache_bytes)
            / sizeof(NativeDriverPoint));
    if (expected_points > driver_log_.capacity()) driver_log_.reserve(expected_points);
}

NativeEventRetention NativeExecutionConsumer::retention() const noexcept {
    if (retention_override_) return *retention_override_;
    const auto* spec = spec_ptr();
    return spec ? spec->event_retention : NativeEventRetention::Window;
}

// Close the window at each script bar (each driver point under stress), up to
// the host's acknowledgement, or everything for a callback-only host. An order
// reader keeps every row above its own mark. Queued applied notifications,
// including the current one, pin their causes; the core also pins live
// deferred chains. Event and group-receipt folds run at commit, before this
// retires either journal rows or their group-effect keys.
void NativeExecutionConsumer::retire_journal() noexcept {
    if (retention() != NativeEventRetention::Window || failed()) return;
    auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    // Mostly nobody reads back and nothing waits to be told: every row goes, if there is one.
    if (!events_acknowledged_ && applied_notifications_.empty()
        && !(windows && (windows->notifications.count || windows->order_reader.in_use()))) {
        if (const auto gone = requests_.retire_history(std::numeric_limits<uint64_t>::max())) {
            order_action::count_work(&order_action::TradeWork::windows_closed);
            dropped_commands_ += gone;
        }
        assert(group_receipts_.count == requests_.group_effect_receipt_count());
        return;
    }
    // Nothing was written since the window last closed: only an order reader's mark can move.
    if (requests_.history_base() == requests_.history_end()
        && !(windows && windows->order_reader.acknowledged)) return;
    order_action::count_work(&order_action::TradeWork::windows_closed);
    retire_read_journal();
}

// The same up to the first row that a reader or a notification still needs.
void NativeExecutionConsumer::retire_read_journal() noexcept {
    auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    uint64_t through = events_acknowledged_ ? acknowledged_through_
                                            : std::numeric_limits<uint64_t>::max();
    if (windows && windows->notifications.count) {
        const auto earliest = windows->first_notification;
        if (!earliest) return;
        through = std::min(through, earliest - 1);
    }
    for (const auto& notification : applied_notifications_) {
        if (notification.ordinal == 0) return;
        through = std::min(through, notification.ordinal - 1);
    }
    // Without an order reader, only the journal's own readers pin its rows.
    if (windows) {
        auto& reader = windows->order_reader;
        if (reader.acknowledged) {
            // The host may have read further. Every row above the order reader's
            // mark stays, and so do the rows that a waiting placement precedes.
            reader.retired = *reader.acknowledged;
            through = std::min(through, reader.retired);
            if (!reader.pending.empty())
                through = std::min(through, reader.pending.front().call.acceptance_ordinal - 1);
        }
        // Nothing more can go before the next acknowledgement. The walk below would
        // read all rows since the last one again, at every bar.
        if (through <= requests_.retired_through()) return;
        // A moved receipt and the commands it passed share one journal span.
        // Keep that span until the last of those commands has been read.
        try {
            detail::OrderReadback::Cursor cursor(reader);
            reader.rewind(through, cursor);
        } catch (...) {
            requests_.carry_live_read_failure(std::current_exception());
            return;
        }
    }
    const std::size_t retired = requests_.retire_history(through);
    if (windows) {
        try {
            windows->order_reader.retire(requests_.retired_through());
        } catch (...) {
            requests_.carry_live_read_failure(std::current_exception());
        }
    }
    // A host that has acknowledged retires only what it acknowledged; before
    // any acknowledgement every retired command leaves unread.
    if (!events_acknowledged_) dropped_commands_ += retired;
#ifndef NDEBUG
    if (group_receipts_.count != requests_.group_effect_receipt_count()) std::abort();
#endif
}

void NativeExecutionConsumer::observe_halt(
        NativeStrategyHost& engine, const NativeDriverPoint& point) const {
    if (declares(HostHook::Halt))
        engine.observe_native_halt(point.raw_price, decision_rate(fx_time(point.coordinate)));
}

void NativeExecutionConsumer::apply_excursion(
        NativeStrategyHost& engine, double price, Mark kind) {
    auto& lots = engine.pyramid_entries_;
    const bool looks = kind == Mark::Look;
    if (lots.empty() || (looks && lots.has_seen(price, price))) return;
    // The price of a fill counts as it is.
    const auto step = looks ? engine.mark_step() : detail::MarkStep{};
    const double mark = step.mark(price);
    if (!std::isfinite(mark)) return;
    orders_->see(mark);
    // RULING A48: a host that declared ownership of per-lot excursion
    // accounting samples its own lots, so the kernel keeps no excursion
    // model for this run — neither at a matched trigger price nor at any
    // point of the delivered path.
    if (engine.lot_excursion_hook_) return;
    const bool is_long = engine.position_side_ == PositionSide::LONG;
    if (looks) lots.look(price, price, step, is_long);
    else lots.look_at_fill(price, is_long, lots.size() - (kind == Mark::OpeningFill ? 1 : 0));
}

// The looks at the lowest and the highest price of a way in one. The account has
// valued these prices, so they are finite.
void NativeExecutionConsumer::apply_way_excursion(
        NativeStrategyHost& engine, double low, double high) {
    auto& lots = engine.pyramid_entries_;
    if (lots.empty() || lots.has_seen(low, high)) return;
    const auto step = engine.mark_step();
    // The position is at its best at one of the two.
    const auto& held = orders_->balances().lots;
    if (!held.empty())
        orders_->see(step.mark(held.front().side() == order_machine::Side::Buy ? high : low));
    if (!engine.lot_excursion_hook_)
        lots.look(low, high, step, engine.position_side_ == PositionSide::LONG);
}

native_order::DriverEligibilityClass NativeExecutionConsumer::classify_driver(
        const NativeDriverPoint& point, bool continuous) const noexcept {
    using Class = native_order::DriverEligibilityClass;
    switch (point.coordinate.provenance) {
    case NativePriceProvenance::CurrentExecution:
        return Class::CurrentExecution;
    case NativePriceProvenance::ObservedPrint:
        return Class::ObservedPrint;
    case NativePriceProvenance::CarriedOpen:
        return Class::CarriedOpen;
    case NativePriceProvenance::AfterCalculationClose:
        // The emitted print is a full second round on either input clock.
        // The journal must accept the machine's priced turns as well as markets.
        return Class::TickAfterCalculation;
    case NativePriceProvenance::ModeledOHLCOpen:
        return Class::ConfirmedOpen;
    case NativePriceProvenance::Confirmed:
        return continuous ? Class::ConfirmedExcursion : Class::ConfirmedOpen;
    case NativePriceProvenance::ModeledOHLCClose:
        return Class::ConfirmedExcursion;
    case NativePriceProvenance::PartialFinalized:
    case NativePriceProvenance::Calculation:
        break; // the driver emits AfterCalculationClose for a closing round
    }
    return static_cast<Class>(255); // unknown is never an observed print
}

native_order::MatchCursor NativeExecutionConsumer::make_cursor(
        const NativeDriverPoint& point, double t) const noexcept {
    return {point.coordinate, t};
}

native_order::PositionIdentity NativeExecutionConsumer::read_position(
        const NativeStrategyHost& engine) const {
    if (engine.position_side_ == PositionSide::FLAT || engine.pyramid_entries_.empty()
        || engine.position_cycle_seq_ <= 0) {
        return native_order::PositionFlat{};
    }
    const native_order::Side side = engine.position_side_ == PositionSide::SHORT
        ? native_order::Side::Short : native_order::Side::Long;
    return native_order::PositionNonflat{engine.position_cycle_seq_, side};
}

// The lots a close takes, in the order they stand on the book. The queue
// says which, by their places in the host's list, which has their sizes. A
// take can answer, and false ends the walk.
template<class Take>
void NativeExecutionConsumer::each_held(const NativeStrategyHost& engine,
        const order_machine::Scope& takes, Take take) const {
    const auto& lots = engine.pyramid_entries_.raw();
    orders_->queue().each_held(takes, lots.size(), [&](std::size_t place) {
        if constexpr (std::is_void_v<decltype(take(lots[place]))>) {
            take(lots[place]);
            return true;
        } else {
            return take(lots[place]);
        }
    });
}

// The openings of those lots, ascending, each once.
std::vector<std::uint64_t> NativeExecutionConsumer::held_openings(const NativeStrategyHost& engine,
        const order_machine::Scope& takes, int64_t cycle) const {
    std::vector<std::uint64_t> held;
    if (cycle != engine.position_cycle_seq_) return held;
    if (takes.set) held.reserve(std::min(takes.set->numbers.size(), engine.pyramid_entries_.size()));
    each_held(engine, takes, [&](const PyramidEntry& lot) { held.push_back(lot.entry_incarnation); });
    std::sort(held.begin(), held.end());
    held.erase(std::unique(held.begin(), held.end()), held.end());
    return held;
}

[[gnu::always_inline]] inline
native_order::ExecutionScope NativeExecutionConsumer::receipt_scope(const NativeStrategyHost& engine,
        const native_order::LiveRequest& live, const order_machine::Scope& takes) const {
    if (const auto* one = std::get_if<native_order::OpeningClose>(&live.authority))
        return execution::OpeningExposure{one->opening.incarnation, one->cycle};
    const auto* list = std::get_if<native_order::OpeningsClose>(&live.authority);
    if (!list && !std::holds_alternative<native_order::CohortClose>(live.authority))
        return execution::Book{};
    // A roster belongs to no holding: it closes what it holds now.
    const auto cycle = list ? list->cycle : engine.position_cycle_seq_;
    return native_order::SelectedExposure{cycle, held_openings(engine, takes, cycle)};
}

// Is this opening held? The journal compares the cycle that the program names.
native_order::OpeningObservation NativeExecutionConsumer::read_opening(
        const NativeStrategyHost& engine, const native_order::RequestHandle& opening,
        int64_t cycle) const {
    return {opening, cycle, read_position(engine),
            opening.run == requests_.identity() && orders_->holds_lot(opening.incarnation)};
}

// The openings that a request names, each looked up as the command core reads it.
// The core may reread a member while validating and freezing the selection.
// This view belongs to that call, including nested calls; it never becomes
// part of the accepted definition or a match target.
class NativeExecutionConsumer::CommandOpeningObservations final
        : public native_order::OpeningObservationReadback {
public:
    [[gnu::always_inline]] CommandOpeningObservations(
            const NativeExecutionConsumer& consumer, const NativeStrategyHost& engine,
            const native_order::Request& request)
        : consumer_(consumer), engine_(engine),
          bind_(std::get_if<native_order::BindOpenings>(&request.owner)) {}

    std::uint64_t count() const noexcept override {
        return native_order::opening_count(bind_->openings, bind_->external_openings.get());
    }
    detail::ScratchStatus observation_at(std::uint64_t i, native_order::OpeningObservation& out)
            const noexcept override {
        native_order::RequestHandle handle;
        const auto status = native_order::opening_at(
            bind_->openings, bind_->external_openings.get(), i, handle);
        if (status == detail::ScratchStatus::ok)
            out = consumer_.read_opening(engine_, handle, bind_->cycle);
        return status;
    }
private:
    const NativeExecutionConsumer& consumer_;
    const NativeStrategyHost& engine_;
    const native_order::BindOpenings* bind_;
};

// Does a close with this owner take lots of the holding there is now?
static bool closes_present_holding(const native_order::Owner& owner, int64_t cycle) {
    if (const auto* one = std::get_if<native_order::BindOpening>(&owner)) return one->cycle == cycle;
    if (const auto* list = std::get_if<native_order::BindOpenings>(&owner)) return list->cycle == cycle;
    return std::holds_alternative<native_order::Independent>(owner);
}

std::optional<double> NativeExecutionConsumer::bought_units(const native_order::Sized& size, double price,
        double& asked, ExecutionBooks* books, std::uint64_t replaced) const {
    auto units = orders_->account().units_for(NativeOrderLink::budget(size, *spec_ptr()), price, &asked);
    if (!units) return units;
    make_room(*units, books, replaced);
    if (orders_->book_unit() != order_action::quantity_unit) units = orders_->book_size(*units).units;
    return *units > 0.0 ? units : std::nullopt;
}

// The size as asked for, when its count is not all of it. Otherwise 0. With a declared
// step an order has the number it named, and a size from money or a share its whole steps.
[[gnu::always_inline]] inline double NativeExecutionConsumer::asked_size(double units) const {
    // A close of everything names no size, and the last one counted stays at hand.
    if (units == 0.0 || requests_.instance_->quantity_step) return 0.0;
    const double size = std::abs(units);
    const auto count = orders_->book_size(size).steps;
    return count && *count && orders_->uncounted(size, *count) != 0.0 ? size : 0.0;
}

// Can this order end among the lots of the other side where their counts alone
// would not end it? From 16,777,216 units on four last bits are more than one
// unit of the count, and a declared tolerance can be. Below that a program's own sum
// of several lots can stand a unit beside them, as each addition rounds. Such a sum is more
// than the oldest lot, so an order for no more than that one goes by its count.
[[gnu::always_inline]] inline bool NativeExecutionConsumer::beyond_counts(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live) const {
    const auto* left = std::get_if<native_order::RemainingUnits>(&live.remaining);
    const auto& lots = engine.pyramid_entries_.raw();
    const auto long_sum = [&](double units) {
        return lots.size() > 1 && units > lots.front().qty
            && units * static_cast<double>(lots.size() + 1) >= 0x1p25;
    };
    return live.asked_units != 0.0 || engine.native_quantity_tolerance_ > 0
        || (left && (left->q >= 0x1p24 || long_sum(left->q)))
        || (uneven_lots_ && std::any_of(lots.begin(), lots.end(),
                                        [](const auto& lot) { return lot.uncounted != 0.0; }));
}

[[gnu::always_inline]] inline std::int64_t NativeExecutionConsumer::call_time(bool rests) const {
    const auto floor = decision_floor();
    if (!current_frame_) return floor;
    const auto& at = current_frame_->point.decision.coordinate;
    const auto time = at.effective_time_ms;
    // A decision at a modeled halt can trade in its second round,
    // even when the input has already supplied the entire bar.
    if (callback_phase_ == CallbackPhase::PreOpen
        || (at.path_phase != NativePathPhase::None
            && current_frame_->point.quote_kind == NativeCurrentQuoteKind::MarketDecision)) return time;
    if (callback_phase_ != CallbackPhase::Applied) return floor;
    // A price placed by a fill works on the remaining path, including
    // the first leg out of the open, and so does a market request in a run
    // that trades it there. Any other one still observes the floor already
    // reached by the input.
    const bool remaining_leg = at.path_phase != NativePathPhase::None && rests;
    const bool bucket_open = aggregates_input()
        && at.provenance == NativePriceProvenance::ModeledOHLCOpen
        && at.path_phase == NativePathPhase::Open
        && at.completion == NativeCompletionKind::Confirmed
        && floor <= at.next_period_open_ms;
    return time >= floor || bucket_open || remaining_leg ? time : floor;
}

[[gnu::always_inline]] inline native_order::CommandContext NativeExecutionConsumer::call_moment(
        native_order::CommandSurface surface, bool rests) const {
    native_order::CommandContext ctx;
    ctx.surface = surface;
    const auto [time, bar] = current_decision();
    ctx.decision_time_ms = call_time(rests);
    ctx.decision_bar_index = bar;
    if (current_frame_) ctx.decision_event_time_ms = time;
    return ctx;
}

native_order::CommandContext NativeExecutionConsumer::make_command_context(
        const NativeStrategyHost& engine, const native_order::Request& request,
        native_order::CommandSurface surface, CommandOpeningObservations& external,
        std::optional<NativeOrderLink::Quote>& quoted, std::uint64_t replaced) const {
    const auto* const spec = spec_ptr();
    auto ctx = call_moment(surface, !std::holds_alternative<native_order::Market>(request.trigger)
                                        || (spec && spec->order_rules.market_trades_on_the_way));
    if (spec) {
        // A signal fixes the price independently of the conversion time.
        const auto* native_sized = std::get_if<native_order::Sized>(&request.intent);
        double units = 0.0, price = 0.0;
        double asked = 0.0;  // before its cut to whole units
        if (native_sized && requests_.valid_size_basis(native_sized->basis)) {
            if (const auto point = current_execution_point()) {
                price = sizing_point_price(*spec, *native_sized, point->price);
                if (native_sized->price != native_order::SizePrice::Resolved) {
                    ctx.sizing_price = price;
                }
                if (native_sized->time == native_order::SizeTime::AtAcceptance) {
                    orders_->rate(decision_rate(fx_time(point->decision.coordinate)));
                    // Money that buys no step is no refusal. The order ends at
                    // its fill, unless the host gives units there.
                    ctx.sizing_units = bought_units(*native_sized, price, asked, nullptr, replaced);
                    const double amount = ctx.sizing_units.value_or(0.0);
                    units = native_sized->side == native_order::Side::Long ? amount : -amount;
                }
            }
        } else if (const auto* flow = std::get_if<native_order::Transact>(&request.intent)) {
            units = flow->signed_units;
        } else if (const auto* target = std::get_if<native_order::ReverseTo>(&request.intent)) {
            units = target->signed_units;
        }
        if (!native_sized) asked = units;

        if (const auto* reduce = std::get_if<native_order::Reduce>(&request.intent)) {
            if (const auto* explicit_size = std::get_if<native_order::ExplicitUnits>(&reduce->size))
                asked = explicit_size->units;
            // A ScopeBasis::AtAcceptance fraction freezes the exposure of the
            // scope it is about to bind to, measured exactly as the candidate
            // would measure it.
            const auto* fraction = std::get_if<native_order::ScopeFraction>(&reduce->size);
            if (fraction && fraction->basis == native_order::ScopeBasis::AtAcceptance) {
                if (const auto takes = NativeOrderLink::scope(request))
                    ctx.sizing_scope = placement_scope_units(engine, *takes);
            }
        }
        if (native_order::has_explicit_units(request.intent)) {
            const bool closes = native_matching::closes_only(request);
            make_room(closes ? 0.0 : std::abs(asked), nullptr, replaced);
            // An order for a size between two steps is refused, unless it closes up to the end of a lot.
            // Without a declared step it can also name more than there is to close.
            const auto whole = orders_->named_units(asked, spec->quantity_grid, closes);
            ctx.sizing_units = whole.value_or(asked);
            bool fits = whole.has_value();
            if (!fits && std::holds_alternative<native_order::Reduce>(request.intent)
                && closes_present_holding(request.owner, engine.position_cycle_seq_)) {
                const auto takes = NativeOrderLink::scope(request);
                fits = takes && scope_boundary_units(engine, *takes, asked, !spec->quantity_grid);
            }
            if (!fits) {
                ctx.sizing_admissible = false;
                ctx.sizing_refusal = native_order::RequestRejectReason::OffGrid;
            }
        }
        // A size that is its own count names nothing beyond it.
        if (!native_order::has_explicit_units(request.intent) || ctx.sizing_units != asked)
            ctx.asked_units = asked_size(asked);
        if (ctx.sizing_admissible && std::holds_alternative<native_order::Independent>(request.owner)
            && std::isfinite(units) && units != 0.0 && NativeOrderLink::can_quote(request.trigger)) {
            // Money that is asked here goes by the rate here. A frozen size has set it already.
            const auto point = spec->order_rules.money_at_call && !native_sized
                ? current_execution_point() : std::nullopt;
            if (point) orders_->rate(decision_rate(fx_time(point->decision.coordinate)));
            // Explicit orders are quoted before the journal stages them. The quote is made
            // where the placement reads it.
            struct Quoted {
                const NativeOrderLink& link;
                const native_order::Request& request;
                double units;
                operator NativeOrderLink::Quote() const { return link.quote(request, units); }
            };
            quoted.emplace(Quoted{*orders_, request, units});
            using Why = order_machine::Outcome::Why;
            ctx.sizing_admissible = quoted->steps > 0 || (native_sized && quoted->why == Why::NoUnits);
            if (quoted->why == Why::UnrepresentableQuantity)
                ctx.sizing_refusal = native_order::RequestRejectReason::InvalidQuantity;
        }
        // A size frozen here has to fit here, at the price it was worked out at, and again
        // at its fill. The host is asked at the fill alone.
        if (ctx.sizing_admissible && native_sized && ctx.sizing_units
            && NativeOrderLink::can_quote(request.trigger))
            ctx.sizing_admissible = orders_->fits_at_call(request, units, price,
                                                          quoted ? quoted->highest : std::nullopt);
        ctx.sizing_admissible = ctx.sizing_admissible && calls_have_units();
        ctx.price_tick = spec->price_tick;
    }
    if (const auto* bind = std::get_if<native_order::BindOpening>(&request.owner)) {
        ctx.opening = read_opening(engine, bind->opening, bind->cycle);
    } else if (std::holds_alternative<native_order::BindOpenings>(request.owner)) {
        ctx.external_openings = &external;
    } else if (const auto* wait = std::get_if<native_order::WaitForApplied>(&request.owner)) {
        ctx.parent_stands = wait->parent.run == requests_.identity()
            && orders_->stands(wait->parent.incarnation);
    }
    return ctx;
}

// Every look and every fill asks for it, and most runs have one rate from end to end.
inline double NativeExecutionConsumer::decision_rate(std::int64_t at) const {
    if (!downcast_host_) throw std::logic_error("missing native rate provider");
    return downcast_host_->account_currency_fx_at(at);
}

bool NativeExecutionConsumer::submit_account_order(
        NativeStrategyHost& engine, const native_order::Request& request, const NativeCoordinate& at,
        native_order::RequestHandle& handle, native_order::RequestOrigin origin) {
    native_order::CommandContext ctx;
    ctx.decision_time_ms = at.effective_time_ms;
    ctx.decision_bar_index = at.interval_index;
    // The account has counted its own order in whole steps, also where a double
    // can no longer prove that. The order stays that count.
    if (const auto* units = native_matching::named_units(request.intent))
        ctx.sizing_units = order_machine::counted_size(std::abs(*units), orders_->book_unit()).units;
    ctx.surface = native_order::CommandSurface::General;
    native_order::CommandInstalled<native_order::SubmitResult> ok;
    try {
        ok = requests_.apply_submit(request, ctx, engine.next_order_incarnation_,
                                    next_timeline_ordinal_, origin);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement});
        render_exception(engine, e);
        return false;
    }
    note_install(ok.events);
    if (ok.result.status != native_order::SubmitStatus::Accepted || !ok.result.handle) {
        return false;
    }
    ++engine.next_order_incarnation_;
    handle = *ok.result.handle;
    return true;
}

NativeHostState* NativeExecutionConsumer::host_state() const noexcept {
    return host_state_.get();
}

NativeHostState* NativeExecutionConsumer::adopt_host_state(std::unique_ptr<NativeHostState> state) noexcept {
    host_state_ = std::move(state);
    return host_state_.get();
}

bool NativeExecutionConsumer::look_at_point(NativeStrategyHost& engine, const NativeDriverPoint* halt) {
    if (!orders_ || failed()) return false;
    // A limit that is reached here closes what is held ahead of a margin call.
    if (risk_limits() && (halt || !orders_->looks_at_halts())
        && (limits().asks_prices() || !limits().due().empty())
        && look_at_limits(engine, halt, true)) notify_applied(engine);
    if (failed()) return false;
    // Behind a live price the walk has looked where the account's orders wait (Run::print). Two
    // looks at one price would send two margin calls.
    if (halt && live_price(halt->coordinate) && orders_->closes_wait()) return false;
    const auto* fill = halt ? nullptr : &applied_notifications_.back();
    const double price = halt ? halt->raw_price : fill->price();
    orders_->rate(decision_rate(fx_time(halt ? halt->coordinate : fill->coordinate())));
    // A call trades at the place of that price: the halt, or where the last fill traded.
    const auto place = [&] {
        const bool way_end = halt && halt->excursion && halt->coordinate.path_phase > NativePathPhase::Open;
        return halt ? make_cursor(*halt, way_end ? 1.0 : 0.0)
            : std::get<native_order::ExecutionAppliedEvent>(
                  requests_.history_at(applied_notifications_.back().history_index)).cursor;
    };
    const bool at_halt = halt != nullptr;
    const auto ask = [&](const native_order::Request& sale) { return terms_of_call(engine, place(), price, sale); };
    // A sale that is due brings the first unit back (Machine::call_here), see look_for_room.
    if (rarely(orders_->book_unit() != order_action::quantity_unit)) finish_script_hash();
    const auto call = listens(engine, HostHook::Terms) ? orders_->look_at(price, at_halt, ask)
                                                       : orders_->look_at(price, at_halt);
    if (!call) return false;
    // The program hears of the sale like of any other fill.
    if (trade_call(engine, place(), price, *call)) notify_applied(engine);
    return true;
}

std::optional<bool> NativeExecutionConsumer::trade_waiting(
        NativeStrategyHost& engine, const NativeDriverPoint& point, double price) {
    const auto order = orders_->waiting_order();
    if (!order) return std::nullopt;
    const bool again = trade_call(engine, make_cursor(point, 0.0), price, *order);
    notify_applied(engine);
    check_turn(engine);
    return again;
}

void NativeExecutionConsumer::trade_behind_calculation(
        NativeStrategyHost& engine, const NativeDriverPoint& point) {
    if (!failed() && trade_waiting(engine, point, point.raw_price)) finish_fill_print(engine);
}

void NativeExecutionConsumer::look_behind_calculation(
        NativeStrategyHost& engine, const NativeDriverPoint& round) {
    // What is missing behind that turn waits for the round of the orders on the close, or for the
    // next opening.
    if (trade_waiting(engine, round, round.raw_price).value_or(true)) finish_fill_print(engine, nullptr, &round);
}

bool NativeExecutionConsumer::end_live_bar(
        NativeStrategyHost& engine, const NativeCoordinate& calculation, double price) {
    // Where none waits, the account has looked at this price already.
    if (!orders_->closes_wait() || !orders_->machine_.has_waiting_call()) return true;
    NativeDriverPoint end{calculation, price, std::nullopt, true};
    end.coordinate.ordinal = last_driver_ordinal_; // the last trade's, whose price this is
    end.coordinate.effective_time_ms = std::max(calculation.effective_time_ms, decision_floor());
    end.coordinate.provenance = NativePriceProvenance::ObservedPrint;
    open_point_epoch();
    orders_->rate(decision_rate(fx_time(end.coordinate)));
    trade_waiting(engine, end, price);
    orders_->machine_.look(price);
    finish_fill_print(engine, nullptr, &end);
    return !failed();
}

// The program's own names go on the order. The notice keeps the numbered one.
native_order::Request NativeExecutionConsumer::named_sale(native_order::Request sale) const {
    const auto& margin = *spec_ptr()->margin;
    if (!margin.liquidation_label.empty()) sale.label = margin.liquidation_label;
    if (!margin.liquidation_comment.empty()) sale.comment = margin.liquidation_comment;
    return sale;
}

auto NativeExecutionConsumer::send_account_order(
        NativeStrategyHost& engine, const native_order::Request& request, const native_order::MatchCursor& at,
        double price, native_order::RequestOrigin origin) -> SentOrder {
    SentOrder order;
    if (!submit_account_order(engine, request, at.point, order.handle, origin))
        throw coded<std::runtime_error>(recorded_cause(engine), "account order receipt refused");
    order.point.coordinate = at.point;
    order.point.coordinate.ordinal = take_ordinal(engine);
    order.point.raw_price = price;
    order.point.matching = true;
    record_driver(order.point);
    order.eval.cursor = make_cursor(order.point, at.t);
    order.eval.driver_class = classify_driver(order.point, at.point.path_phase > NativePathPhase::Open);
    return order;
}

bool NativeExecutionConsumer::trade_call(NativeStrategyHost& engine, const native_order::MatchCursor& at,
                                         double price, const NativeOrderLink::AccountOrder& sale) {
    const bool margin = sale.origin == native_order::RequestOrigin::KernelLiquidation;
    auto order = send_account_order(engine, margin ? named_sale(sale.request) : sale.request, at, price,
                                    sale.origin);
    const auto row = trade_at_once(engine, order.handle, order.point, order.eval,
        native_order::NativeCandidatePriceKind::PointPrice, NativeCurrentPriceRule::AsPresented, &sale);
    if (row == no_row) return false;
    const auto& end = requests_.history_at(row);
    const bool traded = std::holds_alternative<native_order::ExecutionAppliedEvent>(end);
    const auto* refused = std::get_if<native_order::MatchRejectedEvent>(&end);
    const bool too_dear = refused && refused->reason == native_order::MatchRejectReason::InitialMargin;
    return traded || too_dear;
}

std::optional<std::size_t> NativeExecutionConsumer::record_margin_call(
        NativeStrategyHost& engine, const native_order::DefinitionRef& sale,
        const native_order::EventId& applied, const native_order::MatchCursor& cursor,
        native_order::MarginCallEvent event) {
    event.definition = sale;
    event.applied = applied;
    event.cursor = cursor;
    event.side = event.position_before < 0.0 ? native_order::Side::Short : native_order::Side::Long;
    event.mark = event.fill_price;
    event.bar_time_ms = cursor.point.open_ms;
    const std::size_t index = requests_.history_end();
    const CoreStep step = requests_.apply_margin_call(event, next_timeline_ordinal_);
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return std::nullopt;
    }
    if (!settle_step(engine, step)) return std::nullopt;
    return index;
}

std::optional<std::size_t> NativeExecutionConsumer::record_margin_sale(
        NativeStrategyHost& engine, const native_order::DefinitionRef& sale,
        const native_order::EventId& applied, const native_order::MatchCursor& cursor,
        const order_machine::Deal& fill, double units, double price, double equity,
        double position_before, double position_after) {
    native_order::MarginCallEvent event;
    event.id = orders_->margin_call_name();
    event.fill_price = price;
    event.units = units;
    event.position_before = position_before;
    event.position_after = position_after;
    event.ticket = fill.place;
    // The account behind the sale, at the price of the sale.
    event.equity = equity;
    event.required = orders_->account().required(price);
    event.liquidation_price = orders_->liquidation_price().value_or(0.0);
    return record_margin_call(engine, sale, applied, cursor, std::move(event));
}

namespace {
// A missing calendar answer supplies neither session facts nor a day
// boundary. Resource failures must reach the run in either lookup.
template<class Lookup>
auto calendar_answer(Lookup lookup) -> decltype(lookup()) {
    try {
        return lookup();
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::length_error& error) {
        // Calendar strings and spans exhausting their capacity are resource
        // failures, not an instant the calendar cannot key.
        throw coded<std::length_error>(RunFailureCode::out_of_memory, {}, error);
    } catch (const std::system_error& error) {
        if (error.code() == std::errc::not_enough_memory
            || error.code() == std::errc::resource_unavailable_try_again) {
            throw coded<std::system_error>(RunFailureCode::out_of_memory, {}, error);
        }
        return {};
    } catch (...) {
        return {};
    }
}
} // namespace

std::optional<std::int64_t> NativeExecutionConsumer::risk_day(
        std::int64_t timestamp_ms, std::int64_t* until) const {
    const auto* risk = risk_limits();
    if (!risk) return std::nullopt;
    const bool civil = risk->day_basis == NativeRiskDay::CalendarDayInTimezone;
    if (civil && !risk_day_calendar_) return std::nullopt;
    const auto& calendar = civil ? *risk_day_calendar_ : calendar_;
    return calendar_answer([&]() -> std::optional<std::int64_t> {
        const auto at = day_label_origin(timestamp_ms);
        const auto day = !civil && calendar_memo_.has_own_hours()
            ? native_calendar::session_day_at(calendar, at, calendar_memo_)
            : native_calendar::session_day_at(calendar, at);
        if (!day) return std::nullopt;
        // The day's hours keep its date. A moment outside them can have another behind a
        // clock change, and a bar labelled by its feed is looked up by that label.
        if (until && day_labels_.empty() && day->holds(at)) {
            for (const auto& [open, close] : day->spans)
                if (open <= at && at < close) *until = std::min(close, day->next_origin_ms);
        }
        return day->ordinal;
    });
}

void NativeExecutionConsumer::fail_preparation(
        NativeStrategyHost& engine, const native_order::PreparationError& error,
        NativeFailureOperation operation) {
    NativeFailureCode code = NativeFailureCode::Contract;
    switch (error.code) {
    case native_order::CoreFailure::NonrepresentableQuantity:
    case native_order::CoreFailure::UnrepresentableReservation:
    case native_order::CoreFailure::InvalidProposal:
    case native_order::CoreFailure::InvalidScope:
        code = NativeFailureCode::SettlementFailure;
        break;
    case native_order::CoreFailure::MissingObservation:
    case native_order::CoreFailure::ObservationMismatch:
        code = NativeFailureCode::SettlementFailure;
        break;
    default:
        code = NativeFailureCode::Contract;
        break;
    }
    NativeFailure failure{code, operation, error.cause.ordinal,
                          static_cast<uint32_t>(error.code)};
    failure.context = native_failure_context_in_run(
            requests_.identity(), &error.cause, &error.target, nullptr);
    fail(engine, failure);
    render(engine, "native working-request preparation failed");
}

void NativeExecutionConsumer::catch_up_timeline() noexcept {
    // The core's last committed ordinal, which a retired journal prefix does
    // not move (0 before the first commit, which catches nothing up).
    const uint64_t last = requests_.last_ordinal();
    if (last >= next_timeline_ordinal_) next_timeline_ordinal_ = last + 1;
}

bool NativeExecutionConsumer::install_result(NativeStrategyHost& engine,
        const native_order::InstallResult& result, NativeFailureOperation operation, uint64_t ordinal) {
    if (const auto* err = std::get_if<native_order::InstallError>(&result)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, operation, ordinal,
                                   static_cast<uint32_t>(*err)});
        render(engine, "native mutation install failed");
        return false;
    }
    note_install(std::get<native_order::Installed>(result).events);
    return true;
}

template<class... Events>
bool NativeExecutionConsumer::install_events(NativeStrategyHost& engine, uint64_t ordinal,
                                              Events&&... events) {
    // A store can refuse the transaction at begin, put or commit.
    // Report it only after the batch has rolled back. Keep identity,
    // journal position and epoch errors as preparation exceptions.
    try {
        native_order::WorkingRequestCore::EventBatch batch(requests_, sizeof...(events));
        (batch.push(std::forward<Events>(events)), ...);
        note_install(batch.publish());
        return true;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::length_error&) {
        throw;
    } catch (const std::logic_error&) {
        return install_result(engine, native_order::InstallError::StalePreparation,
                              NativeFailureOperation::Settlement, ordinal);
    } catch (const detail::ScratchIoError&) {
        return install_result(engine, native_order::InstallError::StalePreparation,
                              NativeFailureOperation::Settlement, ordinal);
    }
}

[[gnu::always_inline]] inline bool NativeExecutionConsumer::apply_execution(
        NativeStrategyHost& engine, HeldOrder& order,
        const native_order::WorkingRequestCore::FillProposal& proposal,
        const native_order::CommittedExecutionFacts& facts, uint64_t ordinal) {
    const auto result = requests_.book_fill(order, proposal, facts, next_timeline_ordinal_);
    if (const auto* err = std::get_if<native_order::InstallError>(&result)) {
        fail(engine, NativeFailure{NativeFailureCode::Contract,
                                   NativeFailureOperation::Settlement, ordinal,
                                   static_cast<uint32_t>(*err)});
        render(engine, "native execution install failed after settlement");
        return false;
    }
    note_install(std::get<native_order::Installed>(result).events);
    return true;
}

// One install can finish at most one range of numbers. Fold it while it is still
// resident so even the first continuation read needs no scratch reads.
[[gnu::always_inline]] inline void NativeExecutionConsumer::note_numbers() noexcept {
    order_action::count_work(&order_action::TradeWork::sums_taken);
    const auto issued = requests_.issued_incarnations();
    if (usually(issued.size() <= issued_ranges_.count + 1)) return;
    assert(issued.size() == issued_ranges_.count + 2);
    const auto range = issued[issued_ranges_.count];
    StateFold ranges;
    ranges.h = issued_ranges_.h;
    ranges.u(range.first);
    ranges.u(range.second);
    issued_ranges_.h = ranges.h;
    ++issued_ranges_.count;
}

void NativeExecutionConsumer::note_install(const native_order::EventRange& events) noexcept {
    note_committed_events(events);
    catch_up_timeline();
}

bool NativeExecutionConsumer::settle_step(NativeStrategyHost& engine, const CoreStep& step) {
    const auto* done = std::get_if<native_order::Installed>(&step);
    if (!done) return false;
    note_install(done->events);
    return true;
}

NativeExecutionConsumer::CoreStep NativeExecutionConsumer::trigger_step(
        const native_order::RequestHandle& target,
        const native_order::TriggerTransition& transition,
        std::optional<bool> buys) {
    const native_order::ActivationGrid trigger_grid = activation_grid(*spec_ptr());
    return requests_.apply_trigger(target, transition, next_timeline_ordinal_, buys, trigger_grid);
}

bool NativeExecutionConsumer::ended_by_group(const native_order::RequestHandle& order,
                                             const native_order::ExecutionAppliedEvent& fill) const {
    const auto* source = fill.request().group_member();
    const auto live = source ? requests_.hold_live(order) : nullptr;
    const auto* own = live ? live->request().group_member() : nullptr;
    if (!own || own->group != source->group || own->cohort == source->cohort) return false;
    // Members that end and members that lose units can be two groups of one name.
    if (own->effect != source->effect && spec_ptr()->order_rules.group_ends_other_side) return false;
    if (source->effect == native_order::GroupEffect::Cancel) return fill.terminal;
    // A close of everything has no units to lose, only its lots or its parent.
    const auto* units = std::get_if<native_order::RemainingUnits>(&live->remaining);
    if (!units) return requests_.nothing_to_lower(*live, source->effect);
    // An order that stands has been lowered already, a child that waits has not.
    if (!std::holds_alternative<native_order::Wait>(live->authority)) return false;
    const auto balance = internal::balance_after(units->q, fill.filled_working,
                                                 requests_.instance_->quantity_step);
    return balance && balance->left == 0;
}

void NativeExecutionConsumer::end_children(
        NativeStrategyHost& engine, const native_order::EventId& cause,
        std::pair<int64_t, int> at, NativeFailureOperation operation,
        const native_order::RequestHandle& parent, std::optional<std::size_t> row) {
    if (failed()) return;
    const auto& children = orders_->children();
    auto& ended = requests_.instance_->windows->seeds;
    try {
        if (children.first(parent.incarnation)) ended.push_back({cause, parent});
        // The children of the first one end in the order of their calls, then those
        // of the next. A child with children of its own goes to the end of the list.
        for (std::size_t i = 0; i < ended.size(); ++i) {
            const auto gone = ended[i];
            while (const auto number = children.first(gone.order.incarnation)) {
                const native_order::RequestHandle child{requests_.identity(), number};
                const bool group = row && ended_by_group(child, fill_at(*row));
                settle_step(engine, requests_.end_child(
                    child, group ? native_order::CancelReason::Group : native_order::CancelReason::OwnerGone,
                    group ? cause : gone.cause, next_timeline_ordinal_, at.first, at.second));
                orders_->leave_parent(number);
                if (children.first(number))
                    ended.push_back({{requests_.identity(), requests_.last_ordinal()}, child});
            }
        }
        ended.clear();
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, operation, cause.ordinal});
        render_exception(engine, e);
    }
}

void NativeExecutionConsumer::queue_group_member(std::uint64_t incarnation, native_order::GroupEffect effect,
                                                 order_machine::Group::Cut cut) {
    const native_order::RequestHandle handle{requests_.identity(), incarnation};
    const auto* live = requests_.find_live(handle);
    if (!live || (cut != order_machine::Group::Ends && requests_.nothing_to_lower(*live, effect))) return;
    // A fill notifies each member once in queue order. A replacement
    // may keep its handle while moving behind its peers.
    const auto priority = live->priority();
    auto& due = requests_.instance_->windows->due;
    const auto end = due.size();
    auto pos = end;
    while (pos) {
        const auto prior = due[pos - 1].order;
        if (prior == handle) return;
        const auto* sibling = requests_.find_live(prior);
        if (!sibling || sibling->priority() < priority) break;
        --pos;
    }
    due.push_back({handle, cut});
    for (auto i = end; i > pos; --i) due.set(i, due[i - 1]);
    if (pos < end) due.set(pos, {handle, cut});
}

void NativeExecutionConsumer::reaches_group_member(std::uint64_t source, std::uint64_t incarnation,
                                                   order_machine::Group::Cut cut) {
    const auto origin = requests_.hold_live({requests_.identity(), source});
    const auto* member = origin ? origin->request().group_member() : nullptr;
    assert(member && source != incarnation && requests_.find_live({requests_.identity(), incarnation}));
    if (member) queue_group_member(incarnation, member->effect, cut);
}

void NativeExecutionConsumer::drain_group(NativeStrategyHost& engine, const native_order::EventId& cause,
                                          NativeFailureOperation operation,
                                          std::optional<std::pair<int64_t, int>> refused) {
    // The machine chose the recipients, and it knows which of them end or have nothing left.
    using Group = order_machine::Group;
    auto& recipients = requests_.instance_->windows->due;
    for (std::size_t i = 0; i < recipients.size(); ++i) {
        const auto [recipient, cut] = recipients[i];
        if (failed()) return;
        const CoreStep step = refused
            ? requests_.end_child(recipient, native_order::CancelReason::Group, cause, next_timeline_ordinal_,
                                  refused->first, refused->second)
            : requests_.apply_group_effect(cause, recipient, next_timeline_ordinal_,
                                           cut == Group::LastUnit, cut == Group::Ends);
        if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *err, operation);
            return;
        }
        if (!settle_step(engine, step) || requests_.find_live(recipient)) continue;
        orders_->cancel(recipient.incarnation);
        // Only the end of a request that others wait for goes on to them.
        if (orders_->children().first(recipient.incarnation))
            requests_.instance_->windows->seeds.push_back(
                {{cause.run, requests_.last_ordinal()}, recipient});
    }
    recipients.clear();
}

void NativeExecutionConsumer::drain_after_applied(
        NativeStrategyHost& engine, const native_order::EventId& applied,
        const native_order::RequestHandle& filler, std::size_t row,
        const native_order::EvaluationContext& evaluation) {
    const std::pair at{evaluation.cursor.point.effective_time_ms, evaluation.cursor.point.interval_index};
    try {
        const auto& list = orders_->children();
        auto& seeds = requests_.instance_->windows->seeds;
        seeds.clear();
        auto note_absent = [&](const native_order::RequestHandle& parent) {
            if (orders_->stands(parent.incarnation) || requests_.last_ordinal() == 0) return;
            orders_->cancel(parent.incarnation);
            // Only the end of a request that others wait for goes on to them.
            if (!list.first(parent.incarnation)) return;
            native_order::EventId cause = applied;
            cause.ordinal = requests_.last_ordinal();
            seeds.push_back({std::move(cause), parent});
        };
        // The group comes first, also where the fill has taken the lots or the parent.
        const auto word = [&](const native_order::RequestHandle& order, native_order::CancelReason other) {
            return ended_by_group(order, fill_at(row)) ? native_order::CancelReason::Group : other;
        };

        drain_group(engine, applied, NativeFailureOperation::Settlement);
        if (failed()) return;

        // Each child reads the fill where the journal has it now. The rows of the one before
        // can have moved it.
        const native_order::ExecutionAppliedEvent* fill = nullptr;
        // The program may state a child's level anew, once, before the child is armed.
        // A hook that throws stops the run and arms nothing.
        const bool restates = listens(engine, HostHook::AnchoredLevel);
        const auto stated = [&](const native_order::LiveRequest& leg, double level) {
            const auto& request = leg.request();
            NativeAnchoredLevelView view;
            view.owner = filler;
            view.owner_applied_ordinal = applied.ordinal;
            view.owner_lot_incarnation = fill->opened_lot_incarnation;
            view.owner_fill_price = fill->resolved_price;
            view.owner_cursor = fill->cursor;
            view.leg = leg.handle();
            view.leg_side = fill->opened_units < 0.0 ? native_order::Side::Long : native_order::Side::Short;
            view.trigger = std::holds_alternative<native_order::Stop>(request.trigger)
                ? NativeAnchoredTrigger::Stop
                : std::holds_alternative<native_order::Trail>(request.trigger)
                    ? NativeAnchoredTrigger::TrailArm
                    : NativeAnchoredTrigger::Limit;
            view.offset = std::get<native_order::FromOwnerFill>(request.anchor).offset;
            view.price_tick = spec_ptr()->price_tick;
            view.kernel_level = level;
            try {
                return engine.resolve_anchored_level(view).value_or(level);
            } catch (const std::exception& e) {
                fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                           NativeFailureOperation::Settlement, applied.ordinal});
                render_exception(engine, e);
            } catch (...) {
                fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                           NativeFailureOperation::Settlement, applied.ordinal});
                render_unclassified(engine, "native anchored level callback exception");
            }
            return level;
        };
        // The children of the order that traded, in the order of their calls. Each leaves
        // the list as it is armed or ends, so the next one is read before that.
        for (auto number = list.first(filler.incarnation); number;) {
            const native_order::RequestHandle child{requests_.identity(), number};
            number = list.next(number);
            const auto waiting = requests_.hold_live(child);
            if (!waiting) continue;
            fill = &fill_at(row);
            const double traded_at = fill->raw_price;
            auto arm = NativeOrderLink::arm(waiting->request(), *fill, spec_ptr()->price_tick);
            if (restates && arm && arm->level) arm->level = stated(*waiting, *arm->level);
            if (failed()) return;
            if (restates) fill = &fill_at(row); // the program can have read other rows
            if (!arm && !fill->terminal) continue; // its parent can still open a lot for it
            // A level that is no number is no price to wait for.
            const CoreStep step = arm && (!arm->level || std::isfinite(*arm->level))
                ? requests_.arm_child(*fill, child, arm->units, arm->level, next_timeline_ordinal_)
                : requests_.end_child(child, word(child, native_order::CancelReason::UnsupportedRelation), applied,
                                      next_timeline_ordinal_, at.first, at.second);
            if (!install_turn_step(engine, step)) return;
            orders_->leave_parent(child.incarnation);
            // An armed child has its place before the program hears of the fill.
            if (const auto armed = requests_.hold_live(child)) {
                orders_->place(*armed);
                orders_->show_opening(child.incarnation, traded_at);
            } else {
                note_absent(child);
            }
        }

        // The closes that this fill has ended with the last of their lots. One that its
        // group has ended is written down already.
        auto& closes = orders_->closes_of_lost_lots();
        for (std::size_t i = 0; i < closes.size(); ++i) {
            const native_order::RequestHandle handle{requests_.identity(), closes[i].incarnation};
            if (auto* const work = order_action::TradeWork::active) ++work->close_looks;
            if (settle_step(engine, requests_.end_child(
                    handle, word(handle, native_order::CancelReason::OwnerGone), applied,
                    next_timeline_ordinal_, at.first, at.second)))
                note_absent(handle);
        }
        closes.clear();

        // Each child of the filler has opened or ended above, or it waits for the
        // rest of that order. The children of the others that ended are left.
        if (!seeds.empty()) end_children(engine, applied, at, NativeFailureOperation::Settlement, {}, row);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement, applied.ordinal});
        render_exception(engine, e);
    }
}

// Where the chart closes: the end of the way, the calculation, the round behind it.
static bool chart_close(const NativeDecisionContext& context, const NativeCoordinate& at) noexcept {
    return at.provenance == NativePriceProvenance::Calculation
        || at.provenance == NativePriceProvenance::AfterCalculationClose
        || (context.is_terminal_sub_bar && at.path_phase == NativePathPhase::Close);
}

static bool closing_calculation(const NativeDecisionContext& context, const NativeCoordinate& at) noexcept {
    // Distribution samples carry their waypoint in the sample number.
    return chart_close(context, at) || (context.is_terminal_sub_bar && at.distribution_point == 4);
}

bool NativeExecutionConsumer::install_turn_step(NativeStrategyHost& engine, const CoreStep& step) {
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return false;
    }
    settle_step(engine, step);
    return true;
}

auto NativeExecutionConsumer::look_up_order(const native_order::RequestHandle& handle) -> HeldOrder {
    ++requests_.instance_->windows->fill_work.finds;
    return requests_.look_up_held(handle);
}

bool NativeExecutionConsumer::evaluate_turn(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& eval, HeldOrder& row, bool ended) {
    if (!row) {
        // The run looks here for itself, at every price where a waiting entry can't trade yet.
        // No program gets to see the row, so its next call can still be written over it.
        row = requests_.look_up_held(handle);
    }
    if (!row) return false;
    // The machine has found none of its lots, so it ends without effect.
    if (ended) {
        finish_without_fill(engine, handle, eval, std::nullopt);
        return false;
    }
    // From here on the row is the one in the book, if it was a copy of a spilled one.
    auto* const live = requests_.change_held(row);
    if (!live) {
        row.reset();
        return false;
    }
    // Only a close that has just met its lots is still to be bound to them.
    if (!std::holds_alternative<native_order::UnboundBookClose>(live->authority)) return true;
    ++requests_.instance_->windows->fill_work.steps;
    return install_turn_step(engine, requests_.bind_close(*live, eval.cursor, read_position(engine),
                                                          next_timeline_ordinal_));
}

// The price, the way to it and the words in which the journal is told of it are the same for
// every order that has its turn on one visit. Each adds its own place on the way.
struct NativeExecutionConsumer::Turns : NativeOrderLink::Receiver {
    NativeExecutionConsumer& driver;
    NativeStrategyHost& engine;
    const NativeDriverPoint* point = nullptr;
    double from = 0;         // where the way to the point begins
    bool continuous = false; // it is the end of a way, no price by itself
    native_order::EvaluationContext context;

    Turns(NativeExecutionConsumer& driver, NativeStrategyHost& engine) : driver(driver), engine(engine) {}
    // One price by itself.
    Turns(NativeExecutionConsumer& driver, NativeStrategyHost& engine, const NativeDriverPoint& price)
        : driver(driver), engine(engine), point(&price), from(price.raw_price) {}

    // Ahead of the first turn at this point. A quiet price has none.
    void open() {
        ++driver.requests_.instance_->windows->fill_work.contexts;
        context.cursor = driver.make_cursor(*point, 0.0);
        context.driver_class = driver.classify_driver(*point, continuous);
    }

    void receive(NativeOrderLink::Activations& activations, NativeOrderLink::Delivery* row,
                 const NativeOrderLink::Take& take) override {
        if (row) driver.receive_turn(*this, activations, *row, take);
        else driver.start_orders(*this, activations);
    }
    void reaches(NativeOrderLink::Ticket filler, NativeOrderLink::Ticket other,
                 order_machine::Group::Cut cut) override {
        driver.reaches_group_member(filler, other, cut);
    }
    // The program hears of a fill, and calculates on it if the run asks for
    // that, at that fill and before the next order has its turn.
    void tell() override {
        const auto count = driver.notification_count();
        if (driver.failed() || driver.notification_head_ == count) return;
        if (!driver.pass_ready(engine, count)) driver.notify_applied(engine, count);
        driver.check_turn(engine);
    }

    // A way begins at 0. One without length has a single price: an order at a price (`priced`)
    // meets it at the beginning, one at market at the end.
    const native_order::EvaluationContext& at_price(double price, bool priced) {
        double t = 0.0;
        if (continuous && from == point->raw_price) t = priced && price == from ? 0.0 : 1.0;
        else if (continuous && price != from)
            t = std::clamp((price - from) / (point->raw_price - from), 0.0, 1.0);
        context.cursor.t = t;
        return context;
    }
    // A live leg reports the print, even when the machine met
    // a trail start between prints. Historical crossings stand alone.
    double seen(double price) const {
        return point->coordinate.provenance == NativePriceProvenance::ObservedPrint ? point->raw_price : price;
    }
    // The price at this place for the running trails: that of the first level crossed there, or else
    // its own.
    double shown_at(double place) const {
        const auto& way = driver.orders_->machine_.way;
        return seen(way.crossed == place ? way.level : place);
    }
    // At the first turn of a halt the trails that have met their lots on this way see its price,
    // ahead of what the turn does.
    void shows(double price) const {
        auto& orders = *driver.orders_;
        if (std::exchange(orders.first_turn_, false)) orders.machine_.show_new(price);
    }
    // An order that came late on an earlier way is one like any other on this one.
    bool came_late(std::uint64_t late) const {
        const auto& way = driver.orders_->machine_.way;
        return way.falls && late && late == way.to;
    }
};

[[gnu::always_inline]] inline void NativeExecutionConsumer::receive_turn(
        Turns& turns, NativeOrderLink::Activations& activations,
        NativeOrderLink::Delivery& row, const NativeOrderLink::Take& take) {
    const auto start = notification_count();
    const native_order::RequestHandle handle{requests_.identity(), row.incarnation};
    {
        auto live = look_up_order(handle);
        // A turn can come without units: that of a close, of a size that is still open and
        // of one that the book cannot count. A close that has ended at its turn has nothing
        // to take. Its end is in `activations`.
        const bool due = live && take
            && (row.fill.steps || native_matching::closes_only(*live)
                || NativeOrderLink::needs_terms(*live) || !orders_->bookable(*live));
        if (!activations.empty()) {
            start_orders(turns, activations,
                         due && row.fill.price_order.kind != order_machine::Price::Market);
            // A start can change the order that was looked up before it.
            if (due && !failed()) live = look_up_order(handle);
        }
        if (due && !failed()) deliver_turn(turns, handle, row, take, live);
    }
    // The request has ended with its turn, or what is left of its order waits again.
    assert(failed() || !requests_.find_live(handle) || orders_->holds(handle.incarnation));
    finish_turn(start);
    check_turn(turns.engine);
}

bool NativeExecutionConsumer::receive_call(
        Turns& turns, const order_machine::Order& order, double price) {
    const auto start = notification_count();
    const bool again = trade_call(turns.engine, make_cursor(*turns.point, 0.0), price,
                                  orders_->account_order(order));
    finish_turn(start);
    check_turn(turns.engine);
    return again;
}

void NativeExecutionConsumer::end_round(const NativeStrategyHost& engine) const {
    // The run boundary renders this exception again. Carry the
    // original diagnostic along with its code and arguments. A
    // recorded text can be empty, so ask for the record itself.
    const bool recorded = failure_value_of(engine).code != RunFailureCode::none;
    throw coded<std::runtime_error>(recorded_cause(engine),
        recorded ? engine.last_error() : "native order turn failed");
}

// On the trigger grid the first level crossed at a place is the price for the orders behind
// it too. One that this price has not reached meets its own level, and so does one that came
// alive on this very stretch and did not see the price where it did. A level counts from a
// raw price.
[[gnu::always_inline]] inline auto NativeExecutionConsumer::met_at(
        double place, const std::optional<double>& level, double counts_from,
        bool le, bool crosses, bool late) -> Met {
    auto& way = orders_->machine_.way;
    if (way.crossed != place || !native_matching::grid_active(native_matching::trigger_grid(*spec_ptr()).tick)) {
        if (!crosses) return {place, false};
        // Where the path has only come back to a level, nobody else has that price.
        if (!late || place == counts_from) {
            way.crossed = place;
            way.level = *level;
        }
        return {*level, true};
    }
    if (!level) return {way.level, false};
    if ((crosses && late) || !native_matching::in_region(way.level, counts_from, le))
        return {*level, true};
    return {way.level, counts_from == place, true};
}

void NativeExecutionConsumer::start_orders(
        Turns& turns, NativeOrderLink::Activations& activations, bool priced) {
    using namespace native_order;
    if (failed() || activations.empty()) return;
    auto& engine = turns.engine;
    const auto& spec = *spec_ptr();
    const auto grid = native_matching::trigger_grid(spec);
    orders_->sort_by_batch(activations);
    for (std::size_t i = 0; i < activations.size(); ++i) {
        const auto activation = activations[i];
        const RequestHandle handle{requests_.identity(), activation.incarnation};
        const auto price = turns.seen(activation.at);
        auto row = look_up_order(handle);
        const auto& eval = turns.at_price(price, priced);
        const bool stands = evaluate_turn(engine, handle, eval, row, activation.ended);
        if (failed()) return;
        // It has ended here, or it has only met its lots and no price has reached it yet.
        if (!stands || activation.kind == order_machine::Price::Market) continue;
        const bool buy = activation.side == order_machine::Side::Buy;
        // No fill comes between a start and this, so a close still has the lots it had there.
        assert(buy == orders_->buys(*row));
        const bool trail = activation.kind == order_machine::Price::Trail;
        const auto level = activation.no_start ? std::nullopt
            : level_for(*row, buy, spec.price_tick, orders_->machine_.level_counts());
        const bool le = trail == buy;
        const double counts_from =
            level ? native_matching::grid_region_threshold(*level, le, grid) : price;
        const bool late = native_matching::grid_active(grid.tick) && turns.came_late(activation.late);
        const auto met = met_at(price, level, counts_from, le,
                                level && (late || (turns.continuous && price == counts_from)), late);
        turns.shows(turns.shown_at(price));
        TriggerTransition transition = trail
            ? TriggerTransition{BeginTrailTracking{eval.cursor, met.price, activation.best}}
            : TriggerTransition{ActivateStopLimit{eval.cursor, met.price}};
        if (!install_turn_step(engine, trigger_step(handle, transition, buy))) return;
    }
    activations.clear();
}

auto NativeExecutionConsumer::meet_level(
        const Turns& turns, const NativeOrderLink::Delivery& row,
        const native_order::LiveRequest* order) -> AtLevel {
    const auto& spec = *spec_ptr();
    const auto& fill = row.fill;
    const auto& due = fill.price_order;
    const bool buy = fill.side == order_machine::Side::Buy;
    const bool limit = due.kind == order_machine::Price::Limit;
    double level = due.level;
    double counts_from = due.level;
    bool late = false;
    const auto grid = native_matching::trigger_grid(spec);
    if (native_matching::grid_active(grid.tick)) {
        // The machine has the raw price from which the level counts. The journal has the
        // level as it was written. The stop of a running trail follows from the machine's best price.
        const auto best = row.best || !order ? row.best : trail_best(*order);
        const auto written = order
            ? level_for(*order, buy, spec.price_tick, orders_->machine_.level_counts(), best) : std::nullopt;
        const auto ridden = !spec.order_rules.trail_meets_at_best ? best : std::nullopt;
        if (written && limit)
            counts_from = native_matching::grid_region_threshold(*written, buy, grid);
        if (written && (limit || counts_from == native_matching::grid_stop_threshold(
                *written, ridden, buy, grid))) level = *written;
        late = order && turns.came_late(row.late);
    }
    // A crossing meets the working level itself, and so does an order to whose level the path
    // had to come. An order placed after that crossing can only take the next point's price.
    const bool crosses = (late && !trail_best(*order))
        || (fill.raw_price == due.level && (turns.continuous || row.at != turns.point->raw_price));
    const double place = crosses ? fill.raw_price : row.at;
    return {level, place, met_at(place, level, counts_from, limit == buy, crosses, late)};
}

double NativeExecutionConsumer::pays_at_level(
        const native_order::LiveRequest& order, const NativeOrderLink::Fill& quote,
        double level, const Met& met) const {
    const auto& spec = *spec_ptr();
    const bool buy = quote.side == order_machine::Side::Buy;
    const bool limit = quote.price_order.kind == order_machine::Price::Limit;
    const bool up = limit ? !buy : buy; // the way that comes to its level
    const auto cap = grid_limit_cap(spec, order, level, buy);
    // At its own level a limit starts from its bound, and with Directional a stop from the tick of
    // its level. Where a way comes to the level of an order before it, the tick of that level is
    // the price for both. With HalfUp a stop takes the tick nearest to the level.
    const bool own = met.price == level, beside = met.other && orders_->machine_.way.falls == !up;
    const bool on_tick = spec.grid_rounding == NativeGridRounding::Directional ? own || beside : own && cap;
    const double start = on_tick ? level_price(spec, met.price, up) : met.price;
    return orders_->market_.fill_price(start, quote.side, limit, cap);
}

// The collected stop belongs to this lot. That of a trail starts with the best price that the
// machine names.
bool NativeExecutionConsumer::start_stop(
        Turns& turns, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& eval, const NativeOrderLink::Delivery& row,
        const HeldOrder& order, double met) {
    using namespace native_order;
    const TriggerTransition transition = std::holds_alternative<TrailTrack>(order->trigger_state)
        ? TriggerTransition{ActivateTrail{eval.cursor, met, row.best}}
        : TriggerTransition{ActivateStop{eval.cursor, met}};
    const bool buys = row.fill.side == order_machine::Side::Buy;
    return install_turn_step(turns.engine, trigger_step(handle, transition, buys));
}

// The machine picked this turn. `row` is its quote: the price, the side and the count of the
// order. Which lots it takes comes later.
[[gnu::always_inline]] inline void NativeExecutionConsumer::deliver_turn(
        Turns& turns, const native_order::RequestHandle& handle, NativeOrderLink::Delivery& row,
        const NativeOrderLink::Take& take, HeldOrder& order) {
    using namespace native_order;
    auto& engine = turns.engine;
    // An order at market takes the price of the place where it has its turn.
    const bool priced = row.fill.price_order.kind != order_machine::Price::Market;
    double level = 0, place = row.at;
    Met met;
    if (priced) {
        const auto found = meet_level(turns, row, order.get());
        level = found.level;
        place = found.place;
        met = found.met;
    } else {
        met = met_at(place, {}, place, false, false, false);
    }
    const auto& eval = turns.at_price(row.at, priced);
    const double here = turns.shown_at(place);
    turns.shows(here);
    if (!evaluate_turn(engine, handle, eval, order)) return;
    // Where the running trails stand when the program hears of this fill. In a round for
    // market orders alone no trail sees the price.
    if (NativeOrderLink::printed(*turns.point))
        requests_.instance_->windows->turn = detail::NativeTurn{here, !orders_->queue().machine.only_markets()};
    const auto& state = order->trigger_state;
    if ((std::holds_alternative<StopIdle>(state) || std::holds_alternative<TrailTrack>(state))
        && !start_stop(turns, handle, eval, row, order, met.price)) return;
    const auto kind = turns.continuous && met.own
        ? NativeCandidatePriceKind::TriggerLevel : NativeCandidatePriceKind::PointPrice;
    const bool shared = kind == NativeCandidatePriceKind::TriggerLevel && met.price != level;
    const double quote = priced ? pays_at_level(*order, row.fill, level, met)
                                : orders_->pays_at_market(row.fill, met.price);
    if (turns.continuous) take.go_on_from(met.price);
    consuming_request_ = true;
    consume_matched_request(engine, handle, eval, met.price, quote, kind,
                            NativeCurrentPriceRule::AsPresented, shared, row, order, take);
    consuming_request_ = false;
}

std::size_t NativeExecutionConsumer::trade_at_once(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const NativeDriverPoint& point, const native_order::EvaluationContext& eval,
        native_order::NativeCandidatePriceKind kind, NativeCurrentPriceRule rule,
        const NativeOrderLink::AccountOrder* own) {
    struct AtOnce final : Turns {
        const native_order::RequestHandle& handle;
        const native_order::EvaluationContext& eval;
        const native_order::NativeCandidatePriceKind kind;
        const NativeCurrentPriceRule rule;
        const native_order::ExecutionTerms* const named;
        HeldOrder live; // as the call found it: nothing changes it before this turn
        std::size_t row = no_row;

        AtOnce(NativeExecutionConsumer& driver, NativeStrategyHost& engine, const NativeDriverPoint& price,
               const native_order::RequestHandle& handle, const native_order::EvaluationContext& eval,
               native_order::NativeCandidatePriceKind kind, NativeCurrentPriceRule rule,
               const native_order::ExecutionTerms* named, const HeldOrder& live)
            : Turns(driver, engine), handle(handle), eval(eval), kind(kind), rule(rule), named(named),
              live(live) {
            point = &price;
        }

        void receive(NativeOrderLink::Activations& waiting, NativeOrderLink::Delivery* turn,
                     const NativeOrderLink::Take& take) override {
            if (!take) {
                // None of its lots is held. That stands last in the list. What stands before it
                // waits for a turn of its own.
                waiting.pop_back();
                row = driver.finish_without_fill(engine, handle, eval, std::nullopt);
                return;
            }
            if (!driver.evaluate_turn(engine, handle, eval, live)) return;
            // The price that a preview shows: an order that waits for a price trades here like one
            // at market.
            const double price = driver.orders_->fill_price(
                start_at_once(engine, point->raw_price, rule), *live);
            driver.consuming_request_ = true;
            row = driver.consume_matched_request(engine, handle, eval, point->raw_price, price,
                                                 kind, rule, false, *turn, live, take, named);
            driver.consuming_request_ = false;
        }
    };
    const auto live = requests_.hold_live(handle);
    if (!live) return no_row;
    AtOnce order{*this, engine, point, handle, eval, kind, rule, own && own->terms ? &*own->terms : nullptr, live};
    orders_->trade_at_once(*live, start_at_once(engine, point.raw_price, rule), order,
                           own ? own->highest : std::nullopt);
    return order.row;
}

void NativeExecutionConsumer::take_turn(NativeStrategyHost& engine, const WalkPlace& place,
        const order_machine::Order* order, double raw, double price,
        const order_machine::Machine::Take* take) {
    // Whoever leads the walk has a clock of its own. It stands still meanwhile.
    const auto time = engine.current_bar_.timestamp;
    const auto index = engine.bar_index_;
    // Each turn is a price with a number of its own, behind all that was sent before it.
    NativeDriverPoint point;
    point.coordinate = place.at;
    point.coordinate.ordinal = take_ordinal(engine);
    point.raw_price = place.price;
    point.matching = true;
    Turns turns(*this, engine);
    turns.point = &point;
    turns.from = place.from;
    turns.continuous = place.continuous;
    begin_turns(turns);
    orders_->take_turn(turns, order, place.continuous ? raw : place.price, raw, price, take);
    end_way();
    engine.current_bar_.timestamp = time;
    engine.bar_index_ = index;
    check_turn(engine);
    tell_settled(engine, place.at.interval_index);
    requests_.instance_->windows->turn.reset();
}

// The engine has taken this position from the account, with the last fill that it wrote
// down. The account books a fill before that, so for a moment it can be one ahead.
NativePhysicalPosition NativeExecutionConsumer::position(const BacktestEngine& engine) const {
    const auto& lots = engine.pyramid_entries_.raw();
    if (lots.empty()) return {};
    const double units = engine.position_qty_;
    // One lot shows the price it was booked at. Multiplying and dividing by the
    // same size can change it.
    return {engine.position_side_ == PositionSide::SHORT ? -units : units,
            lots.size() == 1 ? lots[0].price : engine.position_entry_price_, lots.size()};
}

// What one fill goes by.
struct NativeExecutionConsumer::ExecutionBooks {
    detail::LotTotals::Balance lots; // all that is held before the fill
    order_action::BookSteps position;
    // Which lots the request takes, read once for its whole turn.
    order_machine::Scope takes;
    // What a close can take: these lots, or all that is held on the other side.
    detail::LotTotals::Balance scope, other_side;
    // The units of a close of everything, once its own lots have sized it. Otherwise 0.
    double ends = 0;
};

void NativeExecutionConsumer::look_for_room(double units, ExecutionBooks* books, std::uint64_t replaced) const {
    const auto before = orders_->book_unit();
    // Another unit counts the lots anew. The last report point can still borrow them as they are.
    finish_script_hash();
    if (!orders_->make_room(units, replaced) || !books) return;
    for (auto* balance : {&books->lots, &books->scope, &books->other_side})
        balance->count = order_machine::recount(balance->count, before, orders_->book_unit());
}

void NativeExecutionConsumer::count_book(const BacktestEngine& engine, ExecutionBooks& books) const {
    books.lots = {};
    books.lots.count = std::abs(orders_->account().held());
    auto& steps = books.position = order_action::BookSteps{requests_.instance_->quantity_step};
    if (uneven_lots_) {
        for (const auto& lot : engine.pyramid_entries_.raw()) {
            books.lots.uncounted += lot.uncounted;
            steps.add(lot.qty);
        }
    } else if (steps.grid) {
        steps.count = order_action::steps_on_grid(orders_->units(books.lots.count), steps.grid);
    }
}

[[gnu::always_inline]] inline std::optional<double> NativeExecutionConsumer::working_level(
        const native_order::LiveRequest& live, bool buy) const {
    if (std::holds_alternative<native_order::MarketReady>(live.trigger_state)) return std::nullopt;
    const auto level = level_for(live, buy, spec_ptr()->price_tick, orders_->machine_.level_counts());
    if (!level) throw std::logic_error("native nonfillable state reached terms coordinator");
    return level;
}

NativeExecutionTermsFacts NativeExecutionConsumer::build_terms_facts(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const native_order::EvaluationContext& evaluation, ExecutionBooks& books,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, double raw_price,
        double default_resolved_price, bool shared_cursor_collision) const {
    NativeExecutionTermsFacts out;
    out.target = live.handle();
    out.definition = live.definition;
    out.cursor = evaluation.cursor;
    out.driver_class = evaluation.driver_class;
    out.trigger_state = live.trigger_state;
    out.remaining = live.remaining;
    out.allowance = native_order::WorkingRequestCore::evaluated_allowance(live, evaluation.cursor.point.ordinal);
    out.is_buy = orders_->buys(live);
    out.price_kind = price_kind;
    out.shared_cursor_collision = shared_cursor_collision;
    out.raw_price = raw_price;
    out.default_resolved_price = default_resolved_price;
    out.price_rule = price_rule;
    out.quote_kind = evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution
        && current_frame_ ? current_frame_->point.quote_kind
        : NativeCurrentQuoteKind::MarketDecision;
    out.fx_effective_time_ms = fx_time(evaluation.cursor.point);
    out.active_fx = orders_->queue().rate(decision_rate(out.fx_effective_time_ms));
    if (const auto* pending = std::get_if<native_order::PendingDeferred>(&live.pending)) {
        out.pending_group_deduction = pending->total;
    }

    count_book(engine, books);
    const auto& unit = orders_->book_unit();
    out.position = position(engine);
    const bool opposite = (out.is_buy && engine.position_side_ == PositionSide::SHORT)
        || (!out.is_buy && engine.position_side_ == PositionSide::LONG);
    if (opposite) books.other_side = books.lots;
    out.opposite_book_units = books.other_side.units(unit);

    books.takes = orders_->scope(live);
    out.scope = receipt_scope(engine, live, books.takes);
    if (std::holds_alternative<execution::Book>(out.scope)) books.scope = books.lots;
    else each_held(engine, books.takes, [&](const PyramidEntry& lot) { books.scope.add(lot, unit); });
    out.scope_exposure_units = books.scope.units(unit);

    out.trigger_level = working_level(live, out.is_buy);
    return out;
}

// It stands in its callers, which have at hand all that it asks.
[[gnu::always_inline]] inline native_order::ExecutionPlan NativeExecutionConsumer::plan_of(
        const native_order::LiveRequest& live, bool is_buy, native_order::OpeningShape shape,
        std::optional<double> counted, const ExecutionBooks& books) const {
    const auto& request = live.request();
    if (std::holds_alternative<native_order::RemainingFlattenAll>(live.remaining)
        || std::holds_alternative<native_order::Flatten>(request.intent)) return execution::Flatten{};
    const auto* left = std::get_if<native_order::RemainingUnits>(&live.remaining);
    if (!counted && !left) throw std::logic_error("native unresolved execution quantity");
    const double units = counted ? *counted : left->q;
    if (native_matching::closes_only(request)) return order_action::Reduce{units};
    if (const auto* reverse = std::get_if<native_order::ReverseTo>(&request.intent))
        return execution::ReverseTo{reverse->signed_units};
    if (shape == native_order::OpeningShape::CloseOpposite) {
        if (!books.other_side.compare(units, orders_->book_unit())) return execution::Flatten{};
        return order_action::Reduce{units};
    }
    const double change = is_buy ? units : -units;
    if (shape == native_order::OpeningShape::ReverseTo) return execution::ReverseTo{change};
    // A resolved transaction always draws its slice from the working balance.
    return left ? left->slice(units, is_buy) : order_action::Transact{change};
}

// Preview and commit use the same cuts in machine order.
void NativeExecutionConsumer::stage_cuts(
        FillStage& stage, const BacktestEngine& host, const NativeOrderLink::Delivery& row,
        const native_order::ExecutionPlan& plan, double fx, const order_action::SizeStep& unit,
        const order_action::SizeStep& step, const NativeOrderLink* orders) {
    using order_machine::book_units;
    if (auto* work = order_action::TradeWork::active) ++work->stages;
    const auto& trade = row.fill;
    const auto uneven = [&](double units) {
        return row.uncounted != 0.0 || (step && !order_action::on_quantity_grid(units, step));
    };
    stage.phase = FillStage::Phase::Invalid;
    stage.fx = fx;
    stage.was_long = host.position_side_ == PositionSide::LONG;
    stage.incoming = trade.side == order_machine::Side::Buy ? PositionSide::LONG : PositionSide::SHORT;
    stage.opening = book_units(trade.opened, unit);
    stage.closed = book_units(trade.steps - trade.opened, unit);
    stage.closes = stage.closed != 0;
    stage.uncounted = trade.opened ? row.uncounted : 0.0;
    stage.uneven = trade.opened && uneven(stage.opening);
    const auto& lots = host.pyramid_entries_;
    stage.adds = orders && trade.taken.empty() && !lots.empty();
    stage.prepare(host, trade.taken.size());
    double extra = 0.0;
    for (const auto& cut : trade.taken) {
        const auto index = cut.index;
        if (index >= lots.size() || (orders && lots[index].entry_incarnation != cut.opening)) {
            stage.status = execution::Status::InvalidBook;
            return;
        }
        auto lot = detail::StagedLot::capture(index, lots[index]);
        // A whole lot takes its last fraction with it. Add only that
        // fraction to the fill's count times the book unit.
        const double quantity = order_machine::as_written(lot.qty, cut.steps, unit);
        extra += quantity - book_units(cut.steps, unit);
        stage.closing_indices.push_back(index);
        stage.closing_quantities.push_back(quantity);
        const double rest = book_units(std::abs(cut.remaining), unit);
        lot.price = cut.opened_at;
        lot.reduce(rest);
        if (rest != 0) {
            ++stage.rests;
            lot.uncounted = row.uncounted;
            stage.uneven = stage.uneven || uneven(rest);
        }
        stage.cut_lots.push_back(lot);
    }
    stage.order_cuts();
    stage.untouched = lots.size() - stage.cut_lots.size();
    stage.closed += extra;
    // The rows record the whole lots taken at a nearby boundary. The
    // order tells the quantity it asked for, at the host's resolution.
    if (host.native_quantity_tolerance_ > 0 && stage.closes && !stage.opening) {
        const auto* cut = std::get_if<order_action::Reduce>(&plan);
        const auto* flow = std::get_if<order_action::Transact>(&plan);
        const double asked = cut ? cut->units : flow ? std::abs(flow->signed_units) : stage.closed;
        if (std::abs(asked - stage.closed) <= host.native_quantity_tolerance_) stage.closed = asked;
    }
    stage.status = execution::Status::Applied;
}

// The fee of the whole fill and the position behind it, while the order has not traded yet.
// Behind the trade the account says both.
void NativeExecutionConsumer::price_fill(FillStage& stage, const NativeOrderLink::Fill& trade,
                                         double price, const detail::LotBook& lots) const {
    if (stage.status != execution::Status::Applied) return;
    const auto& account = orders_->account();
    stage.ticket = account.fee_for(price, trade.steps, stage.fx);
    // An opening that lifts the position past the count is refused.
    const auto held = order_machine::trade_steps(
        trade.opened, std::abs(account.held()) - (trade.steps - trade.opened));
    if (!held) {
        stage.status = execution::Status::UnrepresentableQuantity;
        return;
    }
    stage.after_qty = orders_->units(*held);
    if (trade.taken.empty()) {
        // Adding zero clears the minus sign that a short leaves at an average of zero.
        const bool buys = trade.side == order_machine::Side::Buy;
        stage.after_price = account.average_with(price, buys ? trade.opened : -trade.opened) + 0.0;
    } else if (!stage.survivor_count() || !account.lot_by_lot()) {
        // Beside lots that stay, a preview reads this only where it marks them at their average.
        order_machine::EntryValue entries;
        stage.each_survivor(lots, [&](std::size_t, double entry, double units) { entries.add(entry, units); });
        if (stage.opening) entries.add(price, stage.opening);
        stage.after_price = entries.average(stage.after_qty, orders_->book_unit().arithmetic());
    }
    stage.phase = FillStage::Phase::Ready;
}

// The machine that holds the lots of the run picks them, whoever placed the orders. The
// size is counted as at a call.
NativeExecutionConsumer::FillStage NativeExecutionConsumer::what_if(const BacktestEngine& engine,
        native_order::ExecutionPlan plan, const execution::SelectedOpeningSet* only,
        const execution::Fill& fill, double fx) {
    using execution::Status;
    const auto none = [&](Status status) {
        FillStage stage;
        stage.fx = fx;
        stage.status = status;
        if (status == Status::NoEffect) {
            stage.phase = FillStage::Phase::NoEffect;
            if (fill.commission_account && *fill.commission_account != 0.0)
                stage.status = Status::InvalidAccounting;
        }
        return stage;
    };
    if (!std::isfinite(fill.price)) return none(Status::InvalidPrice);
    if (fill.commission_account && !std::isfinite(*fill.commission_account))
        return none(Status::InvalidAccounting);
    auto* cut = std::get_if<order_action::Reduce>(&plan);
    auto* flow = std::get_if<order_action::Transact>(&plan);
    auto* turn = std::get_if<execution::ReverseTo>(&plan);
    double all = 0.0;
    double& units = cut ? cut->units : flow ? flow->signed_units : turn ? turn->signed_units : all;
    if (!std::isfinite(units) || (cut && units < 0.0) || (turn && !units))
        return none(Status::InvalidQuantity);

    const auto& lots = engine.pyramid_entries_;
    const auto* book = engine.trade_book();
    std::optional<order_machine::Machine> empty, recounted;
    if (!book) { // before the first run
        order_machine::Market market{order_action::quantity_unit, 1.0};
        market.grows = true;
        book = &empty.emplace(market);
    }
    if ((engine.position_side_ == PositionSide::FLAT) != lots.empty()
        || lots.size() != book->lots().size()
        || std::any_of(lots.begin(), lots.end(), [](const auto& lot) { return !(lot.qty > 0.0); }))
        return none(Status::InvalidBook);

    // A close names each opening once, and holds a lot of every one of them.
    std::optional<order_machine::storage::Index<>> takes;
    const auto among = [&takes](const order_machine::Lot& lot) { return takes->count(lot.number) != 0; };
    const auto every = [](const order_machine::Lot&) { return true; };
    order_machine::Machine::Preferred chosen;
    if (only) {
        const auto pool = order_machine::storage::make_pool(
            engine.cache_policy_for_run().lot_cache_bytes, detail::Store::lots);
        pool->set_scratch(engine.report_scratch_directory(), engine.scratch_io_policy_for_run());
        order_machine::storage::Index<> named(pool), held(pool);
        takes.emplace(pool);
        bool valid = !flow && only->cycle > 0 && only->cycle == engine.position_cycle_seq_
            && !only->incarnations.empty();
        for (const auto id : only->incarnations) valid = valid && id && named.insert(id);
        for (std::size_t i = 0; valid && i < lots.size(); ++i) {
            if (!named.count(lots[i].entry_incarnation)) continue;
            held.insert(lots[i].entry_incarnation);
            takes->insert(book->lots()[i].number);
        }
        if (!valid || held.size() != named.size()) return none(Status::InvalidCloseTarget);
        chosen = among;
    }

    // Where the book would take another unit for this order, a copy of its lots counts in that one.
    if (const auto next = book->unit_for(cut ? 0.0 : std::abs(units)); next != book->quantity_step())
        book = &recounted.emplace(*book, next);
    const auto* spec = engine.execution_consumer_slot_.ptr ? bound(engine).state_spec() : nullptr;
    const auto& unit = book->quantity_step();
    const order_action::SizeStep step{spec ? spec->quantity_grid.value_or(0.0) : 0.0, unit.arithmetic()};
    const double tolerance = engine.native_quantity_tolerance_;
    double asked = 0.0;
    // Without a declared step 0.00000001 cuts a size to its count. A larger unit of the book cuts none.
    if (!step && unit == order_action::quantity_unit) {
        const auto counted = order_machine::counted_size(std::abs(units), unit, tolerance);
        if (counted.steps.value_or(0)
            && order_machine::beyond_steps(std::abs(units), *counted.steps, unit) != 0.0) {
            asked = std::abs(units);
            units = std::copysign(counted.units, units);
        }
    }
    NativeOrderLink::Delivery row;
    const auto status = NativeOrderLink::pick(row, *book, chosen, plan, lots, step, tolerance, asked);
    if (status != Status::Applied) return none(status);
    // The size is known. The stage also needs the lots that it cuts.
    const auto trade = order_machine::along(row.fill.side, row.fill.steps);
    if (chosen) book->allocation(row.fill, trade, chosen);
    else book->allocation(row.fill, trade, every);
    FillStage stage;
    stage_cuts(stage, engine, row, plan, fx, unit, step);
    // Only an order that can open brings a side with it.
    if (!flow && !turn) stage.incoming = PositionSide::LONG;
    if (stage.status == Status::Applied) engine.finish_native_settlement_stage(stage, fill, unit);
    return stage;
}

// A turn of a fixed size goes by the counts, and so does a close, if no tolerance can end
// it at a lot beside its size.
[[gnu::always_inline]] inline bool NativeExecutionConsumer::counts_decide(
        const NativeStrategyHost& engine,
        const native_order::LiveRequest& live, const NativeOrderLink::Delivery* turn) const {
    if (!turn && !native_matching::closes_only(live)) return false;
    return (turn && turn->fill.opened == turn->fill.steps) || !(engine.native_quantity_tolerance_ > 0);
}

// A program can have put another lot in a place of its list, or given it another size than
// its count. The walk ends with the last lot that the close needs.
[[gnu::always_inline]] inline bool NativeExecutionConsumer::takes_own_lots(
        const NativeStrategyHost& engine,
        const order_machine::Scope& takes, order_machine::Steps closing) const {
    const auto& lots = engine.pyramid_entries_.raw();
    bool own = true;
    orders_->queue().machine.each_lot(takes, [&](std::size_t place, const order_machine::Lot& lot) {
        own = place < lots.size() && lots[place].entry_incarnation == lot.id.number()
            && lots[place].qty == orders_->units(std::abs(lot.steps));
        closing -= std::min(closing, std::abs(lot.steps));
        return own && closing > 0;
    });
    return own && !closing;
}

// Does this order close all that is held of its lots?
static bool closes_all(const native_order::LiveRequest& live) {
    return std::holds_alternative<native_order::RemainingFlattenAll>(live.remaining)
        || std::holds_alternative<native_order::Flatten>(live.request().intent);
}

// Such a close takes what is held of its lots, so the walk that compares them counts them
// too. A lot that isn't its count is measured like that of any other order.
[[gnu::always_inline]] inline void NativeExecutionConsumer::size_held(
        const NativeStrategyHost& engine, ExecutionBooks& books,
        NativeOrderLink::Delivery& row) const {
    const auto& lots = engine.pyramid_entries_.raw();
    const auto& machine = orders_->queue().machine;
    const auto& book = machine.lots();
    if (books.takes.closed_by || lots.size() != book.size()) return;
    const auto& unit = orders_->book_unit();
    order_machine::Steps held = 0;
    double units = 0.0;
    std::size_t met = 0;
    bool own = true;
    machine.each_lot(books.takes, [&](std::size_t place, const order_machine::Lot& lot) {
        const auto size = std::abs(lot.steps);
        units = order_machine::book_units(size, unit);
        own = lots[place].entry_incarnation == lot.id.number() && lots[place].qty == units
            && size <= std::numeric_limits<order_machine::Steps>::max() - held;
        if (own) held += size;
        ++met;
        return own;
    });
    if (!own || !held) return;
    row.fill.side = book.front().steps < 0 ? order_machine::Side::Buy : order_machine::Side::Sell;
    row.fill.steps = held;
    orders_->size_up(row);
    row.uncounted = 0;
    // A plan to close everything has used its whole request, whatever number that named.
    row.spent = true;
    books.ends = met == 1 ? units : orders_->units(held);
}

// The fill of an order without its texts, for a question that none of them answers.
static execution::Fill fill_numbers(const native_order::LiveRequest& live, double price) {
    return {price, {}, {}, live.handle().incarnation, std::nullopt, close_cause_for(*live.definition)};
}

// It stands in its caller, which has at hand all that it reads.
[[gnu::always_inline]] inline bool NativeExecutionConsumer::inspect_candidate(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        ExecutionBooks& books, detail::Room<FillStage>& stage,
        NativeOrderLink::Delivery& row, double resolved, double fx,
        const native_order::ExecutionPlan& plan, bool sized,
        double asked, std::optional<order_machine::Steps> count, bool cuts, FillNumbers& inspect) const {
    if (std::holds_alternative<native_order::Wait>(live.authority)
        || std::holds_alternative<native_order::ArmedTransaction>(live.authority))
        throw std::logic_error("native unresolved execution authority");
    // The size of the call counts while the request still has all of its units.
    if (!asked && live.asked_units != 0.0) {
        const auto* left = std::get_if<native_order::RemainingUnits>(&live.remaining);
        if (left && left->q == orders_->book_size(live.asked_units).units) asked = live.asked_units;
    }
    // Can it trade there? The stage gets the reason if it can't.
    const auto trades = [&](NativeOrderLink::Delivery& answer) __attribute__((always_inline)) {
        const auto status = orders_->allocation(answer, books.takes, plan,
            engine.pyramid_entries_.raw(), requests_.instance_->quantity_step,
            engine.native_quantity_tolerance_, asked, count);
        if (status == execution::Status::Applied) return true;
        auto& none = stage.emplace();
        none.fx = fx;
        none.status = inspect.status = status;
        if (status == execution::Status::NoEffect) none.phase = FillStage::Phase::NoEffect;
        return false;
    };
    // Whoever is asked on the way is shown the lots of a close by name.
    const bool counted = !cuts && books.ends;
    if (sized) {
        // The answer to a quote has this already.
        if (asked) row.uncounted = orders_->uncounted(asked, row.fill.opened);
    } else if (!counted && !trades(row)) {
        // A close, a look ahead and a size that comes at its turn have a plan but no count.
        // Keep the machine's answer through admission, never a rounded sum.
        return cuts;
    }
    const auto& fill = row.fill;
    const auto closing = fill.steps - fill.opened;
    if (cuts || (closing && !counted && !takes_own_lots(engine, books.takes, closing))) {
        orders_->name_lots(row, books.takes);
        auto& made = stage.emplace();
        stage_cuts(made, engine, row, plan, fx, orders_->book_unit(),
                   requests_.instance_->quantity_step, orders_.get());
        price_fill(made, fill, resolved, engine.pyramid_entries_);
        const auto seen = made.inspect(engine, fill_numbers(live, resolved));
        inspect = {seen.status, seen.closed_units, seen.opened_units, seen.current_ticket};
        return true;
    }
    // Each lot that goes is its count, so the counts say what the trade will close and open.
    const double opening = fill.opened ? orders_->units(fill.opened) : 0.0;
    // An opening that lifts the position past the count is refused.
    if (!order_machine::trade_steps(fill.opened, closing ? 0 : books.lots.count)) {
        inspect.status = execution::Status::UnrepresentableQuantity;
        return false;
    }
    inspect = {execution::Status::Applied,
               counted ? books.ends : closing ? orders_->units(closing) : 0.0,
               fill.side == order_machine::Side::Buy ? opening : 0.0 - opening,
               orders_->account().fee_for(resolved, fill.steps, fx).amount};
    return false;
}

// What the other reduces of this scope leave. Each takes the units it names,
// sent before this one or behind it, and a share that still waits names none. A
// close of everything is no reduce, nor is a trail on an order that names units.
std::optional<double> NativeExecutionConsumer::unclaimed_units(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        double basis) const {
    // A row can leave the ring during this walk, so keep what is compared.
    const native_order::RequestHandle handle = live.handle();
    const native_order::Authority authority = live.authority;
    const auto position = read_position(engine);
    const auto& grid = requests_.instance_->quantity_step;
    for (const auto& other : requests_.live()) {
        const auto* units = std::get_if<native_order::RemainingUnits>(&other.remaining);
        if (!units || other.handle() == handle
            || !std::holds_alternative<native_order::Reduce>(other.request().intent)
            || !same_reduction_scope(authority, other.authority, position)) continue;
        // Count steps while both lie on the grid, so no step is lost to rounding.
        const auto balance = internal::balance_after(basis, units->q, grid);
        if (!balance) return std::nullopt;
        basis = balance->left;
    }
    return basis;
}

// The exposure a ScopeBasis::AtAcceptance fraction freezes, measured on the
// lots its owner names as build_terms_facts measures it at the candidate. The
// core checks the run, uniqueness and every member's liveness before it
// accepts this measurement.
std::optional<double> NativeExecutionConsumer::placement_scope_units(
        const NativeStrategyHost& engine, const order_machine::Scope& takes) const {
    if (takes.id.empty() && !takes.set) return orders_->units(std::abs(orders_->account().held()));
    const auto& unit = orders_->book_unit();
    detail::LotTotals::Balance balance;
    each_held(engine, takes, [&](const PyramidEntry& lot) { balance.add(lot.qty, unit); });
    const double units = balance.units(unit);
    if (!std::isfinite(units)) return std::nullopt;
    return units;
}

bool NativeExecutionConsumer::scope_boundary_units(const NativeStrategyHost& engine,
                                                   const order_machine::Scope& takes,
                                                   double units, bool or_more) const {
    const auto& unit = orders_->book_unit();
    detail::LotTotals::Balance balance;
    int beside = 1;  // with nothing held any size is more
    each_held(engine, takes, [&](const PyramidEntry& lot) {
        balance.add(lot, unit);
        beside = balance.compare(units, unit);
        // The sum only grows, so past the size no later lot can end there.
        return beside > 0;
    });
    return beside == 0 || (or_more && beside > 0) || added_up(engine, takes, units, false);
}

bool NativeExecutionConsumer::added_up(const NativeStrategyHost& engine, const order_machine::Scope& takes,
                                       double units, bool all) const {
    const auto& lots = engine.pyramid_entries_.raw();
    if (lots.size() < orders_->machine_.lots().size()) return false;
    const auto& unit = orders_->book_unit();
    const double parts = unit / order_action::quantity_unit;
    order_machine::OwnSum sum;
    bool met = false;
    orders_->machine_.each_lot(takes, [&](std::size_t place, const order_machine::Lot& lot) {
        const auto& held = lots[place];
        sum.add(held.qty, std::abs(lot.steps), held.uncounted / parts, unit);
        met = sum.is(units);
        return all || !met;
    });
    return met;
}

std::optional<double> NativeExecutionConsumer::resolve_sized_units(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const NativeExecutionTermsFacts& facts, double* asked, double lowered,
        ExecutionBooks* books) const {
    const auto* spec = spec_ptr();
    if (!spec) return std::nullopt;
    if (const auto* native_sized = sized_intent(live)) {
        if (native_sized->time != native_order::SizeTime::AtMatch) {
            if (asked) *asked = live.asked_units;
            return live.sizing_units;
        }
        double price = facts.default_resolved_price;
        if (native_sized->price != native_order::SizePrice::Resolved) {
            if (!live.sizing_price) return std::nullopt;
            price = *live.sizing_price;
        }
        orders_->rate(facts.active_fx);
        double quantity = 0.0;
        const auto units = bought_units(*native_sized, price, quantity, books);
        if (asked) *asked = asked_size(quantity);
        return units;
    }
    const auto* fraction = scope_fraction_intent(live);
    if (!fraction) return std::nullopt;
    const double held = facts.scope_exposure_units;
    const bool at_call = fraction->basis == native_order::ScopeBasis::AtAcceptance;
    auto scope = at_call ? live.sizing_scope : std::optional{held};
    if (scope && fraction->claim == native_order::ScopeClaim::NetOfSiblings) {
        requests_.rethrow_book_read_failure();
        scope = unclaimed_units(engine, live, *scope);
    }
    const double share = scope.value_or(0.0) * fraction->fraction;
    if (!std::isfinite(share) || share <= 0.0) return std::nullopt;
    // The share is cut in the unit that the book has room for now.
    if (orders_) make_room(0.0, books);
    // The share of a scope fixed at the call is the exact number asked for. The lot
    // it ends in remembers what the cut leaves out.
    if (at_call && asked) *asked = asked_size(share);
    const auto& declared = requests_.instance_->quantity_step;
    // Before the first run no book has a unit yet.
    const auto step = orders_ ? orders_->cut_step() : internal::counted_step(declared);
    const double units = order_machine::counted_size(share, step).units;
    // A share fixed at the call can ask for more than is held now. It stays the size of its
    // order: the group takes its part off it, and what is held bounds what the order closes.
    const bool more = share > held;
    // Everything that is held goes as it stands, on the grid or not, unless its group
    // takes some of it.
    if (share >= held) {
        const auto open = internal::balance_after(held, lowered, declared);
        if (!lowered || (open && open->left > 0.0 && !open->deducted))
            return more ? std::max(held, units) : held;
    }
    // Any other share is cut to whole steps, and less than one step is nothing.
    if (!units || (declared && !order_action::on_quantity_grid(units, declared))) return std::nullopt;
    return more ? units : std::min(held, units);
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::move_context(
        NativeDecisionContext& context, const NativeCoordinate& to, std::int64_t floor_ms) const {
    context.coordinate = to;
    context.decision_floor_ms = floor_ms;
    if (!read_input_interval(to.open_ms, context.input_interval)) context.input_interval = {};
    if (!read_script_interval(to.open_ms, context.script_interval)) context.script_interval = {};
}

void NativeExecutionConsumer::anchor_execution(
        NativeCurrentPointView& view, const native_order::MatchCursor& cursor, double resolved,
        uint64_t ordinal) const {
    move_context(view.decision, cursor.point, std::max(decision_floor(), cursor.point.effective_time_ms));
    view.price = resolved;
    view.quote_kind = NativeCurrentQuoteKind::ExecutionAnchor;
    view.quote_origin_ordinal = ordinal;
}

NativeCurrentPointView NativeExecutionConsumer::shown_point(const AppliedNotification& notice) const {
    const auto* place = std::get_if<AppliedNotification::Place>(&notice.point);
    if (!place) return std::get<NativeCurrentPointView>(notice.point);
    if (const auto& run = requests_.instance_; run && run->windows) ++run->windows->fill_work.pictures;
    NativeCurrentPointView view{current_frame_.context(), place->price,
                                NativeCurrentQuoteKind::ExecutionAnchor, notice.ordinal};
    move_context(view.decision, place->coordinate, place->floor_ms);
    return view;
}

const native_order::ExecutionAppliedEvent& NativeExecutionConsumer::fill_at(std::size_t row) const {
    return std::get<native_order::ExecutionAppliedEvent>(requests_.history_at(row));
}

template<class Copy>
const native_order::ExecutionAppliedEvent& NativeExecutionConsumer::copy_fill(std::size_t row, Copy& copy) {
    ++requests_.instance_->windows->fill_work.copies;
    return copy.emplace(fill_at(row));
}

NativeExecutionConsumer::FillWork NativeExecutionConsumer::fill_work() const noexcept {
    const auto& run = requests_.instance_;
    auto work = run && run->windows ? run->windows->fill_work : FillWork{};
    if (orders_) work.looks = orders_->looks();
    if (run) {
        work.checks = run->execution_checks;
        work.moves = run->execution_moves;
    }
    return work;
}

NativeCurrentExecutionResult NativeExecutionConsumer::current_outcome(std::size_t row) {
    const auto& event = requests_.history_at(row);
    if (const auto* applied = std::get_if<native_order::ExecutionAppliedEvent>(&event)) {
        ++requests_.instance_->windows->fill_work.copies;
        return *applied;
    }
    if (const auto* rejected = std::get_if<native_order::MatchRejectedEvent>(&event)) return *rejected;
    if (const auto* no_effect = std::get_if<native_order::NoEffectEvent>(&event)) return *no_effect;
    return std::get<native_order::CancelledEvent>(event);
}

std::size_t NativeExecutionConsumer::terminal_from_history(
        NativeStrategyHost& engine, const native_order::RequestHandle& cause_handle,
        const native_order::EvaluationContext& evaluation) {
    if (requests_.history().empty()) {
        throw std::logic_error("native terminal history is empty");
    }
    const auto row = requests_.history_end() - 1;
    const auto& event = requests_.history_at(row);
    if (!std::holds_alternative<native_order::MatchRejectedEvent>(event)
        && !std::holds_alternative<native_order::NoEffectEvent>(event)
        && !std::holds_alternative<native_order::CancelledEvent>(event)) {
        throw std::logic_error("native terminal outcome missing");
    }
    const native_order::EventId cause{cause_handle.run, command_ordinal(event)};
    const std::pair at{evaluation.cursor.point.effective_time_ms, evaluation.cursor.point.interval_index};
    drain_group(engine, cause, NativeFailureOperation::Settlement, at);
    end_children(engine, cause, at, NativeFailureOperation::Settlement, cause_handle);
    return failed() ? no_row : row;
}

std::size_t NativeExecutionConsumer::finish_without_fill(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation,
        std::optional<native_order::MatchRejectReason> rejection,
        std::optional<native_order::ExecutionTerms> attempted) {
    const CoreStep step = rejection
        ? requests_.apply_match_rejected(handle, evaluation, *rejection,
                                         std::move(attempted), next_timeline_ordinal_)
        : requests_.apply_no_effect(handle, evaluation, next_timeline_ordinal_);
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return no_row;
    }
    if (!settle_step(engine, step)) return no_row;
    return terminal_from_history(engine, handle, evaluation);
}

std::size_t NativeExecutionConsumer::end_turn(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation,
        std::optional<native_order::MatchRejectReason> rejection,
        const std::optional<native_order::ExecutionTerms>& attempted) {
    return finish_without_fill(engine, handle, evaluation, rejection, attempted);
}

std::size_t NativeExecutionConsumer::stop_fill(
        NativeStrategyHost& engine, std::uint64_t ordinal, execution::Status status, const char* text) {
    fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
        NativeFailureOperation::Settlement, ordinal, static_cast<uint32_t>(status)});
    render(engine, text);
    return no_row;
}

// The one-lot pass of a fill for its settlement: the one a program was shown, or the one
// that is made of what has traded.
struct NativeExecutionConsumer::FillPreview {
    detail::Room<FillStage::OneLot> kept;
    std::uint64_t generation = 0; // the settlements before it, where a program was shown it
    bool uneven = false; // the lot that it opens lies beside its count or the declared step
};

// Such a fill ends one lot, opens one, or does both. All that the settlement books of it
// follows from the trade, so no lot is read into a row. A lot whose size is not the count
// that has traded goes through a stage like any other fill.
[[gnu::always_inline]] inline bool NativeExecutionConsumer::settles_alone(
        const NativeStrategyHost& host, const NativeOrderLink::Delivery& row, double price,
        double fx, const FillNumbers& numbers, FillPreview& out) const {
    const auto& trade = row.fill;
    const auto& held = host.pyramid_entries_.raw();
    const auto closing = trade.steps - trade.opened;
    // At most one lot is held, and it is what this order closes.
    if (held.size() > 1 || held.empty() != !closing || trade.taken.size() != (closing ? 1u : 0u)
        || !FillStage::OneLot::enabled()) return false;
    const double closed = numbers.closed_units;
    if (closing) {
        const auto& cut = trade.taken.front();
        if (cut.index || cut.steps != closing || cut.remaining || held[0].qty != closed
            || held[0].entry_incarnation != cut.opening) return false;
    }
    const double opening = std::abs(numbers.opened_units);
    // The account has just booked this fill, so it says the position behind it, and it still
    // has the fee. Adding zero clears the minus sign that a short leaves at an average of zero.
    // The pass is written once, where it stays: a room that is cleared first is written twice.
    const auto& account = orders_->account();
    const auto& ticket = account.fee_for(price, trade.steps, fx);
    out.kept.emplace(trade.side == order_machine::Side::Buy ? PositionSide::LONG : PositionSide::SHORT,
                     host.position_side_ == PositionSide::LONG, closing != 0, closed, closed, opening,
                     ticket, orders_->units(std::abs(account.held())), account.average_price() + 0.0, fx,
                     opening ? row.uncounted : 0.0);
    if (opening) {
        const auto& step = requests_.instance_->quantity_step;
        out.uneven = row.uncounted != 0.0 || (step && !order_action::on_quantity_grid(opening, step));
    }
    return true;
}

// Completes the view of an attempt with the preview of its settlement and asks
// the program for its verdict. Without `asked` only the owner of the lots'
// excursions is consulted, by the preview's own rows. No answer means that the
// run has failed.
std::optional<NativePrecommitVerdict> NativeExecutionConsumer::consult_host(
        NativeStrategyHost& engine, const FillStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context, bool asked,
        native_order::ExecutionScope& scope, FillPreview& shown) {
    // The consumer's view is reused fill after fill (capacity only): the
    // caller writes its request and its units, all else is written here.
    NativePrecommitView& view = precommit_view_;
    const auto P = view.cursor.point.ordinal;
    view.scope = std::move(scope); // lent to the hook, back before the receipt
    view.account = execution::AccountEffectProjection{};
    view.closed_row_pnl.clear();
    view.settlement_readiness = execution::Status::Applied;
    const auto* span_host = asked
        ? dynamic_cast<const NativePrecommitRows*>(&engine) : nullptr;
    detail::ScratchArray<double> profits;
    const auto profit_bytes = engine.cache_policy_for_run().output_cache_bytes;
    detail::PreviewProfits output(view.closed_row_pnl,
                                  !asked || span_host ? &profits : nullptr, profit_bytes);
    struct GiveBack {
        NativePrecommitView& view;
        native_order::ExecutionScope& scope;
        std::size_t bytes;
        ~GiveBack() {
            // The receipt owns its selection. The callback borrows it only for this fill.
            scope = std::exchange(view.scope, execution::Book{});
            auto& rows = view.closed_row_pnl;
            if (rows.capacity() > bytes / sizeof(double)) std::vector<double>().swap(rows);
        }
    } give_back{view, scope, profit_bytes};
    shown.generation = settlement_generation_;
    view.settlement_readiness = stage.preview(engine, fill, context, view.account, output,
                                              settlement_carry_ ? &shown.kept : nullptr);
    auto verdict = NativePrecommitVerdict::Admit;
    if (asked) {
        if (view.settlement_readiness != execution::Status::Applied) return verdict;
        try {
            profits.discard_pages();
            verdict = span_host
                ? span_host->validate_precommit_rows(view, profits.data(), profits.size())
                : engine.validate_execution_precommit(view);
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement, P});
            render_exception(engine, e);
            return std::nullopt;
        } catch (...) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement, P});
            render_unclassified(engine, "native precommit callback exception");
            return std::nullopt;
        }
    }
    if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) {
        return std::nullopt;
    }
    if (verdict == NativePrecommitVerdict::AdmitWithHostMargin) {
        const auto* admitted_spec = spec_ptr();
        if (admitted_spec && (admitted_spec->initial_margin_fraction || admitted_spec->margin)) {
            StateFold digest;
            digest.run_base = requests_.identity().run_number;
            digest.h = precommit_digest_.h;
            digest.u(P);
            digest.u(static_cast<std::uint64_t>(verdict));
            hash_handle(digest, view.target);
            precommit_digest_.h = digest.h;
            ++precommit_digest_.count;
        }
    }
    return verdict;
}

std::optional<native_order::MatchRejectReason> NativeExecutionConsumer::agree_on_terms(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live, ExecutionBooks& books,
        std::optional<double> size, FillTerms& out) const {
    using Reason = native_order::MatchRejectReason;
    using Shape = native_order::OpeningShape;
    const bool unresolved = size_is_open(live);
    auto& terms = out.terms;
    out.restated = terms.shape != Shape::Transact || (terms.units && terms.units != size);
    // The host has the last word on the units, whenever they were worked out.
    if (terms.units) out.asked = 0.0;
    else terms.units = size;

    if (!unresolved && terms.units) return Reason::InvalidTerms;
    if (unresolved && !terms.units) return Reason::TermsUnresolved;
    // Only an OPENING may name a nondefault physical shape; a host-sized
    // close and a scope fraction settle through the ordinary
    // Transact/Reduce plan. A kernel-sized opening serves the same
    // ReverseTo / CloseOpposite shapes a HostSized{Open} does: the units
    // are the sized opening on the declared side, and the reversal
    // transaction closes the opposite book and opens them.
    if (!(sized_intent(live) || (unresolved && sized_opening(live))) && terms.shape != Shape::Transact)
        return Reason::InvalidTerms;
    if (terms.shape != Shape::Transact && terms.shape != Shape::ReverseTo
        && terms.shape != Shape::CloseOpposite)
        return Reason::InvalidTerms;
    if (terms.units && (!std::isfinite(*terms.units) || *terms.units < 0.0))
        return Reason::InvalidTerms;
    make_room(opening_units(live, &terms), &books);
    const auto& step = requests_.instance_->quantity_step;
    const auto& unit = orders_->book_unit();
    internal::QuantityBalance open{0.0, 0.0};
    if (unresolved) {
        open = open_balance(*terms.units, out.lowered, step);
        if (open.deducted > 0.0) out.asked = 0.0;
    }
    const auto own_sum = [&](double units) {
        return added_up(engine, terms.shape == Shape::CloseOpposite ? order_machine::Scope{} : books.takes,
                        units, true);
    };
    if (const auto refusal = execution_terms_refusal(terms, live, books.scope, books.other_side,
                                                     open.deducted, step, unit, own_sum))
        return refusal;
    out.reshaped = std::holds_alternative<native_order::ReverseTo>(live.request().intent)
        || terms.shape != Shape::Transact;
    if (out.reshaped && books.other_side.units(unit) == 0.0) return Reason::NoOppositeExposure;
    if (unresolved) out.open = open.left;
    return std::nullopt;
}

bool NativeExecutionConsumer::ask_for_terms(
        NativeStrategyHost& engine, const NativeExecutionTermsFacts& facts,
        native_order::ExecutionTerms& terms) {
    if (!listens(engine, HostHook::Terms)) return true;
    const auto P = facts.cursor.point.ordinal;
    try {
        terms = engine.resolve_execution_terms(facts);
        return true;
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                   NativeFailureOperation::Settlement, P});
        render_exception(engine, e);
    } catch (...) {
        fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                   NativeFailureOperation::Settlement, P});
        render_unclassified(engine, "native terms callback exception");
    }
    return false;
}

// The program sees the order and the turn that trade_call makes next, with the numbers that
// they get. Only its units can still change.
std::optional<native_order::ExecutionTerms> NativeExecutionConsumer::terms_of_call(
        NativeStrategyHost& engine, const native_order::MatchCursor& at, double price,
        const native_order::Request& sale) {
    const auto accepted = next_timeline_ordinal_;
    auto words = std::make_shared<native_order::RequestDefinition>();
    words->handle = {requests_.identity(), engine.next_order_incarnation_};
    words->request = named_sale(sale);
    words->birth = {accepted, at.point.effective_time_ms};
    words->origin = native_order::RequestOrigin::KernelLiquidation;
    NativeDriverPoint point;
    point.coordinate = at.point;
    point.coordinate.ordinal = accepted + 1;
    native_order::EvaluationContext eval;
    eval.cursor = make_cursor(point, at.t);
    eval.driver_class = classify_driver(point, at.point.path_phase > NativePathPhase::Open);

    native_order::LiveRequest row;
    row.traits = native_matching::order_traits(*words);
    row.definition = std::move(words);
    const auto* cut = std::get_if<native_order::Reduce>(&sale.intent);
    if (cut) row.remaining = native_order::RemainingUnits{std::get<native_order::ExplicitUnits>(cut->size).units};
    else row.remaining = native_order::RemainingFlattenAll{};

    // The program's clock stands as at that turn.
    if (eval.driver_class != native_order::DriverEligibilityClass::CurrentExecution)
        engine.current_bar_.timestamp = at.point.effective_time_ms;
    ExecutionBooks books;
    native_order::ExecutionTerms terms;
    terms.resolved_price = orders_->fill_price(price, row);
    const auto facts = build_terms_facts(engine, row, eval, books,
        native_order::NativeCandidatePriceKind::PointPrice, NativeCurrentPriceRule::AsPresented,
        price, terms.resolved_price);
    consuming_request_ = true;
    const bool answered = ask_for_terms(engine, facts, terms)
        && check_abort_or_projection(engine, NativeFailureOperation::Settlement, accepted + 1);
    consuming_request_ = false;
    if (!answered) return std::nullopt;
    return terms;
}

std::optional<order_machine::Steps> NativeExecutionConsumer::left_by_group(
        const native_order::LiveRequest& live, const FillTerms* agreed,
        const NativeOrderLink::Delivery* turn, const order_action::SizeStep& unit) const {
    const auto& request = live.request();
    // An order that names a target goes to it, whatever its group has traded.
    if (std::holds_alternative<native_order::NoGroup>(request.group)
        || std::holds_alternative<native_order::ReverseTo>(request.intent)) return std::nullopt;
    const double size = opening_units(live, agreed ? &agreed->terms : nullptr);
    if (size == 0.0) return std::nullopt;
    const std::optional<double> open = agreed ? agreed->open : std::nullopt;
    const auto& now = orders_->book_unit();
    if (turn && !open) {
        // The count of the turn and the size are compared in the unit of the turn. The book can
        // have another one by now. A finer one counts the same units, a larger one cuts what
        // does not fill it.
        const auto steps = turn->fill.steps;
        if (steps == order_machine::counted_size(size, unit).steps) return std::nullopt;
        return order_machine::recount(steps, unit, now);
    }
    std::optional<order_machine::Steps> left;
    if (open) {
        // The cut of a size that was open has waited for it.
        const auto cut = orders_->lowered_steps(live, turn);
        left = orders_->named_steps(size);
        if (left) *left -= turn ? order_machine::recount(cut, unit, now) : cut;
    } else if (const auto* order = orders_->order_of(live.handle().incarnation)) {
        // Only a look ahead comes without a turn, and its order still waits in the queue.
        left = order->steps;
    }
    const auto said = orders_->named_steps(open.value_or(size));
    return left == said ? std::nullopt : left;
}

std::optional<NativeExecutionConsumer::TurnEnd> NativeExecutionConsumer::work_out_terms(
        NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const native_order::EvaluationContext& evaluation, double raw_price,
        native_order::NativeCandidatePriceKind price_kind, NativeCurrentPriceRule price_rule,
        bool shared_cursor_collision, const NativeOrderLink::Delivery* delivery,
        ExecutionBooks& books, FillTerms& out, const native_order::ExecutionTerms* named) {
    using Reason = native_order::MatchRejectReason;
    const auto P = evaluation.cursor.point.ordinal;
    const auto ends = [](std::optional<Reason> rejection,
                         std::optional<native_order::ExecutionTerms> attempted = std::nullopt) {
        return TurnEnd{false, rejection, std::move(attempted)};
    };
    const TurnEnd stopped{true, std::nullopt, std::nullopt};
    ++requests_.instance_->windows->fill_work.terms;

    const bool unresolved = size_is_open(live);
    // What its group has taken waits until the size is known.
    out.lowered = unresolved ? orders_->lowered(live, delivery) : 0.0;
    auto& terms = out.terms;
    const double default_resolved_price = terms.resolved_price;
    auto facts = build_terms_facts(engine, live, evaluation, books, price_kind, price_rule, raw_price,
                                   default_resolved_price, shared_cursor_collision);
    // Publish a deferred quantity before asking for the price and shape.
    std::optional<double> kernel_units;
    if (unresolved && !host_sized_intent(live)) {
        kernel_units = resolve_sized_units(engine, live, facts, &out.asked, out.lowered, &books);
        if (kernel_units) facts.remaining = native_order::RemainingUnits{*kernel_units};
    }
    if (named) terms = *named;
    else if (!ask_for_terms(engine, facts, terms)) return stopped;
    // A virtual can invoke a guarded public entry point and latch the run,
    // request abort, or perturb projection state without throwing.
    if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) return stopped;
    const auto rejection = agree_on_terms(engine, live, books, kernel_units, out);
    if (!identity_terms(terms, default_resolved_price)) out.attempt = terms;
    // An order of a known size that finds no other side names only terms that differ from its own.
    if (rejection == Reason::NoOppositeExposure && !unresolved) return ends(rejection, out.attempt);
    if (rejection) return ends(rejection, terms);
    out.trigger_level = facts.trigger_level;
    out.scope = std::move(facts.scope);
    out.fx = facts.active_fx;
    out.is_buy = facts.is_buy;
    if (invalid_price_override(terms.resolved_price, default_resolved_price)) {
        if (evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution) {
            engine_command_value_invalid_or_count("slippage.fill_price", EngineValueStage::slippage,
                                                  EngineValueReason::nonfinite);
            throw std::overflow_error("native current price is not finite");
        }
        return ends(Reason::NonpositivePrice, out.attempt);
    }
    return std::nullopt;
}

bool NativeExecutionConsumer::bind_terms(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation,
        native_order::TermsResolvedInput input, const FillTerms& agreed) {
    // A bound request records only the price here. The execution plan
    // carries its shape without a second quantity binding.
    if (!agreed.open) input.terms.shape = native_order::OpeningShape::Transact;
    const CoreStep step = requests_.apply_terms(handle, evaluation, input,
                                                next_timeline_ordinal_, agreed.lowered);
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return false;
    }
    if (settle_step(engine, step)) return true;
    fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Settlement,
                               evaluation.cursor.point.ordinal});
    render(engine, "native terms preparation did not produce a mutation");
    return false;
}

std::size_t NativeExecutionConsumer::consume_matched_request(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation, double raw_price,
        double default_resolved_price,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, bool shared_cursor_collision,
        NativeOrderLink::Delivery& traded, HeldOrder& held, const NativeOrderLink::Take& take,
        const native_order::ExecutionTerms* named) {
    using Reason = native_order::MatchRejectReason;
    const auto P = evaluation.cursor.point.ordinal;
    const bool current = evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution;
    try {
        // Held: a matched row may stand outside the heap (a bound close is
        // refreshed where it stands), and the reads below walk other rows --
        // a NetOfSiblings fraction's sibling claims read the whole book, a
        // cohort target reads its lots' rows -- through the small ring that
        // would let a bare copy go.
        const native_order::LiveRequest* live = held.get();
        // A current execution leaves the presented clock at the host frame.
        if (!current) engine.current_bar_.timestamp = evaluation.cursor.point.effective_time_ms;

        // A host without a precommit hook (listens) is not consulted: its
        // verdict is the default Admit. The preview moves no state and is read
        // by the hook alone, except that building its closing rows consults a
        // host that owns lot excursions, so it is still built for such a host,
        // which is asked exactly as often as before. No other fill has a view.
        const bool consulted = listens(engine, HostHook::Precommit);
        const bool shows = consulted || engine.lot_excursion_hook_;
        const bool answers = listens(engine, HostHook::Terms);
        const bool closes = native_matching::closes_only(*live);
        // Most orders fill in the units that they name, at the price they were
        // offered. Such a fill needs its rate, the level it works at and the
        // count of the lots. The rest is worked out only for an order that the
        // book sizes or shapes, and for a program that answers for the terms.
        ExecutionBooks books;
        detail::Room<FillTerms> agreed;
        FillTerms* told = nullptr; // these terms, for such an order alone
        double resolved_price = default_resolved_price;
        double execution_fx = 1.0;
        double asked = 0.0;
        std::optional<double> trigger_level; // none at market
        std::optional<double> counted; // the units of a size that was open, or of the turn's count
        auto shape = native_order::OpeningShape::Transact;
        bool is_buy = false;
        const double unit = orders_->book_unit(); // of the counts that came with the turn
        if (answers || sized_by_book(*live)) {
            told = &agreed.emplace();
            told->terms.resolved_price = default_resolved_price;
            if (const auto end = work_out_terms(engine, *live, evaluation, raw_price, price_kind,
                                                price_rule, shared_cursor_collision, &traded, books,
                                                *told, named)) {
                if (end->stopped) return no_row;
                return end_turn(engine, handle, evaluation, end->rejection, end->attempted);
            }
            resolved_price = told->terms.resolved_price;
            execution_fx = told->fx;
            asked = told->asked;
            trigger_level = told->trigger_level;
            counted = told->open;
            shape = told->terms.shape;
            is_buy = told->is_buy;
        } else {
            // A close asks for its own lots, so nobody has to count the book for it.
            if (closes) orders_->read_scope(*live, books.takes);
            else count_book(engine, books);
            execution_fx = orders_->queue().rate(decision_rate(fx_time(evaluation.cursor.point)));
            // An opening has its side from this, and a level counts from one side.
            const bool at_price = !std::holds_alternative<native_order::MarketReady>(live->trigger_state);
            if (at_price || !closes) is_buy = orders_->buys(*live);
            if (at_price) trigger_level = working_level(*live, is_buy);
            // A hook that an earlier fill called can have asked for the end of the run. From
            // here to the fill the program is asked again only where the fill is shown.
            if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P))
                return no_row;
            make_room(opening_units(*live, nullptr), &books);
            // A close of everything is sized by the lots that it takes.
            if (closes && !shows && closes_all(*live)) size_held(engine, books, traded);
        }
        // Few turns end without a fill. Only then somebody asks which terms the order came to.
        const auto end_here = [&](std::optional<Reason> why) __attribute__((always_inline)) {
            return end_turn(engine, handle, evaluation, why, told ? told->attempt : std::nullopt);
        };
        // An opening trades the count of its turn, if the book still counts in that unit.
        // Everything else is measured against what is held now, and so is an opening where a
        // size there can say more than its count.
        bool sized = traded.fill.steps && orders_->book_unit() == unit && !closes
            && !(told && told->reshaped) && !NativeOrderLink::needs_terms(*live);
        if (sized) {
            orders_->size_up(traded);
            sized = traded.fill.opened == traded.fill.steps || !beyond_counts(engine, *live);
        }
        // Any other opening asks what its group leaves of it.
        const auto own_count = sized || closes ? std::nullopt : left_by_group(*live, told, &traded, unit);
        if (sized) {
            // Its group or the run can have cut the order. A full transaction spends its literal
            // remaining amount; reconstructing it from the step count can lose its low bits.
            const auto& left = std::get<native_order::RemainingUnits>(live->remaining);
            counted = order_machine::as_written(left.q, traded.fill.steps, orders_->book_unit());
        }
        // Which lots it can take. A close and the terms have asked for them, and an order
        // that only opens takes none.
        if (!closes && !told && !(sized && traded.fill.opened == traded.fill.steps))
            orders_->read_scope(*live, books.takes);
        // Whoever is asked on the way hears of the lots that the order would take,
        // and an answer for the terms can have edited one. For all others the order
        // trades first, and its lots are read once, from what has traded.
        bool cuts = shows || answers || !counts_decide(engine, *live, sized ? &traded : nullptr);
        // The notice of a margin call also tells what was held in front of its sale.
        const bool margin_sale = native_matching::has_trait(*live, native_order::order_trait::margin_sale);
        const double units_before = margin_sale ? position(engine).signed_units : 0.0;
        detail::Room<FillStage> stage; // of a fill whose lots have to be read
        ResolvedCandidate candidate;
        FillNumbers inspect;
        bool looked = false;
        const auto inspect_fill = [&]() __attribute__((always_inline)) {
            looked = true;
            // Made where it stays: a copy of the whole would wait for the words just written.
            ::new (static_cast<void*>(&candidate.physical)) native_order::ExecutionPlan(
                plan_of(*live, is_buy, shape, counted, books));
            cuts = inspect_candidate(engine, *live, books, stage, traded, resolved_price, execution_fx,
                                     candidate.physical, sized, asked, own_count, cuts, inspect);
        };
        // An order that would open at a price that it doesn't take ends before its terms are
        // bound. One that only spends held units goes on.
        const bool no_plan_terminal = told && told->open == 0.0; // it has no plan to inspect
        if (rarely(resolved_price <= 0.0) && !no_plan_terminal
            && !NativeOrderLink::funding(live->request()).takes(resolved_price, true)) {
            inspect_fill();
            if (inspect.opened_units != 0.0) return end_here(Reason::NonpositivePrice);
        }
        if (trigger_level && !no_plan_terminal) {
            const auto cap = grid_limit_cap(*spec_ptr(), *live, trigger_level, is_buy);
            if (cap && std::isfinite(resolved_price)
                && native_matching::protect_limit(resolved_price, *cap, is_buy) != resolved_price)
                return end_turn(engine, handle, evaluation, Reason::InvalidTerms,
                                told ? told->terms : native_order::ExecutionTerms{resolved_price});
        }

        if (told && (told->open || told->attempt)) {
            if (!bind_terms(engine, handle, evaluation,
                            {price_kind, shared_cursor_collision, raw_price, default_resolved_price, told->terms},
                            *told)) {
                return no_row;
            }
            held = requests_.hold_live(handle);
            live = held.get();
            if (!live) return terminal_from_history(engine, handle, evaluation);
        }

        // A close that was sent between two declared steps came in because it ended with a
        // lot. The machine asks that of what is left of it now, and needs the size as sent.
        if (native_matching::has_trait(*live, native_order::order_trait::names_cut)
            && requests_.instance_->quantity_step > 0.0) {
            const auto& reduce = std::get<native_order::Reduce>(live->request().intent);
            asked = std::get<native_order::ExplicitUnits>(reduce.size).units;
        }
        // One that was sized by that look keeps its answer.
        if (sized || !looked) inspect_fill();
        if (inspect.status != execution::Status::Applied) {
            if (inspect.status == execution::Status::NoEffect) return end_here(std::nullopt);
            // A quantity the settlement cannot book exactly on this book is that
            // request's refusal, not the run's failure: the request ends with a
            // typed MatchRejected and nothing moves (the representable-quantity refusal change).
            if (inspect.status == execution::Status::UnrepresentableQuantity)
                return end_here(Reason::UnrepresentableQuantity);
            return stop_fill(engine, P, inspect.status, "native settlement inspection failed");
        }
        // Lent to a hook on the way. The receipt takes it over.
        native_order::ExecutionScope scope =
            told ? std::move(told->scope) : receipt_scope(engine, *live, books.takes);
        // Only a close on a roster waits for more lots.
        traded.fill.left = books.takes.waits_on(false)
            ? orders_->rest_of(*live, books.takes, traded, inspect.closed_units) : 0;
        const int64_t cycle_before = engine.position_cycle_seq_;
        requests_.make_room_for_fill(held);
        live = held.get(); // in the book from here on, if it was a copy of a spilled row
        execution::PhysicalExecutionContext ctx;
        ctx.effective_time_ms = evaluation.cursor.point.effective_time_ms;
        ctx.interval_index = evaluation.cursor.point.interval_index;
        ctx.account_fx = execution_fx;
        // The highest price that the order has from its call. For a size or a shape that the
        // host gives it here the money is asked here.
        std::optional<double> highest;
        if (!told || !told->restated) highest = take.highest();
        const bool too_high = highest && take.too_high(resolved_price);
        // The host is asked before the run's own limits and the money, so it
        // also hears of an opening that one of them then refuses. Above its highest price
        // an order is refused whatever the host would say.
        FillPreview shown;
        if (shows && !too_high) {
            NativePrecommitView& view = precommit_view_;
            view.target = handle;
            view.definition = live->definition;
            view.cursor = evaluation.cursor;
            view.plan = candidate.physical;
            view.raw_price = raw_price;
            view.resolved_price = resolved_price;
            view.inspected_closed_units = inspect.closed_units;
            view.inspected_opened_units = inspect.opened_units;
            view.inspected_current_ticket = inspect.current_ticket;
            view.current = current;
            const auto answer = consult_host(engine, *stage, fill_numbers(*live, resolved_price), ctx,
                                             consulted, scope, shown);
            if (!answer) return no_row;
            if (*answer == NativePrecommitVerdict::Refuse) return end_here(Reason::HostPrecommit);
            // The host can take the question of the money over. The order then trades at any
            // price, and the account is not asked.
            if (*answer == NativePrecommitVerdict::AdmitWithHostMargin)
                highest = std::numeric_limits<double>::infinity();
        }
        // The order trades what it was quoted, and what has moved is written over the quote.
        const auto opening = traded.fill.opened, closing = traded.fill.steps - opening;
        if (closing) finish_script_hash();
        // The hooks of an earlier fill can have asked or traded at a later moment's rate.
        orders_->rate(execution_fx);
        orders_->settle(traded, take, books.takes, traded.fill, inspect.closed_units, resolved_price,
                        highest);
        // A refused turn leaves the book as it was and says what was in the way.
        if (traded.fill.refused) return end_here(NativeOrderLink::reason(traded.fill.refused));
        const auto& account = orders_->account();
        // Allocate before financial effects, with geometric growth rather than
        // recopying the complete observation/notification prefix on each fill.
        auto& windows = *requests_.instance_->windows;
        const bool keeps_account = retention() != NativeEventRetention::Window;
        if (keeps_account)
            windows.accounts.prepare(account_log_, requests_.instance_->policy.event_cache_bytes);
        windows.notifications.prepare(applied_notifications_, requests_.instance_->policy.event_cache_bytes, true);
        const auto row = requests_.history_end();
        // The fill with the names that its rows show.
        const auto words = [&] {
            if (auto* work = order_action::TradeWork::active) ++work->fill_texts;
            auto fill = fill_numbers(*live, resolved_price);
            fill.id = live->request().label;
            fill.comment = live->request().comment;
            return fill;
        };
        // Where the driver keeps the lots itself, it writes the fill into the rows, the balance and
        // the position, and leads the numbers of the bar.
        bool keeps_lots = false;
        const auto own = [&]() -> execution::Result {
            keeps_lots = true;
            // The machine trades the lots that it has named, so a stage of the quote is the
            // stage of the fill. Without one the settlement goes by what has traded, and only
            // a book with other lots in it still needs the stage.
            const bool as_quoted = traded.fill.opened == opening && traded.fill.steps - opening == closing;
            if (!cuts && !(as_quoted
                    && settles_alone(engine, traded, resolved_price, execution_fx, inspect, shown))) {
                auto& made = stage.emplace();
                stage_cuts(made, engine, traded, candidate.physical, execution_fx, orders_->book_unit(),
                           requests_.instance_->quantity_step, orders_.get());
                if (made.status != execution::Status::Applied) {
                    stop_fill(engine, P, made.status, "native settlement inspection failed");
                    return {};
                }
                made.ticket = account.fee_for(resolved_price, traded.fill.steps, execution_fx);
                made.phase = FillStage::Phase::Ready;
            }
            // The fill is booked. The rows, the balance and the position now take the account's own
            // numbers. Adding zero clears the minus sign that a short leaves at an average of zero.
            if (stage) {
                stage->booked_cuts = &traded.closed;
                stage->after_qty = orders_->units(std::abs(account.held()));
                stage->after_price = account.average_price() + 0.0;
                stage->after_fees = account.open_fees();
            }
            const auto generation = settlement_generation_++;
            const auto& order = live->request();
            // Only a program that is shown the fill can have settled another one since.
            if (shown.kept && (!shows || generation == shown.generation)) {
                shown.kept->booked_cuts = &traded.closed;
                shown.kept->after_fees = account.open_fees();
                const detail::FillView fill(resolved_price, order.label, order.comment,
                                            live->handle().incarnation, close_cause_for(*live->definition));
                carried_settlements_ += shows;
                return shown.kept->settle_kept(engine, fill, ctx);
            }
            const auto fill = words();
            stage->exit_id = fill.id;
            return engine.commit_native_settlement_stage(*stage, fill, ctx);
        };
        // Settled where the journal reads it.
        native_order::CommittedExecutionFacts committed{
            orders_->queue().write(words, own), cycle_before, engine.position_cycle_seq_};
        const auto& settled = committed.result;
        if (settled.status != execution::Status::Applied)
            return failed() ? no_row // the stage has said why
                : stop_fill(engine, P, settled.status, "native settlement commit failed");
        if (keeps_lots)
            uneven_lots_ = (stage ? stage->uneven : shown.uneven)
                || (uneven_lots_ && !engine.pyramid_entries_.empty());
        // The order leaves the book with its last fill. A sale for missing margin is still to be
        // named in the receipt of its call.
        native_order::DefinitionRef sale;
        if (margin_sale) sale = live->definition;
        const native_order::EventId applied_id{handle.run, next_timeline_ordinal_};
        const native_order::WorkingRequestCore::FillProposal proposal{
            evaluation.cursor, candidate.physical, scope, raw_price, resolved_price,
            inspect.closed_units, inspect.opened_units, inspect.current_ticket,
            books.position.step() > 0.0, traded.spent && !traded.fill.left, traded.fill.left};
        if (!apply_execution(engine, held, proposal, committed, P)) return no_row;
        // The fill marks earlier lots. Settlement appends a new lot
        // last; its own price is only the starting comparison.
        apply_excursion(engine, resolved_price,
                        inspect.opened_units != 0.0 ? Mark::OpeningFill : Mark::Fill);
        // The position with every cut in it. Only a kept row and the receipt of a sale name it.
        const double settled_units = keeps_account || sale ? position(engine).signed_units : 0.0;
        // The equity with this fill's fees paid, at the fill's rate and before the next look
        // of the account. The limits count it as well.
        const double equity = keeps_account || sale || risk_limits()
            ? account.equity_at(resolved_price, execution_fx) : 0.0;
        record_execution_account(engine, applied_id.ordinal, evaluation.cursor.point.effective_time_ms,
                                 equity, settled_units, keeps_account, inspect.closed_units > 0.0);
        if (keeps_lots) {
            if (report_every_look_) engine.fold_equity_at(resolved_price, execution_fx);
            engine.bar_index_ = ctx.interval_index;
        }
        // L4: the margin receipt of a kernel-issued liquidation follows its
        // own fill directly, before any dependency mutation of that fill.
        std::optional<std::size_t> margin_call;
        if (sale) {
            margin_call = record_margin_sale(engine, sale, applied_id, evaluation.cursor, traded.fill,
                                             inspect.closed_units, resolved_price, equity,
                                             units_before, settled_units);
            if (failed()) return no_row;
        }
        if (inspect.opened_units != 0.0) orders_->queue().opened(row);
        // Few fills reach anybody else: a child, a close whose last lot they took, an order of
        // their group.
        if (orders_->reaches_others(handle.incarnation) || !windows.due.empty())
            drain_after_applied(engine, applied_id, handle, row, evaluation);
        if (failed()) return no_row;
        // A turn of the queue has a place and a price of its own. A program's own execution
        // trades at the point that is presented to it, and shows that one.
        auto& notice = enqueue_applied_notification(row, applied_id.ordinal, evaluation.cursor, resolved_price);
        if (current) notice.point = current_frame_->point;
        notice.margin_call_index = margin_call;
        notice.note(settled.first_trade_index, settled.closed_trade_count);
        return row;
    } catch (const std::bad_alloc& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Settlement, P});
        render_exception(engine, e);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::SettlementFailure, NativeFailureOperation::Settlement, P});
        render_exception(engine, e);
    } catch (...) {
        fail(engine, NativeFailure{NativeFailureCode::Unexpected, NativeFailureOperation::Settlement, P});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native settlement exception");
    }
    return no_row;
}

bool NativeExecutionConsumer::quiet_piece(
        NativeStrategyHost& engine, const NativeDriverPoint& from, std::int64_t last_ms,
        std::size_t walked, QuietPiece& piece) {
    const auto& at = from.coordinate;
    auto& prices = piece.prices;
    // The run's limits have been asked at the opening already. Behind it
    // only a fill or the closing calculation asks them again.
    if (!quiet_point_match_ || !orders_ || !spec_ptr() || notification_count()
        || driver_mark_count_ < 2 // the first price of a run has none before it
        || requests_.book_failed() // the ordinary visit ends the run
        || calculates_on_points()) return false;
    // At the opening nothing has happened yet.
    if (!walked && next_timeline_ordinal_ != at.ordinal + 1) return false;
    // What lies before a walked price is over, for the caller too.
    for (std::size_t i = 1; i < walked; ++i) prices[i - 1] = prices[walked - 1];
    // A walked price has left its mark, and a lot that was opened at it afterwards never sees it.
    double low = prices.back(), high = low;
    for (std::size_t i = walked; i != prices.size() - 1; ++i) {
        low = std::min(low, prices[i]);
        high = std::max(high, prices[i]);
    }
    piece.low = low;
    piece.high = high;
    piece.last_ms = last_ms;
    piece.walked = walked;

    // All of them take one rate here, and the account asks for its margin at that rate.
    // The last print can have a later time than the others, but only a list of rates can
    // have another one for it.
    piece.rate = decision_rate(fx_time(at));
    if (!std::isfinite(piece.rate)
        || (!engine.account_currency_fx_timestamps_.empty()
            && piece.rate != decision_rate(fx_time(at.open_ms, last_ms)))) return false;
    orders_->rate(piece.rate);
    // The way departs from the first of them, also if that one was walked.
    if (!orders_->quiet_prices(std::min(low, prices[0]), std::max(high, prices[0]), prices)) return false;

    // The machine has said yes for every order that it holds.
    piece.meet = orders_->unmet();
    // A close that was sent behind the opening meets its lots on the next way. That one is walked.
    if (piece.meet && walked) return false;
    // A close meets its lots at the first price only if it may trade there.
    return !piece.meet || orders_->latest_decision_ <= at.effective_time_ms;
}

order_machine::Band NativeExecutionConsumer::quiet_band() {
    return orders_->quiet_band(risk_limits() != nullptr);
}

// No order trades on a quiet way. So a close that meets its lots at its first price needs
// nothing but the position. If that isn't enough for one of them, they take a turn like any other.
void NativeExecutionConsumer::meet_lots(
        NativeStrategyHost& engine, const NativeDriverPoint& opening) {
    if (hold_lots(engine, opening)) return;
    Turns turns(*this, engine, opening);
    turns.open();
    start_orders(turns, orders_->meet(true));
}

bool NativeExecutionConsumer::hold_lots(NativeStrategyHost& engine, const NativeDriverPoint& opening) {
    const auto ordinal = next_timeline_ordinal_;
    const auto bound = requests_.bind_held(
        orders_->unmet(), make_cursor(opening, 0.0), read_position(engine), ordinal);
    if (!bound) return false;
    // They are named only for a turn, and here to be held against the journal.
#ifdef NDEBUG
    orders_->meet(false);
#else
    const auto known = requests_.shown();
    auto& met = orders_->meet(true);
    requests_.shown(known);
#endif
    catch_up_timeline();
#ifndef NDEBUG
    // The machine names them in the same order.
    for (std::size_t i = 0; i < met.size(); ++i) {
        const auto* close = requests_.live_.find(met[i].incarnation);
        assert(std::get<native_order::BookClose>(close->authority).binding_event.ordinal == ordinal + i);
    }
    met.resize(0);
#endif
    return true;
}

bool NativeExecutionConsumer::begin_way(
        NativeStrategyHost& engine, const NativeDriverPoint& from, bool walked,
        std::optional<bool> print) {
    if (!walked) {
        orders_->pass_print(from.raw_price);
        if (orders_->unmet()) {
            meet_lots(engine, from);
            if (failed()) return false;
#ifndef NDEBUG
            for (std::size_t i = 0; i != requests_.live_.size(); ++i)
                assert(!std::holds_alternative<native_order::UnboundBookClose>(requests_.live_[i].authority)
                       || !requests_.live_[i].priced_book_close());
#endif
        }
        raise_floor(from.coordinate.effective_time_ms);
    }
    // Behind an event a path departs as from a calculation. To the next sample there is none.
    // A close of the position has taken a number where it met its lots, one of a roster none.
    if (!print && next_timeline_ordinal_ != from.coordinate.ordinal + 1) orders_->start(from.raw_price);
    return true;
}

// On a quiet way nobody is asked and nothing is looked at. It departs from `from`, which has its
// number: the opening of the bar, or the last price that was walked. The others take their
// numbers together and leave what the last of them leaves.
template<class PrintAt>
void NativeExecutionConsumer::keep_way(
        NativeStrategyHost& engine, const NativeDriverPoint& from,
        const QuietPiece& piece, std::optional<bool> print, const PrintAt& print_at) {
    constexpr std::size_t all = std::tuple_size_v<order_machine::Machine::Prints>;
    const std::size_t points = all - piece.walked;
    open_point_epoch(points);
    quiet_points_ += points;
    assert(piece.meet == orders_->unmet());
    if (!begin_way(engine, from, piece.walked != 0, print)) return;
    // The report of a run that asks for every look measures at each of the prices.
    if (report_every_look_ && declares(HostHook::Halt))
        for (std::size_t i = piece.walked; i != all; ++i)
            engine.observe_native_halt(piece.prices[i], piece.rate);
    const std::size_t first = std::max<std::size_t>(piece.walked, 1), others = all - first;
    // A log has a row for each price. Without one they are only counted.
    if (retention() == NativeEventRetention::Full || retire_every_point_
        || next_timeline_ordinal_ > std::numeric_limits<uint64_t>::max() - others) {
        for (std::size_t i = first; i != all; ++i) record_driver(print_at(i, take_ordinal(engine)));
    } else {
        next_timeline_ordinal_ += others;
        dropped_drivers_ += others;
        last_driver_ordinal_ = next_timeline_ordinal_ - 1;
    }
    orders_->pass_print(piece.prices[all - 1], others);
    requests_.instance_->last_print = last_driver_ordinal_;
    // A lot is at its best and at its worst at the highest and the lowest price.
    apply_way_excursion(engine, piece.low, piece.high);
    // The account has looked at each of them, and keeps its last look alone.
    orders_->keep_look(piece.prices[all - 1]);
    raise_floor(piece.last_ms);
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::leave_price(
        NativeStrategyHost& engine, const NativeDriverPoint& point, double fx) {
    if (declares(HostHook::Halt)) engine.observe_native_halt(point.raw_price, fx);
    apply_excursion(engine, point.raw_price);
    if (!failed()) requests_.instance_->windows->turn.reset();
}

void NativeExecutionConsumer::begin_turns(Turns& turns) {
    const auto& point = *turns.point;
    // A read of the file that failed in a hash, where nobody could throw, ends the run here.
    if (requests_.book_failed()) requests_.rethrow_book_read_failure();
    requests_.instance_->last_print = point.coordinate.ordinal;
    turns.open();
}

void NativeExecutionConsumer::end_way() {
    orders_->machine_.way.crossed.reset();
    orders_->machine_.way.falls.reset();
    orders_->back_.reset();
}

// The newest order stands behind all others, also one that was moved under its handle. What was
// sent since the last print stays in memory as long as another row can leave it.
bool NativeExecutionConsumer::was_sent(std::uint64_t since) const {
    const auto& rows = requests_.live_;
    return !rows.empty() && rows.back().priority() >= since;
}

// A run of the machine goes to a price and asks here who trades there and how. The driver ends
// the price in passed(), ahead of the calculations at it.
struct NativeExecutionConsumer::PriceHost : Turns, order_machine::Host {
    const Bar& bar; // of a calculation at every point, and of the closing one
    const order_machine::When when;
    // An order trades at a point if its call came before the point was announced. This is the
    // last later call that still can: at an opening the last one of its own hook, on the way
    // every one.
    std::uint64_t newest_call = 0;
    std::optional<NativeOrderLink::Visit> visit; // while the orders have their turns
    FillReceipt last;
    double fx = 0;
    bool account = false; // an order of the account can have its turn here: a print, or where a way begins
    bool again = false;   // it has had it, and the account looks once more
    bool closing = false; // this point has no calculation but the closing one

    PriceHost(NativeExecutionConsumer& driver, NativeStrategyHost& engine, const Bar& bar,
              order_machine::When when)
        : Turns(driver, engine), bar(bar), when(when) {}

    // The next price. Each opens a new budget, and those on the way to it share it. The account
    // and the halt use the same rate, also where nobody has a turn. True if no order stands that
    // could have one here.
    bool arrive(const NativeDriverPoint& price, double departs, bool way, std::uint64_t newest) {
        point = &price;
        from = departs;
        continuous = way;
        newest_call = newest;
        account = !way && price.matching;
        again = false;
        driver.open_point_epoch();
        fx = driver.decision_rate(driver.fx_time(price.coordinate));
        driver.orders_->rate(fx);
        return driver.quiet_point_match_ && driver.requests_.live().empty()
            && driver.orders_->quiet(price.raw_price, price.raw_price);
    }
    void begin_turns_here() {
        driver.begin_turns(*this);
        visit.emplace(*driver.orders_, *point, *this, newest_call);
        visit->at = point->raw_price;
    }
    void leave() {
        if (visit) {
            visit->finish();
            visit.reset();
            if (driver.failed()) return;
            if (!continuous) driver.end_way(); // a way ends later, behind the last look at its end
        }
        if (!driver.failed()) driver.leave_price(engine, *point, fx);
    }

    // Every order of the program has its number for a key, and `give` gives it its turn. One of the
    // account has a name.
    template<class Give>
    void give_turn(const order_machine::Order& order, double raw, const Give& give) {
        if (order.terms.key.number()) give();
        else again |= driver.receive_call(*this, order, raw);
    }
    void at_turn(const order_machine::Order& order, double raw, double price,
                 const order_machine::Machine::Preferred&, const order_machine::Machine::Take& take,
                 std::size_t) override {
        give_turn(order, raw, [&] { visit->at_turn(order, raw, price, take); });
    }
    bool trades_here(const order_machine::Order& order) override {
        return order.margin ? account : visit->trades_here(order);
    }
    std::optional<std::uint64_t> announced() override { return point->coordinate.ordinal; }
    bool met_print(const order_machine::Order& order) override { return !visit || visit->met_print(order); }
    void filled(const order_machine::Fill&) override {} // each turn books its own
    bool has_booked() override { return last.has_value(); }
    void calculate(double, bool) override {
        driver.calculate_at_stop(engine, *point, last);
        if (when.every_point && !std::exchange(closing, false)) driver.recalculate_at_point(engine, bar, *point);
        last.reset();
    }
};

// A price of a live bar.
struct NativeExecutionConsumer::LivePrice final : PriceHost {
    const bool printed; // no print: the opening of an interval without one

    LivePrice(NativeExecutionConsumer& driver, NativeStrategyHost& engine, const NativeDriverPoint& price,
              const Bar& bar, order_machine::When when, std::uint64_t newest)
        : PriceHost(driver, engine, bar, when),
          printed(price.coordinate.provenance == NativePriceProvenance::ObservedPrint) {
        point = &price;
        newest_call = newest;
    }

    // `opens`: a bar, or that interval.
    void walk(bool opens) {
        const auto& orders = driver.orders_;
        if (driver.failed() || !driver.spec_ptr() || !orders) return;
        const double price = point->raw_price;
        bool quiet = arrive(*point, price, false, newest_call);
        if (!quiet) {
            driver.begin_turns(*this);
            quiet = driver.quiet_point_match_ && orders->quiet_print(price, opens);
            visit.emplace(*orders, *point, *this, newest_call);
            if (opens) visit->at = price;
        }
        if (quiet) ++driver.quiet_points_;
        order_machine::Run run(orders->machine_, when, *this, true);
        if (printed) run.print(price, opens, quiet);
        else run.carried_open(price, quiet);
    }
    bool passed(double) override {
        leave();
        driver.finish_fill_print(engine, &last, point);
        if (printed && !driver.failed()) driver.raise_floor(point->coordinate.source_price_time_ms);
        return false;
    }
    void calculate(double price, bool closing) override {
        PriceHost::calculate(price, closing);
        driver.trade_behind_calculation(engine, *point);
    }
};

// The prices of a made bar, up to its close. One run of the machine goes to all of them.
struct NativeExecutionConsumer::BarPath final : PriceHost {
    order_machine::Run run;
    // The price before the present one, which a way departs from.
    struct { double price; std::uint64_t ordinal; std::int64_t time; } before{};
    std::optional<NativeDriverPoint> halt; // the place of a look, while it lasts
    double stands = 0;       // where the way stands
    std::uint64_t since = 0; // the next order's number behind the last halt
    bool sent = false;       // an order that was sent where the way stands still waits for its look
    bool departs = false;    // the way begins there, and nobody has looked yet
    bool leaves = false;     // nor has a running trail seen the price that it leaves
    bool stopped = false;    // the way, or a look on it, has ended at a halt
    bool arrived = false;    // the way is at its end
    bool closes = false;     // the bar's closing calculation is the one of the fills here

    BarPath(NativeExecutionConsumer& driver, NativeStrategyHost& engine, const Bar& bar)
        : PriceHost(driver, engine, bar,
                    {driver.calculates_on(NativeCalculationTrigger::EachStopWithFills),
                     driver.calculates_on_points(),
                     /*on_close=*/false, /*host_looks=*/true, /*priced_on_close=*/false,
                     driver.spec_ptr()->order_rules.market_trades_on_the_way}),
          run(driver.orders_->machine_, when, *this, true) {}

    // An opening or a sample. Each is its own print, and there are no tradable prices between it
    // and the one before. Only the first of a bar opens it.
    void print(const NativeDriverPoint& to, std::uint64_t newest, bool bar_closes = false) {
        using order_machine::Machine;
        using order_machine::Order;
        const bool quiet = arrive(to, to.raw_price, false, newest);
        const bool opens = to.coordinate.distribution_point <= 0;
        closes = bar_closes;
        if (quiet) {
            ++driver.quiet_points_;
            run.made_print(to.raw_price, opens, true);
        } else {
            // No way leads here, so the machine's turn ends in the driver's.
            begin_turns_here();
            const auto receive = [this](NativeOrderLink::Activations& started, NativeOrderLink::Delivery& row,
                                        const NativeOrderLink::Take& take) {
                driver.receive_turn(*this, started, row, take);
            };
            const auto unasked = visit->unasked();
            const bool leaves = to.coordinate.distribution_point == 0; // no way leads on from a sample
            run.made_print(to.raw_price, opens, leaves, unasked,
                [&](const Order& order, double raw, double pays, const Machine::Preferred&,
                    const Machine::Take& take, std::size_t) {
                    give_turn(order, raw, [&] {
                        assert(order.price.kind != order_machine::Price::Market || order.terms.call >= unasked
                               || visit->trades_here(order));
                        visit->offer(order, raw, pays, take, receive);
                    });
                },
                [this](const Order& order) { return PriceHost::trades_here(order); });
        }
        before = {to.raw_price, to.coordinate.ordinal, to.coordinate.effective_time_ms};
    }
    // The chart can close at a quote that its smaller bars do not end at. The account looks
    // there. The orders have a turn only if the run says so, else at the next opening. An order of
    // the account that waits has its own behind the calculation.
    void pause(const NativeDriverPoint& to) {
        const bool quiet = arrive(to, to.raw_price, false, 0);
        const bool trades = to.matching && !quiet;
        account = false;
        if (quiet) ++driver.quiet_points_;
        if (trades) begin_turns_here();
        run.made_quote(to.raw_price, trades);
    }
    // The way from the price before. An order sent on it can still trade on the rest of it.
    void move(const NativeDriverPoint& to) {
        const auto& at = to.coordinate;
        // What was sent at the price before has taken a number there. An order from a later
        // input of this bar is younger than that price and had no look there either.
        const bool replied = at.ordinal != before.ordinal + 1
            || (at.effective_time_ms > before.time && driver.orders_->latest_decision_ > before.time);
        closes = arrived = false;
        since = engine.next_order_incarnation_;
        if (arrive(to, before.price, true, std::numeric_limits<std::uint64_t>::max()) && !replied) {
            ++driver.quiet_points_;
            run.made_print(to.raw_price, false, true); // nobody has a turn on the way to it
        } else {
            driver.begin_turns(*this);
            stands = from;
            departs = leaves = true;
            sent = replied;
            run.move(to.raw_price);
        }
        before = {to.raw_price, at.ordinal, at.effective_time_ms};
    }

    // What was sent where the way stands has one look there, and so has what the hooks of that
    // look send. A market order waits for the next opening, but for the account's own, unless the
    // run trades it where the way stands.
    std::optional<double> looks_again() override {
        if (halt) {
            end_look();
            tell_halt();
        }
        const bool call = departs && driver.orders_->machine_.has_waiting_call();
        if (!(std::exchange(sent, false) || call) || driver.failed()) return {};
        look_at(stands, std::exchange(departs, false));
        return stands;
    }
    bool sets_out() override {
        if (driver.failed()) return false;
        departs = false;
        visit.emplace(*driver.orders_, *point, *this, newest_call);
        return true;
    }
    // `first`: from the quote itself where a way begins, even if nobody had a turn there.
    void look_at(double price, bool first = false) {
        halt.emplace(*point);
        halt->raw_price = price;
        halt->matching = false;
        if (first) halt->coordinate.provenance = NativePriceProvenance::Calculation;
        account = first;
        stopped = false;
        visit.emplace(*driver.orders_, *halt, *this, newest_call);
        if (first) driver.orders_->start(price);
    }
    void end_look() {
        if (!stopped) visit->finish();
        visit.reset();
        halt.reset();
        account = false;
    }
    // Where a way begins, the running trails that have met their lots since the last price was shown
    // see the one that the way leaves, ahead of every turn there.
    std::optional<double> halts_at(double to) override {
        auto& orders = *driver.orders_;
        if (std::exchange(orders.begun_, false)) {
            const auto here = [this](const order_machine::Order& order) { return visit->trades_here(order); };
            orders.machine_.bind_trails(here);
        }
        if (std::exchange(leaves, false)) orders.machine_.show_new(from);
        return visit->halts_at(to);
    }
    // Every running trail sees the price where the way ends, ahead of the turns there. One that had
    // its lots before the way began learns nothing from a halt: it has seen a price as good where the
    // way began, or a better one follows where it ends. So a halt is shown to the others alone, at the
    // first turn there (Turns::shows), and another look where the way stands already to none.
    bool arrives(double price, bool walks, bool ends) override {
        const bool farther = visit->arrives(price, walks, ends);
        driver.orders_->first_turn_ = farther && walks && !ends && !halt;
        if (ends && !halt && price == point->raw_price) driver.orders_->machine_.show(price);
        return false;
    }
    bool goes_back() override { return visit->goes_back(); }
    bool halted(double) override {
        const auto goes_on = [this] { return arrived || tell_halt(); };
        stopped = visit->halted(goes_on);
        if (stopped && !halt) stands = driver.orders_->state().here;
        return stopped;
    }
    // The program hears of the fills of a halt, and it can send orders there. False if the way
    // stops for them.
    bool tell_halt() {
        if (driver.applied_notifications_.empty()) return !driver.failed();
        driver.finish_fill_print(engine, &last);
        if (driver.failed()) return false;
        sent |= driver.was_sent(std::exchange(since, engine.next_order_incarnation_));
        return !sent;
    }

    bool passed(double price) override {
        leave();
        if (!continuous && !point->matching) { // see pause()
            driver.finish_fill_print(engine, nullptr, point);
            return false;
        }
        const auto& at = point->coordinate;
        driver.finish_fill_print(engine, &last, point);
        if (continuous && !driver.failed()) {
            // The end is a halt like those on the way: what the notices there have sent has one look
            // at its price, and so has what the hooks of that look send. A close takes its lots or
            // ends, and a trail without a start begins.
            while (!driver.failed() && driver.was_sent(since)) {
                arrived = true;
                open(); // on a quiet way nobody has asked yet
                since = engine.next_order_incarnation_;
                look_at(price);
                run.way(price);
                end_look();
                if (driver.failed()) break;
                driver.requests_.instance_->windows->turn.reset();
                driver.finish_fill_print(engine, &last);
            }
            if (!driver.failed()) driver.end_way();
        }
        driver.raise_floor(at.effective_time_ms);
        if (driver.failed()) return false;
        // Where the bar closes, the closing calculation is the one of its fills, and the run says
        // whether it is the one of the point as well. A chart that closes elsewhere has one here.
        if (closes || closing_calculation(driver.callback_context_, at)) {
            last.reset();
            closing = price == bar.close && !driver.calculates_on(NativeCalculationTrigger::EachPoint);
        }
        // The bar so far takes in the end of a way behind every trade of that way.
        driver.note_partial_point(at.open_ms, price, 0.0);
        return false;
    }
};

// The end of a bar: its closing calculation and the round behind it.
struct NativeExecutionConsumer::BarEnd final : PriceHost {
    const NativeCoordinate& calculation;
    NativeDriverPoint& round;
    bool calculated = false; // the calculation is over, and the run goes on

    BarEnd(NativeExecutionConsumer& driver, NativeStrategyHost& engine, const Bar& bar,
           order_machine::When when, const NativeCoordinate& calculation, NativeDriverPoint& round)
        : PriceHost(driver, engine, bar, when), calculation(calculation), round(round) {}

    bool close() {
        calculate(round.raw_price, true);
        const auto print = driver.orders_->machine_.way.to; // the round gets a number of its own
        if (!when.on_close || !goes_on()) return calculated;
        const auto turn = [this](const order_machine::Order& order, double raw, double price,
                                 const order_machine::Machine::Preferred& first,
                                 const order_machine::Machine::Take& take, std::size_t pending) {
            at_turn(order, raw, price, first, take, pending);
        };
        const auto trades = [this](const order_machine::Order& order) { return trades_here(order); };
        driver.orders_->machine_.after_close(turn, trades, !when.priced_on_close, print);
        passed(round.raw_price);
        return calculated;
    }
    void calculate(double, bool) override {
        driver.invoke_callback(engine, bar, calculation);
        calculated = !driver.failed() && driver.walk_ != Walk::ToCall;
        if (!calculated || !driver.orders_->account().terms().call_waits) return;
        // An order of the account that waits has its turn behind the calculation. If one that was
        // sent before it trades on the close, both have theirs in that round.
        if (when.on_close && driver.orders_->machine_.call_follows(!when.priced_on_close)) return;
        driver.look_behind_calculation(engine, round);
    }
    // Makes ready for that round. False if the run has stopped.
    bool goes_on() {
        if (!calculated || driver.failed()) return false;
        round.coordinate.ordinal = driver.take_ordinal(engine);
        driver.record_driver(round);
        if (arrive(round, round.raw_price, false, 0)) ++driver.quiet_points_;
        else begin_turns_here();
        return true;
    }
    bool passed(double) override {
        leave();
        // The account has looked at this price. It looks again behind a fill, and where its own order
        // was too dear. What trades here brings no other calculation.
        const bool looks = again || !driver.applied_notifications_.empty();
        driver.finish_fill_print(engine, nullptr, looks ? point : nullptr);
        return false;
    }
};

bool NativeExecutionConsumer::close_bar(
        NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& calculation,
        int64_t time, int64_t price_time, NativePathPhase phase) {
    auto round = closing_round(calculation, bar.close, time, price_time, phase);
    order_machine::When when;
    when.on_close = spec_ptr()->close_execution == NativeCloseExecution::AfterCalculation;
    // Otherwise only market orders trade in that round. A run on ticks looks there at each order in
    // its own place.
    when.priced_on_close = spec_ptr()->order_rules.priced_orders_on_close
        || input_mode_ == InputMode::ObservedTicks;
    return BarEnd(*this, engine, bar, when, calculation, round).close();
}

// How far a request's trigger has got. The machine alone moves a running trail, and it says the
// best price. While one waits for its parent, its own row has that price.
native_order::TriggerState NativeExecutionConsumer::trail_moved(
        const native_order::LiveRequest& live, std::size_t likely) const {
    auto state = live.trigger_state;
    auto* track = std::get_if<native_order::TrailTrack>(&state);
    if (track && orders_ && in_queue(live))
        track->best = orders_->best_of(live.handle().incarnation, likely).value_or(track->best);
    return state;
}

// The same up to the present turn. A running trail has seen the price at which the program
// stands. One that starts there waits until its own turn, and its row says so.
native_order::TriggerState NativeExecutionConsumer::trail_now(
        const native_order::LiveRequest& live, std::size_t likely) const {
    auto state = trail_moved(live, likely);
    auto* track = std::get_if<native_order::TrailTrack>(&state);
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!track || !windows || !windows->turn || !windows->turn->trails) return state;
    // The trail of a close sees no price while nothing is held for it, on a way not the one at which
    // its roster gets a lot again either, and that of a child none before its parent opens. One that
    // names units sees every price.
    if (std::holds_alternative<native_order::CohortClose>(live.authority)
            ? !orders_->held_opening(live) || !orders_->held_then(live)
            : std::holds_alternative<native_order::UnboundBookClose>(live.authority)
                || std::holds_alternative<native_order::Wait>(live.authority))
        return state;
    track->best = orders_->best_after(live, track->best, windows->turn->price);
    return state;
}

std::optional<native_order::TriggerState> NativeExecutionConsumer::trail_now(
        const native_order::RequestHandle& target) const {
    const auto live = requests_.hold_live(target);
    if (!live) return std::nullopt;
    return trail_now(*live);
}

std::optional<NativeTrailState> NativeExecutionConsumer::trail_state(
        const native_order::RequestHandle& target) const {
    const auto held = requests_.hold_live(target);
    const auto* live = held.get();
    if (!live || !std::holds_alternative<native_order::Trail>(live->request().trigger)) {
        return std::nullopt;
    }

    NativeTrailState state;
    const auto now = trail_now(*live);
    if (std::holds_alternative<native_order::TrailWaitArm>(now)) {
        return state;
    }

    if (const auto* tracking = std::get_if<native_order::TrailTrack>(&now)) {
        state.best_price = tracking->best;
        state.activation_ordinal = tracking->activation_ordinal;
    } else if (const auto* active = std::get_if<native_order::TrailActive>(&now)) {
        state.best_price = active->best_at_trigger;
        state.activation_ordinal = active->activation_ordinal;
    } else {
        return std::nullopt;
    }
    state.activated = true;

    // A child that waits closes what its parent opens. A parent that only closes opens nothing.
    auto side = orders_->side_of(*live);
    if (const auto* wait = std::get_if<native_order::Wait>(&live->authority); wait && !side) {
        const auto parent = requests_.hold_live(wait->parent);
        if (!parent || !std::holds_alternative<native_order::BookTransaction>(parent->authority)) {
            state.current_level = std::numeric_limits<double>::quiet_NaN();
            return state;
        }
        side = orders_->buys(*parent) ? native_order::Side::Short : native_order::Side::Long;
    }
    const auto& trail = std::get<native_order::Trail>(live->request().trigger);
    if (!native_matching::checked_trail_stop(
            state.best_price, trail.offset, side == native_order::Side::Long,
            &state.current_level, spec_ptr()->price_tick)) {
        return std::nullopt;
    }
    return state;
}

std::optional<NativeCurrentRefusal> NativeExecutionConsumer::validate_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command) const {
    using Refusal = NativeCurrentRefusal;
    if (!std::holds_alternative<NativeRunning>(state_)) return Refusal::NoExecutionContext;
    if (consuming_request_) return Refusal::Reentrant;
    if (!current_execution_point()) return Refusal::NoExecutionContext;
    if (callback_phase_ != CallbackPhase::PreOpen
        && callback_phase_ != CallbackPhase::Bar
        && callback_phase_ != CallbackPhase::Applied
        && callback_phase_ != CallbackPhase::Tick) {
        return Refusal::NoExecutionContext;
    }
    if (!projection_ok(engine)) return Refusal::ConfigurationMismatch;
    if (command.target.incarnation == 0 || command.target.run != requests_.identity())
        return Refusal::InvalidHandle;
    const auto* live = requests_.find_live(command.target);
    if (!live) return Refusal::NotWorking;
    if (live->birth().acceptance_ordinal <= current_frame_->acceptance_cutoff)
        return Refusal::NotAcceptedInCallback;
    if (command.price_rule != NativeCurrentPriceRule::AsPresented
        && command.price_rule != NativeCurrentPriceRule::NearestTick)
        return Refusal::UnsupportedRequest;
    const auto& request = live->request();
    if (!std::holds_alternative<native_order::Market>(request.trigger)) return Refusal::UnsupportedRequest;
    if (std::holds_alternative<native_order::WaitForApplied>(request.owner)
        || std::holds_alternative<native_order::Wait>(live->authority)
        || std::holds_alternative<native_order::RemainingUnbound>(live->remaining))
        return Refusal::UnreadyOwner;
    if (const auto* reduce = std::get_if<native_order::Reduce>(&request.intent)) {
        if (std::holds_alternative<native_order::OwnerOpenedUnits>(reduce->size))
            return Refusal::UnsupportedRequest;
    } else if (std::holds_alternative<native_order::Sized>(request.intent)) {
        if (!std::holds_alternative<native_order::Independent>(request.owner))
            return Refusal::UnsupportedRequest;
    } else if (std::holds_alternative<native_order::Transact>(request.intent)) {
        if (!std::holds_alternative<native_order::Independent>(request.owner))
            return Refusal::UnsupportedRequest;
    } else if (std::holds_alternative<native_order::ReverseTo>(request.intent)) {
        if (!std::holds_alternative<native_order::Independent>(request.owner))
            return Refusal::UnsupportedRequest;
    } else if (const auto* sized = std::get_if<native_order::HostSized>(&request.intent)) {
        if (sized->kind == native_order::HostSizedKind::Open
            && !std::holds_alternative<native_order::Independent>(request.owner)) {
            return Refusal::UnsupportedRequest;
        }
    } else if (!std::holds_alternative<native_order::Flatten>(request.intent)) {
        return Refusal::UnsupportedRequest;
    }
    // A BindCohort roster is read at the match, never fixed at the command.
    // So a cohort close is refused here, before its point is taken.
    if (!std::holds_alternative<native_order::Independent>(request.owner)
        && !std::holds_alternative<native_order::BindOpening>(request.owner)
        && !std::holds_alternative<native_order::BindOpenings>(request.owner))
        return Refusal::UnsupportedRequest;
    return std::nullopt;
}

NativeCoordinate NativeExecutionConsumer::current_execution_coordinate(uint64_t ordinal) const {
    auto coordinate = current_frame_->point.decision.coordinate;
    coordinate.ordinal = ordinal;
    coordinate.provenance = NativePriceProvenance::CurrentExecution;
    // A synchronous execution cannot move the settlement clock backwards.
    coordinate.effective_time_ms = std::max(coordinate.effective_time_ms, decision_floor());
    return coordinate;
}

double NativeExecutionConsumer::start_at_once(
        const NativeStrategyHost& engine, double price, NativeCurrentPriceRule rule) {
    return rule == NativeCurrentPriceRule::NearestTick ? engine.bar_fill_price(price) : price;
}

// A question leaves the book in the unit that it found. No order can come in meanwhile.
NativeCurrentExecutionPreview NativeExecutionConsumer::inspect_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command,
        detail::ScratchArray<double>* profits) const {
    const auto unit = orders_ ? orders_->book_unit() : order_action::SizeStep{};
    const auto leave = [&] {
        if (orders_ && orders_->book_unit() != unit) orders_->count_again(unit);
    };
    NativeCurrentExecutionPreview out;
    try {
        out = preview_current_execution(engine, command, profits);
    } catch (...) {
        leave();
        throw;
    }
    leave();
    return out;
}

NativeCurrentExecutionPreview NativeExecutionConsumer::preview_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command,
        detail::ScratchArray<double>* profits) const {
    NativeCurrentExecutionPreview out;
    out.refusal = validate_current_execution(engine, command);
    if (out.refusal) return out;
    // Held: the reads below may read other spilled rows.
    const auto held = requests_.hold_live(command.target);
    const auto* live = held.get();
    native_order::MatchCursor cursor;
    cursor.point = current_execution_coordinate(next_timeline_ordinal_);
    native_order::EvaluationContext evaluation;
    evaluation.cursor = cursor;
    evaluation.driver_class = native_order::DriverEligibilityClass::CurrentExecution;
    const bool unresolved = size_is_open(*live);
    if (unresolved && !sized_opening(*live)
        && std::holds_alternative<native_order::UnboundBookClose>(live->authority)
        && engine.position_side_ == PositionSide::FLAT) {
        out.settlement_readiness = execution::Status::NoEffect;
        return out;
    }
    const double raw_price = current_frame_->point.price;
    const double default_resolved =
        orders_->fill_price(start_at_once(engine, raw_price, command.price_rule), *live);
    ExecutionBooks books;
    auto facts = build_terms_facts(engine, *live, evaluation, books,
        native_order::NativeCandidatePriceKind::CurrentQuote, command.price_rule,
        raw_price, default_resolved);
    FillTerms agreed;
    agreed.lowered = unresolved ? orders_->lowered(*live, nullptr) : 0.0;
    std::optional<double> kernel_units;
    if (unresolved && !host_sized_intent(*live)) {
        kernel_units = resolve_sized_units(engine, *live, facts, &agreed.asked, agreed.lowered, &books);
        if (kernel_units) facts.remaining = native_order::RemainingUnits{*kernel_units};
    }
    auto& terms = agreed.terms;
    struct PreviewSeal {
        bool& value;
        explicit PreviewSeal(bool& v) : value(v) { value = true; }
        ~PreviewSeal() { value = false; }
    };
    {
        PreviewSeal seal(consuming_request_);
        terms = engine.resolve_execution_terms(facts);
    }
    // A hook-owned public call may latch or perturb configuration. Preview
    // reports the refusal without adding another mutation of its own.
    if (failed() || engine.abort_requested_.load(std::memory_order_relaxed)
        || !projection_ok(engine)) {
        out.refusal = NativeCurrentRefusal::ConfigurationMismatch;
        return out;
    }
    out.terms_rejection = agree_on_terms(engine, *live, books, kernel_units, agreed);
    if (out.terms_rejection) return out;
    if (invalid_price_override(terms.resolved_price, default_resolved)) {
        out.settlement_readiness = execution::Status::InvalidPrice;
        out.account.status = execution::Status::InvalidPrice;
        return out;
    }
    if (agreed.open == 0.0) {
        if (*terms.units == 0.0) out.settlement_readiness = execution::Status::NoEffect;
        else out.terms_cancellation = native_order::CancelReason::Group;
        return out;
    }
    detail::Room<FillStage> stage;
    NativeOrderLink::Delivery quote;
    const auto plan = plan_of(*live, facts.is_buy, terms.shape, agreed.open, books);
    FillNumbers unread; // the stage has them too
    inspect_candidate(engine, *live, books, stage, quote, terms.resolved_price, facts.active_fx,
                      plan, false, agreed.asked,
                      left_by_group(*live, &agreed, nullptr, orders_->book_unit()), true, unread);
    execution::PhysicalExecutionContext context;
    context.effective_time_ms = cursor.point.effective_time_ms;
    context.interval_index = cursor.point.interval_index;
    context.account_fx = facts.active_fx;
    detail::PreviewProfits output(out.closed_row_pnl, profits, engine.cache_policy_for_run().output_cache_bytes);
    out.settlement_readiness = stage->preview(engine, fill_numbers(*live, terms.resolved_price), context,
                                              out.account, output);
    return out;
}

RunFailureValue NativeExecutionConsumer::recorded_cause(const NativeStrategyHost& engine) const {
    RunFailureValue cause = run_failure_value_of(engine);
    if (cause.code == RunFailureCode::none) {
        cause = RunFailureValue{recoverable_abort() ? RunFailureCode::run_aborted
                                                    : RunFailureCode::engine_invariant,
                                nullptr};
    }
    return cause;
}

NativeCurrentExecutionResult NativeExecutionConsumer::execute_current(
        NativeStrategyHost& engine, const NativeCurrentExecution& command) {
    if (!std::holds_alternative<NativeRunning>(state_)) return NativeCurrentRefusal::NoExecutionContext;
    if (consuming_request_) return NativeCurrentRefusal::Reentrant;
    if (!current_execution_point()) return NativeCurrentRefusal::NoExecutionContext;
    // The in-callback guard must run before allocating a point or inspecting a
    // temporarily modified fee, FX, price tick, calendar or admission setting.
    // It is the execution's own precondition, not a callback boundary, so a
    // pump does not defer it (V19-C).
    // A failure this frame raises after an inner site recorded its cause
    // carries that cause's code under the frame's own text (run_aborted after
    // an abort whose report was cleared).
    if (!check_abort(engine, NativeFailureOperation::Command)
        || !check_projection(engine, NativeFailureOperation::Command))
        throw coded<std::runtime_error>(recorded_cause(engine),
                                        "native current execution projection/abort failure");
    try {
        if (auto refusal = validate_current_execution(engine, command)) return *refusal;
        consuming_request_ = true;
        NativeDriverPoint point;
        const auto ordinal = take_ordinal(engine);
        if (failed()) {
            throw coded<std::runtime_error>(RunFailureCode::out_of_memory, {},
                                            "native current point allocation failed");
        }
        point.coordinate = current_execution_coordinate(ordinal);
        point.raw_price = current_frame_->point.price;
        point.matching = true;
        record_driver(point);
        native_order::EvaluationContext evaluation;
        evaluation.cursor = make_cursor(point, 0.0);
        evaluation.driver_class = native_order::DriverEligibilityClass::CurrentExecution;
        // The execution settles at its own cursor: consume_matched_request
        // threads that instant's rate to the terms, the inspection, the
        // admission and the settlement, and presents no clock. The clock the
        // calling frame presents is the host's, and a host command never
        // writes it, as submit and replace do not.
        const auto row = trade_at_once(engine, command.target, point, evaluation,
            native_order::NativeCandidatePriceKind::CurrentQuote, command.price_rule);
        if (failed() || row == no_row) {
            throw coded<std::runtime_error>(recorded_cause(engine), "native current execution failed");
        }
        consuming_request_ = false;
        return current_outcome(row);
    } catch (const std::bad_alloc& e) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (const std::exception& e) {
        consuming_request_ = false;
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                                                NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (...) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Unexpected, NativeFailureOperation::Settlement});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native current execution exception");
        throw;
    }
}

std::optional<NativeCurrentRefusal> NativeExecutionConsumer::activate_current_stop_limit(
        NativeStrategyHost& engine, const native_order::RequestHandle& target) {
    using Refusal = NativeCurrentRefusal;
    if (!std::holds_alternative<NativeRunning>(state_)) return Refusal::NoExecutionContext;
    if (consuming_request_) return Refusal::Reentrant;
    if (!current_execution_point()) return Refusal::NoExecutionContext;
    if (callback_phase_ != CallbackPhase::PreOpen && callback_phase_ != CallbackPhase::Bar
        && callback_phase_ != CallbackPhase::Applied && callback_phase_ != CallbackPhase::Tick)
        return Refusal::NoExecutionContext;
    const auto recorded_cause = [this, &engine]() {
        auto cause = run_failure_value_of(engine);
        if (cause.code == RunFailureCode::none)
            cause = RunFailureValue{recoverable_abort() ? RunFailureCode::run_aborted
                                                       : RunFailureCode::engine_invariant, nullptr};
        return cause;
    };
    if (!check_abort(engine, NativeFailureOperation::Command)
        || !check_projection(engine, NativeFailureOperation::Command))
        throw coded<std::runtime_error>(recorded_cause(),
                                        "native current activation projection/abort failure");
    try {
        if (target.incarnation == 0 || target.run != requests_.identity())
            return Refusal::InvalidHandle;
        const auto held = requests_.hold_live(target);
        if (!held) return Refusal::NotWorking;
        if (std::holds_alternative<native_order::StopLimitLive>(held->trigger_state))
            return std::nullopt;
        if (!std::holds_alternative<native_order::StopLimitPending>(held->trigger_state))
            return Refusal::UnsupportedRequest;
        if (std::holds_alternative<native_order::Wait>(held->authority)
            || std::holds_alternative<native_order::UnboundBookClose>(held->authority))
            return Refusal::UnreadyOwner;
        const auto side = orders_->side_of(*held);
        const double price = current_frame_->point.price;
        if (!orders_->activate(target.incarnation, price)) return Refusal::UnsupportedRequest;
        consuming_request_ = true;
        const auto ordinal = take_ordinal(engine);
        if (failed())
            throw coded<std::runtime_error>(recorded_cause(), "native current activation point failed");
        NativeDriverPoint point;
        point.coordinate = current_execution_coordinate(ordinal);
        point.raw_price = price;
        point.matching = true;
        record_driver(point);
        const native_order::ActivateStopLimit transition{make_cursor(point, 0.0), price};
        const CoreStep step = trigger_step(target, transition, side == native_order::Side::Long);
        if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *error, NativeFailureOperation::Settlement);
            throw coded<std::runtime_error>(recorded_cause(), "native current activation failed");
        }
        // All ordinary refusals were checked before recording the point.
        // A missing transition here is an internal sequencing failure.
        if (!settle_step(engine, step))
            throw coded<std::runtime_error>(recorded_cause(), "native current activation install failed");
        consuming_request_ = false;
        return std::nullopt;
    } catch (const std::bad_alloc& e) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (const std::exception& e) {
        consuming_request_ = false;
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                                                NativeFailureOperation::Settlement});
        render_exception(engine, e);
        throw;
    } catch (...) {
        consuming_request_ = false;
        fail(engine, NativeFailure{NativeFailureCode::Unexpected, NativeFailureOperation::Settlement});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native current activation exception");
        throw;
    }
}

// ---------------------------------------------------------------------------
// L5 calculation timing
//
// A fill's own calculation follows its notice, before the next order is taken;
// the one of the point follows both.
// ---------------------------------------------------------------------------

void NativeExecutionConsumer::open_point_epoch(uint64_t points) noexcept { point_epoch_ += points; }

bool NativeExecutionConsumer::claim_recalculation() noexcept {
    const auto* spec = spec_ptr();
    const uint32_t budget = spec ? spec->max_recalculations_per_point : 0;
    if (recalc_epoch_ != point_epoch_) {
        recalc_epoch_ = point_epoch_;
        recalc_epoch_count_ = 0;
    }
    if (recalc_epoch_count_ >= budget) {
        ++recalculations_skipped_;
        return false;
    }
    ++recalc_epoch_count_;
    return true;
}

void NativeExecutionConsumer::note_partial_point(
        int64_t script_open_ms, double price, double volume_delta) {
    if (!std::isfinite(price)) return;
    if (!partial_has_ || partial_script_open_ms_ != script_open_ms) {
        partial_ = Bar{price, price, price, price, 0.0, script_open_ms};
        partial_script_open_ms_ = script_open_ms;
        partial_has_ = true;
    } else {
        if (price > partial_.high) partial_.high = price;
        if (price < partial_.low) partial_.low = price;
        partial_.close = price;
    }
    partial_.volume += volume_delta;
}

void NativeExecutionConsumer::clear_partial() noexcept {
    partial_has_ = false;
    partial_ = Bar{};
    partial_script_open_ms_ = 0;
    partial_tick_volume_ = TickVolume{};
}

std::optional<Bar> NativeExecutionConsumer::partial_bar() const {
    if (!partial_has_) return std::nullopt;
    return partial_;
}

NativeCurrentPointView NativeExecutionConsumer::point_frame_view(
        const NativeDriverPoint& point) const {
    NativeCurrentPointView view;
    // The delivery loop already owns this bar's sub-bar labels and driver
    // statistics; only the cursor's own facts are replaced here.
    view.decision = callback_context_;
    view.decision.coordinate = point.coordinate;
    view.decision.decision_floor_ms = decision_floor();
    if (auto input = input_interval_at(point.coordinate.open_ms))
        view.decision.input_interval = *input;
    if (auto script = script_interval_at(point.coordinate.open_ms))
        view.decision.script_interval = *script;
    view.price = point.raw_price;
    view.quote_kind = NativeCurrentQuoteKind::MarketDecision;
    view.quote_origin_ordinal = point.coordinate.ordinal;
    return view;
}

void NativeExecutionConsumer::set_point_context(
        NativeStrategyHost& engine, const NativeCurrentPointView& point) {
    auto& context = current_frame_.context();
    context = point.decision;
    context.decision_floor_ms = decision_floor();
    engine.current_bar_.timestamp = std::max(
        point.decision.coordinate.effective_time_ms, decision_floor());
}

#ifndef NDEBUG
namespace {
bool same_context(const NativeDecisionContext& a, const NativeDecisionContext& b);
}  // namespace
#endif

// What a frame at this fill would leave. A fill of the queue only moves the context of its bar.
[[gnu::always_inline]] inline void NativeExecutionConsumer::set_fill_context(
        NativeStrategyHost& engine, const AppliedNotification& notice) {
    const auto* place = std::get_if<AppliedNotification::Place>(&notice.point);
    if (!place) return set_point_context(engine, std::get<NativeCurrentPointView>(notice.point));
    const auto& at = place->coordinate;
    auto& context = current_frame_.context();
    const auto floor = decision_floor();
    // Each point has a number of its own. At an opening the context stands at the point of
    // the fills already, and behind the first fill of any other price it does as well.
    if (context.coordinate.ordinal == at.ordinal && clock_.input.holds(at.open_ms)
        && clock_.script.holds(at.open_ms)) {
        context.decision_floor_ms = floor;
    } else {
        ++requests_.instance_->windows->fill_work.moved;
        move_context(context, at, floor);
    }
    assert([&] {
        auto moved = context;
        move_context(moved, at, floor);
        return same_context(context, moved);
    }() && "a point's number stands for its place, and for both intervals");
    engine.current_bar_.timestamp = std::max(at.effective_time_ms, floor);
}

void NativeExecutionConsumer::enter_point_frame(
        NativeStrategyHost& engine, const NativeCurrentPointView& point, CallbackPhase phase) {
    set_point_context(engine, point);
    current_frame_.emplace(point.price, point.quote_kind, point.quote_origin_ordinal,
                           next_timeline_ordinal_ - 1);
    in_callback_ = true;
    callback_phase_ = phase;
    if (phase == CallbackPhase::Applied) ++requests_.instance_->windows->fill_work.frames;
}

void NativeExecutionConsumer::invoke_recalculation(
        NativeStrategyHost& engine, const Bar& bar, NativeCalculationReason reason,
        const native_order::ExecutionAppliedEvent* cause) {
    const auto& at = current_frame_.context().coordinate;
    const uint64_t ordinal = at.ordinal;
    // A mark of the feed can be a price only.
    if (reason != NativeCalculationReason::Tick || stream_marks_ != NativeStreamMarks::Price
        || at.provenance != NativePriceProvenance::Calculation)
        ++recalculations_;
    try {
        const NativeDecisionContext presented = current_frame_.context();
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_recalculate(bar, presented, reason, cause);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native recalculation callback exception");
        return;
    }
    finish_callback(engine, ordinal);
}

const Bar& NativeExecutionConsumer::calculating_bar(const NativeStrategyHost&) const noexcept {
    // The driver saved the bar before matching. The callback cursor can
    // already have moved to the fill time by the time we read it.
    assert(calculating_bar_has_);
    return calculating_bar_;
}

void NativeExecutionConsumer::recalculate_at_modeled_point(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point) {
    if (failed()) return;
    if (!calculates_on_points()) return;
    if (in_callback_ || consuming_request_ || draining_notifications_) return;
    enter_point_frame(engine, point_frame_view(point), CallbackPhase::Tick);
    invoke_recalculation(engine, bar, NativeCalculationReason::Tick, nullptr);
    finish_fill_print(engine);
}

void NativeExecutionConsumer::invoke_sub_bar_callback(
        NativeStrategyHost& engine, const Bar& sub, const NativeDriverPoint& point, FillReceipt* last) {
    if (failed()) return;
    if (in_callback_ || consuming_request_ || draining_notifications_) return;
    enter_point_frame(engine, point_frame_view(point), CallbackPhase::Tick);
    const uint64_t ordinal = callback_context_.coordinate.ordinal;
    try {
        const NativeDecisionContext presented = callback_context_;
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_sub_bar(sub, presented);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native sub-bar callback exception");
        return;
    }
    finish_callback(engine, ordinal);
    finish_fill_print(engine, last);
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::record_execution_account(
        const NativeStrategyHost& engine, std::uint64_t ordinal, std::int64_t effective_time_ms,
        double marked_equity, double signed_units, bool kept, bool closes) {
    if (risk_limits()) {
        auto& limits = count_limits();
        if (closes) limits.closed(marked_equity);
        limits.filled(marked_equity);
    }
    // The account row is kept under Full and Commands. Its ordinal is the
    // stream's high water even when the window drops the row.
    last_account_ordinal_ = ordinal;
    if (!kept) {
        ++dropped_accounts_;
        return;
    }
    NativeAccountObservation observation;
    observation.ordinal = ordinal;
    observation.effective_time_ms = effective_time_ms;
    observation.marked_equity = marked_equity;
    observation.realized_balance = engine.current_equity();
    observation.signed_units = signed_units;
    account_log_.push_back(observation);
    requests_.instance_->peaks.accounts.observe(account_log_.size(), sizeof(observation));
}

void NativeExecutionConsumer::stage_order_acceptance(
        std::shared_ptr<native_order::RequestDefinition> definition, OrderSource source) {
    const auto* point = current_point();
    if (!point) throw std::logic_error("order placement requires a current point");
    auto& reader = requests_.instance_->windows->order_reader;
    const auto ordinal = reader.next(next_timeline_ordinal_);
    const native_order::Birth call{ordinal, std::max(point->decision.coordinate.effective_time_ms,
                                                       point->decision.decision_floor_ms)};
    reader.pending.push_back({call, std::move(definition), source});
}

native_order::DefinitionRef NativeExecutionConsumer::take_order_acceptance(
        NativeStrategyHost& engine, std::uint64_t place, OrderSource* source) {
    auto& reader = requests_.instance_->windows->order_reader;
    auto stored = reader.published.extract(place);
    if (stored) {
        if (source) *source = stored.mapped().source;
        return std::move(stored.mapped().definition);
    }
    // A withdrawal may ask for a later placement first. Publish the
    // preceding ones in order and leave their receipts for their owners.
    while (!reader.pending.empty() && reader.pending.front().definition->handle.incarnation <= place) {
        auto& row = reader.pending.front();
        const auto index = requests_.history_end();
        const auto receipt = publish_accepted_order(engine, row.definition);
        if (row.call.acceptance_ordinal != receipt.acceptance_ordinal)
            reader.remember({row.call.acceptance_ordinal, receipt.acceptance_ordinal, index}, row_stores().bytes,
                            engine.report_scratch_directory(), engine.scratch_io_policy_for_run());
        const auto ticket = row.definition->handle.incarnation;
        auto kept = std::move(row);
        reader.pending.pop_front();
        if (ticket == place) {
            if (source) *source = kept.source;
            return std::move(kept.definition);
        }
        reader.published.emplace(ticket, std::move(kept));
    }
    return {};
}

native_order::Birth NativeExecutionConsumer::publish_accepted_order(
        NativeStrategyHost& engine, const std::shared_ptr<native_order::RequestDefinition>& definition) {
    const auto* point = current_point();
    if (!point || !definition || definition->handle.run != requests_.identity() || !definition->handle.incarnation)
        throw std::logic_error("order acceptance requires a current point and order");
    const auto ordinal = requests_.usable_ordinal(next_timeline_ordinal_);
    const native_order::Birth birth{ordinal, std::max(point->decision.coordinate.effective_time_ms,
                                                       point->decision.decision_floor_ms)};
    definition->birth = birth;
    if (!install_events(engine, ordinal, native_order::AcceptedEvent{ordinal, definition}))
        throw std::logic_error("could not record order acceptance");
    return birth;
}

void NativeExecutionConsumer::publish_activation(NativeStrategyHost& engine, native_order::ActivatedEvent event) {
    const auto ordinal = event.ordinal = requests_.usable_ordinal(next_timeline_ordinal_);
    if (auto* track = std::get_if<native_order::TrailTrack>(&event.after)) track->activation_ordinal = ordinal;
    if (!install_events(engine, ordinal, std::move(event)))
        throw std::logic_error("could not record order activation");
}

void NativeExecutionConsumer::publish_refused_match(
        NativeStrategyHost& engine, const native_order::ExecutionAppliedEvent& match) {
    if (!current_point() || !match.definition || match.handle().run != requests_.identity()
        || !match.handle().incarnation)
        throw std::logic_error("match rejection requires a current point and order");

    // The candidate had terms, but never reached settlement. Both rows
    // describe the same quote and the full quantity still outstanding.
    native_order::TermsResolvedEvent terms;
    terms.ordinal = requests_.usable_ordinal(next_timeline_ordinal_);
    terms.definition = match.definition;
    terms.cursor = match.cursor;
    terms.input.raw_price = match.raw_price;
    terms.input.default_resolved_price = match.resolved_price;
    terms.input.terms.resolved_price = match.resolved_price;
    terms.input.terms.units = std::get<native_order::RemainingProjectionUnits>(match.remaining_before).q;
    terms.remaining_after = match.remaining_before;
    terms.allowance_after = match.allowance_before;

    native_order::MatchRejectedEvent rejected;
    rejected.ordinal = requests_.usable_ordinal(terms.ordinal + 1);
    rejected.reason = native_order::MatchRejectReason::HostPrecommit;
    rejected.definition = terms.definition;
    rejected.cursor = terms.cursor;
    rejected.remaining = terms.remaining_after;
    rejected.authority = native_order::BookTransaction{};
    rejected.attempted_terms = terms.input.terms;
    if (!install_events(engine, next_timeline_ordinal_, std::move(terms), std::move(rejected)))
        throw std::logic_error("could not record match rejection");
    end_waiting(engine);
}

NativeExecutionConsumer::Opening::Opening(const native_order::ExecutionAppliedEvent& event)
    : fill{event.handle().run, event.ordinal}, cursor(event.cursor), cycle(event.cycle_after),
      time(event.effective_time_ms()),
      side(event.opened_units > 0 ? native_order::Side::Long : native_order::Side::Short) {}

void NativeExecutionConsumer::arm_legs(native_order::WorkingRequestCore::EventBatch& batch, std::uint64_t first,
                                       const Opening& opening, std::size_t count, const ChildOrder& leg_at) {
    for (std::size_t i = 0; i < count; ++i) {
        auto child = leg_at(i);
        // A leg first submitted on the opening print takes its birth
        // here. A waiting leg already has its acceptance and keeps it.
        if (!child->birth.acceptance_ordinal) {
            const auto ordinal = requests_.usable_ordinal(first + batch.size());
            child->birth = {ordinal, opening.time};
            batch.push(native_order::AcceptedEvent{ordinal, child});
        }
        const auto& owner = std::get<native_order::WaitForApplied>(child->request.owner);
        native_order::ArmedEvent arm;
        arm.ordinal = requests_.usable_ordinal(first + batch.size());
        arm.definition = std::move(child);
        arm.before = native_order::Wait{owner.parent};
        arm.enrollment = native_order::EnrollmentFromApplied{opening.fill, opening.cursor};
        if (owner.scope == native_order::NativeArmScope::Book)
            arm.after = native_order::BookClose{opening.cycle, opening.side,
                                               {requests_.identity(), arm.ordinal}, opening.cursor};
        else
            arm.after = native_order::OpeningClose{owner.parent, opening.cycle, opening.side, arm.enrollment};
        batch.push(std::move(arm));
    }
}

void NativeExecutionConsumer::publish_opening_legs(std::size_t row, std::size_t count, const ChildOrder& leg_at) {
    if (!count) return;
    const Opening opening(fill_at(row));
    native_order::WorkingRequestCore::EventBatch batch(requests_, 2 * count);
    arm_legs(batch, next_timeline_ordinal_, opening, count, leg_at);
    note_install(batch.publish());
}

void NativeExecutionConsumer::end_waiting(NativeStrategyHost& engine, std::uint64_t called) {
    if (!running() || !orders_ || orders_->children().empty()) return;
    const auto end = [&](const native_order::RequestHandle& parent) {
        end_children(engine, {requests_.identity(), requests_.last_ordinal()}, current_decision(),
                     NativeFailureOperation::Command, parent);
        if (failed()) throw std::runtime_error("native cancel dependency cleanup failed");
    };
    if (called) end({requests_.identity(), called});
    // The end of one leaves the list, so it is read from its start each time.
    const auto lost = [&]() -> std::optional<native_order::RequestHandle> {
        for (const auto& live : requests_.live()) {
            const auto* wait = std::get_if<native_order::Wait>(&live.authority);
            if (wait && wait->parent.incarnation && !orders_->stands(wait->parent.incarnation)) return wait->parent;
        }
        return std::nullopt;
    };
    while (const auto parent = lost()) end(*parent);
}

void NativeExecutionConsumer::publish_settled_execution(
        NativeStrategyHost& engine, native_order::ExecutionAppliedEvent event, double execution_fx,
        std::size_t child_count,
        const ChildOrder& child_at, const std::optional<native_order::MarginCallEvent>& call,
        const ChildBirth& birth_at) {
    // A host can also settle one from the notice of another.
    if (!settlement_journal() || failed()
        || (running() && (!current_point() || (callback_phase_ != CallbackPhase::Bar
                                                && callback_phase_ != CallbackPhase::Tick
                                                && callback_phase_ != CallbackPhase::Applied)))
        || !event.definition || event.handle().run != requests_.identity() || event.handle().incarnation == 0)
        throw std::logic_error("settled execution requires a journal and a valid order");

    // The host already changed the physical book and owns the lifetime of
    // the order that filled. Publish its receipts before any callback.
    event.ordinal = requests_.usable_ordinal(next_timeline_ordinal_);
    AppliedNotification notification;
    notification.history_index = requests_.history_end();
    notification.ordinal = event.ordinal;
    auto& shown = std::get<NativeCurrentPointView>(notification.point);
    if (current_frame_ && event.cursor.point.provenance == NativePriceProvenance::CurrentExecution) {
        shown = current_frame_->point;
    } else {
        NativeDecisionContext stamp{};
        stamp.script_bar_open_ms = event.interval_open_ms();
        stamp.sub_bar_open_ms = event.cursor.point.source_price_time_ms;
        shown.decision = current_frame_ ? current_frame_->point.decision : stamp;
        anchor_execution(shown, event.cursor, event.resolved_price, event.ordinal);
    }
    auto& windows = *requests_.instance_->windows;
    if (retention() != NativeEventRetention::Window)
        windows.accounts.prepare(account_log_, requests_.instance_->policy.event_cache_bytes);
    windows.notifications.prepare(applied_notifications_, requests_.instance_->policy.event_cache_bytes, true);
    // The reservation needs only the births, not the children's texts.
    std::size_t births = 0;
    for (std::size_t i = 0; i < child_count; ++i)
        births += !(birth_at ? birth_at(i) : child_at(i)->birth).acceptance_ordinal;
    native_order::WorkingRequestCore::EventBatch batch(
        requests_, 1 + child_count + births);
    const Opening opening(event);
    const auto& cursor = opening.cursor;
    const auto filler = event.handle().incarnation;
    notification.note(event.first_trade_index, event.closed_trade_count);
    batch.push(std::move(event));
    // Publish the whole transition before notifying the host. A later
    // match at this same print can already have consumed a child.
    arm_legs(batch, notification.ordinal, opening, child_count, child_at);
    note_install(batch.publish());

    const auto& applied = std::get<native_order::ExecutionAppliedEvent>(
        requests_.history_at(notification.history_index));
    // Both numbers go over every open lot. Only a kept row holds them, and
    // the limits read the equity.
    const bool kept = retention() != NativeEventRetention::Window;
    record_execution_account(engine, applied.ordinal, applied.effective_time_ms(),
        kept || risk_limits() ? engine.marked_equity_at(applied.resolved_price, execution_fx) : 0.0,
        kept ? position(engine).signed_units : 0.0, kept, applied.closed_units > 0.0);
    if (call) {
        // The account is the host's own. The fill has the price and the units.
        auto sale = *call;
        sale.fill_price = applied.resolved_price;
        sale.units = applied.closed_units;
        const auto definition = applied.definition;
        notification.margin_call_index = record_margin_call(engine, definition,
            {applied.handle().run, applied.ordinal}, cursor, std::move(sale));
        if (failed() || !notification.margin_call_index)
            throw std::logic_error("could not record settled margin call");
    }
    // A request can have waited for this order, or for a lot that it took.
    if (orders_ && orders_->reaches_others(filler)) {
        NativeDriverPoint here;
        here.coordinate = cursor.point;
        here.coordinate.ordinal = notification.ordinal;
        native_order::EvaluationContext evaluation;
        evaluation.cursor = {here.coordinate, cursor.t};
        evaluation.driver_class = classify_driver(here, here.coordinate.path_phase > NativePathPhase::Open);
        drain_after_applied(engine, {requests_.identity(), notification.ordinal},
                            {requests_.identity(), filler}, notification.history_index, evaluation);
        if (failed()) throw std::runtime_error("settled execution could not reach the orders behind it");
    }
    end_waiting(engine); // the fill can have ended others of the host, too
    enqueue_applied_notification(notification.history_index, notification.ordinal, cursor, shown.price) = notification;
    tell_settled(engine, cursor.point.interval_index);
}

void NativeExecutionConsumer::tell_settled(NativeStrategyHost& engine, int interval_index) {
    if (draining_notifications_ || notification_head_ == notification_count()) return;
    // The host may settle another execution before it returns. Notify now
    // while the observer can still see this execution's rows and lots, then
    // resume the bar or tick with its original quote and clock.
    const auto phase = callback_phase_;
    const auto time = engine.current_bar_.timestamp;
    const auto index = engine.bar_index_;
    // The notice is about another point, so it gets a frame of its own: the
    // calculation reads its context by reference, and that one stands still.
    struct NoticeFrame {
        explicit NoticeFrame(NativeExecutionConsumer& driver) noexcept
            : run(driver), published(driver.published_point_) {
            const bool shared = published == &run.current_frame_->point;
            run.current_frame_.lend(frame);
            if (shared) run.published_point_ = &frame.point;
        }
        ~NoticeFrame() {
            // A failed run keeps what the notice left.
            run.current_frame_.take_back(!told);
            run.published_point_ = published;
        }
        NativeExecutionConsumer& run;
        const NativeCurrentPointView* const published;
        CurrentExecutionFrame frame;
        bool told = false;
    };
    // Appending a receipt can invalidate the borrowed fill.
    engine.bar_index_ = interval_index;
    in_callback_ = false;
    {
        NoticeFrame notice(*this);
        drain_queued_notifications(engine);
        notice.told = !failed();
    }
    engine.bar_index_ = index;
    engine.current_bar_.timestamp = time;
    if (failed()) throw std::runtime_error("settled execution notification failed");
    callback_phase_ = phase;
    in_callback_ = current_frame_.has_value();
}

void NativeExecutionConsumer::publish_cancelled_order(
        NativeStrategyHost& engine, native_order::DefinitionRef definition,
        native_order::CancelReason reason) {
    // A host can also call between two live prints, where the run stands at no point.
    if ((!current_point() && !commands_allowed()) || !definition
        || definition->handle.run != requests_.identity() || !definition->handle.incarnation)
        throw std::logic_error("order cancellation requires a current point and order");

    // A host command already took the request off its own book. Only the
    // event belongs in the request journal, dated like the kernel's own cancel.
    native_order::CancelledEvent event;
    event.ordinal = requests_.usable_ordinal(next_timeline_ordinal_);
    event.definition = std::move(definition);
    event.reason = reason;
    event.cause = native_order::EventId{requests_.identity(), event.ordinal};
    const auto [decision_time, decision_bar] = current_decision();
    event.decision_time_ms = decision_time;
    event.decision_bar_index = decision_bar;
    note_install(requests_.record(std::move(event)).events);
    end_waiting(engine);
}

[[gnu::always_inline]] inline auto NativeExecutionConsumer::enqueue_applied_notification(
        std::size_t row, uint64_t ordinal, const native_order::MatchCursor& cursor,
        double price) -> AppliedNotification& {
    auto& windows = *requests_.instance_->windows;
    // One notice always has a place, so the limit counts only where another one waits.
    if (!applied_notifications_.empty()
        && applied_notifications_.size() == windows.notifications.granted<AppliedNotification>(
               requests_.instance_->policy.event_cache_bytes)) {
        // The old tail was staged before settlement. Only now may it move.
        if (!windows.notifications.count)
            windows.first_notification = applied_notifications_.front().ordinal;
        windows.notifications.count += applied_notifications_.size();
        applied_notifications_.clear();
    }
    auto& notice = applied_notifications_.emplace_back(row, ordinal, cursor.point,
        std::max(decision_floor(), cursor.point.effective_time_ms), price);
    requests_.instance_->peaks.notifications.observe(applied_notifications_.size(), sizeof(notice));
    return notice;
}

void NativeExecutionConsumer::finish_callback(NativeStrategyHost& engine, uint64_t ordinal) {
    in_callback_ = false;
    callback_phase_ = CallbackPhase::None;
    current_frame_.reset();
    if (check_abort_or_projection(engine, NativeFailureOperation::Callback, ordinal))
        drain_applied_notifications(engine);
}

inline void NativeExecutionConsumer::prepare_fill(const AppliedNotification& applied) {
    // A booking below the final mark means the host removed rows.
    if (applied.first_trade < closed_rows_final_) {
        closed_rows_final_ = applied.first_trade;
        rewind_closed_rows(applied.first_trade);
    }
}

void NativeExecutionConsumer::deliver_margin(
        NativeStrategyHost& engine, const AppliedNotification& notification) {
    if (!notification.margin_call_index || *notification.margin_call_index >= requests_.history_end()) return;
    const auto* margin_call = std::get_if<native_order::MarginCallEvent>(
        &requests_.history_at(*notification.margin_call_index));
    if (!margin_call) return;
    const auto receipt = *margin_call;
    if (engine.metrics_streaming_.fold)
        engine.metrics_streaming_.receipt.stop_boundary.kind = metrics::MetricsStopBoundaryKindV1::MarginCallback;
    engine.on_native_margin_call(receipt);
}

template<class Action>
void NativeExecutionConsumer::invoke_applied_callback(
        NativeStrategyHost& engine, const NativeCurrentPointView& point, uint64_t ordinal,
        const Action& action) {
    try {
        enter_point_frame(engine, point, CallbackPhase::Applied);
        const auto presented = current_frame_.context();
        HostCallScope call(*this, &engine.bar_index_);
        action(presented);
        finish_callback(engine, ordinal);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native applied callback exception");
    }
}

[[gnu::always_inline]] inline std::size_t NativeExecutionConsumer::notification_count() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return applied_notifications_.size() + (windows ? windows->notifications.count : 0);
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::finish_turn(std::size_t first) {
    if (failed() || first == notification_count()) return;
    const auto& prefix = requests_.instance_->windows->notifications;
    draining_notifications_ = true;
    const auto finish = [&](const AppliedNotification& notification) {
        raise_floor(notification.coordinate().effective_time_ms);
        prepare_fill(notification);
    };
    do {
        const auto i = first++;
        // Only a notice that has left memory is read back into a copy.
        if (i < prefix.count) finish(stored_notice(i));
        else finish(applied_notifications_[i - prefix.count]);
    } while (first < notification_count() && !failed());
    draining_notifications_ = false;
}

NativeExecutionConsumer::FillReceipt NativeExecutionConsumer::trade_account_order(
        NativeStrategyHost& engine, const NativeCurrentPointView& point,
        const native_order::Request& request, native_order::RequestOrigin origin) {
    const auto& at = point.decision.coordinate;
    FillReceipt fill;
    draining_notifications_ = true;
    invoke_applied_callback(engine, point, at.ordinal, [&](const NativeDecisionContext&) {
        native_order::RequestHandle handle;
        if (!submit_account_order(engine, request, at, handle, origin))
            throw coded<std::runtime_error>(recorded_cause(engine), "account order receipt refused");
        auto result = execute_current(engine, {handle, NativeCurrentPriceRule::AsPresented});
        if (auto* applied = std::get_if<native_order::ExecutionAppliedEvent>(&result)) fill = std::move(*applied);
    });
    draining_notifications_ = false;
    if (failed()) fill.reset();
    return fill;
}

bool NativeExecutionConsumer::look_at_limits(NativeStrategyHost& engine, const NativeDriverPoint* halt,
                                             bool of_account) {
    if (!risk_limits() || !orders_ || failed()) return false;
    const auto* fill = halt ? nullptr : &applied_notifications_.back();
    const double price = halt ? halt->raw_price : fill->price();
    orders_->rate(decision_rate(fx_time(halt ? halt->coordinate : fill->coordinate())));
    if (of_account) orders_->ask_day_loss(price);
    std::optional<NativeCurrentPointView> point;
    std::optional<native_order::Request> close;
    bool lost_days = true; // it is they alone that send the close
    // What was reached since the last look comes first, in its order. All of it shares one close.
    // Behind a fill within which the account has looked, it waits for the next halt.
    const bool tells = halt || !orders_->looks_at_halts();
    for (bool more = true; more;) {
        more = tells && !limits().due().empty();
        auto found = of_account ? orders_->next_breach() : orders_->look_at_limits(price, tells);
        if (!found) break;
        if (!point) point.emplace(halt ? point_frame_view(*halt) : shown_point(*fill));
        found->event.cursor.point = point->decision.coordinate;
        // The stop stands before the close, whose own fill can't reach the same limit again.
        const CoreStep step = requests_.apply_risk_event(found->event, next_timeline_ordinal_);
        if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *error, NativeFailureOperation::Settlement);
            return false;
        }
        if (!settle_step(engine, step)) return false;
        if (found->close) close = std::move(found->close);
        lost_days &= found->event.kind == native_order::RiskLimitKind::MaxConsecutiveLossDays;
    }
    if (!close) return false;
    if (orders_->closes_wait()) {
        // The day before has ended with what waits here, so their close takes no other order's place.
        orders_->wait_to_close(/*beside=*/lost_days);
        return false;
    }
    return trade_account_order(engine, *point, *close, native_order::RequestOrigin::KernelRisk).has_value();
}

auto NativeExecutionConsumer::stored_notice(std::size_t i) const -> AppliedNotification {
    return requests_.instance_->windows->notifications.read<AppliedNotification>(i);
}

[[gnu::always_inline]] inline bool NativeExecutionConsumer::pass_unheard(
        NativeStrategyHost& engine, const AppliedNotification& applied, bool prepared) {
    if (applied.margin_call_index || (!prepared && applied.first_trade < closed_rows_final_)) return false;
    raise_floor(applied.coordinate().effective_time_ms);
    set_fill_context(engine, applied);
    closed_rows_final_ = std::max(closed_rows_final_, applied.end_trade);
#ifndef NDEBUG
    advance_closed_rows_prefix(engine.trades_);
#endif
    (void)check_abort_or_projection(engine, NativeFailureOperation::Callback, applied.ordinal);
    return true;
}

[[gnu::always_inline]] inline bool NativeExecutionConsumer::pass_ready(
        NativeStrategyHost& engine, std::size_t count) {
    const auto in_files = requests_.instance_->windows->notifications.count;
    if (in_callback_ || consuming_request_ || draining_notifications_ || notification_head_ < in_files
        || risk_limits() || recalculates_on_fills() || listens(engine, HostHook::Applied)) return false;
    do {
        if (!pass_unheard(engine, applied_notifications_[notification_head_ - in_files], true)) return false;
    } while (++notification_head_ != count && !failed());
    return true;
}

void NativeExecutionConsumer::notify_applied(NativeStrategyHost& engine, std::size_t prepared) {
    if (in_callback_ || consuming_request_ || draining_notifications_ || failed()
        || notification_head_ == notification_count()) return;
    const auto& prefix = requests_.instance_->windows->notifications;
    const bool heard = recalculates_on_fills() || listens(engine, HostHook::Applied);
    draining_notifications_ = true;
    while (notification_head_ < notification_count() && !failed()) {
        const auto i = notification_head_++;
        if (heard || i < prefix.count
            || !pass_unheard(engine, applied_notifications_[i - prefix.count], i < prepared))
            tell_applied(engine, i, i < prepared);
    }
    draining_notifications_ = false;
    if (!risk_limits()) return;
    // The program has heard of the fill. Its price is the next to test the run's limits.
    if (look_at_limits(engine, nullptr)) notify_applied(engine);
}

void NativeExecutionConsumer::tell_applied(NativeStrategyHost& engine, std::size_t i, bool prepared) {
    // Take both values by copy: a reply can grow or spill either journal.
    const auto notification = requests_.instance_->windows->notifications.at(applied_notifications_, i);
    const auto point = shown_point(notification);
    raise_floor(point.decision.coordinate.effective_time_ms);
    detail::Room<native_order::ExecutionAppliedEvent> fill;
    invoke_applied_callback(engine, point, notification.ordinal, [&](const NativeDecisionContext& presented) {
        const auto& applied = copy_fill(notification.history_index, fill);
        if (applied.ordinal != notification.ordinal)
            throw std::logic_error("native notification identity mismatch");
        // Current executions and published settlements come beside every round.
        if (!prepared) {
            prepare_fill(notification);
            if (failed()) return;
        }
        engine.on_native_applied(applied, presented);
        deliver_margin(engine, notification);
        // Later fills may already have booked rows. Only this fill's
        // own rows are final when its hook returns.
        closed_rows_final_ = std::max<std::size_t>(
            closed_rows_final_, applied.first_trade_index + applied.closed_trade_count);
#ifndef NDEBUG
        advance_closed_rows_prefix(engine.trades_);
#endif
    });
    // The fill is delivered even when its chart slot has already closed.
    if (failed() || !recalculates_on_fills()
        || point.decision.coordinate.interval_index < next_script_index_) return;
    // The event is delivered whatever the budget says; only the
    // recalculation it would drive is dropped once this point has spent
    // max_recalculations_per_point. Executions the callback drives
    // through execute_current land at the same cursor, so they spend the
    // same point's budget and the cascade is bounded.
    if (claim_recalculation()) calculate_after_fill(engine, point, *fill);
}

void NativeExecutionConsumer::calculate_after_fill(
        NativeStrategyHost& engine, const NativeCurrentPointView& point,
        const native_order::ExecutionAppliedEvent& cause) {
    enter_point_frame(engine, point, CallbackPhase::Applied);
    invoke_recalculation(engine, calculating_bar(engine), NativeCalculationReason::OrderFill, &cause);
}

void NativeExecutionConsumer::calculate_at_stop(
        NativeStrategyHost& engine, const NativeDriverPoint& point, const FillReceipt& last) {
    if (failed() || !last || !claim_recalculation()) return;
    calculate_after_fill(engine, point_frame_view(point), *last);
    // What it trades here asks for no other calculation of this stop.
    finish_fill_print(engine);
}

void NativeExecutionConsumer::drain_queued_notifications(NativeStrategyHost& engine) {
    if (in_callback_ || consuming_request_ || draining_notifications_ || failed()
        || notification_head_ == notification_count()) return;
    auto& prefix = requests_.instance_->windows->notifications;
    notify_applied(engine);
    if (failed()) return;
    // Keep only the last delivered frame, behind the queue head. It
    // cannot be delivered again and pins its receipt until the print ends.
    if (notification_head_ > 1) {
        if (applied_notifications_.size() > 1)
            applied_notifications_.front() = std::move(applied_notifications_.back());
        prefix.clear();
        applied_notifications_.resize(1);
        notification_head_ = 1;
    }
}

void NativeExecutionConsumer::finish_fill_print(
        NativeStrategyHost& engine, FillReceipt* last, const NativeDriverPoint* halt) {
    if (failed() || (!halt && applied_notifications_.empty())) return;
    const bool sold = look_at_point(engine, halt);
    if (failed() || applied_notifications_.empty()) return;
    // A command from the print hook belongs to the same round. Report
    // it before releasing the journal.
    const auto told = notification_count();
    invoke_print_end(engine);
    if (notification_head_ < notification_count()) notify_applied(engine);
    // One price has one margin call. What it leaves short waits for the next.
    if (told < notification_count() && !sold) look_at_point(engine, nullptr);
    if (!failed()) release_fill_print(last);
}

void NativeExecutionConsumer::release_fill_print(FillReceipt* last) {
    // Keep just the calculation's cause once every hook has returned.
    if (last && calculates_on(NativeCalculationTrigger::EachStopWithFills))
        copy_fill(applied_notifications_.back().history_index, *last);
    requests_.instance_->windows->notifications.clear();
    applied_notifications_.clear();
    notification_head_ = 0;
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::invoke_print_end(NativeStrategyHost& engine) {
    if (listens(engine, HostHook::PrintEnd)) return call_print_end(engine);
    // A host without this hook gets no frame. What the frame leaves is made here.
    const auto& last = applied_notifications_.back();
    set_fill_context(engine, last);
    (void)check_abort_or_projection(engine, NativeFailureOperation::Callback, last.coordinate().ordinal);
}

void NativeExecutionConsumer::call_print_end(NativeStrategyHost& engine) {
    const auto point = shown_point(applied_notifications_.back());
    draining_notifications_ = true;
    const auto ordinal = point.decision.coordinate.ordinal;
    enter_point_frame(engine, point, CallbackPhase::Applied);
    try {
        const auto presented = callback_context_;
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_print_end(presented);
    } catch (const std::bad_alloc& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
    } catch (const std::exception& e) {
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                                 NativeFailureOperation::Callback, ordinal});
        render_exception(engine, e);
    } catch (...) {
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                                 NativeFailureOperation::Callback, ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native print end callback exception");
    }
    finish_callback(engine, ordinal);
    draining_notifications_ = false;
}

void NativeExecutionConsumer::set_opening_context(const NativeDriverPoint& point) {
    callback_context_.coordinate = point.coordinate;
    callback_context_.decision_floor_ms = decision_floor();
    read_input_interval(point.coordinate.open_ms, callback_context_.input_interval);
    read_script_interval(point.coordinate.open_ms, callback_context_.script_interval);
    if (callback_context_.sub_count <= 0) callback_context_.sub_count = 1;
    if (callback_context_.sub_index < 0) callback_context_.sub_index = 0;
}

std::uint64_t NativeExecutionConsumer::invoke_bar_open_callback(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point) {
    if (walk_ == Walk::FromOpening) return call_bar_open_hook(engine, bar, point);
    set_opening_context(point);
    // The driver supplies both opens. Either can be zero and differ from the point.
    // A host without a bar-open hook (listens) is not called. What the call
    // leaves behind for the kernel is the kernel's own and is made here as the
    // call would make it: the context above, the point's epoch, the complete
    // bar at the point's instant (an OpenOnly view is restored to it after the
    // call), no frame, and the boundary's abort check and drain -- exactly the
    // state an empty hook returns, so no later value can tell the two apart.
    if (!hears_opening()) {
        open_point_epoch();
        engine.current_bar_ = bar;
        engine.current_bar_.timestamp = point.coordinate.effective_time_ms;
        finish_callback(engine, point.coordinate.ordinal);
        return 0;
    }
    return call_bar_open_hook(engine, bar, point);
}

std::uint64_t NativeExecutionConsumer::call_bar_open_hook(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point) {
    // L5 open-bar view. OpenOnly masks this one callback's lookahead: the
    // host sees H = L = C = open and no volume, and so does current_bar_
    // while the callback runs. Nothing else moves — the complete bar is
    // restored before the open match, so matching, fills and every later
    // callback are exactly what Complete presents.
    const auto* view_spec = spec_ptr();
    const bool open_only = view_spec
        && view_spec->open_bar_view == NativeOpenBarView::OpenOnly;
    const auto end_call = [&] {
        if (open_only) {
            const int64_t stamp = engine.current_bar_.timestamp;
            engine.current_bar_ = bar;
            engine.current_bar_.timestamp = stamp;
        }
        // What the notices below send comes too late for this opening.
        const auto newest_call = next_timeline_ordinal_ - 1;
        finish_callback(engine, point.coordinate.ordinal);
        return newest_call;
    };
    if (walk_ == Walk::FromOpening) return end_call();
    current_frame_.emplace(point.raw_price, NativeCurrentQuoteKind::MarketDecision,
                           point.coordinate.ordinal, next_timeline_ordinal_ - 1);
    open_point_epoch();
    const Bar open_view = open_only
        ? Bar{bar.open, bar.open, bar.open, bar.open, 0.0, bar.timestamp} : bar;
    engine.current_bar_ = open_view;
    engine.current_bar_.timestamp = point.coordinate.effective_time_ms;
    ++requests_.instance_->windows->opening_calls;
    in_callback_ = true;
    callback_phase_ = CallbackPhase::PreOpen;
    if (walk_ == Walk::ToOpening) return 0;
    if (walk_ >= Walk::ToCall) return end_call(); // the program has had this call
    try {
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_bar_open(open_view, callback_context_);
    } catch (const std::exception& e) {
        opening_threw(engine, point.coordinate.ordinal, &e);
        return 0;
    } catch (...) {
        opening_threw(engine, point.coordinate.ordinal, nullptr);
        return 0;
    }
    return end_call();
}

bool NativeExecutionConsumer::invoke_input_callback(
        NativeStrategyHost& engine, const Bar& bar, const NativeInputContext& context) {
    // Without an input hook (listens) nobody reads what is set up here, and
    // nothing of it stays behind the call.
    if (!hears_input()) return !failed();
    return call_input_hook(engine, bar, context);
}

bool NativeExecutionConsumer::call_input_hook(
        NativeStrategyHost& engine, const Bar& bar, const NativeInputContext& context) {
    input_callback_context_ = context;
    input_callback_bar_ = bar;
    in_callback_ = true;
    try {
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_input(bar, context);
    } catch (const std::exception& e) {
        in_callback_ = false;
        input_callback_context_.reset();
        input_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_exception(engine, e);
        }
        return false;
    } catch (...) {
        in_callback_ = false;
        input_callback_context_.reset();
        input_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_unclassified(engine, "native input callback exception");
        }
        return false;
    }
    in_callback_ = false;
    input_callback_context_.reset();
    input_callback_bar_.reset();
    return !failed();
}

bool NativeExecutionConsumer::invoke_tick_callback(
        NativeStrategyHost& engine, const Bar& bar, const NativeTickContext& context) {
    // Nobody listens. The print leaves behind what an empty hook would.
    if (!listens(engine, HostHook::Tick)) {
        callback_context_ = context.decision;
        callback_context_.decision_floor_ms = decision_floor();
        finish_callback(engine, context.decision.coordinate.ordinal);
        return !failed();
    }
    NativeTickContext presented = context;
    presented.decision.decision_floor_ms = decision_floor();
    tick_callback_context_ = presented;
    tick_callback_bar_ = bar;
    callback_context_ = presented.decision;
    current_frame_.emplace(bar.close, NativeCurrentQuoteKind::MarketDecision,
                           callback_context_.coordinate.ordinal, next_timeline_ordinal_ - 1);
    in_callback_ = true;
    callback_phase_ = CallbackPhase::Tick;
    try {
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_tick(bar, presented);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        tick_callback_context_.reset();
        tick_callback_bar_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Input,
                                   context.decision.coordinate.ordinal});
        render_exception(engine, e);
        return false;
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        tick_callback_context_.reset();
        tick_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input,
                                       context.decision.coordinate.ordinal});
            render_exception(engine, e);
        }
        return false;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        tick_callback_context_.reset();
        tick_callback_bar_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input,
                                       context.decision.coordinate.ordinal});
            render_unclassified(engine, "native tick callback exception");
        }
        return false;
    }
    finish_callback(engine, context.decision.coordinate.ordinal);
    tick_callback_context_.reset();
    tick_callback_bar_.reset();
    return !failed();
}

[[gnu::always_inline]] inline bool NativeExecutionConsumer::call_calculation(
        NativeStrategyHost& engine, const Bar& bar, uint64_t ordinal) {
    // Every calculation routes here; the default recalculation hook
    // forwards to on_native_bar for hosts using the ordinary cadence.
    try {
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_recalculate(bar, callback_context_, NativeCalculationReason::BarClose, nullptr);
    } catch (const std::exception& e) {
        call_threw(engine, ordinal, &e);
        return false;
    } catch (...) {
        call_threw(engine, ordinal, nullptr);
        return false;
    }
    return true;
}

void NativeExecutionConsumer::call_threw(NativeStrategyHost& engine, uint64_t ordinal,
                                         const std::exception* error, const char* unclassified) {
    in_callback_ = false;
    callback_phase_ = CallbackPhase::None;
    current_frame_.reset();
    if (failed()) return;
    fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                               NativeFailureOperation::Callback, ordinal});
    if (error) render_exception(engine, *error);
    else render_unclassified(engine, unclassified);
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::end_calculation(
        NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& coordinate,
        std::int64_t label) {
    ++engine.diag_script_bars_processed_;
    // The host leaves the bar that it calculated here.
    count_selected_script(engine.current_bar_, label);
    // The closing pass shares the calculation's print. Finish the
    // synchronous fills before testing the limits.
    draining_notifications_ = true;
    finish_callback(engine, coordinate.ordinal);
    draining_notifications_ = false;
    // Most calculations trade nothing. Then nobody waits for a notice, and only
    // the closing price is left to look at.
    if (!applied_notifications_.empty() || risk_limits())
        finish_calculation(engine, coordinate, bar.close);
    else if (!failed() && declares(HostHook::Halt))
        engine.observe_native_halt(bar.close, decision_rate(fx_time(coordinate)));
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::open_calculation(
        const NativeCoordinate& coordinate, double price) {
    // The quote kind and origin are the view's defaults, as they were.
    orders_->rate(decision_rate(fx_time(coordinate)));
    orders_->start(price);
    current_frame_.emplace(price, NativeCurrentQuoteKind::MarketDecision,
                           uint64_t{0}, next_timeline_ordinal_ - 1);
    in_callback_ = true;
    callback_phase_ = CallbackPhase::Bar;
}

void NativeExecutionConsumer::invoke_callback(NativeStrategyHost& engine, const Bar& bar,
                                              const NativeCoordinate& coordinate) {
    callback_context_.coordinate = coordinate;
    callback_context_.decision_floor_ms = decision_floor_ms_;
    read_input_interval(bar.timestamp, callback_context_.input_interval);
    read_script_interval(bar.timestamp, callback_context_.script_interval);
    if (callback_context_.sub_count <= 0) callback_context_.sub_count = 1;
    if (callback_context_.sub_index < 0) callback_context_.sub_index = 0;
    // The label this script bar is published under, read before the host runs:
    // the selected window's script counts split on it.
    const std::int64_t published_label = callback_context_.script_bar_open_ms;
    open_calculation(coordinate, bar.close);
    open_point_epoch();
    if (walk_ == Walk::ToCall) return;
    if (walk_ != Walk::Again && !call_calculation(engine, bar, coordinate.ordinal)) return;
    end_calculation(engine, bar, coordinate, published_label);
}

void NativeExecutionConsumer::finish_calculation(
        NativeStrategyHost& engine, const NativeCoordinate& coordinate, double price) {
    finish_turn(notification_head_);
    const auto close = closing_halt(coordinate, price);
    const auto first = notification_count();
    // The limits are measured at the calculation itself, the account at the close behind it.
    const NativeDriverPoint measured{coordinate, price, std::nullopt};
    if (look_at_limits(engine, &measured)) finish_turn(first);
    if (!failed()) observe_halt(engine, close);
    if (failed()) return;
    const auto end = notification_count();
    notify_applied(engine, end);
    // The account has looked at this price before the calculation. It looks
    // again behind a fill, and behind those of the round if one follows.
    if (!applied_notifications_.empty()
        && (end > first || spec_ptr()->close_execution != NativeCloseExecution::AfterCalculation))
        finish_fill_print(engine, nullptr, &close);
}

namespace {
int64_t session_observation(int64_t label,
                            const std::optional<native_calendar::NativeInterval>& slot) {
    return slot ? std::max(label, slot->eligible_open_ms) : label;
}
}  // namespace

// Session-day facts (the kernel session-day integration). A generic reading of the run's own
// calendar, with no platform rule in it: the in-session test and the session
// day are native_calendar's (in_session, session_day_at), asked of the
// script bar's label and of its neighbours. A neighbour is the bar the run
// HOLDS on that side when it holds one -- the pumped batch input or stream
// warmup, and before a live bar the last one that came -- because the input,
// not the schedule, says where a trading day actually stopped (an early close
// the session string does not declare, a holiday) or began (an evening without
// a bar). With nothing held, the neighbour is the calendar's previous or
// next eligible input slot, except at the run's own edges: its first bar opens
// its session day, and a batch's final bar closes it because batch input is
// complete. A stream reads on. Clipped chart cells can share a day edge.
// Two session days can have one trading date: the night before a weekend ends
// its day, and the next bar opens another.
void NativeExecutionConsumer::resolve_session_day(NativeDecisionContext& context,
                                                  int64_t label) const {
    // A bar reads at its label, or at its interval's first eligible instant
    // when that is later (an hourly interval can reopen at 13:30 while its grid
    // label is 13:00); a FeedTolerant label past that instant is the bar's own
    // open, so the instants before it are not the bar's (lane K-SESSION F1).
    //
    // The UTC calendar fast path and the certified zoned-calendar lookup: on a certified cycle
    // (native_calendar::cycle_certificate) every lookup of every instant is
    // the cycle's own day, no other day holds any of them, and the
    // calendar's answers there do not depend on the order they are asked in.
    // An instant in one of the day's spans then reads in session on that
    // day: its interval, when the calendar has one, is the day's
    // bucket holding it, whose first eligible instant is on that day, in
    // session. An instant whose bucket meets no span reads out of session:
    // its interval's first eligible instant, or the instant itself, is in no
    // span. Neither resolves anything (certified_point). A UTC or fixed
    // offset certifies every cycle; a TZif zone, every cycle whose
    // neighbourhood has only small transitions, far apart, none a backward
    // move that keeps the daylight-saving flag. Every other instant (among
    // them a bucket that reaches a span from outside one: whether the
    // calendar has its interval at all turns on finding the next input
    // slot), the walk and the scheduled close below make the calls they
    // always made, in the same order, and a certificate refused asks the
    // calendar nothing. The memo may then hold other days than it did at the
    // base, because certified cycles skip lookups; that moves no answer. A
    // day resolves the same whenever it is resolved, except where a civil
    // time falls in a backward move that keeps the flag, and there glibc's
    // mktime starts from its last answer's offset: every certified cycle
    // keeps such a move 22 days away, and before one is reached the run has
    // made the base's own calls for weeks, so the offset it starts from is
    // the base's.
    std::optional<native_calendar::NativeInterval> slot;
    bool slot_resolved = false;
    const auto resolve_slot = [&] {
        if (slot_resolved) return;
        slot = native_calendar::interval_containing(
            calendar_, script_tf_, input_tf_, label, calendar_memo_);
        slot_resolved = true;
    };
    SessionPoint here;
    const CertifiedCycle* cycle = certified_cycle_of(label);
    if (!cycle || !certified_point(*cycle, label, here)) {
        resolve_slot();
        here = session_point(session_observation(label, slot));
    }
    if (!here.in_session) return;
    context.in_session = true;
    // The part of the day this bar trades in, for the bars behind it. A clipped
    // opening cell can share an edge of the day with the next one
    // (clipped_day_edges), so marked grids start behind it. An installed
    // partition can end before the calendar does.
    if (cycle && !script_period_.source) {
        const int64_t first = cycle->moved || calendar_.has_grid_marks()
            ? cycle->origin_ms + cycle->bucket_ms : cycle->origin_ms;
        for (const auto& span : cycle->spans) {
            if (label < span.first || span.second <= label) continue;
            clock_.traded_from_ms = std::max(span.first, first);
            clock_.traded_until_ms = std::min(span.second, cycle->next_origin_ms);
        }
    }
    const auto edges = native_calendar::clipped_day_edges(calendar_, script_tf_, label, calendar_memo_);
    const auto same_day = [&](int64_t other) {
        SessionPoint there;
        const CertifiedCycle* other_cycle = certified_cycle_of(other);
        if (!other_cycle || !certified_point(*other_cycle, other, there))
            there = eligible_session_point(other);
        return there.in_session && there.origin_ms == here.origin_ms;
    };
    // The bucket this bar's inputs went into, when any have: its first and
    // last input indices place it in the run. A stream whose warmup ended
    // inside a script bar seals that bar in realtime, and it is still the
    // run's first; a print's forming bar has one once a slot has closed.
    const bool has_bucket = script_.has_data && script_.key == label;
    const bool held = has_bucket && pump_bars_ != nullptr;

    std::optional<int64_t> before;
    // In the pump, a bar without a bucket is a chart bar that came without input.
    const bool run_start = has_bucket ? script_.first_index <= 0
                                      : pump_bars_ != nullptr && next_script_index_ == 0;
    if (held && !run_start) {
        before = pumped_last_index_ == script_.first_index - 1
            ? std::optional<int64_t>(pumped_last_label_)
            : pumped_script_label(script_.first_index - 1);
    } else if (!run_start && !pump_bars_ && pumped_last_index_ >= 0 && pumped_last_label_ < label) {
        before = pumped_last_label_;  // live: the last bar that came
    }
    if (!run_start && !before) resolve_slot();
    if (!run_start && !before && slot) {
        // A previous eligible input slot ON THIS session day suffices to
        // establish that this bar does not open it. If none exists, the
        // predecessor is on another day (or absent). Walk this day's spans
        // backwards, skipping any declared closed window, then resolve the
        // slot at the last eligible instant before this script interval.
        const int64_t here_ms = slot->eligible_open_ms;
        if (!session_day_memo_ || !session_day_memo_->holds(here_ms)) {
            session_day_memo_ = native_calendar::session_day_at(
                calendar_, here_ms, calendar_memo_);
        }
        if (session_day_memo_) {
            const auto& spans = session_day_memo_->spans;
            const auto span = std::find_if(spans.rbegin(), spans.rend(),
                [&](const auto& traded) { return traded.first < here_ms; });
            if (span != spans.rend()) {
                const auto previous = native_calendar::interval_containing(
                    calendar_, input_tf_, std::min(here_ms, span->second) - 1, calendar_memo_);
                if (previous && previous->eligible_open_ms < here_ms)
                    before = previous->eligible_open_ms;
            }
        }
    }
    context.opens_session_day = !before || !same_day(*before) || edges.opens;

    std::optional<int64_t> after;
    bool run_end = false;
    if (held) {
        if (script_.last_index + 1 < pump_n_) {
            after = pumped_script_label(script_.last_index + 1);
        } else {
            const auto* running = std::get_if<NativeRunning>(&state_);
            run_end = running && running->phase == NativeRunPhase::Batch;
        }
        pumped_last_index_ = script_.last_index;
        pumped_last_label_ = label;
    }
    if (!after) {
        // The next eligible input jumps across a break within the day.
        resolve_slot();
        if (slot) after = slot->next_input_open_ms;
    }
    context.closes_session_day_open_ended = (after && !same_day(*after)) || edges.closes;
    context.closes_session_day = run_end || context.closes_session_day_open_ended;
}

// Out of line, so the neighbour reading present_session_day inlines stays the
// certified cycle's point alone.
[[gnu::noinline]] NativeExecutionConsumer::SessionPoint
NativeExecutionConsumer::eligible_session_point(int64_t ms) const {
    const auto slot = native_calendar::interval_containing(
        calendar_, script_tf_, input_tf_, ms, calendar_memo_);
    return session_point(session_observation(ms, slot));
}

// The entry holding `ms` among the last few, else a new one: its certified
// cycle, or, when the calendar certifies none there (nothing is resolved for
// it then), the day from `ms` on, read the exact way. present_session_day
// returns before asking for a calendar script timeframe, so the calendar
// either has no interval for an instant (a timeframe is not valid: the instant
// is read at itself) or keys it to its day's fixed bucket, which is what
// certified_point mirrors. A throw: nullptr, the exact path.
[[gnu::noinline]] const NativeExecutionConsumer::CertifiedCycle*
NativeExecutionConsumer::certify_cycle(int64_t ms) const {
    for (std::size_t i = 0; i < certified_cycles_.size(); ++i) {
        const CertifiedCycle& cycle = certified_cycles_[i];
        if (cycle.origin_ms <= ms && ms < cycle.next_origin_ms) {
            certified_cycle_last_ = i;
            return cycle.certified ? &cycle : nullptr;
        }
    }
    try {
        const std::size_t day_span_bound = native_calendar::session_day_span_bound(calendar_);
        const auto available = requests_.instance_->configured.calendar_cache_bytes
            / certified_cycles_.size() / sizeof(std::pair<int64_t, int64_t>);
        // A certificate is optional. The caller uses the exact calendar
        // whenever a day cannot fit, without constructing its span list.
        if (day_span_bound > available) return nullptr;
        for (CertifiedCycle& slot : certified_cycles_) slot.spans.reserve(day_span_bound);
        if (const auto& memory = detail::StoreMemory::current()) {
            std::size_t held = 0;
            for (const auto& slot : certified_cycles_)
                held += slot.spans.capacity() * sizeof(std::pair<int64_t, int64_t>);
            memory->hold(detail::Store::spans, held);
        }
        auto certificate = native_calendar::cycle_certificate(calendar_, ms, calendar_memo_);
        CertifiedCycle& kept = certified_cycles_[certified_cycle_next_];
        kept.certified = false;  // a half-written entry is read the exact way
        if (certificate) {
            kept.spans.assign(certificate->spans.begin(), certificate->spans.end());
            if (requests_.instance_) {
                auto& peak = requests_.instance_->peaks.span_rows;
                peak = std::max(peak, kept.spans.size());
            }
            kept.moved = certificate->moved;
            kept.bucket_ms = native_calendar::fixed_bucket_ms(script_tf_);
            kept.origin_ms = certificate->origin_ms;
            kept.next_origin_ms = certificate->next_origin_ms;
            kept.certified = true;
        } else {
            kept.origin_ms = ms;
            kept.next_origin_ms = ms <= std::numeric_limits<int64_t>::max() - kMsPerDay
                ? ms + kMsPerDay : std::numeric_limits<int64_t>::max();
        }
        certified_cycle_last_ = certified_cycle_next_;
        certified_cycle_next_ = (certified_cycle_next_ + 1) % certified_cycles_.size();
        return kept.certified ? &kept : nullptr;
    } catch (...) {
        return nullptr;
    }
}

// Whether the script interval holding the out-of-session instant `ms` meets
// a span of its certified trading cycle. The caller resolves the next stamp
// day exactly. Invalid and overflowing fixed buckets meet no span.
bool NativeExecutionConsumer::certified_interval_meets_span(const CertifiedCycle& cycle,
                                                            int64_t ms) const {
    const int64_t bucket = cycle.bucket_ms;
    if (bucket <= 0 || !input_tf_.valid()) return false;
    const int64_t stamp = cycle.origin_ms;
    const int64_t open = stamp + ((ms - stamp) / bucket) * bucket;
    if (open > std::numeric_limits<int64_t>::max() - bucket) return false;
    const int64_t end = open + bucket;
    for (const auto& span : cycle.spans)
        if (std::max(open, span.first) < std::min(end, span.second)) return true;
    return false;
}

// (in session, session day) of one instant, through the memo of the
// session day last read: consecutive bars share a day, so a day is resolved
// once. A day the calendar cannot key is no session at all, exactly as
// native_calendar::in_session answers it.
NativeExecutionConsumer::SessionPoint NativeExecutionConsumer::session_point_resolved(
        int64_t ms) const {
    return calendar_answer([&] {
        SessionPoint point;
        if (!session_day_memo_ || !session_day_memo_->holds(ms)) {
            auto day = native_calendar::session_day_at(calendar_, ms, calendar_memo_);
            if (!day) {
                point = {};
            } else if (!day->holds(ms)) {
                point = {day->in_session_at(ms), day->origin_ms};
            } else {
                session_day_memo_ = std::move(day);
                point = {session_day_memo_->in_session_at(ms), session_day_memo_->origin_ms};
            }
        } else {
            point = {session_day_memo_->in_session_at(ms), session_day_memo_->origin_ms};
        }
        auto& entry = session_points_[session_point_next_];
        entry.held = true;
        entry.ms = ms;
        entry.point = point;
        session_point_next_ ^= 1;
        return point;
    });
}

// The script bar an input of the pumped array belongs to, labelled exactly as
// consume_confirmed_input keys it: the script interval of the input's own slot.
std::optional<int64_t> NativeExecutionConsumer::pumped_script_label(int index) const {
    if (pump_bars_ == nullptr || index < 0 || index >= pump_n_) return std::nullopt;
    const auto input = input_interval_at(pump_bars_[index].timestamp);
    if (!input) return std::nullopt;
    const auto script = script_interval_at(input->open_ms);
    if (!script) return std::nullopt;
    return script->open_ms;
}

std::uint64_t NativeExecutionConsumer::open_limited_bar(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point) {
    // A day starts at the open of its first bar, before the program is called there. The
    // account says what the one before has ended with.
    const auto open_ms = point.coordinate.open_ms;
    if (open_ms >= limits().until()) {
        std::int64_t until = open_ms;
        if (const auto day = risk_day(open_ms, &until))
            count_limits().start_day(*day, limits().day_end(orders_->account(), orders_->state().here), until);
    }
    const auto newest_call = invoke_bar_open_callback(engine, bar, point);
    if (walk_ == Walk::ToOpening) return newest_call;
    // The open is tested before its orders trade.
    if (look_at_limits(engine, &point)) drain_applied_notifications(engine);
    return newest_call;
}

void NativeExecutionConsumer::deliver_confirmed_script(NativeStrategyHost& engine, const Bar& bar,
                                                       const NativeCoordinate& base) {
    const auto* spec = spec_ptr();
    calculating_bar_ = bar;
    calculating_bar_.timestamp = base.open_ms;
    calculating_bar_has_ = true;
    const bool high_first = path_uses_high_first(
        bar, spec ? spec->path_order : NativePathOrder::Auto);
    // At most openings nobody is called and nothing waits. What a callback would find there is
    // then set only for a bar that is walked: the calculation of a quiet one sets all of it.
    const bool plain = bar.timestamp == base.open_ms && passes_opening(engine, base.open_ms);
    const bool passes = plain && !hears_opening() && !risk_limits();
    const bool opened = walk_ == Walk::FromOpening; // the program is back from its call there
    passed_plain_ = plain;
    if (passes) {
        callback_context_.sub_index = 0;
        callback_context_.sub_count = 1;
        callback_context_.is_terminal_sub_bar = true;
    } else if (!opened) {
        make_new(callback_context_);
    }
    callback_context_.sub_bar_open_ms = base.open_ms;
    callback_context_.script_bar_open_ms = base.open_ms;
    driver_statistics_.sub_bars_per_script_bar = 1;
    driver_statistics_.samples_per_sub_bar = 0;
    copy_statistics(driver_statistics_, callback_context_.driver_statistics);
    present_session_day(callback_context_, base.open_ms);
    std::optional<BarPath> path; // of a bar that is walked
    QuietPiece piece;
    bool quiet = false;
    const int64_t open_time = script_.has_data ? script_.first_source_time_ms : bar.timestamp;
    const int64_t close_time = calculation_time(base);
    auto& prices = piece.prices;
    prices = {bar.open, high_first ? bar.high : bar.low, high_first ? bar.low : bar.high, bar.close};
    // The end of each way behind the opening.
    const auto way_end = [&](std::size_t i, std::uint64_t ordinal) {
        order_action::count_work(&order_action::TradeWork::points);
        const bool closes = i + 1 == prices.size();
        NativeDriverPoint point{base, prices[i], std::nullopt,
                                spec && spec->exact_waypoint_execution, true};
        point.coordinate.ordinal = ordinal;
        point.coordinate.effective_time_ms = closes ? close_time : open_time;
        point.coordinate.source_price_time_ms = point.coordinate.effective_time_ms;
        point.coordinate.provenance = NativePriceProvenance::Confirmed;
        point.coordinate.path_phase = closes ? NativePathPhase::Close
            : (i == 1) == high_first ? NativePathPhase::High : NativePathPhase::Low;
        return point;
    };
    // If nothing can happen from this price on, the rest of the bar is kept in one go.
    // Nobody asks for the bar so far before the calculation begins it anew.
    const auto quiet_from = [&](const NativeDriverPoint& at, std::size_t walked) {
        quiet = !failed() && walked != prices.size()
            && quiet_piece(engine, at, close_time, walked, piece);
        if (walk_ == Walk::ToRest && (quiet || walked == prices.size())) {
            // A stretch takes the rest of this bar, or the bar goes to its end.
            if (walked && quiet && leave_rest(engine, at, piece)) return true;
            walk_ = Walk::Whole;
        }
        if (quiet) keep_way(engine, at, piece, std::nullopt, way_end);
        return quiet;
    };
    auto emit_discrete = [&](double price, int64_t time, NativePriceProvenance provenance,
                             NativePathPhase phase, bool matching) {
        NativeDriverPoint point{base, price, std::nullopt, matching, false};
        const bool noted = opened && phase == NativePathPhase::Open;
        point.coordinate.ordinal = noted ? opening_number() : take_ordinal(engine);
        point.coordinate.effective_time_ms = time;
        point.coordinate.source_price_time_ms = time;
        point.coordinate.provenance = provenance;
        point.coordinate.path_phase = phase;
        if (!noted) record_driver(point);
        std::uint64_t newest_call = 0;
        if (phase == NativePathPhase::Open) {
            if (passes) {
                assert(!in_callback_ && callback_phase_ == CallbackPhase::None && !current_frame_);
                open_point_epoch();
                engine.current_bar_ = bar;
                engine.current_bar_.timestamp = time;
            } else {
                // A discrete point IS its own cursor, so the bar so far is folded
                // before the callbacks that decide at it.
                if (!noted) note_partial_point(base.open_ms, price, 0.0);
                newest_call = deliver_bar_open_checks(engine, bar, point);
                if (failed() || walk_ == Walk::ToOpening) return;
            }
            // A stretch has asked this before it walks a bar (begin_stretch), and nobody was called since.
            const bool asked = passes && walk_ == Walk::ToRest;
            if (!asked && quiet_from(point, 0) && (!passes || !failed())) return;
            if (passes) {
                note_partial_point(base.open_ms, price, 0.0);
                set_opening_context(point);
                if (failed()) return;
            }
        }
        path.emplace(*this, engine, bar);
        path->print(point, newest_call);
        quiet_from(point, 1);
    };
#ifndef NDEBUG
    // What a stretch has written down of a bar that it walked up to one of its prices is held
    // against the way from there on.
    const std::size_t over = walk_ >= Walk::ToCall ? prices_over(script_.first_index) : 0;
    if (over) {
        NativeDriverPoint from{base, prices[over - 1], std::nullopt, true, over > 1};
        from.coordinate.ordinal = next_timeline_ordinal_ - 1; // the way has departed there already
        from.coordinate.effective_time_ms = from.coordinate.source_price_time_ms = open_time;
        quiet_from(from, over);
        assert(quiet || failed());
    } else
#endif
    emit_discrete(bar.open, open_time, NativePriceProvenance::ModeledOHLCOpen,
                  NativePathPhase::Open, true);
    if (failed() || walk_ == Walk::ToOpening) return;
    for (std::size_t i = 1; !quiet && i != prices.size(); ++i) {
        const NativeDriverPoint point = way_end(i, take_ordinal(engine));
        record_driver(point);
        path->move(point);
        quiet_from(point, i + 1);
        if (failed()) return;
    }
    if (walk_ == Walk::ToRest) return;
    NativeCoordinate calc = base;
    calc.ordinal = take_ordinal(engine);
    calc.effective_time_ms = close_time;
    calc.provenance = NativePriceProvenance::Calculation;
    calc.path_phase = NativePathPhase::None;
    raise_floor(close_time);
    engine.current_bar_ = bar;
    engine.bar_index_ = calc.interval_index;
    engine.current_bar_.timestamp = close_time;
    clear_partial();
    if (!close_bar(engine, bar, calc, close_time, close_time) || failed()) return;
    assert(walk_ != Walk::Again || (plain && quiet && !piece.meet && piece.walked == over));
    record_script_report_point(engine, base.open_ms);
    leave_bar(engine);
}

void NativeExecutionConsumer::deliver_intrabar_script(
        NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& base) {
    const auto* spec = spec_ptr();
    const auto* lower = spec ? spec->intrabar.lower() : nullptr;
    const auto* synthesized = spec ? spec->intrabar.synthesized_path() : nullptr;
    if (!lower && !synthesized) {
        deliver_confirmed_script(engine, bar, base);
        return;
    }

    // A source segment survives this delivery: callbacks cannot pump the
    // next input. The retained feed and the synthesized singleton are also
    // contiguous, so none of these paths needs a list of pointers.
    NativeBarView sub_bars{&bar, 1};
    auto& samples = intrabar_samples_;
    samples.clear();
    if (lower) {
        // A D bar's moved label walks the bar's own sub-bars (day_label_origin).
        const auto cut = [&](int64_t boundary) {
            return native_calendar::lower_cut(calendar_, script_tf_, *intrabar_tf_,
                                              boundary, calendar_memo_);
        };
        const int64_t begin = cut(day_label_origin(base.open_ms));
        // The next tradable input can skip closed periods that the feed still has bars for.
        auto until = std::min(script_.interval.next_input_open_ms, script_.interval.next_period_open_ms);
        // Bars that came behind a date's own close go on with the chart bar that ends there.
        if (script_tf_.is_fixed() && calendar_memo_.has_own_hours()) {
            const auto more = script_interval_at(until);
            if (more && more->open_ms == script_.interval.open_ms) until = std::max(until, more->next_period_open_ms);
        }
        const int64_t end = cut(until);
        // preflight_intrabar_path refused this feed unless its stamps strictly
        // increase (NotStrictlyIncreasing, under either label policy), so the
        // bars of [begin, end) are one contiguous run of it, in feed order:
        // find both ends by binary search. A
        // scan of the whole feed for every script bar made the run quadratic
        // in its length.
        if (active_bar_views_.lower_path != nullptr) {
            NativeBarView segment{nullptr, 0};
            try {
                segment = active_bar_views_.lower_path->segment(begin, end);
            } catch (const std::bad_alloc&) {
                throw;
            } catch (...) {
                throw coded<std::runtime_error>(RunFailureCode::run_options_rejected,
                                                {{"option", "intrabar_path"}},
                                                "native lower source segment failed");
            }
            if (segment.size > static_cast<std::size_t>(std::numeric_limits<int>::max())
                || (segment.size != 0 && segment.data == nullptr))
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                              "native lower source returned an invalid segment");
            active_bar_views_.lower_segment = segment;
            sub_bars = segment;
        } else {
            const auto earlier = [](const Bar& row, int64_t time) { return row.timestamp < time; };
            const auto first = std::lower_bound(lower->bars.begin(), lower->bars.end(), begin, earlier);
            const auto after = std::lower_bound(first, lower->bars.end(), end, earlier);
            sub_bars = {first == after ? nullptr : &*first, static_cast<std::size_t>(after - first)};
        }
        // The generic lower-feed path follows the legacy pump's fallback: a
        // script bar with no assigned lower bars walks its own OHLC path.
        if (!sub_bars.size) {
            deliver_confirmed_script(engine, bar, base);
            return;
        }
    }

    Bar script_bar = bar;
    script_bar.timestamp = base.open_ms;
    calculating_bar_ = script_bar;
    calculating_bar_has_ = true;
    make_new(callback_context_);
    callback_context_.sub_count = static_cast<int>(sub_bars.size);
    callback_context_.script_bar_open_ms = base.open_ms;
    driver_statistics_.intrabar_path_enabled = true;
    driver_statistics_.sub_bars_per_script_bar = static_cast<int>(sub_bars.size);
    driver_statistics_.samples_per_sub_bar = 0;
    copy_statistics(driver_statistics_, callback_context_.driver_statistics);
    present_session_day(callback_context_, base.open_ms);
    const bool distribution_samples = synthesized || lower->sample_eligibility
        == IntrabarPath::SampleEligibility::DistributionSamples;
    const bool exact_corners = spec->exact_waypoint_execution;
    // Locate the chart turns in the lower feed, independently of each
    // child's own path order. Missing or reversed turns leave the leg unknown.
    const bool chart_high_first = path_uses_high_first(script_bar, spec->path_order);
    const std::array<double, 2> turns{chart_high_first ? script_bar.high : script_bar.low,
                                      chart_high_first ? script_bar.low : script_bar.high};
    std::array<std::size_t, 2> turn_bars{sub_bars.size, sub_bars.size};
    if (distribution_samples) {
        for (std::size_t i = 0; i < turns.size(); ++i) {
            const bool high = (i == 0) == chart_high_first;
            const auto at = std::find_if(sub_bars.data, sub_bars.data + sub_bars.size, [&](const Bar& child) {
                return (high ? child.high : child.low) == turns[i];
            });
            turn_bars[i] = static_cast<std::size_t>(at - sub_bars.data);
        }
    }
    NativeDriverPoint sub_last_point{};
    BarPath path(*this, engine, script_bar);
    // Are the chart's own open and close prices for orders, also where the smaller bars have others?
    const bool chart_trades = spec->order_rules.chart_open_and_close_trade;
    bool opened = false; // the bar's opening is over for the hook there
    for (std::size_t sub_index = 0; sub_index < sub_bars.size; ++sub_index) {
        const Bar& sub = sub_bars.data[sub_index];
        callback_context_.sub_index = static_cast<int>(sub_index);
        callback_context_.is_terminal_sub_bar = sub_index + 1 == sub_bars.size;
        callback_context_.sub_bar_open_ms = sub.timestamp;
        // A bar of the retained feed has four turning points of its own.
        // Samples are for a way that is made up.
        const bool high_first = path_uses_high_first(sub, spec->path_order);
        if (synthesized && synthesized->volume_weighted) {
            // This bar is the only one, so the mean volume is its own.
            internal::sample_price_path_volume_weighted_ordered(
                sub, high_first, synthesized->samples, sub.volume,
                synthesized->volume_weighted_min_samples, synthesized->volume_weighted_max_samples,
                synthesized->distribution, samples);
        } else if (synthesized) {
            internal::sample_price_path_ordered(sub, high_first, synthesized->samples,
                                                synthesized->distribution, samples);
        } else if (!spec->walk_still_sub_bars && sub.volume == 0.0 && sub.high == sub.low) {
            // It traded nothing at one price: a single point, with no way to walk.
            samples.assign(1, sub.open);
        } else {
            // Only distinct turning times give the sampler four vertices.
            // Keep repeated prints and explicitly requested corners verbatim.
            double corners[4];
            if (!exact_corners && internal::sample_endpoints4(sub, high_first, corners)) {
                internal::sample_price_path_ordered(sub, high_first, 4,
                                                    MagnifierDistribution::ENDPOINTS, samples);
            } else {
                samples.resize(4);
                internal::fill_bar_path_points_ordered(sub, high_first, samples.data());
            }
        }
        if (samples.empty()) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Input});
            render(engine, "native intrabar path produced no samples");
            return;
        }
        ++driver_statistics_.sub_bars_processed;
        engine.diag_magnifier_sub_bars_processed_ =
            static_cast<std::int64_t>(driver_statistics_.sub_bars_processed);
        driver_statistics_.samples_per_sub_bar = static_cast<int>(samples.size());
        copy_statistics(driver_statistics_, callback_context_.driver_statistics);
        const NativePathPhase phases[]{NativePathPhase::Open,
            high_first ? NativePathPhase::High : NativePathPhase::Low,
            high_first ? NativePathPhase::Low : NativePathPhase::High,
            NativePathPhase::Close};
        // A turn in an earlier child has already been reached at this open.
        // For turns here, use their ordered sample positions, even on repeats.
        std::array<std::size_t, 2> turn_samples{samples.size(), samples.size()};
        bool turns_known = turn_bars[0] <= turn_bars[1] && turn_bars[1] < sub_bars.size;
        auto from = samples.begin();
        for (std::size_t i = 0; turns_known && i < turns.size(); ++i) {
            if (turn_bars[i] < sub_index) {
                turn_samples[i] = 0;
            } else if (turn_bars[i] == sub_index) {
                const auto at = std::find(from, samples.end(), turns[i]);
                turns_known = at != samples.end();
                turn_samples[i] = static_cast<std::size_t>(at - samples.begin());
                if (turns_known) from = at + 1;
            }
        }
        const auto count_prints = [&](std::size_t count) {
            driver_statistics_.sample_ticks_processed += count;
            engine.diag_magnifier_sample_ticks_processed_ += static_cast<std::int64_t>(count);
            copy_statistics(driver_statistics_, callback_context_.driver_statistics);
        };
        // The prints of the smaller bar.
        const auto print_at = [&](std::size_t sample_index, std::uint64_t ordinal) {
            const double price = samples[sample_index];
            const bool opening = sample_index == 0;
            NativeDriverPoint point{base, price, std::nullopt,
                                    distribution_samples || opening || exact_corners, !opening};
            point.coordinate.ordinal = ordinal;
            point.coordinate.effective_time_ms = sub.timestamp;
            point.coordinate.source_price_time_ms = sub.timestamp;
            point.coordinate.path_phase = distribution_samples ? NativePathPhase::Open : phases[sample_index];
            point.coordinate.provenance = distribution_samples || opening ? NativePriceProvenance::ModeledOHLCOpen
                : point.coordinate.path_phase == NativePathPhase::Close
                    ? NativePriceProvenance::ModeledOHLCClose : NativePriceProvenance::Confirmed;
            if (distribution_samples) {
                const bool at_close = callback_context_.is_terminal_sub_bar
                    && sample_index + 1 == samples.size() && price == script_bar.close;
                int slot = 5;
                if (sub_index == 0 && opening) slot = 1;
                else if (at_close) slot = 4;
                else if (turns_known)
                    slot = 1 + (sample_index >= turn_samples[0]) + (sample_index >= turn_samples[1]);
                point.coordinate.distribution_point = static_cast<std::int8_t>(opening ? -slot : slot);
            }
            return point;
        };
        double previous = samples.front();
        QuietPiece piece;
        // If nothing can happen from this price on, the rest of the smaller bar is kept in
        // one go. A distribution can have additional prints. Only replace a complete
        // four-print path, using its actual delivered prices.
        const auto quiet_from = [&](const NativeDriverPoint& at, std::size_t walked) {
            if (path.last || samples.size() != piece.prices.size() || walked == samples.size()) return false;
            piece.prices = {samples[0], samples[1], samples[2], samples[3]};
            if (!quiet_piece(engine, at, sub.timestamp, walked, piece)) return false;
            const std::size_t first = std::max<std::size_t>(walked, 1);
            count_prints(samples.size() - first);
            keep_way(engine, at, piece,
                     distribution_samples ? std::optional<bool>{true} : std::nullopt, print_at);
            sub_last_point = print_at(samples.size() - 1, last_driver_ordinal_);
            for (std::size_t i = first; !failed() && i != samples.size(); ++i)
                note_partial_point(base.open_ms, samples[i], 0.0);
            previous = samples.back();
            return true;
        };
        // What is sent at the chart's own open has its first turn at the open of the smaller bar.
        if (chart_trades && !opened && script_bar.open != samples.front()) {
            NativeDriverPoint own = print_at(0, take_ordinal(engine));
            own.raw_price = script_bar.open;
            record_driver(own);
            note_partial_point(base.open_ms, own.raw_price, 0.0);
            const auto newest_call = deliver_bar_open_checks(engine, script_bar, own);
            opened = true;
            if (failed()) return;
            path.print(own, newest_call);
            if (failed()) return;
        }
        for (std::size_t sample_index = 0; sample_index < samples.size(); ++sample_index) {
            const double price = samples[sample_index];
            count_prints(1);
            const bool opening = sample_index == 0;
            const NativeDriverPoint point = print_at(sample_index, take_ordinal(engine));
            record_driver(point);
            // Same rule as the confirmed path: a discrete sample is its own
            // cursor and folds before its callbacks, a segment folds after it
            // has been consumed.
            if (distribution_samples || opening) {
                note_partial_point(base.open_ms, price, 0.0);
            }
            std::uint64_t newest_call = 0;
            // The bar opens here, also if the chart gives another open that is no price for orders.
            if (!std::exchange(opened, true)) {
                newest_call = deliver_bar_open_checks(engine, script_bar, point);
                if (failed()) return;
            }
            if (opening && quiet_from(point, 0)) break;
            // A last smaller bar of one point opens where the chart bar closes.
            const bool closes = samples.size() == 1 && callback_context_.is_terminal_sub_bar
                && price == script_bar.close;
            if (distribution_samples || opening) path.print(point, newest_call, closes);
            else path.move(point);
            if (failed()) return;
            sub_last_point = point;
            previous = price;
            if (quiet_from(point, sample_index + 1)) break;
        }
        if (failed()) return;
        // CT8/HT3: one hook per completed lower-timeframe sub-bar, after its
        // whole path. A synthesized path has no lower bars of its own — its
        // single "sub-bar" IS the script bar — so it never fires here.
        if (lower) {
            note_partial_point(base.open_ms, previous, sub.volume);
            invoke_sub_bar_callback(engine, sub, sub_last_point, &path.last);
            if (failed()) return;
        }
    }

    // The walk can go on behind a date's own close, and time doesn't run back.
    const auto closing_time = std::max(calculation_time(base), sub_last_point.coordinate.effective_time_ms);
    // The chart can close elsewhere. The account looks there too, before the single closing
    // calculation. If no order trades there, the trails have seen the smaller close alone.
    NativeDriverPoint arrival = sub_last_point;
    if (script_bar.close != sub_last_point.raw_price) {
        arrival.coordinate = base;
        arrival.coordinate.ordinal = take_ordinal(engine);
        arrival.coordinate.effective_time_ms = closing_time;
        arrival.coordinate.source_price_time_ms = arrival.coordinate.effective_time_ms;
        arrival.coordinate.provenance = NativePriceProvenance::ModeledOHLCClose;
        arrival.coordinate.path_phase = NativePathPhase::Close;
        arrival.raw_price = script_bar.close;
        arrival.matching = chart_trades;
        arrival.excursion = false;
        record_driver(arrival);
        note_partial_point(base.open_ms, arrival.raw_price, 0.0);
        path.pause(arrival);
        if (failed()) return;
    }

    NativeCoordinate calculation = base;
    calculation.ordinal = take_ordinal(engine);
    calculation.effective_time_ms = closing_time;
    calculation.source_price_time_ms = arrival.coordinate.source_price_time_ms;
    calculation.provenance = NativePriceProvenance::Calculation;
    calculation.path_phase = NativePathPhase::None;
    callback_context_.sub_index = static_cast<int>(sub_bars.size - 1);
    callback_context_.is_terminal_sub_bar = true;
    callback_context_.sub_bar_open_ms = sub_bars.data[sub_bars.size - 1].timestamp;
    callback_context_.script_bar_open_ms = base.open_ms;
    raise_floor(calculation.effective_time_ms);
    engine.current_bar_ = script_bar;
    engine.bar_index_ = calculation.interval_index;
    engine.current_bar_.timestamp = calculation.effective_time_ms;
    clear_partial();
    if (!close_bar(engine, script_bar, calculation, calculation.effective_time_ms,
                   calculation.source_price_time_ms) || failed()) return;
    record_script_report_point(engine, base.open_ms);
    leave_bar(engine);
}

int64_t NativeExecutionConsumer::calculation_time(const NativeCoordinate& base) const noexcept {
    int64_t t = base.last_traded_close_ms;
    if (base.next_period_open_ms > t) t = base.next_period_open_ms;
    if (script_.latest_close_ms > t) t = script_.latest_close_ms;
    return t;
}

// One report point per script calculation. The label is the script
// interval's open, not current_bar_.timestamp, which the intrabar walk
// overwrites — that keeps the curve identical with and without a path.
//
// Opening lots supply position peaks, or the marks of a host that names them.
// Both account extremes count the equity here,
// once per calculation, at the bar's close: the instant and the value of the
// curve's point, so a walk over the curve gives them again. A point that stays
// in the list waits there for that walk until somebody asks. They measure the
// run, not the report, so a HostRecorded host, which owns its series, has
// them too. A host that marks its own points supplies its own account looks
// or folds at its marks.
//
// The per-bar broker-state hash is a row of that same report, so the policy
// that hands the kernel the report hands it this array too: with the
// recording switch on (set_broker_state_hash_recording, off by default) one
// row follows each point. This keeps broker_state_hash_len 1:1 with the
// curve and with script_bars_processed. Reporting only — the switch is not continuation
// state and the row is never read back. Under HostRecorded the report is the
// host's; under KernelRecordedAtHostMarks the marking host appends its own
// row, after the continuation snapshot only it can name.
//
// The host excursion and bracket-cause integration: the kernel takes that snapshot for the policy it records, at
// every point and whatever the switch says (NativeStrategyHost::
// broker_state_hash_projection folds it), so the run's final broker_state_hash()
// is the last point's fingerprint -- the last row, when there are rows -- and
// not the continuation of the torn-down run. The row folds this same value.
void NativeExecutionConsumer::record_script_report_point(
        NativeStrategyHost& engine, int64_t script_open_ms) {
    const auto* spec = spec_ptr();
    if (!spec) return;
    const bool has_point = walk_ == Walk::Again; // the bar went by in a stretch
    // Without points of its own the run takes the equity of every bar here.
    if (!has_point && spec->report_policy == NativeReportPolicy::HostRecorded)
        engine.fold_closing_equity(engine.closing_value().equity);
    // Under a policy whose host owns the report cadence no hash is folded
    // here, but a read of the book that failed inside a noexcept fold the host
    // asked for since (a hash it caught the throw of, its own continuation
    // capture) ends the run at this point, as it does under KernelRecorded,
    // rather than completing over it. (The early return keeps its one-line
    // spelling: scripts/check_broker_state_hash_coverage.py pins it.)
    if (spec->report_policy != NativeReportPolicy::KernelRecorded) {
        requests_.rethrow_book_read_failure();
        if (spec->report_policy == NativeReportPolicy::HostRecorded) seal_own_rows(engine);
    }
    if (spec->report_policy != NativeReportPolicy::KernelRecorded) return;
    if (!has_point) record_report_point(engine, script_open_ms, engine.closing_value());
    keep_report_digest(engine);
    if (engine.broker_state_hash_recording_) {
        engine.prepare_recorded_hash();
        engine.broker_state_hashes_.push_back(engine.broker_state_hash());
    }
}

// Keeps the orders of a plain point (below) with what has happened to them since their calls.
// False if one of them says more than that, and then the last writing stands as before.
[[gnu::noinline]] bool NativeExecutionConsumer::keep_orders_as_they_are(
        detail::ReportDigest& digest) const noexcept {
    using Digest = detail::ReportDigest;
    auto& part = digest.parts[Digest::Orders];
    auto& next = part.copies[part.last ^ 1U];
    auto& last = part.copies[part.last];
    const auto rows = requests_.live_.size();
    const auto give_up = [&next, &last](std::size_t held) {
        next.give_up(held, last);
        return false;
    };
    PlainWords f(next);
    f.u(rows);
    for (std::size_t i = 0; i < rows; ++i) {
        if (rarely(!f.fits())) return give_up(i);
        const auto& live = requests_.live_[i];
        next.hold(i, live.definition, last);
        const auto& kept = keep_order(f, live, true);
        // Any other authority may have to be read from a file.
        if (rarely((!kept.bound && !kept.authority)
                   || !std::holds_alternative<native_order::PendingNone>(live.pending))) return give_up(i + 1);
        f.u(live.pending.index());
        hash_measures(f, live);
    }
    f.u(requests_.cohort_lookup().size());
    fold_carried(f, requests_.event_digest());
    next.half = f.place();
    const auto& orders = orders_->state().orders;
    const auto& at_market = orders_->state().at_market;
    f.u(orders.size() + at_market.size());
    for (const auto& row : at_market) {
        if (rarely(!f.fits())) return give_up(rows);
        keep_resting(f, row);
    }
    for (const auto& order : orders)
        if (rarely(!f.fits() || !keep_resting(f, order))) return give_up(rows);
    next.end = f.place();
    next.held = rows;
    next.stands = true;
    return true;
}

// Keeps a report point that has none of the seldom pieces but that of the limits, of a book whose
// orders each say in a few numbers what they are: closes of the position or of one opening, and
// orders that trade the whole book. Their words go straight to their places, the same as on the
// general way. False if the point has to go that way, which then starts anew.
[[gnu::always_inline]] inline bool NativeExecutionConsumer::keep_plain_point(
        detail::ReportDigest& digest, std::size_t deferred, bool goes_on) const noexcept {
    using Digest = detail::ReportDigest;
    auto& point = digest.points[digest.last ^ 1U];
    const auto versions_stand = [&]() __attribute__((always_inline)) {
        const auto* running = std::get_if<NativeRunning>(&state_);
        return running && digest.stands(Digest::Versions,
            {state_.index(), static_cast<uint64_t>(running->phase), batch_script_tail_,
             static_cast<uint64_t>(batch_inputs_)});
    };
    // From one point of a stretch to the next one the run stays what it is.
    assert(!goes_on || versions_stand());
    if (rarely(!(goes_on || versions_stand())
               || !all_at_once(orders_ != nullptr, !(point.there & ~(1U << Digest::Risk)),
                               !requests_.cohort_lookup().size(), digest.stands(Digest::Zone)))) return false;
    digest.fresh = 0;
    point.count = 0;
    point.from[0] = point.end = point.words.data();
    if (point.there) {
        if (rarely(!limits().due().empty())) return false; // so many words can't be told ahead
        PointWords f(point.end);
        hash_limits(f, limits());
        point.from[++point.count] = point.end = f.at;
    }
    const auto& queue = orders_->machine_;
    const Digest::Count count{requests_.epoch_, queue.book_revision(), queue.resting_orders(), deferred};
    if (digest.stands(Digest::Orders, count)) return true;

    auto& part = digest.parts[Digest::Orders];
    auto& last = part.copies[part.last];
    auto& next = part.copies[part.last ^ 1U];
    const auto rows = requests_.live_.size();
    if (rarely(!all_at_once(next.room >= part.room, rows <= next.requests.size()))) return false;
    if (rarely(next.held != 0)) next.let_go();
    // A program that sends its orders anew does so at each bar, and then nothing has happened to
    // any of them. There is room for so many rows: each is shorter than that of an order as it is.
    const auto sent = [&]() __attribute__((always_inline)) {
        const auto& machine = orders_->state();
        const auto& sums = requests_.event_digest();
        PlainWords f(next);
        std::size_t i = 0;
        const auto keep = [&](const auto& there) __attribute__((always_inline)) {
            const auto& live = requests_.live_[i]; // no reader is shown it
            if (rarely(!keep_sent(f, live, there))) return false;
            next.hold(i++, live.definition, last);
            return true;
        };
        const auto keep_all = [&](const auto& orders) __attribute__((always_inline)) {
            for (auto at = orders.begin(), end = orders.end(); at != end; ++at)
                if (rarely(!keep(*at))) return false;
            return true;
        };
        const bool all = machine.at_market.size() + machine.orders.size() == rows
            && keep_all(machine.at_market) && keep_all(machine.orders);
        if (rarely(!all)) {
            next.give_up(i, last);
            return false;
        }
        next.held = i;
        next.half = f.place();
        fold_carried(f, sums);
        next.end = f.place();
        next.stands = true;
        return true;
    };
    next.sent = sent();
    if (rarely(!next.sent) && !keep_orders_as_they_are(digest)) return false;
    next.stand_under(count);
    ++digest.written;
    digest.words += next.end.words;
    // Nothing that is still to come can fail, so it takes the last writing's place here.
    last.let_go();
    part.last ^= 1U;
    return true;
}

void NativeExecutionConsumer::keep_report_digest(NativeStrategyHost& engine) {
    using Digest = detail::ReportDigest;
    auto& windows = *requests_.instance_->windows;
    if (rarely(!windows.digest)) {
        windows.digest = std::make_unique<Digest>();
        windows.digest->declared = declared_pieces();
        windows.digest->driver.keep_settings(*this);
    }
    auto& digest = *windows.digest;
    auto& next = digest.points[digest.last ^ 1U];
    auto& driver = digest.driver;
    const bool in_stretch = stretch_ != nullptr, goes_on = driver.in_stretch && in_stretch;
    // In a stretch only two other pieces can be there: the higher series that the run evaluates, and
    // the orders that a way has run past unseen. Such a run has no price ticks of a table and takes
    // no prints (lets_bars_by), and at the end of a bar every call has given back its context and
    // its frame, each notice is told, and the orders of the opening have had it.
    next.there = goes_on
        ? digest.declared | std::uint32_t{!engine.security_eval_states_.empty()} << Digest::Tables
            | std::uint32_t{!orders_->state().run_past.empty()} << Digest::RunPast
        : seldom_pieces(digest.declared);
    assert(next.there == seldom_pieces(digest.declared));
    // Only opening words at the end of the fold can wait, so no piece may stand
    // behind them. Before a cut changes a borrowed lot, finish the fold for the
    // last stored bar. What a plain point says of the limits waits with them.
    constexpr auto behind = 1U << Digest::RunPast | 1U << Digest::Tables;
    const bool lots_wait = all_at_once(!engine.broker_state_hash_recording_,
                                       !(next.there & behind), orders_ != nullptr);
    auto suffix = lots_wait ? orders_->state().lots.size() : 0;
    // The listed days that count change with the trading day, and a stretch lies in one.
    const auto past_days = goes_on ? driver.past_days : past_listed_days(*spec_ptr());
    // The digest waits for a reader. A recorded hash is asked for at once.
    const bool resting = digest.rest && digest.rest--;
    // Mostly there is no file at all.
    const bool whole = usually(!requests_.book_spill_ && !requests_.instance_->resident_read_failure)
        || requests_.book_whole();
    // Orders on disk are left to the reader too, as long as nobody but the program can be one: the
    // loop over the bars reads them before it gives the run back (settle_report_digest). In a live
    // run every point reads them.
    const bool filed = rarely(!whole) && pump_bars_ && !requests_.book_failed()
        && !requests_.instance_->resident_read_failure;
    const bool can_wait = (whole || filed) && !engine.broker_state_hash_recording_ && !resting;
    const bool plain = can_wait && usually(whole && keep_plain_point(digest, suffix, goes_on));
    next.limits_last = plain && next.there;
    if (next.limits_last) next.there = 0; // a reader finds them behind the openings
    else if (next.there >> Digest::Risk & 1U) suffix = 0;
    const bool waits = plain
        || (can_wait && engine.price_tick_table().empty() && continuation_prefix<Fold::Later>(suffix)
            && !requests_.instance_->resident_read_failure);
    if (usually(waits)) {
        driver.moved_on = goes_on;
        if (usually(goes_on)) driver.keep_moved(*this);
        else driver.keep(*this);
        driver.past_days = past_days;
        driver.in_stretch = in_stretch;
        digest.complete(suffix);
        next.filed = !whole;
        if (rarely(!whole)) {
            requests_.keep_spilled_rows([](const void* reader) noexcept {
                static_cast<const NativeExecutionConsumer*>(reader)->script_hash(kDigestWaits);
            }, this);
        } else if (rarely(requests_.book_spill_ != nullptr)) {
            requests_.let_spilled_rows_go();
        }
        // A bar with orders alone still owes a part of the driver. Its digest is held against
        // that of the ordinary way instead (end_orders).
        assert((stands_for_order() || last_point() == continuation_prefix(0))
               && "a kept report point is not the driver's state");
    } else {
        // This fold reads all of the driver, so what such a bar owes comes first.
        if (stands_for_order()) stand_behind_order(*stretch_);
        // A read of the book that failed inside the noexcept fold is thrown
        // here, before the hash it cut short is latched: the latch keeps the
        // last point it held as valid, never the cut hash. No read failed at a
        // point that waits, or before it.
        driver.in_stretch = false;
        requests_.rethrow_book_read_failure();
        const auto execution = continuation_prefix(suffix);
        requests_.rethrow_book_read_failure();
        digest.take(execution, suffix);
        requests_.let_spilled_rows_go();
    }
    engine.last_script_continuation_hash_ = kDigestWaits;
    engine.last_script_continuation_valid_ = true;
}

// The same curve point, at an instant only the host can name
// (NativeReportPolicy::KernelRecordedAtHostMarks). A host whose report
// cadence is its own — a source adapter that publishes a script bar to its
// generated code, re-enters that script on a fill, or advances its source
// history over a bar the script never calculates — marks the point inside
// its own callback, where its broker-state hash and its report rows already
// read the curve. Recording is still the kernel's: the host names when, not
// what. Inert under every other policy, so a host that records its own
// report, or one that asked for the per-calculation cadence, is unaffected.
bool NativeExecutionConsumer::mark_script_report_point(
        NativeStrategyHost& engine, int64_t script_bar_ts) const {
    const auto* spec = spec_ptr();
    if (!std::holds_alternative<NativeRunning>(state_) || !spec
        || spec->report_policy != NativeReportPolicy::KernelRecordedAtHostMarks) return false;
    record_report_point(engine, script_bar_ts, engine.closing_value(), declares(HostHook::Halt));
    return true;
}

bool NativeExecutionConsumer::Unmoved::mark_script_report_point(
        NativeStrategyHost& engine, int64_t script_bar_ts) const {
    // Here the driver itself reads the account, for a point that needs nothing of what is owed.
    struct Unasked {
        Watch& watch;
        const Watch before;
        ~Unasked() { watch = before; }
    } const reads{run_.watch_, std::exchange(run_.watch_, Watch::None)};
    return run_.mark_script_report_point(engine, script_bar_ts);
}

void NativeExecutionConsumer::record_report_point(NativeStrategyHost& engine, int64_t report_ts,
        NativeStrategyHost::ClosingValue close, bool counts) const {
    // Only a stream of the hashes or their summary has one to give away, if one was recorded.
    if (!engine.broker_state_hashes_.empty()
            && (engine.report_sink_state_.writer
                || engine.optional_report_mode_ == report_sequence::ReportMode::SummaryOnly))
        engine.retire_report_sink_hashes();
    if (counts) engine.record_closing_point(report_ts, close);
    else engine.record_equity_point(report_ts, close);
}
// The generic mark-to-market producer both report shapes share. One row per
// open physical lot at `mark_price`, built by the same non-mutating builder a
// full close uses and pinned to the engine's terminal mark descriptor; the
// summed NET row P&L comes back for a caller that re-derives a report figure
// from it. The rows themselves are rebuilt by each reader one at a time, so
// this producer retains no per-lot row or string. Host-owned excursion
// answers are resolved once into bounded numeric scratch for those readers.
//
// Nothing here is a policy: the caller decides when to mark, what to clear
// first and what (if anything) downstream of the rows it re-marks.
double NativeExecutionConsumer::append_open_position_report_rows(
        BacktestEngine& engine, double mark_price, int64_t mark_time_ms,
        int interval_index, double account_fx, bool counted) const {
    const bool was_long = engine.position_side_ == PositionSide::LONG;
    // O1 R12: begin builds and validates each row in lot order, retaining any
    // host-owned excursion answer before publishing the terminal generation.
    // Report construction rebuilds from those facts without replaying a host
    // callback. The terminal generation keeps its own net of the two sums.
    // A second mark (without an intervening clear) replaces the generation,
    // exactly as clear+append did at both call sites.
    engine.range_end_trades_.begin(mark_price, mark_time_ms, interval_index,
                                   account_fx, was_long, engine.pyramid_entries_.size(), counted);
    return engine.range_end_trades_.pnl();
}

bool NativeExecutionConsumer::script_bucket_completions(
        const Bar* bars, std::size_t n, std::vector<unsigned char>& completes,
        std::vector<unsigned char>& boundary_completes) const {
    const auto* spec = spec_ptr();
    if (!spec) return false;
    completes.assign(n, 0U);
    boundary_completes.assign(n, 0U);
    ScriptBucketCursor cursor(*spec, script_period_.source, script_period_.first_ms);
    for (std::size_t i = 0; i < n; ++i) {
        const auto flags = cursor.next(bars[i]);
        completes[i] = flags.complete;
        boundary_completes[i] = flags.boundary;
    }
    return true;
}

// A position still open when the feed ends is reported as the rows a close at
// the last bar's close would record — the kernel's own use of the producer
// above, once, after the last point of the run. Reporting only: the live book,
// the realized sums, the equity curve and every hash are left exactly as the
// run left them, so enabling this cannot move a fill or a continuation.
// The mark is the raw close rounded to its price tick with no
// slippage: slippage models a market order's fill uncertainty, and this row is
// a mark, not an order. The last equity point dates the row. The mark
// takes the account's current rate, as of the last time the run presented.
void NativeExecutionConsumer::record_open_position_report_rows(NativeStrategyHost& engine) const {
    const auto* spec = spec_ptr();
    if (!spec || spec->report_policy != NativeReportPolicy::KernelRecorded
        || !spec->report_open_position_at_end) return;
    engine.range_end_trades_.clear();
    if (engine.position_side_ == PositionSide::FLAT || engine.pyramid_entries_.empty()) return;
    if (!std::isfinite(engine.current_bar_.close)) return;
    const auto* last = std::as_const(engine).last_equity_point();
    (void)append_open_position_report_rows(
        engine, engine.bar_fill_price(engine.current_bar_.close),
        last ? last->time_ms : engine.current_bar_.timestamp,
        engine.bar_index_, engine.active_account_currency_fx());
}

void NativeExecutionConsumer::deliver_aggregate_calculation(
        NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& base) {
    calculating_bar_ = bar;
    calculating_bar_.timestamp = calculation_time(base);
    calculating_bar_has_ = true;
    make_new(callback_context_);
    callback_context_.sub_bar_open_ms = base.open_ms;
    callback_context_.script_bar_open_ms = base.open_ms;
    present_session_day(callback_context_, base.open_ms);
    const int64_t close_time = calculating_bar_.timestamp;
    raise_floor(close_time);
    engine.current_bar_ = bar;
    engine.bar_index_ = base.interval_index;
    engine.current_bar_.timestamp = close_time;
    clear_partial();
    NativeCoordinate calc = base;
    calc.effective_time_ms = close_time;
    calc.source_price_time_ms = script_.latest_close_ms;
    calc.provenance = NativePriceProvenance::Calculation;
    calc.path_phase = NativePathPhase::None;
    if (!end_live_bar(engine, calc, bar.close)) return;
    calc.ordinal = take_ordinal(engine);
    // The last print supplies the price, but the slot may have closed later.
    // Match no earlier than the orders born in the calculation: their time is
    // the floor, and no calculation moves it.
    if (!close_bar(engine, bar, calc, std::max(close_time, decision_floor()),
                   calc.source_price_time_ms) || failed()) return;
    record_script_report_point(engine, base.open_ms);
    leave_bar(engine);
}

// The lazy seal. A script interval none of its own inputs sealed -- a session
// close clips it short of its nominal end (the last "60" of a 09:30-16:00
// session, every "D" over an intraday input), or the feed has a hole over its
// last slot -- is sealed by the first input of a LATER interval, as
// LazyComplete, before that input contributes anything: the calculation runs
// with the bucket exactly as its own contributing inputs left it. False only
// when that calculation failed.
bool NativeExecutionConsumer::seal_left_open(NativeStrategyHost& engine) {
    seal_script(engine, NativeCompletionKind::LazyComplete);
    if (failed()) return false;
    make_new(script_);
    return true;
}

bool NativeExecutionConsumer::script_waits(std::int64_t next_open_ms) const noexcept {
    return script_.has_data && !script_.sealed && script_.key != next_open_ms
        && ScriptBucketCursor::includes_open(script_period_.source, script_period_.first_ms,
                                             script_.interval.open_ms);
}

void NativeExecutionConsumer::seal_script(NativeStrategyHost& engine, NativeCompletionKind kind) {
    if (!script_.has_data || script_.sealed) return;
    // An installed chart partition returns bars beginning inside its input
    // range. A leading bucket whose open precedes that range is not a chart
    // bar and consumes no script index.
    if (!ScriptBucketCursor::includes_open(script_period_.source, script_period_.first_ms,
                                            script_.interval.open_ms)) {
        script_.sealed = true;
        script_.has_data = false;
        return;
    }
    NativeCoordinate base;
    base.interval_index = script_.script_index;
    base.input_interval_index = script_.first_index;
    base.open_ms = script_.interval.open_ms;
    base.eligible_open_ms = script_.interval.eligible_open_ms;
    base.last_traded_close_ms = script_.interval.last_traded_close_ms;
    base.next_period_open_ms = script_.interval.next_period_open_ms;
    base.next_input_open_ms = script_.interval.next_input_open_ms;
    base.completion = kind;
    if (script_.modeled_ohlc) {
        if (const auto* spec = spec_ptr(); spec && !spec->intrabar.is_none()) {
            deliver_intrabar_script(engine, script_.agg, base);
        } else {
            deliver_confirmed_script(engine, script_.agg, base);
        }
    } else {
        deliver_aggregate_calculation(engine, script_.agg, base);
    }
    if (!pump_bars_) {  // the bar before the next one of a stream
        pumped_last_index_ = script_.last_index;
        pumped_last_label_ = script_.key;
    }
    if (!stops_at_call()) close_bucket();
}

bool NativeExecutionConsumer::script_trading_ends(
        const native_calendar::NativeInterval& script, const native_calendar::NativeInterval& input,
        std::optional<std::int64_t> print) const {
    const SymInfo* const symbol = listed_symbol();
    if (!symbol)
        return native_calendar::trading_ends_with(calendar_, script, input, print, calendar_memo_);
    return native_calendar::trading_ends_with(calendar_, *symbol, script, input, print,
                                              calendar_memo_);
}

bool NativeExecutionConsumer::final_script_session_closed(bool listed_days) const noexcept {
    if (!script_.has_data || script_.sealed || !last_accepted_input_) return false;
    std::optional<std::int64_t> print;
    if (script_.first_index == script_.last_index) print = script_.first_source_time_ms;
    try {
        // A nominally unfinished bucket can be complete at the calendar's
        // final traded input; a feed that merely stops mid-interval is not.
        if (listed_days) return script_trading_ends(script_.interval, *last_accepted_input_, print);
        return native_calendar::trading_ends_with(calendar_, script_.interval, *last_accepted_input_,
                                                  print, calendar_memo_);
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
        return false;
    }
}

bool NativeExecutionConsumer::last_script_runs(
        const native_calendar::NativeInterval& script, const native_calendar::NativeInterval& input,
        std::int64_t stamp) const {
    if (!ScriptBucketCursor::includes_open(script_period_.source, script_period_.first_ms,
                                            script.open_ms)) return false;
    // A pending pre-roll bar is sealed at the selected start even if there
    // is no later input (complete_selected_preroll_horizon).
    return run_is_stream_ || batch_script_tail_
        || (selected_epoch_.admitted_selected && selected_preroll(script.open_ms))
        || input.next_period_open_ms >= script.next_period_open_ms
        || script_trading_ends(script, input, stamp);
}

// Input counts advance after dispatch. Seed the balance before the first
// price in the window, including when that price comes from a live tick.
void NativeExecutionConsumer::select_equity_window(
        NativeStrategyHost& engine, std::int64_t label) const noexcept {
    if (!selected_epoch_.admitted_selected) return;
    const auto& window = selected_epoch_.admitted_window;
    const bool outside = selected_preroll(label) || label >= window.end_ms;
    if (outside == !std::isfinite(engine.window_low_)) return;
    engine.take_points(); // the ones that wait lie on this side of the window's edge
    if (outside)
        engine.window_low_ = std::numeric_limits<double>::infinity();
    else
        engine.window_low_ = engine.window_peak_ =
            engine.reported_equity(0, report_entry_fee_when_paid_);
}

// The selected window's consumption counts (declared with the seal helpers).
// The flag load is all an OFF handle pays. The admission reset in
// admit_selected_generation zeroes the counts per generation and the counts
// getter alone attaches the three identities, so nothing here is copied from a
// planner's expectation: each increment is one primary input or script callback
// that actually completed. The window starts at T, the row or label at or after
// it is window, any before it pre-roll.
void NativeExecutionConsumer::count_selected_input(const Bar& bar, std::uint64_t bars) noexcept {
    if (!selected_epoch_.admitted_selected) return;
    pf_selected_window_counts_v1& counts = selected_epoch_.counts;
    counts.fed_input_bars += bars;
    if (selected_preroll(bar.timestamp)) {
        counts.preroll_input_bars += bars;
    } else {
        counts.window_input_bars += bars;
        // With no fill, use the first window open, never a pre-roll price.
        if (!selected_has_window_input_) {
            selected_has_window_input_ = true;
            selected_first_open_ = bar.open;
        }
        selected_last_close_ = bar.close;
    }
}

void NativeExecutionConsumer::count_selected_script(const Bar& bar, std::int64_t label,
                                                    std::uint64_t bars) noexcept {
    if (!selected_epoch_.admitted_selected) return;
    pf_selected_window_counts_v1& counts = selected_epoch_.counts;
    counts.fed_script_bars += bars;
    if (selected_preroll(label)) {
        counts.preroll_script_bars += bars;
    } else {
        // A chart bar can have other prices than its inputs, or no input at all. The
        // window's first one comes by itself (pass_stretch).
        if (counts.window_script_bars == 0) selected_first_open_ = bar.open;
        counts.window_script_bars += bars;
        selected_has_window_input_ = true;
        selected_last_close_ = bar.close;
    }
}

// The accepted pre-roll horizon. A pre-T script bucket is sealed by its own
// last input or by the first input of a later interval; a feed that stops
// short of the interval's end leaves the last one pending, so the source would
// never see its final pre-roll intent (no window row at all), or only after the
// first window input's own work. This seals it once at the accepted T from the
// real aggregate its own inputs left, LazyComplete as the native lazy seal
// does, and resets the bucket: the calculation reads no later input, price,
// fill or order, a natural seal that already ran left nothing to seal here, and
// a second call finds an empty bucket. Only a bucket whose label precedes T is
// completed; a WINDOW bucket that is still incomplete is never forced.
bool NativeExecutionConsumer::complete_selected_preroll_horizon(NativeStrategyHost& engine) {
    if (!selected_epoch_.admitted_selected || !script_.has_data || script_.sealed) return true;
    if (!selected_preroll(script_.interval.open_ms)) return true;
    seal_script(engine, NativeCompletionKind::LazyComplete);
    if (failed()) return false;
    script_ = ScriptBucket{};
    return true;
}

[[gnu::always_inline]] inline bool NativeExecutionConsumer::count_input(
        NativeStrategyHost& engine, const Bar& bar, int index, bool quiet) {
    engine.current_bar_ = bar;
    engine.bar_index_ = latest_script_index();
    next_interval_index_ = index + 1;
    // The feed supplied nothing for a quiet interval.
    if (!failed() && !quiet) {
        ++engine.diag_input_bars_processed_;
        count_selected_input(bar);
    }
    return !failed();
}

// Laid into its three callers: each knows its kind, and a confirmed bar drops
// all that a tick needs.
[[gnu::always_inline]] inline bool NativeExecutionConsumer::contribute_input(
        NativeStrategyHost& engine, const Bar& bar,
        const native_calendar::NativeInterval& interval,
        int index, InputContribution kind,
        const native_calendar::NativeInterval* script_slot) {
    native_calendar::NativeInterval script_interval;
    if (script_slot) {
        script_interval = *script_slot;
    } else if (!read_script_interval(interval.open_ms, script_interval)) {
        render(engine, "native script interval lookup failed");
        return false;
    }
    const int64_t script_key = script_interval.open_ms;
    if (!seal_stale_script(engine, script_key)) return false;
    // Confirmed bars entered the provider before their input callback.
    // Tick slots have no input callback; record their accepted
    // OHLCV here, after the preceding script bar has been sealed.
    if (kind != InputContribution::ConfirmedBar
        && engine.runtime_contexts().history_enabled())
        engine.runtime_contexts().append_live(bar);
    // An observed slot has a print of its own. A quiet one opens with its
    // trading, and its price is the last print's, if there has been any.
    const bool quiet = kind == InputContribution::QuietCarried;
    const int64_t source_close = (kind == InputContribution::ConfirmedBar)
        ? std::max(interval.last_traded_close_ms, interval.next_period_open_ms)
        : quiet && last_print_time_ms_ == 0 ? interval.last_traded_close_ms : last_print_time_ms_;
    const int64_t source_open = (kind == InputContribution::ConfirmedBar)
        ? bar.timestamp
        : quiet ? interval.eligible_open_ms : last_print_time_ms_;
    if (!script_.has_data) {
        script_.key = script_key;
        script_.interval = script_interval;
        script_.agg = bar;
        script_.has_data = true;
        script_.first_open_ms = interval.open_ms;
        script_.first_source_time_ms = source_open;
        script_.latest_close_ms = source_close;
        script_.script_index = next_script_index_;
        script_.first_index = index;
        script_.last_index = index;
        script_.sealed = false;
        script_.modeled_ohlc = (kind == InputContribution::ConfirmedBar);
    } else {
        script_.agg.high = std::max(script_.agg.high, bar.high);
        script_.agg.low = std::min(script_.agg.low, bar.low);
        script_.agg.close = bar.close;
        script_.agg.volume += bar.volume;
        if (kind != InputContribution::ConfirmedBar || source_open < script_.interval.next_period_open_ms)
            script_.latest_close_ms = std::max(script_.latest_close_ms, source_close);
        script_.last_index = index;
        if (kind != InputContribution::ConfirmedBar) script_.modeled_ohlc = false;
    }
    current_input_open_ = interval.open_ms;
    // A confirmed bar is accepted before it gets here (consume_confirmed_input).
    if (kind != InputContribution::ConfirmedBar) last_accepted_input_ = interval;
    const auto* spec = spec_ptr();
    // These paths advance the decision floor as they deliver each point.
    // Advancing to input completion first would put a waypoint's birth
    // after later destinations that share its time.
    const bool path_drives_floor = kind == InputContribution::ConfirmedBar
        && spec && (!spec->intrabar.is_none() || spec->exact_waypoint_execution);
    if (!path_drives_floor && (kind != InputContribution::ConfirmedBar
            || source_open < script_.interval.next_period_open_ms || script_.first_index == index)) {
        raise_floor(native_canonical_input_completion(interval));
    }
    const bool exhausted = kind == InputContribution::ConfirmedBar && accepted_input_
        ? accepted_input_->context.completes_script_interval
        : interval.next_period_open_ms >= script_.interval.next_period_open_ms
            && !print_due(engine, script_.interval.open_ms, interval.next_period_open_ms);
    const int before = next_script_index_;
    if (exhausted) {
        seal_script(engine, NativeCompletionKind::Confirmed);
        if (failed()) return false;
        if (stops_at_call()) return true;
        make_new(script_);
    }
    // A chart bar can close at another price than its last input. Once it is
    // calculated, its own close is the last one, and the report reads it here.
    Bar shown = bar;
    if (next_script_index_ != before) shown.close = engine.current_bar_.close;
    return count_input(engine, shown, index, quiet);
}

// ---- declared higher-timeframe series ---------------------------------------
//
// Aggregation determines the final prices. Lookahead changes when a
// subscription delivers them. Only delivery advances the expression.
//
// Entanglement the host inherits with authoritative bars: the feed store is
// TradingView-calibrated. A "W"/"M" series with no feed of its own is built
// from installed DAILY bars, and an installed feed's stamps become the
// period partition, so a session with no stamp of its own folds into the next
// trade date's bar.

void NativeExecutionConsumer::forget_subscription_feed(const std::string& timeframe) noexcept {
    if (!requests_.instance_ || !requests_.instance_->windows) return;
    bool found = false;
    try {
        requests_.instance_->windows->feeds.erase_if([&](const auto& text) {
            if (found || text.view() != timeframe) return false;
            found = true;
            return true;
        });
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
    }
}

void NativeExecutionConsumer::clear_timeframe_subscriptions(NativeStrategyHost& engine) {
    subscription_warmup_inputs_ = -1;
    auxiliary_tf_.reset();
    std::vector<Bar>().swap(auxiliary_appended_);
    auxiliary_appended_digest_ = 0;
    // The feed store retires the old spelling on replacement or removal.
    // Each remaining entry still belongs to the preceding subscription.
    if (!requests_.instance_ || !requests_.instance_->windows) return;
    auto& windows = *requests_.instance_->windows;
    windows.auxiliary.release();
    windows.auxiliary_base = 0;
    windows.reads_auxiliary = false;
    for (std::size_t i = 0; i < windows.feeds.size(); ++i) {
        const auto tf = windows.feeds[i];
        for (auto it = engine.native_security_feeds_.begin();
             it != engine.native_security_feeds_.end(); ++it) {
            if (it->tf != tf.view()) continue;
            engine.native_security_feeds_.erase(it); engine.native_security_feeds_changed_ = true;
            break;
        }
    }
    windows.feeds.clear();
    if (subscriptions_.empty()) return;
    // Erase exactly the evaluator states this consumer registered, and only
    // while they are still the vector's tail exactly as it registered them.
    // This runs at the next begin BEFORE the host's on_native_run_begin, so a
    // state that callback registers -- even one identical to the kernel's
    // last registration, as a host moving a series from the kernel's drive
    // to its own does -- is never mistaken for the kernel's tail; a host that
    // touched the vector between runs owns every state in it, and the kernel
    // takes none of them away.
    const std::size_t base = subscription_states_base_;
    // An instrument series registered no evaluator state, so the tail holds
    // one state per other series, in declaration order.
    std::size_t registered = 0;
    for (std::size_t i = 0; i < windows.series_count(); ++i) {
        const auto subscription = windows.series_at(subscriptions_, i);
        if (!subscription.instrument) ++registered;
    }
    if (engine.security_eval_states_.size() == base + registered) {
        bool registered_by_this_consumer = true;
        std::size_t ordinal = 0;
        for (std::size_t i = 0; i < windows.series_count(); ++i) {
            const auto subscription = windows.series_at(subscriptions_, i);
            if (subscription.instrument) continue;
            const auto& state = engine.security_eval_states_[base + ordinal];
            if (state.sec_id != static_cast<int>(base + ordinal)
                || state.tf != subscription.text.view()) {
                registered_by_this_consumer = false;
                break;
            }
            ++ordinal;
        }
        if (registered_by_this_consumer) {
            engine.security_eval_states_.erase(
                engine.security_eval_states_.begin()
                    + static_cast<std::ptrdiff_t>(base),
                engine.security_eval_states_.end());
        }
    }
    subscription_states_base_ = 0;
    decltype(subscriptions_){}.swap(subscriptions_);
    windows.resident_series = 0;
    windows.series.clear();
    windows.clear_projection();
    windows.ranges.clear();
    subscription_input_bars_ = nullptr;
    subscription_input_n_ = 0;
    engine.security_input_tf_.clear();
}

bool NativeExecutionConsumer::begin_timeframe_subscriptions(
        NativeStrategyHost& engine, const NativeRunSpec& spec,
        const Bar* input_bars, int n_input, bool is_stream) {
    // This wiring runs after the run is Running, so the engine's public feed
    // setter would refuse it as an in-run source mutation. It is the kernel's
    // own registration, not a host ingress, and no host callback runs inside
    // this scope.
    struct WiringScope {
        bool& flag;
        const Bar*& bars;
        int& n;
        ~WiringScope() { flag = false; bars = nullptr; n = 0; }
    } wiring{wiring_subscriptions_, subscription_input_bars_, subscription_input_n_};
    wiring_subscriptions_ = true;
    clear_timeframe_subscriptions(engine);
    if (spec.auxiliary_feed) {
        // The feed is the run's from here on, series or none: a stream may
        // append to it, and those bars are part of the continuation identity.
        try {
            auxiliary_tf_ = native_calendar::parse_timeframe(spec.auxiliary_feed->tf);
        } catch (...) {
            auxiliary_tf_.reset();
        }
        if (!auxiliary_tf_) {
            fail(engine, NativeFailure{NativeFailureCode::Calendar,
                                       NativeFailureOperation::Begin});
            render(engine, "native auxiliary feed parse failed at begin");
            return false;
        }
        auxiliary_appended_digest_ = 1469598103934665603ULL;
    }
    if (spec.subscriptions.empty()) return true;
    if (input_bars == nullptr || n_input < 0) n_input = 0;
    subscription_input_bars_ = input_bars;
    subscription_input_n_ = n_input;
    // A stream resolves its series over the warmup input exactly as a batch of
    // those same bars does -- including the last one, whose successor a batch
    // does not know either -- and then continues the same aggregators live.
    // This is where that phase change happens: a live input has no successor
    // and no future, so it extends the current bucket and delivers it at
    // completion under both publication modes (Pine's lookahead is a
    // historical-resolution mode; the realtime bar has nothing to look into).
    subscription_warmup_inputs_ = is_stream ? n_input : -1;
    try {
        engine.security_input_tf_ = spec.input_tf;
        // Evaluator states the host registered for itself keep their sec_ids:
        // this consumer's own states are appended after them, and the base is
        // zero for the whole population that registers none.
        subscription_states_base_ = engine.security_eval_states_.size();
        auto& windows = *requests_.instance_->windows;
        windows.series_calendar = std::make_unique<detail::NativeExecutionWindows::SeriesCalendar>();
        windows.series_calendar->answers.hours = &calendar_;
        const auto bytes = requests_.instance_->policy.subscription_cache_bytes;
        const auto limit = windows.series.allowance<TimeframeSubscription>(
            bytes, spec.subscriptions.size());
        subscriptions_.reserve(std::min(limit + 1, spec.subscriptions.size()));
        // Evaluator states registered so far: an instrument series takes none,
        // so the others keep sec_id = base + their own ordinal, which is their
        // index for every spec that declares no instrument series.
        std::size_t registered = 0;
        for (std::size_t i = 0; i < spec.subscriptions.size(); ++i) {
            const auto& declared = spec.subscriptions[i];
            const int sec_id = static_cast<int>(subscription_states_base_ + registered);
            auto parsed = native_calendar::parse_timeframe(declared.tf);
            if (!parsed) {
                fail(engine, NativeFailure{NativeFailureCode::Calendar,
                                           NativeFailureOperation::Begin});
                render(engine, "native timeframe subscription parse failed at begin");
                return false;
            }
            TimeframeSubscription subscription;
            subscription.index = i;
            subscription.sec_id = sec_id;
            subscription.tf = std::move(*parsed);
            subscription.tf_literal = declared.tf;
            subscription.lookahead = declared.lookahead;
            subscription.gaps = declared.gaps;
            if (declared.source == NativeSeriesSource::InstrumentFeed) {
                // Another instrument's own bars: no evaluator, no aggregator,
                // no authoritative feed -- the kernel hands the feed's bars
                // over as they are, by the delivery rule of
                // NativeInstrumentFeed, and guesses no calendar for them.
                std::optional<std::size_t> feed_index;
                for (std::size_t k = 0; k < spec.instrument_feeds.size(); ++k) {
                    const auto& feed = spec.instrument_feeds[k];
                    if (feed.instrument != declared.instrument) continue;
                    const auto feed_tf = native_calendar::parse_timeframe(feed.tf);
                    if (feed_tf && feed_tf->unit() == subscription.tf.unit()
                        && feed_tf->count() == subscription.tf.count()) {
                        feed_index = k;
                        break;
                    }
                }
                if (!feed_index) {
                    fail(engine, NativeFailure{NativeFailureCode::Contract,
                                               NativeFailureOperation::Begin});
                    render(engine,
                           "native timeframe subscription names an undeclared instrument feed");
                    return false;
                }
                subscription.sec_id = -1;
                subscription.instrument = true;
                subscription.instrument_feed = *feed_index;
                windows.add_series(subscriptions_, std::move(subscription), bytes);
                continue;
            }
            ++registered;
            subscription.auxiliary = declared.source == NativeSeriesSource::AuxiliaryFeed;
            windows.reads_auxiliary |= subscription.auxiliary;
            if (subscription.auxiliary && !spec.auxiliary_feed) {
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Begin});
                render(engine, "native timeframe subscription names an undeclared auxiliary feed");
                return false;
            }
            const bool from_feed = subscription.auxiliary;
            windows.add_series(subscriptions_, std::move(subscription), bytes);
            // A series built from the auxiliary feed aggregates the FEED's
            // bars, so its evaluator is registered against the feed's
            // timeframe; every other series keeps the input's.
            if (from_feed) engine.security_input_tf_ = spec.auxiliary_feed->tf;
            engine.register_security_eval(sec_id, declared.tf, spec.input_tf);
            engine.security_eval_states_.back().aggregator.set_hours_end_bars(!series_on_chart_grid());
            if (from_feed) engine.security_input_tf_ = spec.input_tf;
            if (declared.authoritative_bars.empty()) continue;
            if (!engine.set_native_security_feed(
                    declared.tf, declared.authoritative_bars.data(),
                    static_cast<int>(declared.authoritative_bars.size()))) {
                const std::string reason = engine.last_error().empty()
                    ? std::string("native timeframe subscription feed was refused")
                    : engine.last_error();
                // The setter's own refusal keeps the code it recorded beside
                // its text; the fallback text is an engine invariant.
                RunFailureValue refused = engine.last_error().empty()
                    ? RunFailureValue{RunFailureCode::engine_invariant, nullptr}
                    : run_failure_value_of(engine);
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Begin});
                store_rendered(engine, reason.c_str(), std::move(refused));
                return false;
            }
            // The setter released any previous claim for this period.
            windows.feeds.push_back(detail::NativeTimeframeText(declared.tf));
        }
        if (engine.security_eval_states_.size()
                != subscription_states_base_ + registered) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Begin});
            render(engine, "native timeframe subscription registration is inconsistent");
            return false;
        }
        engine.prepare_native_security_feeds(input_bars, n_input);
        return windows.visit_series(subscriptions_, [&](TimeframeSubscription& subscription) {
            const auto start = windows.projection_size();
            windows.ranges.push_back({start, 0});
            if (!subscription.lookahead || subscription.instrument) return true;
            const bool ready = project_timeframe_subscription(engine, subscription, input_bars, n_input);
            const auto end = windows.projection_size();
            windows.ranges.set(subscription.index, {end, end - start});
            return ready;
        });
    } catch (const std::bad_alloc&) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Begin});
        render(engine, "native timeframe subscription allocation failed",
               RunFailureCode::out_of_memory);
        return false;
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Unexpected,
                                   NativeFailureOperation::Begin});
        render_exception(engine, e);
        return false;
    } catch (...) {
        fail(engine, NativeFailure{NativeFailureCode::Unexpected,
                                   NativeFailureOperation::Begin});
        render_unclassified(engine, "native timeframe subscription preparation failed");
        return false;
    }
    return true;
}

// The begin-time declaration hook. A host whose series are known only to its
// own run-begin registration names them here, inside on_native_run_begin and
// nowhere else, and the list REPLACES the staged spec's own before the kernel
// registers -- so it is also what the run's continuation identity folds, and
// the staged spec keeps naming exactly what ran. A list this run's input
// timeframe would refuse is refused here, leaving the staged list untouched:
// the same validation configure_native applied, against the running spec's
// own input timeframe. The two refusals are separate answers -- a call made
// anywhere but inside on_native_run_begin judged no list at all and says so
// with WrongPhase, where a judged list carries the validation's own first
// error field.
NativeSetupResult NativeExecutionConsumer::declare_timeframe_subscriptions(
        std::vector<NativeTimeframeSubscription> declared) {
    NativeSetupResult result;
    auto* running = std::get_if<NativeRunning>(&state_);
    if (!in_run_begin_ || failed() || running == nullptr) {
        result.validation = {NativeRunSpecError::WrongPhase, NativeRunSpecField::None};
        return result;
    }
    auto& spec = requests_.instance_->shared_spec ? *requests_.instance_->shared_spec : running->spec;
    result.validation = validate_subscription_views(
        declared, spec.input_tf, spec.timeframe_undetected,
        spec.auxiliary_feed, spec.instrument_feeds, bar_views(), spec.legacy_tolerance);
    if (!result.validation) return result;
    spec.subscriptions = std::move(declared);
    forget_spec_digests();
    result.status = NativeSetupStatus::Applied;
    return result;
}

// The same begin-time hook for the auxiliary feed. The feed REPLACES the
// staged spec's own (nullopt withdraws it) before the kernel registers, so it
// is what the run's continuation identity folds. It is judged with the series
// the staged spec names at that moment: a feed this run's input timeframe
// would refuse, or one that leaves a staged AuxiliaryFeed series without its
// bars or finer than them, is refused and changes nothing. A host that names
// both at begin therefore declares the feed first and the series second.
NativeSetupResult NativeExecutionConsumer::declare_auxiliary_feed(
        std::optional<NativeAuxiliaryFeed> declared) {
    NativeSetupResult result;
    auto* running = std::get_if<NativeRunning>(&state_);
    if (!in_run_begin_ || failed() || running == nullptr) {
        result.validation = {NativeRunSpecError::WrongPhase, NativeRunSpecField::None};
        return result;
    }
    auto& spec = requests_.instance_->shared_spec ? *requests_.instance_->shared_spec : running->spec;
    result.validation = validate_subscription_views(
        spec.subscriptions, spec.input_tf, spec.timeframe_undetected,
        declared, spec.instrument_feeds, bar_views(), spec.legacy_tolerance);
    if (!result.validation) return result;
    spec.auxiliary_feed = std::move(declared);
    forget_spec_digests();
    result.status = NativeSetupStatus::Applied;
    return result;
}

// A realtime stream learns its finer bars as they complete. They join the
// declared feed behind every bar it already holds and are folded by the very
// routing rule a batch applies: on the next accepted input whose period they
// opened before. A bar that opened before the END of the last accepted
// input's period belonged to that input's slice, and folding it now would
// build a series no batch of the same bars could, so it is refused by name --
// as is every other malformed append -- without failing the host.
NativeAuxiliaryAppendResult NativeExecutionConsumer::append_auxiliary_bars(
        NativeStrategyHost& engine, const Bar* bars, std::size_t n) {
    // Each `refused` below carries the SAME name the presentation text has
    // always rendered; the text stays exactly where it was.
    const auto refused = [](NativeAuxiliaryAppendError error,
                            std::size_t index = 0) noexcept {
        NativeAuxiliaryAppendResult result;
        result.error = error;
        result.index = index;
        return result;
    };
    // The two legality refusals admit_public_stream_input folds into one bool:
    // a host that was ALREADY failed on entry, and a reentrant call, which is
    // the Contract failure this very call latches.
    const bool entered_failed = failed();
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) {
        return refused(entered_failed ? NativeAuxiliaryAppendError::HostFailed
                                      : NativeAuxiliaryAppendError::Reentrant);
    }
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Realtime) {
        present_refusal(engine, "native append_auxiliary_bars requires realtime",
                        RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::NotRealtime);
    }
    if (!auxiliary_tf_ || !spec_ptr()->auxiliary_feed) {
        present_refusal(engine, "native append_auxiliary_bars requires a declared auxiliary feed",
                        RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::NoAuxiliaryFeed);
    }
    NativeAuxiliaryAppendResult applied;
    applied.status = NativeSetupStatus::Applied;
    if (n == 0) return applied;
    if (bars == nullptr) {
        present_refusal(engine, "native auxiliary bar array is invalid",
                        RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::InvalidBarArray);
    }
    auto& windows = *requests_.instance_->windows;
    const auto& declared = spec_ptr()->auxiliary_feed->bars;
    const auto appended = auxiliary_bar_count() - declared.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (!native_live_bar_structurally_valid(*spec_ptr(), bars[i])) {
            present_refusal(engine, "native auxiliary bar has invalid OHLCV",
                            RunFailureCode::stream_input_rejected);
            return refused(NativeAuxiliaryAppendError::InvalidBar, i);
        }
        const bool ordered = i > 0 ? bars[i].timestamp > bars[i - 1].timestamp
                           : appended ? bars[i].timestamp > windows.last_auxiliary_ms
                           : declared.empty() || bars[i].timestamp > declared.back().timestamp;
        if (!ordered) {
            present_refusal(engine, "native auxiliary bars must be strictly increasing",
                            RunFailureCode::stream_input_rejected);
            return refused(NativeAuxiliaryAppendError::UnorderedBars, i);
        }
    }
    if (last_accepted_input_
        && bars[0].timestamp < last_accepted_input_->next_period_open_ms) {
        present_refusal(engine,
            "native auxiliary bar opened inside an input period that was already accepted",
            RunFailureCode::stream_input_rejected);
        return refused(NativeAuxiliaryAppendError::InputPeriodAlreadyAccepted);
    }
    detail::NativeRows<Bar> rows(requests_.instance_->policy.feed_window_bytes,
                                 windows.auxiliary, auxiliary_appended_);
    const auto before = rows.size();
    try {
        if (windows.reads_auxiliary) {
            if (!appended)
                windows.auxiliary.configure(engine.report_scratch_directory(), scratch_io_policy_run_,
                                            detail::Store::instruments);
            detail::ScratchRun::Scope scope(windows.scratch);
            if (!before) rows.reserve(n);
            for (std::size_t i = 0; i < n; ++i) rows.push_back(bars[i]);
        }
    } catch (const std::bad_alloc&) {
        rows.shrink(before);
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Input});
        render(engine, "native auxiliary feed allocation failed", RunFailureCode::out_of_memory);
        return refused(NativeAuxiliaryAppendError::AllocationFailure);
    } catch (const std::exception& error) {
        rows.shrink(before);
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Input});
        render_exception(engine, error);
        return refused(NativeAuxiliaryAppendError::AllocationFailure);
    }
    if (!windows.reads_auxiliary) windows.auxiliary_base += n;
    windows.last_auxiliary_ms = bars[n - 1].timestamp;
    for (std::size_t i = 0; i < n; ++i) {
        const Bar& bar = bars[i];
        const auto fold = [this](const void* data, std::size_t count) noexcept {
            const auto* values = static_cast<const unsigned char*>(data);
            for (std::size_t at = 0; at < count; ++at) {
                auxiliary_appended_digest_ ^= values[at];
                auxiliary_appended_digest_ *= 1099511628211ULL;
            }
        };
        fold(&bar.open, sizeof bar.open); fold(&bar.high, sizeof bar.high);
        fold(&bar.low, sizeof bar.low); fold(&bar.close, sizeof bar.close);
        fold(&bar.volume, sizeof bar.volume); fold(&bar.timestamp, sizeof bar.timestamp);
    }
    return applied;
}

std::size_t NativeExecutionConsumer::auxiliary_bar_count() const noexcept {
    const auto* spec = spec_ptr();
    const std::size_t declared =
        spec && spec->auxiliary_feed ? spec->auxiliary_feed->bars.size() : 0;
    const auto& windows = *requests_.instance_->windows;
    return declared + windows.auxiliary_base + windows.auxiliary.count + auxiliary_appended_.size();
}

const Bar& NativeExecutionConsumer::auxiliary_bar(std::size_t at, Bar& transfer) const {
    const auto& declared = spec_ptr()->auxiliary_feed->bars;
    if (at < declared.size()) return declared[at];
    const auto& windows = *requests_.instance_->windows;
    const auto row = at - declared.size() - windows.auxiliary_base;
    if (row >= windows.auxiliary.count)
        return auxiliary_appended_[row - windows.auxiliary.count];
    transfer = windows.auxiliary.read<Bar>(row);
    return transfer;
}

// Check only the primary input. Auxiliary bars have their own labels and indexes.
bool NativeExecutionConsumer::check_fixed_subscription_input(
        NativeStrategyHost& engine, int index) {
    const bool indexed = subscription_input_bars_ != nullptr;
    if (!indexed || (index >= 0 && index < subscription_input_n_)) {
        if (!accepted_input_) return true;  // begin-time projection
        const auto& accepted = *accepted_input_;
        const auto stamp = indexed ? subscription_input_bars_[index].timestamp
                                   : accepted.bar.timestamp;
        const auto& interval = accepted.interval;
        // Calendar aliases name the same slot. A provider stamp outside
        // those aliases must match the stamp actually accepted.
        if (accepted.context.input_index == index
            && (stamp == accepted.stamp
                || (native_confirmed_bar_label_admitted(interval, accepted.stamp)
                    && native_confirmed_bar_label_admitted(interval, stamp)))) return true;
    }
    fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Input});
    render(engine, "native timeframe subscription input identity mismatch");
    return false;
}

std::int64_t NativeExecutionConsumer::reopening_from(std::int64_t ms) const {
    if (calendar_.windows().size() < 2 || series_on_chart_grid()) return ms;
    const auto hours = native_calendar::hours_on_any_day(calendar_, calendar_memo_);
    if (native_calendar::in_session(hours.calendar, ms, hours.memo)) return ms;
    const auto day = native_calendar::session_day_at(hours.calendar, ms, hours.memo);
    for (std::size_t i = 0; day && i < day->spans.size(); ++i)
        if (day->spans[i].first > ms) return day->spans[i].first;
    return ms;
}

// The completion callback receives the bucket, the primary index and clock
// instant of its first feed contribution, and the kind of completion.
template <typename Completed>
bool NativeExecutionConsumer::feed_fixed_subscription(
        NativeStrategyHost& engine, TimeframeSubscription& subscription, int index,
        const Bar* feed_bar, std::int64_t eligible_open_ms,
        std::int64_t horizon_ms, std::optional<std::int64_t> next_feed_ms, Completed&& completed) {
    if (!check_fixed_subscription_input(engine, index)) return false;
    auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    auto& clock = state.fixed_clock;
    // A label in a break can name an interval that still has traded time.
    // Use that time on the clock; delivery keeps the accepted primary label.
    const auto feed_stamp = feed_bar && accepted_input_ && feed_bar == &accepted_input_->bar
        ? accepted_input_->stamp : feed_bar ? feed_bar->timestamp : horizon_ms;
    const auto observed_ms = fixed_clock_seat(feed_stamp, eligible_open_ms, horizon_ms);
    if (!clock.cursor_ms) {
        if (!feed_bar || horizon_ms <= observed_ms) return true;
        clock.cursor_ms = observed_ms;
    }
    // Completion only needs to know whether an input is present.
    // The delivery callback supplies the actual primary bar's timestamp.
    const bool has_completion_input =
        feed_bar || accepted_input_ || subscription_input_bars_;
    const auto until_ms = reopening_from(horizon_ms);
    // A date with hours of its own counts its buckets by these.
    const auto with_dates = [&](const auto& ask) {
        if (engine.syminfo_.session_corrections.empty()) return ask();
        const internal::TradingCalendarScope dates(nullptr, nullptr, &engine.syminfo_);
        return ask();
    };

    const auto drain = [&](std::int64_t horizon, bool contributed = false,
                           std::int64_t input_ms = 0,
                           std::optional<std::int64_t> next_ms = std::nullopt) {
        while (true) {
            if (!check_fixed_subscription_input(engine, index)) return false;
            auto bucket = with_dates([&] {
                return engine.next_native_fixed_security_bar(state, horizon, input_ms, next_ms);
            });
            if (!bucket) return true;
            const int first_index = subscription.bucket_first_index;
            const auto first_ms = first_index >= 0
                ? subscription.bucket_first_ms : bucket->bar.timestamp;
            // The bar just added reaches this horizon. It closes the bucket it
            // joined and every later row of this drain that no feed bar can
            // join (a session-end sliver); a drain before it only reveals.
            const bool own_close = contributed;
            const auto kind = own_close || !has_completion_input
                ? NativeCompletionKind::Confirmed : NativeCompletionKind::LazyComplete;
            next_ms.reset();
            subscription.bucket_first_index = -1;
            subscription.bucket_first_ms = 0;
            // A clock row supplies one price under the caller's indicator settings.
            if (!completed(SubscriptionBar{bucket->bar, 1, {}}, first_index, first_ms, kind)
                || !check_fixed_subscription_input(engine, index)) {
                return false;
            }
        }
    };
    if (feed_bar) {
        if (!drain(std::min(observed_ms, horizon_ms))) return false;
        if (observed_ms < horizon_ms) {
            const int before = clock.observed_count;
            Bar observation = *feed_bar;
            observation.timestamp = observed_ms;
            with_dates([&] { state.aggregator.observe_fixed(clock, observation); });
            ++state.feed_count;
            const bool contributed = clock.observed_count > before;
            if (before == 0 && contributed) {
                // FIRST CONTRIBUTING FEED bar: a primary slice can start
                // before this requested period and still contain that bar.
                subscription.bucket_first_index = index;
                subscription.bucket_first_ms = observed_ms;
            }
            // Only a feed bar just observed carries the early-close context:
            // its accepted successor tells whether it was the session's last.
            return drain(until_ms, contributed, observed_ms,
                         contributed ? next_feed_ms : std::nullopt) && !failed();
        }
    }
    return drain(until_ms) && !failed();
}

#ifndef NDEBUG
static thread_local std::uint64_t series_steps = 0;

std::uint64_t NativeExecutionConsumer::debug_series_steps() noexcept {
    return series_steps;
}
#endif

// Deliver the older bucket before advancing the expression to the next one.
// A boundary input is the first contributor to the new bucket, even when
// that bucket also finishes on this input.
template <typename Completed>
bool NativeExecutionConsumer::feed_aggregated_subscription(
        NativeStrategyHost& engine, TimeframeSubscription& subscription, int index,
        const Bar& input, std::optional<std::int64_t> next, Completed&& completed) {
    auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    // Most inputs only join the bucket. The last whole step said how far that
    // goes, and none of them is the first one of a bucket.
    if (next && *next > input.timestamp && state.aggregator.merges(subscription.merges, *next)) {
        join_bucket(state, input);
        return true;
    }
#ifndef NDEBUG
    ++series_steps;
#endif
    const auto& calendar = *requests_.instance_->windows->series_calendar;
    // Until when the hours hold the openings of later inputs as they hold this one's.
    auto held_until = std::numeric_limits<std::int64_t>::max();
    // Under the word "regular" a bar that opens outside the hours is in no day,
    // week or month and says nothing about the end of one. With a chart width of
    // its own the engine asks for the chart's bar instead (aggregate_request_input).
    const auto& symbol = engine.syminfo_;
    if (symbol.session_kind == "regular" && engine.script_tf_seconds_ <= 0
        && state.aggregator.calendar_period() != CalendarPeriod::NONE) {
        const internal::TradingCalendarScope hours(nullptr, nullptr, &symbol, nullptr, &calendar.answers);
        const auto counts = [&](std::int64_t open) {
            return internal::TradingCalendarScope::holds_chart_open(open, symbol.timezone, symbol.session);
        };
        if (!counts(input.timestamp)) return true;
        held_until = internal::TradingCalendarScope::chart_open_until(
            input.timestamp, symbol.timezone, symbol.session);
        if (next && !counts(*next)) next.reset();
    }
    const auto start = [&] {
        subscription.bucket_first_index = index;
        subscription.bucket_first_ms = input.timestamp;
    };
    const bool opens = subscription.bucket_first_index < 0;
    if (opens) start();
    const auto result = engine.aggregate_security_input(
        state, input, state.evaluator_input_tf, !subscription.lookahead, next, &calendar.answers);
    subscription.merges = result.merges;
    subscription.merges.until = std::min(subscription.merges.until, held_until);
    const auto finish = [&](const Bar& bar, int count, NativeCompletionKind kind) {
        const int first = subscription.bucket_first_index;
        const auto stamp = subscription.bucket_first_ms;
        if (kind == NativeCompletionKind::LazyComplete) {
            start();
        } else {
            subscription.bucket_first_index = -1;
            subscription.bucket_first_ms = 0;
        }
        return completed(SubscriptionBar{bar, count, engine.security_eval_ambient(state)},
                         first, stamp, kind);
    };
    if (result.earlier_completion) {
        const auto& earlier = *result.earlier_completion;
        if (!finish(earlier.bar, earlier.sub_bar_count, NativeCompletionKind::LazyComplete))
            return false;
    }
    if (!result.is_complete) {
        // Behind the close of a bucket that is told already, an input is in no
        // bar: it is not the first one of the next bucket.
        if (opens && result.sub_bar_count != 1) {
            subscription.bucket_first_index = -1;
            subscription.bucket_first_ms = 0;
        }
        return true;
    }
    const bool boundary = state.aggregator.is_active()
        && state.aggregator.current().timestamp != result.bar.timestamp;
    return finish(result.bar, result.sub_bar_count, boundary ? NativeCompletionKind::LazyComplete
                                                            : NativeCompletionKind::Confirmed);
}

// Feed this input's auxiliary slice in order through the same evaluator.
template <typename Completed>
bool NativeExecutionConsumer::feed_auxiliary_slice(
        NativeStrategyHost& engine, TimeframeSubscription& subscription, int index,
        const native_calendar::NativeInterval& input_interval, Completed&& completed) {
    auto& state =
        engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    const std::string& feed_tf = spec_ptr()->auxiliary_feed->tf;
    const auto input_period_end_ms = input_interval.next_period_open_ms;
    const bool fixed = engine.native_fixed_security_clock(state);
    const auto accepted = fixed ? completion_input_interval(input_interval) : std::nullopt;
    const auto horizon = accepted
        ? std::min(accepted->last_traded_close_ms, accepted->next_period_open_ms) : 0;
    const std::size_t total = auxiliary_bar_count();
    // The successor is the next iteration's input. Borrow resident rows
    // directly and alternate transfer slots only for a spilled pair.
    Bar transfer[2];
    const Bar* ahead = nullptr;
    while (subscription.auxiliary_cursor < total) {
        const auto at = subscription.auxiliary_cursor;
        const Bar& feed_bar = ahead ? *ahead : auxiliary_bar(at, transfer[at % 2]);
        if (feed_bar.timestamp >= input_period_end_ms) break;
        ++subscription.auxiliary_cursor;
        ahead = nullptr;
        const auto successor = [&]() -> std::optional<std::int64_t> {
            if (at + 1 == total) return std::nullopt;
            ahead = &auxiliary_bar(at + 1, transfer[(at + 1) % 2]);
            return ahead->timestamp;
        };
        if (fixed) {
            if (!accepted) continue;
            const auto feed_interval = native_calendar::interval_containing(
                calendar_, *auxiliary_tf_, feed_bar.timestamp, calendar_memo_);
            if (!feed_interval) continue;
            auto close = std::min(horizon, std::min(feed_interval->last_traded_close_ms,
                                                  feed_interval->next_period_open_ms));
            const auto next = successor();
            if (next && *next > feed_bar.timestamp) close = std::min(close, *next);
            if (!feed_fixed_subscription(
                    engine, subscription, index, &feed_bar, feed_interval->eligible_open_ms, close,
                    next, completed))
                return false;
            continue;
        }
        if (!feed_aggregated_subscription(engine, subscription, index, feed_bar, successor(), completed)) {
            return false;
        }
    }
    if (fixed && accepted)
        return feed_fixed_subscription(engine, subscription, index, nullptr,
                                       horizon, horizon, std::nullopt, completed);
    return !failed();
}

// barmerge.lookahead_on: resolve the whole series over the historical input
// now, so each completed bucket's FINAL values can be delivered at the input
// bar that opened it. This pass IS the subscription's only feed for those
// inputs; the pump is skipped over them, so the substitution/miss diagnostics
// count each bucket exactly once. A stream's historical input is its warmup,
// and the aggregator is left holding whatever bucket the warmup left open --
// the live phase continues that very bucket through the aggregating pump.
bool NativeExecutionConsumer::project_timeframe_subscription(
        NativeStrategyHost& engine, TimeframeSubscription& subscription,
        const Bar* input_bars, int n_input) {
    auto& windows = *requests_.instance_->windows;
    detail::NativeRows<detail::ProjectedBucket> projection(
        requests_.instance_->policy.subscription_cache_bytes, windows.projection, windows.projection_tail);
    const auto record = [&projection](const SubscriptionBar& bucket, int first_index,
                                      std::int64_t first_ms, NativeCompletionKind kind) {
        // A bucket without a contributor has no input to project onto.
        if (first_index >= 0) projection.push_back({bucket, first_index, first_ms, kind});
        return true;
    };
    if (subscription.auxiliary) {
        // The same projection over the auxiliary feed: each historical input
        // folds its own slice, and a bucket is keyed to the input whose slice
        // held its first contributing feed bar.
        for (int i = 0; i < n_input; ++i) {
            const auto interval = input_interval_at(input_bars[i].timestamp);
            if (!interval) {
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Begin});
                render(engine, "native auxiliary feed projection found an unaligned input");
                return false;
            }
            if (!feed_auxiliary_slice(engine, subscription, i,
                                      *interval, record)) {
                return false;
            }
        }
        return !failed();
    }
    auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    if (engine.native_fixed_security_clock(state)) {
        for (int i = 0; i < n_input; ++i) {
            const auto partition = input_interval_at(input_bars[i].timestamp);
            const auto interval = partition ? completion_input_interval(*partition) : std::nullopt;
            if (!interval) continue;
            auto horizon = std::min(interval->last_traded_close_ms, interval->next_period_open_ms);
            const auto next = subscription_next_input_ms(i);
            if (next && *next > input_bars[i].timestamp) horizon = std::min(horizon, *next);
            if (!feed_fixed_subscription(engine, subscription, i, &input_bars[i],
                                         interval->eligible_open_ms, horizon, next, record))
                return false;
        }
        return !failed();
    }
    for (int i = 0; i < n_input; ++i) {
        if (!feed_aggregated_subscription(engine, subscription, i, input_bars[i],
                                          subscription_next_input_ms(i), record))
            return false;
    }
    return !failed();
}

bool NativeExecutionConsumer::keeps_merge_ranges(NativeStrategyHost& engine) {
    auto& calendar = *requests_.instance_->windows->series_calendar;
    const internal::TradingCalendarScope trading_days(
        nullptr, &engine.daily_stamp_calendar_, &engine.syminfo_, nullptr, &calendar.answers);
    const auto mark = internal::TradingCalendarScope::mark(engine.daily_stamp_calendar_);
    if (mark.generation && mark == calendar.mark) return true;
    for (auto& subscription : subscriptions_) subscription.merges = {};
    calendar.mark = mark;
    return false;
}

bool NativeExecutionConsumer::pump_timeframe_subscriptions(
        NativeStrategyHost& engine, const Bar& bar, int index,
        const native_calendar::NativeInterval& input_interval) {
    detail::ListLimitsScope list_policy(*list_limits_);
    // barmerge.gaps_on for one series: the input delivered nothing of its own,
    // so the series has no value on it -- on the pull side (native_series_bar
    // answers nullopt) and on the push side (clear_security, the counterpart of
    // the evaluate_security the step dispatches: a bare host's is the base no-op,
    // a source host's reaches the generated clear_security() of the same sec_id,
    // exactly where the Pine source host's own step clears a gaps_on site).
    // gaps_off leaves the delivered bucket standing, which is every established run.
    const auto clear_if_gapped = [&engine](TimeframeSubscription& subscription) {
        if (subscription.gaps) subscription.latest.reset();
        if (subscription.gaps) engine.clear_security(subscription.sec_id);
    };
    auto& live = *requests_.instance_->windows;
    (void)keeps_merge_ranges(engine);
    auto consumed = std::numeric_limits<std::size_t>::max();
    const bool ok = live.visit_series(subscriptions_, [&](TimeframeSubscription& subscription) {
        if (subscription.instrument) {
            return pump_instrument_subscription(engine, subscription, bar, input_interval);
        }
        auto& state =
            engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
        const bool fixed = engine.native_fixed_security_clock(state);
        if (fixed && !check_fixed_subscription_input(engine, index)) return false;
        const auto delivered_at = fixed && accepted_input_ ? accepted_input_->stamp : bar.timestamp;
        bool delivered = false;
        if (subscription.lookahead) {
            const auto range = live.ranges[subscription.index];
            while (subscription.projected_cursor < range.count) {
                const auto at = range.end - (range.count - subscription.projected_cursor);
                const auto bucket = live.projection.at(live.projection_tail, at);
                if (bucket.first_index != index) break;
                if (fixed && !check_fixed_subscription_input(engine, index)) return false;
                ++subscription.projected_cursor;
                if (!deliver_timeframe_bar(engine, subscription, bucket.value,
                                           bucket.first_ms, delivered_at, bucket.completion)
                    || (fixed && !check_fixed_subscription_input(engine, index))) {
                    return false;
                }
                if (at < live.projection.count) ++live.delivered_file;
                else ++live.delivered_tail;
                delivered = true;
            }
            // Historical inputs are served entirely by that projection. A
            // stream's live inputs are not in it and have no future to be
            // resolved over, so they fall through to the aggregating pump
            // below: the same buckets, delivered when they complete.
            if (subscription_warmup_inputs_ < 0 || index < subscription_warmup_inputs_) {
                if (!delivered) clear_if_gapped(subscription);
                return true;
            }
        }
        const auto deliver = [&](const SubscriptionBar& bucket, int, std::int64_t first_ms,
                                 NativeCompletionKind completion) {
            delivered = true;
            return deliver_timeframe_bar(engine, subscription, bucket, first_ms,
                                         delivered_at, completion);
        };
        if (subscription.auxiliary) {
            if (!feed_auxiliary_slice(engine, subscription, index, input_interval, deliver))
                return false;
            consumed = std::min(consumed, subscription.auxiliary_cursor);
        } else if (fixed) {
            const auto interval = completion_input_interval(input_interval);
            if (interval) {
                auto horizon = std::min(interval->last_traded_close_ms, interval->next_period_open_ms);
                const auto next = subscription_next_input_ms(index);
                if (next && *next > delivered_at) horizon = std::min(horizon, *next);
                if (!feed_fixed_subscription(engine, subscription, index, &bar,
                                             interval->eligible_open_ms, horizon, next, deliver))
                    return false;
            }
        } else if (!feed_aggregated_subscription(engine, subscription, index, bar,
                                                 subscription_next_input_ms(index), deliver)) {
            return false;
        }
        if (!delivered) clear_if_gapped(subscription);
        return true;
    });
    if (ok) live.retire_periods(subscriptions_);
    // Only the slowest reader can release a block. Cursors and the digest
    // count every accepted row, including those no longer in the window.
    if (ok && consumed != std::numeric_limits<std::size_t>::max() && !auxiliary_appended_.empty()) {
        const auto first = spec_ptr()->auxiliary_feed->bars.size() + live.auxiliary_base;
        if (consumed <= first) return ok;
        const auto read = consumed - first;
        const auto spilled = live.auxiliary.count;
        if (read >= spilled) {
            live.auxiliary_base += spilled;
            if (spilled) {
                live.auxiliary.clear();
                live.auxiliary.file.clear();
            }
            if (read - spilled == auxiliary_appended_.size()) {
                live.auxiliary_base += auxiliary_appended_.size();
                auxiliary_appended_.clear();
            }
        } else {
            // A tail flush is one block. Keep a partly read block and
            // move the suffix only when the retired blocks pay for it.
            const auto bytes = requests_.instance_->policy.feed_window_bytes;
            const auto block = live.auxiliary.granted<Bar>(bytes);
            const auto drop = read - read % block;
            const auto keep = spilled - drop;
            if (drop >= keep) {
                detail::FileRowPacker<Bar> disk(live.auxiliary);
                disk.keep(drop, keep);
                disk.finish();
                live.auxiliary_base += drop;
            }
        }
    }
    return ok;
}

// A declared series is a function of the accepted CONFIRMED input, which is
// the whole input a batch of the same bars has. An observed tick slot is
// finalized after its own matching pass, so a stream that declares a series
// takes confirmed bars only.
bool NativeExecutionConsumer::refuse_subscription_tick_input(NativeStrategyHost& engine) {
    if (subscriptions_.empty()) return false;
    present_refusal(engine,
        "native timeframe subscriptions require confirmed-bar stream input",
        RunFailureCode::stream_input_rejected);
    return true;
}

// FP6: a declared curve supports confirmed-bar streams. A price takes the
// rate there that it takes in a batch.
bool NativeExecutionConsumer::refuse_fx_curve_tick_input(NativeStrategyHost& engine) {
    if (!staged_fx_curve_) return false;
    present_refusal(engine,
        "a declared native FX curve requires confirmed-bar stream input",
        RunFailureCode::run_mode_unsupported, {{"feature", "stream_fx_curve_input"}});
    return true;
}

bool NativeExecutionConsumer::deliver_timeframe_bar(
        NativeStrategyHost& engine, TimeframeSubscription& subscription, const SubscriptionBar& completed,
        std::int64_t first_contributing_ms, std::int64_t delivered_at_ms,
        NativeCompletionKind completion) {
    auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    const auto& built_from = subscription.auxiliary && auxiliary_tf_ ? *auxiliary_tf_ : input_tf_;
    const auto period = state.aggregator.late_open_period(first_contributing_ms, engine.daily_stamp_calendar_);
    auto interval = period
        ? native_calendar::interval_containing(calendar_, subscription.tf, built_from,
            first_contributing_ms, native_calendar::PeriodBounds{period->open, period->close}, calendar_memo_)
        : native_calendar::interval_containing(calendar_, subscription.tf, built_from,
            &built_from == &input_tf_ && input_tf_.is_calendar() ? day_label_origin(first_contributing_ms)
                                                                 : first_contributing_ms, calendar_memo_);
    Bar bucket = completed.bar;
    if (interval && subscription.tf.is_calendar() && !series_on_chart_grid()) {
        // Bars of its own say by their time on which evening they opened.
        const auto first = state.aggregator.has_native_periods() ? bucket.timestamp : first_contributing_ms;
        const auto opening = interval->open_ms;
        if (native_calendar::open_with_input(calendar_, nullptr, first, *interval, calendar_memo_)
            && bucket.timestamp == opening) bucket.timestamp = interval->open_ms;
    }
    // Publish before the expression runs so its argument and series read agree.
    subscription.latest = bucket;
    engine.evaluate_security_completion(state, bucket, completed.input_count, completed.ambient);
    NativeTimeframeBarContext context;
    context.subscription = subscription.index;
    if (interval) context.interval = *interval;
    context.completion = completion;
    context.delivered_at_ms = delivered_at_ms;
    return invoke_timeframe_callback(engine, bucket, context);
}

bool NativeExecutionConsumer::invoke_timeframe_callback(
        NativeStrategyHost& engine, const Bar& bucket, const NativeTimeframeBarContext& context) {
    in_callback_ = true;
    try {
        HostCallScope call(*this, &engine.bar_index_);
        engine.on_native_timeframe_bar(bucket, context);
    } catch (const std::exception& e) {
        in_callback_ = false;
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_exception(engine, e);
        }
        return false;
    } catch (...) {
        in_callback_ = false;
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Input});
            render_unclassified(engine, "native timeframe callback exception");
        }
        return false;
    }
    in_callback_ = false;
    return !failed();
}

// One input's deliveries to an InstrumentFeed series (the rule is
// NativeInstrumentFeed's, in native_run_spec.hpp): every bar of the feed not
// yet handed over that is visible at this input -- closed by the input's last
// traded close, or, under lookahead, open by the input's open -- in feed
// order. Both the opens and the closes of a feed strictly increase, so the
// first bar that is not yet visible ends the slice. The bar's interval is the
// feed's own: its open and its close_ms, never a calendar of the run's.
bool NativeExecutionConsumer::pump_instrument_subscription(
        NativeStrategyHost& engine, TimeframeSubscription& subscription, const Bar& bar,
        const native_calendar::NativeInterval& input_interval) {
    const auto* spec = spec_ptr();
    if (spec == nullptr || subscription.instrument_feed >= spec->instrument_feeds.size()) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Input});
        render(engine, "native instrument series lost its feed");
        return false;
    }
    const auto context = bar_views();
    const auto* slot = context.instrument_feed_count == 0
        ? nullptr : context.instrument_feeds[subscription.instrument_feed];
    const auto feed = native_instrument_feed_view(
        spec->instrument_feeds[subscription.instrument_feed], slot);
    // The input's own calendar interval. A raw label partition presents every
    // input as a zero-length interval (timestamp_partition), which states no
    // close to judge a feed bar against, so the rule reads the interval the
    // run's session, zone and input timeframe give the input's label. It is
    // resolved here without touching the interval cache: the run's other
    // lookups keep answering exactly what they did.
    native_calendar::NativeInterval horizon = input_interval;
    if (uses_raw_label_partition()) {
        if (const auto resolved = native_calendar::interval_containing(
                calendar_, input_tf_, day_label_origin(bar.timestamp), calendar_memo_)) {
            horizon = *resolved;
        }
    }
    const std::size_t total = feed.bars.size;
    bool delivered = false;
    while (subscription.instrument_cursor < total) {
        const std::size_t at = subscription.instrument_cursor;
        const bool visible = subscription.lookahead
            ? feed.bars.data[at].timestamp <= horizon.open_ms
            : feed.close_ms[at] <= horizon.last_traded_close_ms;
        if (!visible) break;
        ++subscription.instrument_cursor;
        delivered = true;
        // The pull accessor answers with this bar for the whole callback.
        subscription.latest = feed.bars.data[at];
        NativeTimeframeBarContext context;
        context.subscription = subscription.index;
        context.interval.open_ms = feed.bars.data[at].timestamp;
        context.interval.eligible_open_ms = feed.bars.data[at].timestamp;
        context.interval.last_traded_close_ms = feed.close_ms[at];
        context.interval.next_period_open_ms = feed.close_ms[at];
        context.interval.next_input_open_ms =
            at + 1 < total ? feed.bars.data[at + 1].timestamp : feed.close_ms[at];
        context.completion = NativeCompletionKind::Confirmed;
        context.delivered_at_ms = bar.timestamp;
        if (!invoke_timeframe_callback(engine, feed.bars.data[at], context)) return false;
    }
    // gaps: the subscription contract's rule, on the pull side. An instrument
    // series has no evaluator of the kernel's to clear on the push side; its
    // host reads each bar in the callback above.
    if (!delivered && subscription.gaps) subscription.latest.reset();
    return true;
}

std::optional<Bar> NativeExecutionConsumer::series_bar(std::size_t subscription) const {
    if (subscriptions_.empty()) return std::nullopt;
    const auto& windows = *requests_.instance_->windows;
    if (subscription >= windows.series_count()) return std::nullopt;
    return windows.series_at(subscriptions_, subscription).latest;
}

// Why a bar behind the end of trading is refused, after the words of every bar off the grid.
static constexpr char kUnannouncedPrint[] =
    "native confirmed bar timestamp is out of order or off the input grid: it lies at the close "
    "itself. If the feed sends closing prints, set closing_prints in the run's settings";
static constexpr char kEndedBar[] =
    "native confirmed bar timestamp is out of order or off the input grid: by the run's hours and "
    "listed dates the trading of the chart's bar that holds it was over";

bool NativeExecutionConsumer::admit_stream_label(
        NativeStrategyHost& engine, const Bar& bar, std::optional<std::int64_t>& calendar_successor) {
    const bool tolerant_realtime = legacy_tolerant_slot_labels();
    // Both looks for a missing bar begin here.
    const auto quiet = quiet_until();
    // The calendar says where the next bar opens, for every period and count.
    // A raw partition does not retain it, so ask from the accepted label.
    if (last_accepted_input_ && native_calendar::follows_without_gap(
            calendar_, engine.syminfo_, input_tf_, last_accepted_input_->open_ms, bar.timestamp, calendar_memo_,
            quiet)) {
        calendar_successor = bar.timestamp;
    } else if (tolerant_realtime && last_accepted_input_ && !input_tf_.is_fixed()) {
        // Days, weeks and months have no fixed width. Behind a month, and behind
        // a bar that opens with a trading day, only the calendar's next one
        // follows. Days and weeks with other labels have the steps below.
        const auto before = last_accepted_input_->open_ms;
        const auto previous = native_calendar::labelled_period(calendar_, input_tf_, before, calendar_memo_);
        if (previous && previous->last_traded_close_ms > previous->eligible_open_ms
            && (input_tf_.unit() == native_calendar::TimeframeUnit::Month
                || native_calendar::opens_a_day(calendar_, engine.syminfo_, before, calendar_memo_))) {
            processing_input_ = false;
            present_refusal(engine, native_calendar::gap_text("native confirmed bar timestamp is out of order "
                "or off the input grid", calendar_, input_tf_, native_calendar::missing_bar(calendar_,
                    engine.syminfo_, input_tf_, before, bar.timestamp, calendar_memo_, quiet), calendar_memo_)
                .c_str(), RunFailureCode::stream_input_rejected);
            return false;
        }
    }
    if (tolerant_realtime && last_accepted_input_ && !calendar_successor) {
        // Other FeedTolerant provider labels keep the caller's raw grid
        // (ab9714be pine_stream.cpp:167-205). Validate before any driver,
        // digest, aggregation, or callback mutation; a calendar successor
        // never falls back to this grid.
        std::int64_t unit_ms = 0;
        switch (input_tf_.unit()) {
        case native_calendar::TimeframeUnit::Second: unit_ms = 1000; break;
        case native_calendar::TimeframeUnit::Minute: unit_ms = 60'000; break;
        case native_calendar::TimeframeUnit::Day: unit_ms = 86'400'000; break;
        case native_calendar::TimeframeUnit::Week: unit_ms = 604'800'000; break;
        case native_calendar::TimeframeUnit::Month: break;
        }
        const auto count = static_cast<std::int64_t>(input_tf_.count());
        if (!(unit_ms > 0) || !(count > 0)
            || count > std::numeric_limits<std::int64_t>::max() / unit_ms) {
            processing_input_ = false;
            present_refusal(engine, "native confirmed bar timeframe is not a fixed grid",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        const std::int64_t step = count * unit_ms;
        const std::int64_t previous = last_accepted_input_->open_ms;
        if (previous > std::numeric_limits<std::int64_t>::max() - step
            || bar.timestamp > std::numeric_limits<std::int64_t>::max() - step) {
            processing_input_ = false;
            present_refusal(engine, "native confirmed bar timestamp overflows the input grid",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        const std::int64_t expected = previous + step;
        if (bar.timestamp < expected || (bar.timestamp - expected) % step != 0) {
            processing_input_ = false;
            present_refusal(engine,
                "native confirmed bar timestamp is out of order or off the input grid",
                RunFailureCode::stream_input_rejected);
            return false;
        }
        for (std::int64_t missing = expected; missing < bar.timestamp;) {
            if (missing >= quiet && !native_calendar::closed_until(calendar_, engine.syminfo_, missing, previous,
                                                                   bar.timestamp, calendar_memo_)) {
                processing_input_ = false;
                present_refusal(engine, native_calendar::gap_text("native stream has an in-session gap", calendar_,
                    input_tf_, missing, calendar_memo_).c_str(), RunFailureCode::stream_input_rejected);
                return false;
            }
            if (missing > std::numeric_limits<std::int64_t>::max() - step) {
                processing_input_ = false;
                present_refusal(engine, "native confirmed bar timestamp overflows the input grid",
                                RunFailureCode::stream_input_rejected);
                return false;
            }
            missing += step;
        }
    }
    return true;
}

bool NativeExecutionConsumer::admit_stream_interval(
        NativeStrategyHost& engine, const Bar& bar, std::optional<std::int64_t> calendar_successor) {
    const auto quiet = quiet_until();
    int64_t expected_label = calendar_successor.value_or(
        last_accepted_input_->next_input_open_ms);
    if (expected_label <= last_accepted_input_->open_ms) {
        int64_t unit_ms = 0;
        switch (input_tf_.unit()) {
        case native_calendar::TimeframeUnit::Second: unit_ms = 1000; break;
        case native_calendar::TimeframeUnit::Minute: unit_ms = 60 * 1000; break;
        case native_calendar::TimeframeUnit::Day: unit_ms = 24 * 60 * 60 * 1000; break;
        case native_calendar::TimeframeUnit::Week:
            unit_ms = 7 * 24 * 60 * 60 * 1000;
            break;
        case native_calendar::TimeframeUnit::Month: break;
        }
        const int64_t count = input_tf_.count();
        if (unit_ms <= 0 || count <= 0
            || unit_ms > std::numeric_limits<int64_t>::max() / count
            || last_accepted_input_->open_ms
                > std::numeric_limits<int64_t>::max() - unit_ms * count) {
            processing_input_ = false;
            present_refusal(engine, "native confirmed bar timestamp overflows",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        const int64_t step = unit_ms * count;
        expected_label = last_accepted_input_->open_ms + step;
        // A raw label partition has no calendar successor, so its grid steps
        // over the slots at which no bar is due: the night after an RTH 15:45
        // is skipped to Tue 09:30. A bar that is due is the gap refused below.
        while (expected_label < bar.timestamp
               && (expected_label < quiet
                   || native_calendar::closed_until(calendar_, engine.syminfo_, expected_label,
                          last_accepted_input_->open_ms, bar.timestamp, calendar_memo_))) {
            if (expected_label > std::numeric_limits<int64_t>::max() - step) {
                processing_input_ = false;
                present_refusal(engine, "native confirmed bar timestamp overflows",
                                RunFailureCode::stream_input_rejected);
                return false;
            }
            expected_label += step;
        }
    }
    expected_label = native_calendar::next_open_with_bars(calendar_, engine.syminfo_, input_tf_,
        expected_label, last_accepted_input_->open_ms, bar.timestamp, calendar_memo_, quiet);
    if (bar.timestamp != expected_label) {
        const auto missing = native_calendar::missing_bar(calendar_, engine.syminfo_, input_tf_,
            last_accepted_input_->open_ms, bar.timestamp, calendar_memo_, quiet);
        const bool print = !missing && native_calendar::trading_ends_at(
            calendar_, engine.syminfo_, bar.timestamp, calendar_memo_);
        if (print && spec_ptr()->closing_prints) return true;
        processing_input_ = false;
        present_refusal(engine, print ? kUnannouncedPrint
                            : native_calendar::gap_text("native stream has an in-session gap", calendar_,
                                                        input_tf_, missing, calendar_memo_).c_str(),
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    return true;
}

bool NativeExecutionConsumer::consume_confirmed_input(NativeStrategyHost& engine, const Bar& bar,
                                                      int index, bool last) {
    (void)last;
    processing_input_ = true;
    const auto* running = std::get_if<NativeRunning>(&state_);
    const bool realtime_labels = running && running->phase == NativeRunPhase::Realtime;
    std::optional<std::int64_t> calendar_successor;
    if (realtime_labels && !admit_stream_label(engine, bar, calendar_successor)) return false;
    // Nobody else gets hold of this one: a callback and every other function
    // read a copy of it.
    native_calendar::NativeInterval interval;
    if (!read_input_interval(bar.timestamp, interval)) {
        processing_input_ = false;
        present_refusal(engine, "native input is not aligned",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    const bool canonical_labels = !legacy_tolerant_slot_labels() || realtime_labels;
    // A period can begin with days without trading. A feed's bar then has the
    // opening of a later day.
    if (canonical_labels && !(legacy_tolerant_slot_labels() && calendar_successor)
        && !native_confirmed_bar_label_admitted(
            interval, input_tf_.is_calendar() ? day_label_origin(bar.timestamp) : bar.timestamp)) {
        processing_input_ = false;
        present_refusal(engine, "native confirmed bar timestamp is not a canonical slot label",
                        RunFailureCode::chart_bars_rejected,
                        {{"field", "timestamp"}, {"reason", "not_canonical_slot"}});
        return false;
    }
    if (last_accepted_input_) {
        if (canonical_labels
            && interval.open_ms <= last_accepted_input_->open_ms) {
            processing_input_ = false;
            present_refusal(engine, "native duplicate overlapping input slot",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (realtime_labels && !admit_stream_interval(engine, bar, calendar_successor)) return false;
    }
    label_live_bar(bar.timestamp);
    native_calendar::NativeInterval script_slot;
    if (!read_script_interval(interval.open_ms, script_slot)) {
        processing_input_ = false;
        present_refusal(engine, "native script interval lookup failed");
        return false;
    }
    const int64_t script_open = script_slot.open_ms;
    // A chart's bar that has ended with its trading takes nothing more, and no other gets its time.
    if (realtime_labels && aggregates_input() && !script_.has_data && last_accepted_input_) {
        const auto ended = script_interval_at(last_accepted_input_->open_ms);
        if (ended && ended->open_ms == script_open) {
            const bool print = !spec_ptr()->closing_prints && native_calendar::trading_ends_at(
                calendar_, engine.syminfo_, bar.timestamp, calendar_memo_);
            processing_input_ = false;
            present_refusal(engine, print ? kUnannouncedPrint : kEndedBar,
                            RunFailureCode::stream_input_rejected);
            return false;
        }
    }
    NativeInputContext input_context{interval, script_slot, index,
        interval.next_period_open_ms >= script_slot.next_period_open_ms};
    // A window can end inside a chart slot. Keep its trading end, but
    // finish only after the last input with this chart open.
    if (script_tf_.is_fixed() && aggregates_input()
        && (calendar_.has_grid_marks() || calendar_memo_.has_own_hours())) {
        if (script_.has_data && script_.key == script_open)
            input_context.script_interval = script_.interval;
        const auto& slot = input_context.script_interval;
        input_context.completes_script_interval = interval.next_period_open_ms >= slot.next_period_open_ms;
        if (input_context.completes_script_interval && slot.next_input_open_ms > slot.next_period_open_ms) {
            const auto next = subscription_next_input_ms(index);
            if (!next) {
                input_context.completes_script_interval =
                    !print_due(engine, slot.open_ms, interval.next_period_open_ms);
            } else if (*next < slot.next_input_open_ms) {
                const auto owner = script_interval_at(*next);
                if (owner && owner->open_ms == slot.open_ms)
                    input_context.completes_script_interval = false;
            }
        }
    }
    const AcceptedInput accepted{input_context, bar, bar.timestamp, interval};
    struct AcceptedInputScope {
        NativeExecutionConsumer& consumer;
        const AcceptedInput* previous;
        AcceptedInputScope(NativeExecutionConsumer& value, const AcceptedInput& input)
            : consumer(value), previous(value.accepted_input_) {
            consumer.accepted_input_ = &input;
        }
        ~AcceptedInputScope() { consumer.accepted_input_ = previous; }
    } accepted_scope(*this, accepted);
    // The accepted pre-roll horizon of a selected batch: the first input at or
    // after T finds the last pre-T bucket still pending when its own inputs
    // stopped short of the script interval's end. It is completed here, ahead
    // of this input's callback, bar open and matching work, so the source has
    // produced its last pre-roll intent first. A bucket this very input would
    // continue (the same script key) is never split, and a stream is untouched.
    if (selected_epoch_.admitted_selected && running
        && running->phase == NativeRunPhase::Batch
        && !selected_preroll(bar.timestamp)
        && script_.has_data && script_.key != script_open
        && !complete_selected_preroll_horizon(engine)) {
        processing_input_ = false;
        return false;
    }
    if (selected_epoch_.admitted_selected) select_equity_window(engine, script_open);
    if (engine.runtime_contexts().history_enabled()) {
        if (run_is_stream_)
            engine.runtime_contexts().append_live(bar);
        else
            engine.runtime_contexts().accept_batch(static_cast<std::uint64_t>(index) + 1);
    }
    const bool native_fixed = !engine.security_eval_states_.empty() && std::any_of(
        engine.security_eval_states_.begin(), engine.security_eval_states_.end(),
        [&engine](const auto& state) { return engine.native_fixed_security_clock(state); });
    // A source callback can itself publish requested bars. A lazy chart seal
    // must therefore precede that callback, as well as the subscription pump,
    // when authoritative completion is active. The incoming close otherwise
    // leaks into the old chart (including when it falls inside this input).
    if (native_fixed && !seal_stale_script(engine, script_open)) {
        processing_input_ = false;
        return false;
    }
    if (!invoke_input_callback(engine, bar, input_context)) {
        processing_input_ = false;
        return false;
    }
    // A bar that goes this way behind its stretch has joined the series already.
    if (!subscriptions_.empty() && walk_ == Walk::Whole) {
        // Declared higher-timeframe series are pumped from the accepted-input
        // path, and the pump is ordered against the SCRIPT interval, not the
        // raw input. A script bar this input does not belong to and that its
        // own last input never sealed -- the lazy seal contribute_input would
        // otherwise perform below, AFTER the pump -- is calculated FIRST,
        // reading the series exactly as its own contributing inputs left
        // them. Only then does this input reach the series: the bucket it
        // completes, the boundary it closes, the gapped series it clears, the
        // lookahead bucket it opens, each ahead of this input's own
        // aggregation, matching and calculation point. A bare host therefore
        // never calculates a bar against a bucket that already holds a later
        // input. With no such script bar pending -- always so when the input
        // and script timeframes are equal, where each input seals its own
        // interval -- the seal is a no-op and this is the statement order it
        // always was; a run without subscriptions never enters the branch and
        // keeps its lazy seal inside contribute_input.
        if (!seal_stale_script(engine, script_open)) {
            processing_input_ = false;
            return false;
        }
        if (!pump_timeframe_subscriptions(engine, bar, index, accepted.interval)) {
            processing_input_ = false;
            return false;
        }
    }
    last_accepted_input_ = interval;
    last_price_ = bar.close;
    has_last_price_ = true;
    if (!contribute_input(engine, bar, accepted.interval, index, InputContribution::ConfirmedBar,
                          &script_slot)) {
        processing_input_ = false;
        return false;
    }
    if (stops_at_call()) return true;
    processing_input_ = false;
    return !failed();
}

#ifndef NDEBUG
namespace {
bool same_context(const NativeDecisionContext& a, const NativeDecisionContext& b) {
    const auto words = [](const NativeDecisionContext& of) {
        const auto& c = of.coordinate;
        const auto slot = [](const native_calendar::NativeInterval& i) {
            return std::array{i.open_ms, i.eligible_open_ms, i.last_traded_close_ms,
                              i.next_period_open_ms, i.next_input_open_ms};
        };
        const auto& s = of.driver_statistics;
        return std::make_tuple(c.ordinal, c.interval_index, c.input_interval_index,
            std::array{c.open_ms, c.eligible_open_ms, c.last_traded_close_ms, c.next_period_open_ms,
                       c.next_input_open_ms, c.effective_time_ms, c.source_price_time_ms},
            std::array{static_cast<int>(c.provenance), static_cast<int>(c.path_phase),
                       static_cast<int>(c.completion), static_cast<int>(c.distribution_point)},
            of.decision_floor_ms, slot(of.input_interval), slot(of.script_interval),
            std::array{of.sub_index, of.sub_count}, of.sub_bar_open_ms, of.script_bar_open_ms,
            std::array{of.is_terminal_sub_bar, of.in_session, of.opens_session_day,
                       of.closes_session_day, of.closes_session_day_open_ended},
            std::make_tuple(s.intrabar_path_enabled, s.sub_bars_per_script_bar, s.samples_per_sub_bar,
                            s.sub_bars_processed, s.sample_ticks_processed));
    };
    return words(a) == words(b);
}
}  // namespace
#endif

// The bars from the last one on, and what is the same for all that can go by with it.
struct NativeExecutionConsumer::Ahead {
    const Bar* bars;
    int last;              // the one that ends the way of all others: of the run, or the one that
                           // completes a higher bar
    std::int64_t length;   // from one bar's open to the next, 0 for the feed's own labels
    std::int64_t until;    // the last open in this part of the day
};

// Behind the first bar that owes, those between these prices are quiet.
struct NativeExecutionConsumer::QuietBand : order_machine::Band {
    // Which band of the orders went into it, counted as they are drawn. 0: a bar behind it didn't
    // go by.
    std::uint64_t drawn = 0;
};

struct NativeExecutionConsumer::Stretch {
    NativeExecutionConsumer& consumer;
    NativeStrategyHost& engine;
    const Ahead& ahead;
    const Bar* const bars;
    const bool open_only; // so much of a bar the program is shown at its opening
    // Such a host has written the bar's point of the curve by the end of its call. Any other has
    // its account measured there, and gets a point if it keeps no curve of its own.
    const bool marked, recorded;
    int owes;  // its first bar that isn't written down yet
    // The first of them that owes all it leaves. Those before it had an order in their call, so
    // their numbers and prices stand. The bar has been asked for by itself.
    int bare;
    int at;    // the bar under way. Those before it are over.
    std::size_t over = 0; // so many prices of that first bar are over: it was walked up to there
    QuietBand band;
    // The lowest and the highest price of the bars that owe all, while a lot is held: it is at its
    // best and at its worst there.
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    bool asked = false; // the bar under way stands at the program's call as on the ordinary way
    bool sent = false;  // it stands there for an order, and nothing else has been asked
    std::optional<NextBar> next; // what ended the way of the others behind such a bar
    bool opens = false; // that call is the one at the opening
    NativeCurrentPointView point; // of the call at the close, for the program alone
    NativeDecisionContext& context = point.decision; // of the bar under way
    std::optional<NativeCurrentPointView> opening; // the same for a program that hears the opening
    // What the ordinary way holds around the call of a bar that stands there.
    NativeInputContext input;
    std::optional<AcceptedInput> accepted;

    Stretch(NativeExecutionConsumer& owner, NativeStrategyHost& host, const Ahead& way, int first,
            const QuietBand& quiet)
        : consumer(owner), engine(host), ahead(way), bars(way.bars),
          open_only(owner.spec_ptr()->open_bar_view == NativeOpenBarView::OpenOnly),
          marked(owner.marks_itself()), recorded(owner.records_points()),
          owes(first), bare(first), at(first), band(quiet), point{owner.callback_context_} {
        consumer.stretch_ = this;
    }
    ~Stretch() {
        consumer.stretch_ = nullptr;
        consumer.called_ = nullptr;
        consumer.watch_ = Watch::None;
        if (accepted) consumer.accepted_input_ = nullptr;
    }
    Stretch(const Stretch&) = delete;
    Stretch& operator=(const Stretch&) = delete;

    // Where the call of the bar under way is.
    const NativeCurrentPointView& called() const noexcept { return opens ? *opening : point; }
    const NativeCoordinate& call() const noexcept { return called().decision.coordinate; }
    // Is the bar under way the one that was walked up to one of its prices?
    bool walked() const noexcept { return over && at == owes; }

    // The bars before are written down.
    void begin() {
        owes = bare = at;
        over = 0;
        low = std::numeric_limits<double>::infinity();
        high = -low;
        asked = sent = opens = false;
        next.reset();
        drop_input();
        number();
    }
    // The next bar takes the next free numbers. One that was walked up to here has some already.
    void number() {
        context.coordinate.ordinal = consumer.next_timeline_ordinal_ - 1 - over;
        // The program can have said in its last call that it hears the openings from now on.
        if (consumer.hears_opening()) hear_opening();
        else opening.reset();
    }
    // The bar under way is accepted, for whoever asks for the input.
    void take_input(std::int64_t open, std::int64_t close) {
        input.input_interval = slot(open, close);
        input.script_interval = slot(open, close);
        input.input_index = at;
        input.completes_script_interval = true;
        consumer.accepted_input_ = &accepted.emplace(
            AcceptedInput{input, bars[at], open, input.input_interval});
    }
    void drop_input() noexcept {
        accepted.reset();
        consumer.accepted_input_ = nullptr;
    }
    // The opening is the first of the bar's four prices. The bar is accepted before it, so the
    // decision floor is the bar's close already.
    void hear_opening() {
        auto& at = opening.emplace(point).decision.coordinate;
        at.ordinal -= kQuietPrices;
        at.provenance = NativePriceProvenance::ModeledOHLCOpen;
        at.path_phase = NativePathPhase::Open;
    }
    // The next bar is under way.
    [[gnu::always_inline]] void go_on(const Bar& bar, std::int64_t length) noexcept {
        stand(context, 1, bar.timestamp, bar.timestamp + length);
        point.price = bar.close;
    }
    void go_on_opening(const Bar& bar, std::int64_t length) noexcept {
        stand(opening->decision, 1, bar.timestamp, bar.timestamp + length);
        auto& at = opening->decision.coordinate;
        at.effective_time_ms = at.source_price_time_ms = bar.timestamp;
        opening->price = bar.open;
        opening->quote_origin_ordinal = at.ordinal;
    }
    // The context so many bars further on. Each is whole and lies between two others of the
    // same day, so all its times follow from its open. They are not moved on in memory, and no
    // interval is copied from another: a copy right behind would wait for them.
    [[gnu::always_inline]] static void stand(NativeDecisionContext& context, std::uint64_t bars,
                                             std::int64_t open, std::int64_t close) noexcept {
        auto& at = context.coordinate;
        at.ordinal += kQuietNumbers * bars;
        at.interval_index += static_cast<int>(bars);
        at.input_interval_index += static_cast<int>(bars);
        at.open_ms = at.eligible_open_ms = open;
        at.last_traded_close_ms = at.next_period_open_ms = at.next_input_open_ms = close;
        at.effective_time_ms = context.decision_floor_ms = close;
        context.input_interval = slot(open, close);
        context.script_interval = slot(open, close);
        context.sub_bar_open_ms = context.script_bar_open_ms = open;
    }
    static void between_others(NativeDecisionContext& context) noexcept {
        context.in_session = true;
        context.opens_session_day = false;
        context.closes_session_day = false;
        context.closes_session_day_open_ended = false;
    }
    static native_calendar::NativeInterval slot(std::int64_t open, std::int64_t close) noexcept {
        return {open, open, close, close, close};
    }
    static constexpr std::uint64_t kQuietPrices = 4, kQuietNumbers = 5, kQuietEpochs = 6;

#ifndef NDEBUG
    template<class... T>
    static std::tuple<T...> copy_of(const std::tuple<T&...>& members) { return members; }
    // Of the driver's own. The peak of a limit stays.
    auto moved() const noexcept {
        auto& run = consumer;
        return std::tie(run.callback_context_, run.script_, run.calculating_bar_, run.last_accepted_input_,
            run.current_input_open_, run.last_price_, run.decision_floor_ms_,
            run.next_timeline_ordinal_, run.last_driver_ordinal_, run.dropped_drivers_, run.point_epoch_,
            run.quiet_points_, run.next_interval_index_, run.next_script_index_, run.pumped_last_index_,
            run.pumped_last_label_, run.processing_input_, run.in_callback_, run.callback_phase_,
            run.requests_.instance_->windows->opening_calls, run.selected_epoch_.counts,
            run.selected_last_close_);
    }
    // The run's digest, the one of its last report point, and what neither of them holds.
    struct Left {
        std::vector<std::uint64_t> counts;
        std::vector<double> prices;
        bool operator==(const Left& other) const { return counts == other.counts && prices == other.prices; }
    };
    // The lists of a proof keep their room for the next one: who counts the engine's allocations
    // in Debug finds none of a proof among them.
    struct Proof {
        std::vector<std::pair<double, double>> seen;
        Left walked, written;
    };
    static Proof& proof() {
        static thread_local Proof lists;
        return lists;
    }
    const Left& left(Left& to) const {
        const auto& run = consumer;
        const auto known = run.requests_.shown();
        // A host that marks its own points keeps the digest of the last one itself.
        const auto last_point = run.records_points() ? run.last_point() : std::uint64_t{0};
        auto& [counts, prices] = to;
        counts.assign({run.continuation_prefix(0), last_point,
            run.last_driver_ordinal_, run.dropped_drivers_, run.point_epoch_, run.quiet_points_,
            run.orders_->state().tick, run.opening_calls(),
            static_cast<std::uint64_t>(run.pumped_last_index_),
            static_cast<std::uint64_t>(run.pumped_last_label_),
            static_cast<std::uint64_t>(run.calculating_bar_.timestamp)});
        const auto& window = run.selected_epoch_.counts;
        counts.insert(counts.end(), {window.fed_input_bars, window.fed_script_bars,
                                     window.preroll_input_bars, window.preroll_script_bars,
                                     window.window_input_bars, window.window_script_bars});
        const auto& bar = run.calculating_bar_;
        prices.assign({bar.open, bar.high, bar.low, bar.close, bar.volume,
                       run.orders_->balances().last, run.limits().state().peak.value_or(0)});
        for (const auto& lot : engine.pyramid_entries_)
            for (const double price : {lot.max_runup, lot.max_drawdown}) prices.push_back(price);
        // The best price of the position. The bars set back can't take it back, so it only
        // shows a price in one go that none of them had. A host with an account of its own
        // holds its lots there.
        const auto& account = run.orders_->balances();
        if (!account.lots.empty()) prices.push_back(account.best_price);
        if (run.selected_has_window_input_) prices.push_back(run.selected_last_close_);
        run.requests_.shown(known);
        return to;
    }
    // What a reader is told in the call of the bar under way without a question (Unmoved).
    auto told() const {
        const Unmoved run(engine);
        const Bar& bar = bars[at];
        const auto* here = run.current_point();
        return std::make_tuple(run.state_kind(), run.state_spec(), run.state_phase(), run.running(),
            run.in_run_begin(), run.calculating(), run.aggregates_input(), &run.link_windows(), run.host_state(),
            run.hears_input(), run.hears_opening(), run.quiet_point_match(), run.streams_closed_rows(engine),
            consumer.requests_.history_end() - consumer.requests_.history_base(),
            run.path_high_first(bar), run.chart_open_for(bar.timestamp), run.active_fx_time(bar.timestamp),
            run.calculation_price(bar.close), here ? here->price : -1.0,
            here ? static_cast<int>(here->quote_kind) : -1, here ? here->quote_origin_ordinal : 0);
    }
    // The bars go the ordinary way first. What that has moved is set back, so that a value that
    // nobody writes down is missing, and then both have to leave the same. `back`: that is set back
    // too, where only a part of it is to be written down now.
    template<class Ordinary, class Write>
    void prove(const Ordinary& walk, const Write& write, bool back = false) {
        auto& run = consumer;
        const auto begin = copy_of(moved());
        const auto tick = run.orders_->state().tick;
        const double here = run.orders_->state().here, last = run.orders_->balances().last;
        auto& lots = engine.pyramid_entries_;
        auto& lists = proof();
        auto& seen = lists.seen;
        seen.clear();
        for (const auto& lot : lots) seen.emplace_back(lot.max_runup, lot.max_drawdown);
        const auto known = run.requests_.shown();
        const auto set_back = [&] {
            moved() = begin;
            run.requests_.shown(known);
            run.current_frame_.reset();
            run.orders_->pass_print(here, tick - run.orders_->state().tick);
            run.orders_->keep_look(last);
            for (std::size_t i = 0; i < seen.size(); ++i)
                std::tie(lots[i].max_runup, lots[i].max_drawdown) = seen[i];
        };
        // A bar that was walked up to one of its prices is accepted already.
        if (over) run.processing_input_ = true;
        walk();
        if (run.failed()) return;
        const auto& walked = left(lists.walked);
        const auto shown = run.callback_context_;
        set_back();
        write();
        assert(left(lists.written) == walked
               && "quiet bars leave something else than what is written down of them");
        assert(same_context(run.callback_context_, shown)
               && "the program was shown another context than on the ordinary way");
        if (back) set_back();
    }
#endif
};

std::uint64_t NativeExecutionConsumer::opening_number() const noexcept {
    return stretch_->call().ordinal;
}

std::size_t NativeExecutionConsumer::prices_over(int input) const noexcept {
    return stretch_->owes == input ? stretch_->over : 0;
}

bool NativeExecutionConsumer::leave_rest(NativeStrategyHost& engine, const NativeDriverPoint& from,
                                         const QuietPiece& piece) {
    // In a notice on the way the program can have asked for a call at each input.
    if (hears_input()) return false;
    auto& stretch = *stretch_;
    stretch.band = QuietBand{quiet_band()};
    // Nobody has asked yet whether a limit of the run is reached on the way.
    if (risk_limits() && !stretch.band.holds(piece.low, piece.high)) return false;
    stretch.band.drawn = orders_->machine_.bands_drawn();
    // The prices before have left their marks. A lot that began behind them never sees them.
    stretch.over = piece.walked;
    stretch.low = piece.low;
    stretch.high = piece.high;
    return begin_way(engine, from, true);
}

namespace {
// An abort that comes in while bars are written down belongs behind them.
template<class Flag>
class AbortHeldBack {
public:
    explicit AbortHeldBack(Flag& flag) noexcept
        : flag_(flag), held_(flag.load(std::memory_order_relaxed)
                             && flag.value.exchange(false, std::memory_order_relaxed)) {}
    ~AbortHeldBack() { if (held_) flag_.store(true, std::memory_order_relaxed); }
    AbortHeldBack(const AbortHeldBack&) = delete;
    AbortHeldBack& operator=(const AbortHeldBack&) = delete;

private:
    Flag& flag_;
    bool held_;
};
}  // namespace

void NativeExecutionConsumer::note_stop(NativeStrategyHost& engine, int input) noexcept {
    auto& folded = engine.metrics_streaming_;
    if (!folded.fold) return;
    auto& boundary = folded.receipt.stop_boundary;
    boundary.completed_marks = folded.points;
    boundary.input_index = input;
    boundary.kind = metrics::MetricsStopBoundaryKindV1::IntraBar;
}

bool NativeExecutionConsumer::lets_bars_by(const NativeStrategyHost& engine) const {
    const auto* spec = spec_ptr();
    if (!spec || run_is_stream_) return false;
    // Somebody reads every price or every bar as it passes.
    if (retention() != NativeEventRetention::Window || engine.broker_state_hash_recording_
        || !engine.price_tick_table().empty()) return false;
    // A bar is more than four prices and one calculation.
    return spec->intrabar.is_none() && !spec->exact_waypoint_execution
        && spec->close_execution != NativeCloseExecution::AfterCalculation
        && pairing_.pairing == native_calendar::TimeframePairing::Passthrough
        && !script_period_.source && active_bar_views_.chart_only.empty() && lets_series_by(engine);
}

bool NativeExecutionConsumer::lets_series_by(const NativeStrategyHost& engine) const {
    // The host can have series of its own, and those that didn't fit in memory lie in a file.
    if (engine.security_eval_states_.size() != subscriptions_.size()) return false;
    for (const auto& series : subscriptions_)
        if (series.lookahead || series.gaps || series.auxiliary || series.instrument
            || engine.native_fixed_security_clock(
                engine.security_eval_states_[static_cast<std::size_t>(series.sec_id)])) return false;
    return true;
}

bool NativeExecutionConsumer::watched(const NativeStrategyHost& engine) const {
    return hears_input() || hears(HostHook::Halt) || retire_every_point_
        || (report_every_look_ && declares(HostHook::Halt))
        || engine.runtime_contexts().history_enabled() || requests_.spilled_count() != 0;
}

NativeExecutionConsumer::NextBar NativeExecutionConsumer::next_bar(
        NativeStrategyHost& engine, const Ahead& ahead, int next, QuietBand& band) {
    assert(lets_bars_by(engine) && "the run was set up anew while it ran");
    if (!passed_plain_ || watched(engine)) return NextBar::Ends;
    // The last bar was a regular one, and the context is still that of its calculation: a fill
    // behind it can leave another one. So the next bar is the last one, moved on. The feed's
    // own labels have no length: there all times of a bar are its stamp.
    const auto& last = callback_context_.coordinate;
    const auto length = ahead.length;
    if (clock_.script.length_ms != length || clock_.input.length_ms != length
        || last.next_period_open_ms - last.open_ms != length
        || last.provenance != NativePriceProvenance::Calculation
        || decision_floor_ms_ != last.effective_time_ms
        || callback_context_.decision_floor_ms != last.effective_time_ms
        || pumped_last_index_ != next - 1 || pumped_last_label_ != last.open_ms
        || clock_.traded_from_ms > last.open_ms) return NextBar::Ends;
    return follows(engine, ahead, next, band);
}

NativeExecutionConsumer::NextBar NativeExecutionConsumer::follows(
        NativeStrategyHost& engine, const Ahead& ahead, int next, QuietBand& band) {
    // It follows the last one, and another one behind it opens in the same part of the day, so
    // that it doesn't end the part. The stamps of a run rise, so without a length every bar follows.
    if (next >= ahead.last) return NextBar::Ends;
    const Bar& bar = ahead.bars[next];
    const auto length = ahead.length, behind = ahead.bars[next + 1].timestamp;
    if ((length && bar.timestamp != callback_context_.coordinate.open_ms + length)
        || behind < bar.timestamp + length || behind > ahead.until) return NextBar::Ends;
    return begin_stretch(engine, bar, band) ? NextBar::GoesBy : NextBar::Walks;
}

bool NativeExecutionConsumer::begin_stretch(NativeStrategyHost& engine, const Bar& bar, QuietBand& band) {
    // `band` is that of the last yes. A bar that didn't go by can have gone beyond it, and a limit
    // of the run counts from the highest equity. So it is handed on from one yes to the next only.
    const auto drawn = std::exchange(band.drawn, 0);
    // The orders alone tell most of the bars that aren't quiet.
    if (!orders_ || !orders_->quiet(bar.low, bar.high)) return false;
    // While the orders have the same band as then, none of them has traded, come or left. Some have
    // gone to another price, and each of these has cut it. So a bar between the two prices of
    // `band` gets the same answer to all that is asked below.
    const bool stands = drawn == orders_->machine_.bands_drawn() && band.holds(bar.low, bar.high);
    if (!stands) order_action::count_work(&order_action::TradeWork::whole_questions);
#ifdef NDEBUG
    const bool ask = !stands;
#else
    const bool ask = true; // all the same, to compare the two answers
#endif
    bool spared = !risk_limits() || stands; // no price of the bar reaches a limit of the run
    if (ask || orders_->unmet()) {
        // The opening as the ordinary way makes it.
        const std::int64_t close = bar.timestamp + clock_.script.length_ms;
        NativeDriverPoint opening{callback_context_.coordinate, bar.open, std::nullopt, true, false};
        auto& at = opening.coordinate;
        at.ordinal = take_ordinal(engine);
        ++at.interval_index;
        ++at.input_interval_index;
        at.open_ms = at.eligible_open_ms = at.effective_time_ms = at.source_price_time_ms = bar.timestamp;
        at.last_traded_close_ms = at.next_period_open_ms = at.next_input_open_ms = close;
        at.provenance = NativePriceProvenance::ModeledOHLCOpen;
        at.path_phase = NativePathPhase::Open;
        bool quiet = true;
        if (ask) {
            const bool high_first = path_uses_high_first(bar, spec_ptr()->path_order);
            QuietPiece piece;
            piece.prices = {bar.open, high_first ? bar.high : bar.low, high_first ? bar.low : bar.high, bar.close};
            quiet = quiet_piece(engine, opening, close, 0, piece);
            assert(quiet || !stands);
        }
        // A program has its call at the opening before the closes meet their lots. So has a limit of
        // the run its look, but one that finds nothing can come later. Once they have met them the
        // bar goes by, so the limits are asked first. Behind them the way would start anew
        // (begin_way), but nobody trades on it, and the bar's calculation starts it again.
        if (quiet && orders_->unmet())
            quiet = !hears_opening() && (spared || (spared = orders_->spares(bar.low, bar.high)))
                && hold_lots(engine, opening);
        // The opening's number is one of those that every quiet bar takes.
        --next_timeline_ordinal_;
        if (!quiet) return false;
    }
    if (const auto* kept = stands ? orders_->machine_.kept_band() : nullptr) {
        band.edge(false, kept->below);
        band.edge(true, kept->above);
    } else {
        band = QuietBand{quiet_band()};
    }
    // Nobody may have asked yet whether a limit of the run is reached on the way. A look outside the
    // band ends it, so behind such a bar the next one is asked for by itself.
    if (risk_limits() && !band.holds(bar.low, bar.high)) {
        band.below = std::numeric_limits<double>::infinity();
        return spared;
    }
    band.drawn = orders_->machine_.bands_drawn();
    return true;
}

void NativeExecutionConsumer::take_in(const Bar& bar, std::int64_t open, std::int64_t close,
                                      int script_index, int input_index) {
    processing_input_ = true;
    last_accepted_input_ = Stretch::slot(open, close);
    current_input_open_ = open;
    last_price_ = bar.close;
    script_.key = script_.first_open_ms = script_.first_source_time_ms = open;
    script_.interval = Stretch::slot(open, close);
    script_.agg = bar;
    script_.has_data = true;
    script_.latest_close_ms = decision_floor_ms_ = close;
    script_.script_index = script_index;
    script_.first_index = script_.last_index = input_index;
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::take_numbers(
        const Bar& last, std::uint64_t bars, std::size_t over) {
    auto& context = callback_context_;
    const std::int64_t open = last.timestamp, close = open + clock_.script.length_ms;
    // What was sent in the last call has taken numbers of its own.
    context.coordinate.ordinal = next_timeline_ordinal_ - 1 - over;
    Stretch::stand(context, bars, open, close);
    Stretch::between_others(context);
    decision_floor_ms_ = close;
    // An order can move both on: a trail that starts at its own call takes a point of the driver.
    next_timeline_ordinal_ = context.coordinate.ordinal + 1;
    last_driver_ordinal_ = context.coordinate.ordinal - 1;
    // Four prices and a calculation each. A price that is over has its number and its epoch, and
    // the opening a second one.
    open_point_epoch(Stretch::kQuietEpochs * bars - (over ? over + 1 : 0));
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::take_rest(
        const Bar& last, std::uint64_t bars, std::size_t over) {
    const auto& at = callback_context_.coordinate;
    const std::int64_t open = last.timestamp;
    take_in(last, open, open + clock_.script.length_ms, at.interval_index, at.input_interval_index);
    calculating_bar_ = last;
    next_script_index_ = at.interval_index;
    next_interval_index_ = pumped_last_index_ = at.input_interval_index;
    pumped_last_label_ = open;
    const std::uint64_t prices = Stretch::kQuietPrices * bars - over;
    dropped_drivers_ += prices;
    quiet_points_ += prices;
    if (hears_opening()) requests_.instance_->windows->opening_calls += bars - (over != 0);
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::pass_prices(
        NativeStrategyHost& engine, double last, std::uint64_t prices, double low, double high) {
    orders_->pass_print(last, prices);
    requests_.instance_->last_print = last_driver_ordinal_;
    apply_way_excursion(engine, low, high);
    orders_->keep_look(last);
}

void NativeExecutionConsumer::pass_quiet_bars(NativeStrategyHost& engine, const Bar& last, std::uint64_t bars,
                                              double low, double high, std::size_t over) {
    take_numbers(last, bars, over);
    take_rest(last, bars, over);
    pass_prices(engine, last.close, Stretch::kQuietPrices * bars - over, low, high);
}

// What the bars up to there leave behind the last point of the curve.
void NativeExecutionConsumer::leave_quiet_bars(Stretch& stretch, int behind) {
    const Bar& last = stretch.bars[behind - 1];
    const auto bars = static_cast<std::uint64_t>(behind - stretch.owes);
    close_bucket();
    make_new(script_);
    // The program could read both counters at every bar, so they have it already.
    (void)count_input(stretch.engine, last, behind - 1, true);
    // Those of a selected window can't be read before the run is over. The bars all lie on
    // one side of its start (pass_stretch).
    count_selected_input(last, bars);
    count_selected_script(last, last.timestamp, bars);
    processing_input_ = false;
}

void NativeExecutionConsumer::leave_rest_behind(Stretch& stretch, int behind) {
    take_rest(stretch.bars[behind - 1], static_cast<std::uint64_t>(behind - stretch.owes), 0);
    leave_quiet_bars(stretch, behind);
    stretch.owes = behind;
}

// Of a bar that is over the program has had its calls and the curve its point. All else that
// it leaves is written down here, for as many as there are.
void NativeExecutionConsumer::settle_stretch(Stretch& stretch) {
    auto& engine = stretch.engine;
    stand_inside(nullptr);
    if (stretch.owes != stretch.bare) leave_rest_behind(stretch, stretch.bare);
    if (stretch.owes == stretch.at) return;
    const int last = stretch.at - 1;
    // Is that the bar that was walked up to one of its prices?
    const auto walked = [&](int i) { return stretch.over && i == stretch.owes; };
    // The limits of a run look at each opening and at each close and keep the highest equity.
    // It lies at the lowest of these prices or at the highest one.
    std::array<double, 2> looked_at{std::numeric_limits<double>::infinity(),
                                    -std::numeric_limits<double>::infinity()};
    if (risk_limits())
        for (int i = stretch.owes; i <= last; ++i) {
            const Bar& bar = stretch.bars[i];
            const auto [low, high] = std::minmax(walked(i) ? bar.close : bar.open, bar.close);
            looked_at = {std::min(looked_at[0], low), std::max(looked_at[1], high)};
        }
    const auto write = [&] {
        pass_quiet_bars(engine, stretch.bars[last], static_cast<std::uint64_t>(stretch.at - stretch.owes),
                        stretch.low, stretch.high, stretch.over);
        if (risk_limits())
            for (const double price : looked_at) (void)orders_->look_at_limits(price);
        // What was sent before their calculations has rested there.
        orders_->start(stretch.bars[last].close);
        if (records_points()) keep_report_digest(engine);
        retire_journal();
        leave_quiet_bars(stretch, stretch.at);
    };
#ifdef NDEBUG
    write();
#else
    const AbortHeldBack abort(engine.abort_requested_);
    const auto peak = limits().state().peak;
    stretch.prove([&] {
        const WalkScope way(*this, Walk::Again);
        for (int i = stretch.owes; i <= last && !failed(); ++i) {
            --engine.diag_script_bars_processed_;
            --engine.diag_input_bars_processed_;
            if (!walked(i)) {
                consume_confirmed_input(engine, stretch.bars[i], i, false);
                continue;
            }
            // This one is accepted already.
            seal_script(engine, NativeCompletionKind::Confirmed);
            make_new(script_);
            (void)count_input(engine, stretch.bars[i], i, false);
            processing_input_ = false;
        }
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (int i = stretch.owes; i <= last; ++i) {
            const Bar& bar = stretch.bars[i];
            const bool high_first = path_uses_high_first(bar, spec_ptr()->path_order);
            const std::array way{high_first ? bar.high : bar.low, high_first ? bar.low : bar.high, bar.close};
            for (std::size_t j = walked(i) ? stretch.over - 1 : 0; j != way.size(); ++j) {
                low = std::min(low, way[j]);
                high = std::max(high, way[j]);
            }
        }
        assert((engine.pyramid_entries_.empty() || (stretch.low == low && stretch.high == high))
               && "the prices are those of other bars");
        if (!risk_limits() || failed()) return;
        double best = peak.value();
        if (limits().at_points(order_machine::Limits::Kind::Drawdown))
            for (const double price : looked_at) best = std::max(best, orders_->equity(price));
        assert(limits().state().peak == best && "a limit saw another equity in one go than bar by bar");
    }, write);
#endif
    stretch.owes = stretch.bare = stretch.at;
    stretch.over = 0;
}

void NativeExecutionConsumer::stand_at_call(Stretch& stretch) {
    auto& engine = stretch.engine;
    const Bar& bar = stretch.bars[stretch.at];
    const auto over = stretch.over;
    const AbortHeldBack abort(engine.abort_requested_);
    const auto walk = [&](Walk way) {
        const WalkScope scope(*this, way);
        if (over) seal_script(engine, NativeCompletionKind::Confirmed); // it is accepted already
        else consume_confirmed_input(engine, bar, stretch.at, false);
    };
    const auto write = [&] {
        pass_quiet_bars(engine, bar, 1, over ? stretch.low : bar.low, over ? stretch.high : bar.high, over);
        if (risk_limits() && !over) (void)orders_->look_at_limits(bar.open);
        open_calculation(callback_context_.coordinate, bar.close);
    };
    if (stretch.opens) walk(Walk::ToOpening);
#ifdef NDEBUG
    else write();
#else
    else stretch.prove([&] { walk(Walk::ToCall); }, write);
#endif
    if (failed()) return;
    assert(same_context(callback_context_, stretch.called().decision)
           && "the program was shown another context than on the ordinary way");
    stretch.take_input(bar.timestamp, bar.timestamp + stretch.ahead.length);
}

[[gnu::always_inline]] inline bool NativeExecutionConsumer::lets_order_by(const Stretch& stretch) const {
    // A program that hears the openings has a call before its closes meet their lots. That takes the
    // whole bar, and so does one that was walked up to one of its prices.
    if (stretch.opening || stretch.walked()) return false;
    // A digest tells such a bar by what is new in it. The first of a stretch is kept whole.
    const auto* digest = requests_.instance_->windows->digest.get();
    return !stretch.recorded || (digest && digest->driver.in_stretch);
}

void NativeExecutionConsumer::stand_for_order(Stretch& stretch) {
    auto& engine = stretch.engine;
    const Bar& bar = stretch.bars[stretch.at];
    const auto write = [&] {
        take_numbers(bar, 1, 0);
        pass_prices(engine, bar.close, Stretch::kQuietPrices, bar.low, bar.high);
        if (risk_limits()) (void)orders_->look_at_limits(bar.open);
        open_calculation(callback_context_.coordinate, bar.close);
    };
    stand_inside(nullptr);
#ifndef NDEBUG
    const AbortHeldBack abort(engine.abort_requested_);
    const int owes = stretch.owes;
    stretch.prove([&] {
        if (owes != stretch.at) leave_rest_behind(stretch, stretch.at);
        stretch.owes = owes;
        const WalkScope scope(*this, Walk::ToCall);
        consume_confirmed_input(engine, bar, stretch.at, false);
    }, [&] {
        write();
        stand_rest(stretch);
    }, true);
    if (failed()) return;
#endif
    write();
    assert(same_context(callback_context_, stretch.context)
           && "the program was shown another context than on the ordinary way");
    stand_inside(&stretch.point);
    stretch.sent = true;
}

bool NativeExecutionConsumer::stands_for_order() const noexcept { return stretch_ && stretch_->sent; }

void NativeExecutionConsumer::stand_rest(Stretch& stretch) {
    const auto before = static_cast<std::uint64_t>(stretch.at - stretch.owes);
    take_rest(stretch.bars[stretch.at], before + 1, 0);
    if (!before) return;
    const Bar& last = stretch.bars[stretch.at - 1];
    count_selected_input(last, before);
    count_selected_script(last, last.timestamp, before);
}

void NativeExecutionConsumer::stand_behind_order(Stretch& stretch) {
    const auto open = stretch.bars[stretch.at].timestamp;
    called_ = nullptr;
    stand_rest(stretch);
    stretch.take_input(open, open + stretch.ahead.length);
    stretch.owes = stretch.at;
    stretch.asked = true;
    stretch.sent = false;
}

void NativeExecutionConsumer::end_orders(Stretch& stretch) {
    auto& engine = stretch.engine;
    const int behind = stretch.at + 1;
    const auto end = [&] {
        // As finish_callback leaves it where nothing has traded.
        current_frame_.reset();
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        // The limits of the run look at the close behind the call. None of them is reached there.
        if (risk_limits()) (void)orders_->look_at_limits(stretch.bars[stretch.at].close);
        if (stretch.recorded) {
            // Of the bar the digest reads its context, which stands, and its prices.
            script_.agg = stretch.bars[stretch.at];
            keep_report_digest(engine);
        }
        retire_journal();
    };
#ifndef NDEBUG
    const AbortHeldBack abort(engine.abort_requested_);
    const int owes = stretch.owes;
    stretch.prove([&] {
        const WalkScope way(*this, Walk::Again);
        stand_rest(stretch);
        stretch.sent = false;
        --engine.diag_script_bars_processed_;
        --engine.diag_input_bars_processed_;
        end_standing_call(stretch);
        end_standing_bar(stretch);
        --stretch.at;
        stretch.sent = true;
    }, [&] {
        end();
        if (stretch.sent) leave_rest_behind(stretch, behind);
        else leave_quiet_bars(stretch, behind);
    }, true);
    stretch.owes = owes;
    stretch.asked = false;
    stretch.sent = true;
    stretch.drop_input();
#endif
    end();
    if (stretch.sent) {
        order_action::count_work(&order_action::TradeWork::order_bars);
    } else { // a digest that couldn't wait has taken the whole bar
        leave_quiet_bars(stretch, behind);
        stretch.drop_input();
        stretch.owes = behind;
    }
    stretch.asked = stretch.sent = false;
    stretch.bare = behind;
    stretch.low = std::numeric_limits<double>::infinity();
    stretch.high = -stretch.low;
    stand_inside(&stretch.point);
}

void NativeExecutionConsumer::settle_for_question(bool order) noexcept {
    auto& stretch = *stretch_;
    auto& engine = stretch.engine;
    const bool by = order && lets_order_by(stretch);
    stretch.asked = !by;
#ifndef NDEBUG
    const auto told = stretch.told();
#endif
    // A calculation under way (CalculationBody) goes on at the point of the driver's own frame.
    const bool calculates = std::exchange(published_point_, nullptr) != nullptr;
    const auto pay = [&] {
        try {
            if (stretch.sent) return stand_behind_order(stretch);
            // For an order the bars before can go on owing if each of them had one as well.
            if (!by || stretch.bare != stretch.at) settle_stretch(stretch);
            if (failed()) return;
            if (by) stand_for_order(stretch);
            else stand_at_call(stretch);
        } catch (const std::exception& e) {
            fail_from_exception(engine, NativeFailureOperation::Input, e);
        } catch (...) {
            fail_unclassified(engine, NativeFailureOperation::Input);
        }
    };
    // The program is in the middle of its call. What it wrote into these two stays. Only the bars
    // before this one and the way to an opening write into them, and the comparison in Debug.
#ifdef NDEBUG
    const bool rewritten = (by ? stretch.bare : stretch.owes) != stretch.at || stretch.opens;
#else
    const bool rewritten = true;
#endif
    if (rewritten) {
        const Bar shown = engine.current_bar_;
        const int index = engine.bar_index_;
        pay();
        engine.current_bar_ = shown;
        engine.bar_index_ = index;
    } else {
        pay();
    }
    if (calculates && current_frame_) published_point_ = &current_frame_->point;
    if (stretch.sent) watch_ = Watch::Rest;
    else stretch.asked = true;
    assert((failed() || stretch.told() == told)
           && "a reader was told something else in quiet bars than on the ordinary way");
}

void NativeExecutionConsumer::end_standing_call(Stretch& stretch) {
    auto& engine = stretch.engine;
    const Bar& bar = stretch.bars[stretch.at];
    const auto& at = stretch.call();
    end_calculation(engine, bar, at, at.open_ms);
    if (!failed() && orders_->closes_wait())
        look_behind_calculation(engine, closing_round(at, bar.close, at.effective_time_ms, at.effective_time_ms));
}

void NativeExecutionConsumer::end_standing_bar(Stretch& stretch) {
    if (!failed()) {
        record_script_report_point(stretch.engine, stretch.call().open_ms);
        retire_journal();
    }
    close_bucket();
    leave_standing_bar(stretch);
}

void NativeExecutionConsumer::go_on_from_opening(Stretch& stretch) {
    if (stretch.accepted) {
        const WalkScope way(*this, Walk::FromOpening);
        seal_script(stretch.engine, NativeCompletionKind::Confirmed);
    } else {
        close_bucket();
    }
    leave_standing_bar(stretch);
}

void NativeExecutionConsumer::leave_standing_bar(Stretch& stretch) {
    if (!failed()) {
        make_new(script_);
        (void)count_input(stretch.engine, stretch.bars[stretch.at], stretch.at, false);
    }
    processing_input_ = false;
    accepted_input_ = nullptr;
    ++stretch.at;
}

void NativeExecutionConsumer::join_series(NativeStrategyHost& engine, const Bar& bar) {
    for (const auto& series : subscriptions_)
        join_bucket(engine.security_eval_states_[static_cast<std::size_t>(series.sec_id)], bar);
}

bool NativeExecutionConsumer::walk_bar(Stretch& stretch) {
    auto& engine = stretch.engine;
    const Bar& bar = stretch.bars[stretch.at];
    const auto length = stretch.ahead.length;
    note_stop(engine, stretch.at);
    join_series(engine, bar);
    take_in(bar, bar.timestamp, bar.timestamp + length, next_script_index_, stretch.at);
    stretch.take_input(bar.timestamp, bar.timestamp + length);
    bool rest;
    {
        const WalkScope way(*this, Walk::ToRest);
        seal_script(engine, NativeCompletionKind::Confirmed);
        rest = walk_ == Walk::ToRest;
    }
    if (rest && !failed()) {
        // What its prices so far have shown to others is over. The rest counts from the bar before.
        clear_partial();
        callback_context_ = stretch.context;
        stretch.drop_input();
        stretch.number();
        return true;
    }
    if (rest) close_bucket();
    stretch.go_on(bar, length);
    leave_standing_bar(stretch);
    return false;
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::pass_bars(Stretch& stretch) {
    auto& engine = stretch.engine;
    auto& context = stretch.context;
    const auto& band = stretch.band;
    const Bar* const bars = stretch.bars;
    const auto length = stretch.ahead.length;
    int last = stretch.ahead.last;
    const bool joins = !subscriptions_.empty();
    // A program can read a lot without a question to the run. So the lots have seen a bar's
    // prices before its call.
    auto& lots = engine.pyramid_entries_;
    const bool held = !lots.empty(), looks = held && !engine.lot_excursion_hook_;
    const bool is_long = engine.position_side_ == PositionSide::LONG;
    const auto step = looks ? engine.mark_step() : detail::MarkStep{};
    // Somebody needs what the bar under way finds on the ordinary way.
    const auto end_call = [&] {
        if (!stretch.asked) settle_for_question(false);
        if (stretch.accepted) end_standing_call(stretch);
    };
    const auto threw = [&](const std::exception* error) {
        watch_ = Watch::None;
        if (!stretch.asked) settle_for_question(false);
        if (stretch.opens) opening_threw(engine, stretch.call().ordinal, error);
        else call_threw(engine, stretch.call().ordinal, error);
        end_standing_bar(stretch);
    };
    bool called = false; // the program has had the bar under way
    try {
        const HostCallScope call(*this, &engine.bar_index_);
        stand_inside(&stretch.point);
        // So many of the next points of the curve are a row each and nothing else. No order
        // fills and the rate stays, so one mark of the book does for them all. The first bar
        // makes it at its end: a program that trades at every bar never gets there.
        std::size_t rows = 0;
        std::optional<NativeStrategyHost::ClosingMark> mark;
        while (stretch.at < last) {
            const Bar& bar = bars[stretch.at];
            const auto close = bar.timestamp + length, behind = bars[stretch.at + 1].timestamp;
            // Mostly the bar behind opens as this one closes. If it opens later, no other
            // follows this one.
            if (behind != close) {
                if (behind < close) break;
                if (length) last = stretch.at + 1;
            }
            // The first is quiet or was walked, whatever the band says of it. So is the next one
            // behind orders.
            if (behind > stretch.ahead.until
                || (!band.holds(bar.low, bar.high) && stretch.at != stretch.bare)) break;
            stretch.go_on(bar, length);
            // The program's higher bars have had an input before any of its calls. They owe nothing.
            if (joins && !stretch.walked()) join_series(engine, bar);
            // A run that folds its metrics has no such rows.
            if (!rows) note_stop(engine, stretch.at);
            if (stretch.opening) stretch.go_on_opening(bar, length);
            // Of a bar that was walked up to one of its prices the opening is over.
            if (stretch.opening && !stretch.walked()) {
                const Bar view = stretch.open_only
                    ? Bar{bar.open, bar.open, bar.open, bar.open, 0.0, bar.timestamp} : bar;
                engine.current_bar_ = view;
                engine.current_bar_.timestamp = stretch.opening->decision.coordinate.effective_time_ms;
                engine.bar_index_ = context.coordinate.interval_index - 1; // the last one done
                callback_phase_ = CallbackPhase::PreOpen;
                stretch.opens = true;
                called_ = &*stretch.opening;
                watch_ = Watch::Owed;
                try {
                    engine.on_native_bar_open(view, stretch.opening->decision);
                } catch (const std::exception& e) {
                    return threw(&e);
                } catch (...) {
                    return threw(nullptr);
                }
                watch_ = Watch::None;
                if (stretch.asked || engine.abort_requested_.load(std::memory_order_relaxed)) break;
                stretch.opens = false;
                called_ = &stretch.point;
                callback_phase_ = CallbackPhase::Bar;
            }
            if (looks) {
                // Of a bar that was walked up to one of its prices only the rest.
                const double low = stretch.walked() ? stretch.low : bar.low;
                const double high = stretch.walked() ? stretch.high : bar.high;
                if (!lots.has_seen(low, high)) lots.look_ahead(low, high, step, is_long);
            }
            engine.current_bar_ = bar;
            engine.current_bar_.timestamp = context.coordinate.effective_time_ms;
            engine.bar_index_ = context.coordinate.interval_index;
            watch_ = Watch::Owed;
            try {
                engine.on_native_recalculate(bar, context, NativeCalculationReason::BarClose, nullptr);
            } catch (const std::exception& e) {
                return threw(&e);
            } catch (...) {
                return threw(nullptr);
            }
            watch_ = Watch::None;
            called = true;
            // An abort asked for inside the call belongs to it. So does an order that ended the run,
            // or one for which others had to leave the memory.
            if (stretch.asked || engine.abort_requested_.load(std::memory_order_relaxed)
                || (stretch.sent && (failed() || requests_.spilled_count() != 0))) break;
            // A table of rates goes by the bar's time, and the program can have changed that.
            const bool in_time = engine.current_bar_.timestamp == close;
            if (rows && in_time) {
                --rows;
                engine.add_equity_row_at(context.script_bar_open_ms, engine.current_bar_.close, *mark);
            } else {
                if (!stretch.marked) {
                    rows = stretch.recorded ? engine.equity_rows_left(true) : 0;
                    const bool stands = in_time && (rows || !stretch.recorded);
                    if (stands && !mark)
                        mark = engine.closing_mark(report_entry_fee_when_paid_,
                            engine.account_currency_fx_at(fx_time(callback_context_.coordinate)));
                    if (stands && rows) {
                        --rows;
                        engine.add_equity_row_at(context.script_bar_open_ms, engine.current_bar_.close, *mark);
                    } else {
                        const auto value = stands ? mark->at(engine.current_bar_.close) : engine.closing_value();
                        if (stretch.recorded) {
                            record_report_point(engine, context.script_bar_open_ms, value);
                            rows = mark ? engine.equity_rows_left(true) : 0;
                        } else {
                            engine.fold_closing_equity(value.equity);
                            seal_own_rows(engine);
                        }
                    }
                }
            }
            if (held && !stretch.walked()) {
                stretch.low = std::min(stretch.low, bar.low);
                stretch.high = std::max(stretch.high, bar.high);
            }
            // Whatever traded on the way of the first, and closes that have met their lots at an
            // opening, left rows in the journal. They go with the end of that bar: a later one can
            // be asked how many are kept.
            if (stretch.sent) end_orders(stretch);
            else if (stretch.at == stretch.bare) retire_journal();
            ++engine.diag_script_bars_processed_;
            ++engine.diag_input_bars_processed_;
            called = false;
            ++stretch.at;
            if (run_sigterm_requested()) break;
            // The band was that of the orders before. With those of now the next bar is asked for by
            // itself, and it takes the numbers behind theirs.
            if (stretch.at == stretch.bare) {
                const auto next = follows(engine, stretch.ahead, stretch.at, stretch.band);
                if (next != NextBar::GoesBy) {
                    stretch.next = next;
                    break;
                }
                context.coordinate.ordinal = next_timeline_ordinal_ - 1;
            }
        }
    } catch (...) {
        // There was no room for the curve's point.
        if (called) end_call();
        else settle_stretch(stretch);
        throw;
    }
    if (stretch.opens) {
        if (!stretch.asked) settle_for_question(false);
        return go_on_from_opening(stretch);
    }
    if (called) {
        end_call();
        return end_standing_bar(stretch);
    }
    [[maybe_unused]] const bool owed = stretch.owes != stretch.at;
    settle_stretch(stretch);
    assert(!owed || failed() || same_context(callback_context_, stretch.context));
}

bool NativeExecutionConsumer::pass_stretch(NativeStrategyHost& engine, const Bar* bars, int n, int& i) {
    const auto length = clock_.script.length_ms;
    if (length <= 0 && !uses_raw_label_partition()) return true;
    const auto last_open = callback_context_.coordinate.open_ms;
    auto until = clock_.traded_until_ms - 1;
    if (length) until = std::min({until, clock_.input.through_ms, clock_.script.through_ms});
    // What a run may lose on a day counts from the day's first opening.
    if (risk_limits()) until = std::min(until, std::max(limits().until(), last_open) - 1);
    // A bar has closed before the one behind it opens. Until then the last bar's rate has to stay.
    if (!engine.account_currency_fx_timestamps_.empty())
        until = std::min(until, engine.account_currency_fx_until(fx_time(callback_context_.coordinate)) - 1);
    // A selected window opens and closes ahead of a bar, and the run looks at its equity there.
    if (selected_epoch_.admitted_selected) {
        const auto& window = selected_epoch_.admitted_window;
        for (const std::int64_t edge : {window.start_ms, window.end_ms})
            if (last_open < edge) until = std::min(until, edge - 1);
    }
    // An input that completes or opens a higher bar goes the ordinary way. How many before it only
    // join theirs is known since the last of these.
    int last = n - 1;
    if (!subscriptions_.empty()) {
        if (!keeps_merge_ranges(engine)) return true;
        for (const auto& series : subscriptions_) {
            const auto& range = series.merges;
            if (range.until <= last_open) return true;
            until = std::min(until, range.until - 1);
            const auto& state = engine.security_eval_states_[static_cast<std::size_t>(series.sec_id)];
            last = static_cast<int>(std::min<std::int64_t>(
                last, std::int64_t{i} + range.below - 1 - state.aggregator.merged_bars()));
        }
    }
    const Ahead ahead{bars, last, length, until};
    QuietBand band;
    auto next = next_bar(engine, ahead, i, band);
    if (next == NextBar::Ends || failed()) return !failed();
    Stretch stretch(*this, engine, ahead, i, band);
    Stretch::between_others(stretch.context);
    // A bar in which the program asked ends like every other, and so does one that was walked.
    // The next ones go by again if what happened there lets them.
    do {
        i = stretch.at;
        stretch.begin();
        if (next == NextBar::GoesBy || walk_bar(stretch)) pass_bars(stretch);
        if (stretch.at == i || failed() || run_sigterm_requested()
            || engine.abort_requested_.load(std::memory_order_relaxed)) break;
        next = stretch.next ? *stretch.next : next_bar(engine, ahead, stretch.at, stretch.band);
    } while (next != NextBar::Ends && !failed());
    i = stretch.at;
    return !failed();
}

int NativeExecutionConsumer::lengthen_bar(NativeStrategyHost& engine, const Bar* bars, int last, int i) {
    auto& input = clock_.input;
    auto& script = clock_.script;
    const auto length = input.length_ms;
    if (length <= 0 || !script_.has_data || hears_input()
        || engine.runtime_contexts().history_enabled()) return i;
    auto open = last_accepted_input_->open_ms + length;
    if (!input.holds(open) || !script.holds(open) || script.at(open).open_ms != script_.key) return i;
    // The one behind it still opens in this part of the day, and it doesn't end the bar.
    const auto until = std::min({input.through_ms, script.through_ms,
                                 script_.interval.next_period_open_ms - length - 1}) - length;
    const int first = i;
    auto& bar = script_.agg;
    double high = bar.high, low = bar.low, volume = bar.volume;
    for (; i < last && open <= until && bars[i].timestamp == open
           && bars[i + 1].timestamp == open + length; ++i) {
        high = std::max(high, bars[i].high);
        low = std::min(low, bars[i].low);
        volume += bars[i].volume;
        open += length;
    }
    bar.high = high;
    bar.low = low;
    bar.volume = volume;
    engine.diag_input_bars_processed_ += i - first;
    order_action::count_work(&order_action::TradeWork::inputs, static_cast<std::uint64_t>(i - first));
    return i;
}

void NativeExecutionConsumer::pump_batch(NativeStrategyHost& engine, const Bar* bars, int n) {
    // All synchronous batch entries keep this scope until every callback and
    // replay reader unwinds. Stream warmup uses the live store instead: its
    // caller's borrowed warmup array may disappear at stream_begin's exit.
    if (engine.runtime_contexts().history_enabled()) {
        if (run_is_stream_)
            engine.runtime_contexts().begin_live();
    }
    // Every script bar this pump seals reads the bars around it off this
    // array (present_session_day); the view ends with the call.
    struct PumpView {
        NativeExecutionConsumer& consumer;
        PumpView(NativeExecutionConsumer& owner, const Bar* input, int count) : consumer(owner) {
            consumer.pump_bars_ = input;
            consumer.pump_n_ = count;
            consumer.pumped_last_index_ = -1;
            consumer.subscription_input_bars_ = input;
            consumer.subscription_input_n_ = count;
        }
        // The last script bar of a warmup stays known: a stream goes on behind it.
        ~PumpView() {
            consumer.pump_bars_ = nullptr;
            consumer.pump_n_ = 0;
            consumer.subscription_input_bars_ = nullptr;
            consumer.subscription_input_n_ = 0;
        }
    } view(*this, bars, n);
    // A batch knows its length, so the two logs it appends to -- the driver
    // log and the command history -- are sized for it instead of regrown by
    // doubling, where every regrowth moves the whole log into a freshly
    // faulted block and unmaps the old one. Capacity is not observable: no
    // hash, readback or event reads it. A reservation the allocator refuses
    // leaves the log growing as it always did.
    //
    // The driver log is reserved exactly, up front, where its length is a
    // fact of the spec: one script bar per input (a Passthrough pairing) and
    // a fixed number of points per script bar -- the four modeled waypoints
    // or a synthesized path's samples, and the after-calculation close --
    // with a small allowance for current executions. Any other driver log (a
    // lower feed, volume-weighted samples, an aggregated script timeframe)
    // and every command history, whose length the host's commands decide, is
    // sized at doubling checkpoints from the rate this batch has shown so
    // far: to its projected end and an eighth, but never beyond
    // kPresizeFactor times what the log already holds, so a burst early in a
    // run cannot reserve address space in proportion to the rest of the
    // batch.
    constexpr std::size_t kPresizeFactor = 16;
    const std::size_t total = n > 0 ? static_cast<std::size_t>(n) : 0;
    const std::size_t driver_base = driver_log_.size();
    const std::size_t history_base = requests_.history().size();
    const auto hint = [](auto&& reserve) {
        try {
            reserve();
        } catch (const std::bad_alloc&) {
        }
    };
    if (const auto* spec = spec_ptr(); spec && total > 0
        && pairing_.pairing == native_calendar::TimeframePairing::Passthrough) {
        std::size_t per_bar = 0;
        if (spec->intrabar.is_none()) {
            per_bar = 4;
        } else if (const auto* synthesized = spec->intrabar.synthesized_path();
                   synthesized && !synthesized->volume_weighted) {
            per_bar = static_cast<std::size_t>(synthesized->samples);
        }
        if (per_bar != 0) {
            if (spec->close_execution == NativeCloseExecution::AfterCalculation) ++per_bar;
            const std::size_t points = per_bar * total;
            hint([&] {
                reserve_driver_log(std::min(driver_base + points + points / 64 + 16,
                                            driver_log_.max_size()));
            });
        }
    }
    // The capacity to give a log after `consumed` inputs, or 0 to leave it.
    const auto presize = [total](std::size_t base, std::size_t size, std::size_t capacity,
                                 std::size_t consumed, std::size_t max_size) -> std::size_t {
        if (size <= base || size > max_size / (2 * kPresizeFactor)) return 0;
        const std::size_t grown = size - base;
        if (grown > std::numeric_limits<std::size_t>::max() / total) return 0;
        const std::size_t projected = size + grown * (total - consumed) / consumed;
        if (projected <= capacity) return 0;
        const std::size_t wanted = std::min(projected + projected / 8, max_size);
        const std::size_t bound = size * kPresizeFactor;
        if (wanted <= bound) return wanted;
        // At the bound, grow only once the log could not absorb another
        // window like the one it has just recorded.
        return size + grown > capacity ? bound : 0;
    };
    std::size_t checkpoint = 64;
    // At each doubling checkpoint of the inputs consumed, size both logs for
    // the rest of the batch at the rate it has shown so far.
    const auto presize_logs = [&](std::size_t consumed_inputs) {
        if (consumed_inputs != checkpoint || checkpoint >= total) return;
        const std::size_t consumed = checkpoint;
        checkpoint *= 2;
        if (const std::size_t points = presize(driver_base, driver_log_.size(),
                                               driver_log_.capacity(), consumed,
                                               driver_log_.max_size())) {
            hint([&] { reserve_driver_log(points); });
        }
        // v19-B: under Window the journal is a window, whose length says
        // nothing about the batch's; only a retained journal is presized.
        if (retention() == NativeEventRetention::Window) return;
        const auto& history = requests_.history();
        if (const std::size_t events = presize(history_base, history.size(),
                                               history.capacity(), consumed,
                                               history.max_size())) {
            hint([&] { requests_.reserve(events); });
        }
    };
    // The pump compares the projected fields before its first input and after
    // its last (v19, lane V19-C). Every boundary in between -- each input's own
    // checks, and every callback and policy hook the inputs drive -- re-reads
    // only the abort flag, the one thing another thread may set; a host that
    // writes a projected field inside the pump fails at its end.
    if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return;
    {
        PumpScope pump(*this);
        // Merge complete chart bars into the walk without inventing input
        // prices for subscriptions, or letting a later input reach them first.
        const auto& chart_only = active_bar_views_.chart_only;
        auto next_chart = chart_only.begin();
        // How the run was set up says once whether its bars can go by at all.
        const bool lets_by = lets_bars_by(engine);
        // So does it whether anybody but the script's bar is told of an input.
        const bool lengthens = !run_is_stream_ && aggregates_input() && !selected_epoch_.admitted_selected
            && chart_only.empty() && subscriptions_.empty() && engine.security_eval_states_.empty();
        // Behind an input both flags are read, and nothing runs before the next.
        bool flags_read = false;
        for (int i = 0; i < n || next_chart != chart_only.end();) {
            // Between inputs, even a pending aggregate is at a stable boundary:
            // its previous input has finished and no callback is in flight.
            if (!flags_read) {
                if (!check_sigterm_abort(engine, true)) return;
                if (i != 0 && !check_abort(engine, NativeFailureOperation::Input)) return;
            }
            flags_read = false;
            if (next_chart != chart_only.end() && (i == n || next_chart->timestamp < bars[i].timestamp)) {
                const Bar& bar = *next_chart++;
                if (!seal_stale_script(engine, bar.timestamp)) return;
                active_bar_views_.lower_segment = {nullptr, 0};
                auto span = script_interval_at(bar.timestamp).value_or(timestamp_partition(bar.timestamp));
                span.open_ms = bar.timestamp;
                auto base = coordinate_from(span, next_script_index_, -1, bar.timestamp,
                    NativePriceProvenance::Confirmed, NativePathPhase::None);
                base.completion = NativeCompletionKind::Confirmed;
                last_price_ = bar.close;
                has_last_price_ = true;
                select_equity_window(engine, bar.timestamp);
                deliver_confirmed_script(engine, bar, base);
                if (failed()) return;
                ++next_script_index_;
                continue;
            }
            note_stop(engine, i);
            if (!consume_confirmed_input(engine, bars[i], i, i + 1 == n)) {
                if (!failed()) {
                    fail(engine, NativeFailure{NativeFailureCode::Preflight,
                                               NativeFailureOperation::Input});
                }
                return;
            }
            // Q7 bar boundary: consume_confirmed_input has returned with
            // processing_input_ false, cursors/counts advanced, and the whole
            // work this input drove (path, callbacks, close match, report point
            // and journal retirement) finished. A pending aggregate is valid
            // continuation state, with none of its callbacks in flight.
            if (!check_sigterm_abort(engine, true)) return;
            if (!check_abort(engine, NativeFailureOperation::Input)) return;
            flags_read = true;
            ++i;
            presize_logs(static_cast<std::size_t>(i));
            // Both logs are sized at the checkpoint, so it isn't passed here.
            if (lengthens) i = lengthen_bar(engine, bars, static_cast<int>(std::min(total, checkpoint)) - 1, i);
            if (lets_by && passed_plain_ && !watched(engine)) {
                if (!pass_stretch(engine, bars, n, i)) return;
                if (!check_sigterm_abort(engine, true)) return;
                if (!check_abort(engine, NativeFailureOperation::Input)) return;
            }
        }
        // stream_begin uses this pump for Warmup too. Its pending bucket must
        // carry into Realtime; only a complete batch ends its input here.
        // A bucket whose trading is over by its last input has nothing to wait for.
        const auto* running = std::get_if<NativeRunning>(&state_);
        if (running && running->phase == NativeRunPhase::Warmup && last_accepted_input_
            && !end_traded_bar(engine, last_accepted_input_->next_period_open_ms,
                               NativeCompletionKind::LazyComplete)) return;
        const bool session_closed = final_script_session_closed();
        if (running && running->phase == NativeRunPhase::Batch
            && (session_closed
                || (batch_script_tail_ && script_.has_data && !script_.sealed))) {
            // A host-requested input horizon does not confirm the period's
            // calendar close. Use the same available-input seal as a later
            // interval, without advancing any requested-series aggregator.
            seal_script(engine, session_closed ? NativeCompletionKind::Confirmed
                                               : NativeCompletionKind::LazyComplete);
            if (failed()) return;
            script_ = ScriptBucket{};
        }
        // The accepted pre-roll horizon of a selected batch: with no later
        // input to seal it, the last pending pre-T bucket is completed now,
        // before the terminal capture, once the natural final seal above has
        // had its say. An incomplete window bucket stays unsealed.
        if (running && running->phase == NativeRunPhase::Batch
            && selected_epoch_.admitted_selected
            && !complete_selected_preroll_horizon(engine)) {
            return;
        }
    }
    // The final natural/session seal has also returned. Any unfinished bucket
    // has consumed all supplied inputs and would not calculate in this batch.
    if (!check_sigterm_abort(engine, true)) return;
    if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return;
    settle_report_digest();
}
void NativeExecutionConsumer::run_simple(NativeStrategyHost& engine, const Bar* bars, int n) {
    const NativeStrategyHost::ReportSinkCallScope sink_call(engine);
    const EntryExitGuard exit_scope(*this, engine, false);
    std::optional<RuntimeBatchLease> runtime_lease;
    if (refuse_dispatch_reentry()) return;
    const NativeStrategyHost::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    if (!mint_attempt(engine, exit_scope.nested())) return;
    NativeBeginArgs args{bars, n, {}, {}, false, 4,
        MagnifierDistribution::ENDPOINTS, engine.magnifier_volume_weighted_, 2};
    args.simple_run = args.bar_magnifier_not_given = true;
    if (!prepare_public_begin(engine, args)) return;
    if (!admit_public_begin(engine, "native run requires configure_native before each run")) return;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!preflight_bars(engine, bars, n, false) || !preflight_intrabar_path(engine)) return;
        const int64_t initial = n > 0 ? bars[0].timestamp
                                      : std::numeric_limits<int64_t>::min();
        if (!begin_ready(engine, NativeRunPhase::Batch, initial)) return;
        n = batch_inputs(n);
        if (engine.runtime_contexts().history_enabled()) {
            runtime_lease.emplace(bars, static_cast<std::size_t>(n));
            engine.runtime_contexts().bind_batch(*runtime_lease);
        }
        pump_batch(engine, bars, n);
        if (failed()) return;
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) return;
        leave_running();
        state_ = NativeCompleted{std::move(running->spec),
                                 NativeCompletion::BatchComplete};
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
    }
}
void NativeExecutionConsumer::run_tf(NativeStrategyHost& engine,
                                     const Bar* input_bars, int n_input,
                                     const std::string& input_tf,
                                     const std::string& script_tf,
                                     int bar_magnifier, int magnifier_samples,
                                     MagnifierDistribution magnifier_dist) {
    const NativeStrategyHost::ReportSinkCallScope sink_call(engine);
    const EntryExitGuard exit_scope(*this, engine, false);
    std::optional<RuntimeBatchLease> runtime_lease;
    if (refuse_dispatch_reentry()) return;
    const NativeStrategyHost::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    if (!mint_attempt(engine, exit_scope.nested())) return;
    NativeBeginArgs args{input_bars, n_input, input_tf, script_tf, bar_magnifier > 0,
        magnifier_samples, magnifier_dist, engine.magnifier_volume_weighted_, 2};
    args.bar_magnifier_not_given = bar_magnifier < 0;
    if (!prepare_public_begin(engine, args)) return;
    if (!admit_public_begin(engine, "native run requires configure_native before each run")) return;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!timeframe_args_ok(input_tf, script_tf)) {
            present_refusal(engine, "native timeframe arguments must be empty or match the spec",
                            RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return;
        }
        const auto* configured = spec_ptr();
        if ((args.bar_magnifier || magnifier_samples != 4 || magnifier_dist != MagnifierDistribution::ENDPOINTS)
            && (!configured || configured->intrabar.is_none())) {
            present_refusal(engine, "native magnifier arguments require an intrabar path",
                            RunFailureCode::run_options_rejected, {{"option", "magnifier"}});
            return;
        }
        if (!preflight_bars(engine, input_bars, n_input, false)
            || !preflight_intrabar_path(engine)) return;
        const int64_t initial = n_input > 0 ? input_bars[0].timestamp
                                            : std::numeric_limits<int64_t>::min();
        if (!begin_ready(engine, NativeRunPhase::Batch, initial)) return;
        n_input = batch_inputs(n_input);
        if (engine.runtime_contexts().history_enabled()) {
            runtime_lease.emplace(input_bars, static_cast<std::size_t>(n_input));
            engine.runtime_contexts().bind_batch(*runtime_lease);
        }
        pump_batch(engine, input_bars, n_input);
        if (failed()) return;
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) return;
        leave_running();
        state_ = NativeCompleted{std::move(running->spec),
                                 NativeCompletion::BatchComplete};
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
    }
}
void NativeExecutionConsumer::run_rich(NativeStrategyHost& engine,
                                       const Bar* input_bars, int n_input,
                                       const std::string& input_tf, const std::string& script_tf,
                                       const std::unordered_map<std::string, std::string>& inputs,
                                       const SymInfo& syminfo,
                                       const void* overrides,
                                       int bar_magnifier, int magnifier_samples,
                                       MagnifierDistribution magnifier_dist) {
    const NativeStrategyHost::ReportSinkCallScope sink_call(engine);
    const EntryExitGuard exit_scope(*this, engine, false);
    std::optional<RuntimeBatchLease> runtime_lease;
    if (refuse_dispatch_reentry()) return;
    const NativeStrategyHost::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    if (!mint_attempt(engine, exit_scope.nested())) return;
    NativeBeginArgs args{input_bars, n_input, input_tf, script_tf, bar_magnifier > 0,
        magnifier_samples, magnifier_dist, engine.magnifier_volume_weighted_, 2};
    args.bar_magnifier_not_given = bar_magnifier < 0;
    args.inputs = &inputs;
    args.syminfo = &syminfo;
    args.overrides_opaque = overrides;
    if (!prepare_public_begin(engine, args)) return;
    if (!admit_public_begin(engine, "native run requires configure_native before each run")) return;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!timeframe_args_ok(input_tf, script_tf)) {
            present_refusal(engine, "native timeframe arguments must be empty or match the spec",
                            RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return;
        }
        if (!preflight_bars(engine, input_bars, n_input, false)
            || !preflight_intrabar_path(engine)) return;
        const int64_t initial = n_input > 0 ? input_bars[0].timestamp
                                            : std::numeric_limits<int64_t>::min();
        if (!begin_ready(engine, NativeRunPhase::Batch, initial)) return;
        n_input = batch_inputs(n_input);
        if (engine.runtime_contexts().history_enabled()) {
            runtime_lease.emplace(input_bars, static_cast<std::size_t>(n_input));
            engine.runtime_contexts().bind_batch(*runtime_lease);
        }
        pump_batch(engine, input_bars, n_input);
        if (failed()) return;
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) return;
        leave_running();
        state_ = NativeCompleted{std::move(running->spec),
                                 NativeCompletion::BatchComplete};
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
    }
}
bool NativeExecutionConsumer::stream_begin(NativeStrategyHost& engine,
                                           const Bar* warmup_bars, int n_warmup,
                                           const std::string& input_tf,
                                           const std::string& script_tf) {
    const NativeStrategyHost::ReportSinkCallScope sink_call(engine, true);
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    const NativeStrategyHost::MetricsStreamingAttemptV1 metrics_attempt(engine);
    const AttemptScope attempt(*this);
    // Sink streams are outside v1; refuse before staging or touching the file.
    if (!mint_attempt(engine, exit_scope.nested())) return false;
    if (engine.report_sink_state_.enabled) {
        render(engine, "report sink does not support streaming", RunFailureCode::run_mode_unsupported,
               {{"feature", "stream_report_sink"}});
        return false;
    }
    if (engine.stream_phase_ == NativeStrategyHost::StreamPhase::REALTIME) {
        render(engine, "stream is already realtime");
        return false;
    }
    if (const auto* running = std::get_if<NativeRunning>(&state_);
        running && running->phase == NativeRunPhase::Realtime) {
        render(engine, "stream is already realtime");
        return false;
    }
    // Native hosts that already have a strict staged spec can be rejected
    // before the provider is entered.  Source providers deliberately use the
    // legacy-tolerant policy and perform their equivalent borrowed-array check
    // in prepare_native_begin, where the warmup flag is formed.
    if (!failed()) {
        const auto* staged = spec_ptr();
        if (staged && staged->slot_label_policy == NativeSlotLabelPolicy::Canonical
            && !preflight_bars(engine, warmup_bars, n_warmup, true, true)) {
            return false;
        }
    }
    NativeBeginArgs args{warmup_bars, n_warmup, input_tf, script_tf, false, 4,
        MagnifierDistribution::ENDPOINTS, engine.magnifier_volume_weighted_, 2};
    args.is_stream = true;
    args.warmup_n = n_warmup;
    if (!prepare_public_begin(engine, args)) return false;
    if (!admit_public_begin(engine, "native stream_begin requires Ready")) return false;
    if (active_bar_views_.lower_path) {
        present_refusal(engine, "native lower source cannot begin a stream",
                        RunFailureCode::engine_invariant);
        return false;
    }
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    engine.abort_requested_.store(false, std::memory_order_relaxed);
    try {
        if (!timeframe_args_ok(input_tf, script_tf)) {
            present_refusal(engine, "native timeframe arguments must be empty or match the spec",
                            RunFailureCode::run_options_rejected, {{"option", "timeframes"}});
            return false;
        }
        // FP6: a curve the run itself declared (configure_fx_curve) is the
        // stream's FX epoch -- immutable from Ready to the end of the run and
        // named by the continuation identity, so every realtime conversion
        // reads a rate fixed before the first warmup bar. Mutable setter
        // ingress is not admitted for streaming.
        if (staged_fx_curve_ && staged_ingress_fx_) {
            present_refusal(engine,
                "timestamped account-currency FX is not supported by streaming",
                RunFailureCode::run_mode_unsupported, {{"feature", "stream_account_currency_fx"}});
            return false;
        }
        const auto* spec = spec_ptr();
        // An instrument feed is installed whole at begin and has no realtime
        // ingress, so a live input would read a feed that stopped at the
        // warmup: historical runs only.
        if (spec != nullptr && !spec->instrument_feeds.empty()) {
            present_refusal(engine, "native instrument feeds are not supported by streaming",
                            RunFailureCode::run_mode_unsupported,
                            {{"feature", "stream_instrument_feeds"}});
            return false;
        }
        auto parsed = native_calendar::parse_timeframe(spec->input_tf);
        auto script = native_calendar::parse_timeframe(spec->script_tf);
        if (!parsed || !script) {
            present_refusal(engine, "native stream timeframe parse failed");
            return false;
        }
        if (n_warmup <= 0 || warmup_bars == nullptr) {
            present_refusal(engine, "native stream warmup requires at least one bar",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!preflight_bars(engine, warmup_bars, n_warmup, true)
            || !preflight_intrabar_path(engine)) return false;
        if (!native_feed_accepts_signed_prices(spec->legacy_tolerance)
            && warmup_bars[n_warmup - 1].close <= 0.0) {
            present_refusal(engine, "stream warmup final close must be finite and positive",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!begin_ready(engine, NativeRunPhase::Warmup, warmup_bars[0].timestamp)) return false;
        pump_batch(engine, warmup_bars, n_warmup);
        if (failed()) return false;
        if (auto* running = std::get_if<NativeRunning>(&state_)) {
            running->phase = NativeRunPhase::Realtime;
        }
        engine.stream_phase_ = NativeStrategyHost::StreamPhase::REALTIME;
        stream_marks_ = engine.native_stream_marks();
        engine.stream_observe_actions_ = true;
        engine.stream_order_actions_.clear();
        engine.stream_action_sequence_ = 0;
        // The last confirmed input already supplied the price, even when
        // its script interval is still open.
        return true;
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Stream, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Stream);
        return false;
    }
}

bool NativeExecutionConsumer::admit_stream_bar(NativeStrategyHost& engine) {
    // Each completed stream bar consumes one input index and can finish at
    // most one script bar of its own. Reserve room before dispatching it.
    if (next_interval_index_ < std::numeric_limits<int>::max()) return true;
    present_refusal(engine, "native stream bar count exhausted",
                    RunFailureCode::stream_input_rejected);
    return false;
}

bool NativeExecutionConsumer::stream_push_bar(NativeStrategyHost& engine, const Bar& bar) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        const auto* running = std::get_if<NativeRunning>(&state_);
        if (!running || running->phase != NativeRunPhase::Realtime) {
            present_refusal(engine, "native stream_push_bar requires realtime",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (refuse_mixed_input_mode(engine, InputMode::ConfirmedBars)) return false;
        if (!admit_stream_bar(engine)) return false;
        if (!native_live_bar_structurally_valid(*spec_ptr(), bar)) {
            const auto text = bar_refusal_text("native confirmed bar", next_interval_index_, bar,
                                               "native confirmed bar has invalid OHLCV");
            present_refusal(engine, text.c_str(), RunFailureCode::stream_input_rejected);
            return false;
        }
        if (bar.timestamp < quiet_until()) {
            present_refusal(engine, "native confirmed bar timestamp is out of order or off the input grid",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        {
            // One public input is one pump (V19-C): compared at its two ends.
            PumpScope pump(*this);
            if (!consume_confirmed_input(engine, bar, next_interval_index_, false)) return false;
            select_input_mode(InputMode::ConfirmedBars);
            // A finished bar also tells the time of its own end. A batch completes the chart's
            // bar with its next input, so this one says the same: LazyComplete.
            if (!end_traded_bar(engine, last_accepted_input_->next_period_open_ms,
                                NativeCompletionKind::LazyComplete)) return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        return !failed();
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Input, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
        return false;
    }
}

void NativeExecutionConsumer::TickVolume::reset(const std::optional<double>& step) noexcept {
    *this = TickVolume{};
    if (!step) return;
    double scale = 1.0;
    for (int places = 0; places <= 22; ++places, scale *= 10.0) {
        if (*step != 1.0 / scale) continue;
        divisor = scale;
        decimal_places = places;
        exact = true;
        return;
    }
}

double NativeExecutionConsumer::TickVolume::decimal_value(int64_t quantity_units) const noexcept {
    if (quantity_units <= (int64_t{1} << 53))
        return static_cast<double>(quantity_units) / divisor;
    uint64_t numerator = static_cast<uint64_t>(quantity_units);
    uint64_t denominator = 1;
    for (int places = 0; places < decimal_places; ++places) denominator *= 5;
    int exponent = -decimal_places;
    while (denominator <= numerator / 2) {
        denominator *= 2;
        ++exponent;
    }
    while (numerator < denominator) {
        numerator *= 2;
        --exponent;
    }
    uint64_t remainder = numerator - denominator;
    uint64_t significand = 1;
    for (int bit = 0; bit < 52; ++bit) {
        remainder *= 2;
        significand *= 2;
        if (remainder >= denominator) {
            remainder -= denominator;
            ++significand;
        }
    }
    const uint64_t complement = denominator - remainder;
    if (remainder > complement || (remainder == complement && (significand & 1)))
        ++significand;
    return std::ldexp(static_cast<double>(significand), exponent - 52);
}

void NativeExecutionConsumer::TickVolume::add(double quantity) noexcept {
    const double next_sum = sum + quantity;
    if (std::isfinite(next_sum)) {
        compensation += sum >= quantity
            ? (sum - next_sum) + quantity : (quantity - next_sum) + sum;
    } else {
        compensation = 0.0;
    }
    sum = next_sum;
    if (!exact) return;
    const double rounded = std::round(quantity * divisor);
    if (!std::isfinite(rounded) || rounded >= std::ldexp(1.0, 63)) {
        exact = false;
        return;
    }
    const int64_t quantity_units = static_cast<int64_t>(rounded);
    if (decimal_value(quantity_units) != quantity
        || quantity_units > std::numeric_limits<int64_t>::max() - units) {
        exact = false;
        return;
    }
    units += quantity_units;
}

double NativeExecutionConsumer::TickVolume::value() const noexcept {
    return exact ? decimal_value(units) : sum + compensation;
}

template<class Tick>
bool NativeExecutionConsumer::preflight_ticks(NativeStrategyHost& engine, const Tick* ticks, int n) {
    if (n < 0 || (n > 0 && ticks == nullptr)) {
        present_refusal(engine, "native tick array is invalid",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Realtime) {
        present_refusal(engine, "native stream_push_tick requires realtime",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    if (refuse_mixed_input_mode(engine, InputMode::ObservedTicks)) return false;
    if (refuse_subscription_tick_input(engine)) return false;
    if (refuse_fx_curve_tick_input(engine)) return false;
    if (n == 0) return true;
    uint64_t prev_sequence = last_tick_sequence_;
    bool prev_has_sequence = has_tick_sequence_;
    uint64_t ordinals = next_timeline_ordinal_;
    const auto* spec = spec_ptr();
    const auto step = spec ? spec->quantity_grid : std::optional<double>{};
    std::optional<int64_t> volume_slot;
    TickVolume volume = forming_tick_volume_;
    std::optional<int64_t> partial_slot;
    TickVolume partial_volume = partial_tick_volume_;
    if (partial_has_) partial_slot = partial_script_open_ms_;
    if (has_forming_) {
        volume_slot = forming_.timestamp;
    }
    int64_t prev_array_ts = 0;
    bool has_array_prev = false;
    const bool signed_prices = spec && native_feed_accepts_signed_prices(spec->legacy_tolerance);
    for (int i = 0; i < n; ++i) {
        const auto& tick = ticks[i];
        if (!std::isfinite(tick.price) || (!signed_prices && tick.price <= 0.0)) {
            present_refusal(engine, signed_prices ? "native tick price must be finite"
                                                  : "native tick price must be finite and positive",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        // NaN is a quantity that the feed does not have.
        if ((!std::isfinite(tick.quantity) || tick.quantity < 0.0)
            && !(signed_prices && std::isnan(tick.quantity))) {
            present_refusal(engine, "native tick quantity must be finite and non-negative",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (has_floor_ && tick.timestamp < told_until()) {
            present_refusal(engine, "native tick timestamp is backwards or regresses the decision floor",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (has_array_prev && tick.timestamp < prev_array_ts) {
            present_refusal(engine, "native tick timestamp is backwards or out of order",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        prev_array_ts = tick.timestamp;
        has_array_prev = true;
        if (tick.sequence != 0) {
            if (prev_has_sequence && tick.sequence <= prev_sequence) {
                present_refusal(engine, "native tick sequence must increase",
                                RunFailureCode::stream_input_rejected);
                return false;
            }
            prev_sequence = tick.sequence;
            prev_has_sequence = true;
        }
        auto interval = native_calendar::interval_containing(calendar_, input_tf_, tick.timestamp, calendar_memo_);
        if (!interval) {
            present_refusal(engine, "native tick is not aligned",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        (void)open_input_slot(tick.timestamp, *interval);
        // A day that is its own input can end with its trading. Its later prints are in no bar.
        const bool ended = told_ms_ && last_accepted_input_ && interval->open_ms == last_accepted_input_->open_ms;
        const bool in_forming = has_forming_ && forming_.timestamp == interval->open_ms;
        if (last_accepted_input_ && interval->open_ms <= last_accepted_input_->open_ms
            && !in_forming && !ended) {
            present_refusal(engine, "native tick would reopen a closed input slot",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (!volume_slot || *volume_slot != interval->open_ms) {
            volume_slot = interval->open_ms;
            volume.reset(step);
        }
        volume.add(tick.quantity);
        const auto script_interval = script_interval_at(interval->open_ms);
        const int64_t script_open = script_interval ? script_interval->open_ms : interval->open_ms;
        if (!partial_slot || *partial_slot != script_open) {
            partial_slot = script_open;
            partial_volume.reset(step);
        }
        partial_volume.add(tick.quantity);
        if (std::isinf(volume.value()) || std::isinf(partial_volume.value())) {
            present_refusal(engine, "native tick volume overflow",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (ordinals == 0 || ordinals == std::numeric_limits<uint64_t>::max()) {
            present_refusal(engine, "native timeline ordinal exhausted");
            return false;
        }
        ++ordinals;
    }
    return true;
}

bool NativeExecutionConsumer::finalize_observed_tick_slot(
        NativeStrategyHost& engine,
        const native_calendar::NativeInterval& interval,
        NativeCompletionKind kind) {
    if (!has_forming_ || forming_.timestamp != interval.open_ms) return true;
    if (kind == NativeCompletionKind::PartialFinalized) {
        const bool equal = pairing_.pairing == native_calendar::TimeframePairing::Passthrough;
        if (equal) {
            NativeCoordinate calc;
            calc.interval_index = script_index_for_input(interval);
            calc.input_interval_index = next_interval_index_;
            calc.open_ms = interval.open_ms;
            calc.eligible_open_ms = interval.eligible_open_ms;
            calc.last_traded_close_ms = interval.last_traded_close_ms;
            calc.next_period_open_ms = interval.next_period_open_ms;
            calc.next_input_open_ms = interval.next_input_open_ms;
            calc.source_price_time_ms = last_print_time_ms_;
            calc.completion = kind;
            calc.effective_time_ms = std::max(decision_floor_ms_, last_print_time_ms_);
            calc.provenance = NativePriceProvenance::PartialFinalized;
            raise_floor(calc.effective_time_ms);
            engine.current_bar_ = forming_;
            calculating_bar_ = forming_;
            calculating_bar_.timestamp = calc.effective_time_ms;
            calculating_bar_has_ = true;
            if (engine.runtime_contexts().history_enabled())
                engine.runtime_contexts().append_live(forming_);
            clear_partial();
            if (!end_live_bar(engine, calc, forming_.close)) return false;
            calc.ordinal = take_ordinal(engine);
            if (!close_bar(engine, forming_, calc, calc.effective_time_ms,
                           calc.source_price_time_ms, calc.path_phase)) return false;
        }
        has_forming_ = false;
        forming_tick_volume_ = TickVolume{};
        // A calculation like the others: the report policy decides what is recorded.
        if (equal && !failed()) {
            record_script_report_point(engine, interval.open_ms);
        }
        return !failed();
    }
    if (!admit_stream_bar(engine)) return false;
    const Bar formed = forming_;
    has_forming_ = false;
    forming_tick_volume_ = TickVolume{};
    if (!contribute_input(engine, formed, interval, next_interval_index_,
                          InputContribution::ObservedTickSlot)) {
        return false;
    }
    return !failed();
}

// An interval in trading hours that has passed without a print is a bar: its
// opening at the last price, a match there, then a flat input without volume.
bool NativeExecutionConsumer::deliver_quiet_input(
        NativeStrategyHost& engine, const native_calendar::NativeInterval& interval) {
    if (!admit_stream_bar(engine)) return false;
    select_input_mode(InputMode::ObservedTicks);
    // As at a print, a script bar that its own last input never sealed is
    // calculated before this point is built.
    const auto script_interval = script_interval_at(interval.open_ms);
    const int64_t script_open_ms = script_interval ? script_interval->open_ms : interval.open_ms;
    if (script_interval && !seal_stale_script(engine, script_open_ms)) return false;
    NativeDriverPoint point;
    point.coordinate = coordinate_from(interval, script_index_for_input(interval),
                                       next_interval_index_, interval.eligible_open_ms,
                                       NativePriceProvenance::CarriedOpen, NativePathPhase::Open);
    point.coordinate.ordinal = take_ordinal(engine);
    point.raw_price = last_price_;
    point.matching = true;
    record_driver(point);
    const Bar bar{last_price_, last_price_, last_price_, last_price_, 0.0, interval.open_ms};
    std::uint64_t newest_call = 0;
    if (!partial_has_ || partial_script_open_ms_ != script_open_ms) {
        calculating_bar_ = bar;
        calculating_bar_has_ = true;
        make_new(callback_context_);
        callback_context_.sub_bar_open_ms = script_open_ms;
        callback_context_.script_bar_open_ms = script_open_ms;
        callback_context_.driver_statistics = driver_statistics_;
        present_session_day(callback_context_, script_open_ms);
        select_equity_window(engine, script_open_ms);
        const auto* spec = spec_ptr();
        partial_tick_volume_.reset(spec ? spec->quantity_grid : std::optional<double>{});
        note_partial_point(script_open_ms, last_price_, 0.0);
        newest_call = deliver_bar_open_checks(engine, bar, point);
        if (failed()) return false;
    }
    const order_machine::When when{calculates_on(NativeCalculationTrigger::EachStopWithFills)};
    LivePrice(*this, engine, point, bar, when, newest_call).walk(true);
    return !failed() && contribute_input(engine, bar, interval, next_interval_index_,
                                         InputContribution::QuietCarried);
}

bool NativeExecutionConsumer::finalize_elapsed_input(NativeStrategyHost& engine,
                                                     int64_t through_ms) {
    // Close the input of the last print before the next delivery, however
    // many intervals lie between them.
    if (has_forming_) {
        if (forming_.timestamp >= through_ms) return true;
        const auto interval = input_interval_resolved(last_print_time_ms_);
        if (!interval || interval->next_period_open_ms > through_ms) return true;
        if (!finalize_observed_tick_slot(engine, *interval, NativeCompletionKind::Confirmed))
            return false;
    }
    const auto* spec = spec_ptr();
    if (!spec || !spec->quiet_interval_bars || !has_last_price_ || !last_accepted_input_) return true;
    // Declared series and a rate curve take whole bars alone, and the time brings none of these.
    if (!subscriptions_.empty() || staged_fx_curve_) return true;
    // Closed time makes no bar: an interval names the next opening of the weekly hours,
    // and the days off and early closes that the run lists are passed over. An evening
    // beside a day off can trade. A label off the grid can lead back to its own slot.
    const auto trading = [&](int64_t from) {
        constexpr int64_t never = std::numeric_limits<int64_t>::max();
        return native_calendar::next_open_with_bars(calendar_, engine.syminfo_, input_tf_, from,
                                                    never, through_ms, calendar_memo_);
    };
    int64_t cursor = trading(last_accepted_input_->next_input_open_ms);
    while (const auto interval = native_calendar::interval_containing(
               calendar_, input_tf_, cursor, calendar_memo_)) {
        if (interval->next_period_open_ms > through_ms) break;
        if (interval->open_ms > last_accepted_input_->open_ms
            && !deliver_quiet_input(engine, *interval)) return false;
        cursor = trading(interval->next_input_open_ms);
    }
    return true;
}

bool NativeExecutionConsumer::print_due(const NativeStrategyHost& engine, int64_t bar_open, int64_t end) const {
    const auto* spec = spec_ptr();
    if (!run_is_stream_ || !spec || !spec->closing_prints
        || !native_calendar::trading_ends_at(calendar_, engine.syminfo_, end, calendar_memo_)) return false;
    const auto holder = script_calendar_interval(end);
    return holder && holder->open_ms == bar_open;
}

// A close, a break or a day off can end a chart's bar before its nominal end. The next input,
// which would complete it otherwise, can then lie a night or a weekend away. Quiet time makes no
// bar, so the bar's own last input can lie long before the time told.
bool NativeExecutionConsumer::end_traded_bar(NativeStrategyHost& engine, int64_t told,
                                             NativeCompletionKind kind, bool ends_run) {
    const auto slot = has_forming_ ? input_interval_resolved(last_print_time_ms_) : std::nullopt;
    const auto bar = script_.has_data ? std::optional(script_.interval)
        : slot ? script_calendar_interval(slot->open_ms) : std::nullopt;
    if (!bar || (!ends_run && print_due(engine, bar->open_ms, told))) return true;
    // A closing print can be all that a chart's bar gets.
    const bool print_alone = script_.has_data && spec_ptr()->closing_prints
        && native_calendar::trading_ends_at(calendar_, engine.syminfo_, bar->open_ms, calendar_memo_);
    if (!print_alone
        && !native_calendar::trading_over(calendar_, engine.syminfo_, *bar, told, calendar_memo_)) return true;
    PumpScope pump(*this);
    processing_input_ = true;
    // The bar already shows every print that came before this time was told.
    const bool ok = !slot || finalize_observed_tick_slot(engine, *slot, NativeCompletionKind::Confirmed);
    if (ok && script_.has_data) {
        seal_script(engine, kind);
        script_ = ScriptBucket{};
    }
    processing_input_ = false;
    if (told < decision_floor_ms_) told_ms_ = told;
    return ok && !failed();
}

bool NativeExecutionConsumer::deliver_stream_calculation(
        NativeStrategyHost& engine, const TradeTick& quote) {
    // A calculation identifies a read of an observed price. It cannot
    // supply a missing print, open a slot or change either bound.
    const auto input = input_interval_resolved(quote.timestamp);
    if (!input || !has_forming_ || forming_.timestamp != input->open_ms
        || !partial_has_ || partial_.close != quote.price) return true;
    processing_input_ = true;
    const auto script = script_interval_at(input->open_ms);
    auto calc = coordinate_from(script.value_or(*input), script_index_for_input(*input),
        next_interval_index_, quote.timestamp, NativePriceProvenance::Calculation, NativePathPhase::None);
    calculating_bar_.timestamp = quote.timestamp;
    calc.source_price_time_ms = last_print_time_ms_;
    calc.ordinal = take_ordinal(engine);
    raise_floor(calc.effective_time_ms);
    // The last print already supplied the input, session and volume.
    // Reuse its frame and the running chart without folding a second tick.
    auto decision = callback_context_;
    decision.coordinate = calc;
    const auto saved_time = engine.current_bar_.timestamp;
    enter_point_frame(engine, {decision, partial_.close, NativeCurrentQuoteKind::MarketDecision,
                               last_driver_ordinal_}, CallbackPhase::Tick);
    invoke_recalculation(engine, partial_, NativeCalculationReason::Tick, nullptr);
    if (!applied_notifications_.empty()) finish_fill_print(engine);
    if (running_calculations()) {
        NativeDriverPoint point{calc, partial_.close, std::nullopt, true};
        point.coordinate.provenance = NativePriceProvenance::ObservedPrint; // the mark repeats that print
        trade_behind_calculation(engine, point);
    } else {
        engine.current_bar_.timestamp = saved_time;
    }
    processing_input_ = false;
    return !failed();
}

bool NativeExecutionConsumer::deliver_tick(NativeStrategyHost& engine, const TradeTick& tick) {
    processing_input_ = true;
    select_input_mode(InputMode::ObservedTicks);
    if (tick.timestamp < decision_floor_ms_) told_ms_ = tick.timestamp;
    // A print at a D bar's moved label is its bar's, as the script interval
    // below reads it (day_label_origin).
    auto interval = native_calendar::interval_containing(
        calendar_, input_tf_, day_label_origin(tick.timestamp), calendar_memo_);
    if (!interval) {
        processing_input_ = false;
        present_refusal(engine, "native tick is not aligned",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    (void)open_input_slot(tick.timestamp, *interval);
    if (!finalize_elapsed_input(engine, interval->open_ms)) {
        processing_input_ = false;
        return false;
    }
    label_live_bar(tick.timestamp);
    // A script bar that its own last input never sealed is calculated before
    // this print opens the next one, in the confirmed path's order
    // (consume_confirmed_input): the point below is built after that
    // calculation, and the bar-open checks run once, after it. Left to this
    // slot's contribution, the seal's calculation would clear the partial bar
    // this print opened and the next slot would open the same bar again. The
    // key is the slot's own script interval, the one contribute_input reads;
    // only a pending bucket pays for the lookup.
    if (script_.has_data && !script_.sealed) {
        const auto slot_script_interval = script_interval_at(interval->open_ms);
        if (slot_script_interval
            && !seal_stale_script(engine, slot_script_interval->open_ms)) {
            processing_input_ = false;
            return false;
        }
    }
    NativeDriverPoint point;
    point.coordinate = coordinate_from(*interval, script_index_for_input(*interval),
                                       next_interval_index_, tick.timestamp,
                                       NativePriceProvenance::ObservedPrint,
                                       NativePathPhase::None);
    const bool closed = point.coordinate.interval_index < next_script_index_;
    point.coordinate.ordinal = take_ordinal(engine);
    point.coordinate.source_price_time_ms = tick.timestamp;
    point.raw_price = tick.price;
    if (tick.sequence != 0) point.sequence = tick.sequence;
    point.matching = true;
    point.excursion = true;
    record_driver(point);
    NativeTickContext tick_context;
    tick_context.decision.coordinate = point.coordinate;
    tick_context.decision.input_interval = *interval;
    if (const auto script_interval = script_interval_at(interval->open_ms)) {
        tick_context.decision.script_interval = *script_interval;
        tick_context.decision.script_bar_open_ms = script_interval->open_ms;
    } else {
        tick_context.decision.script_bar_open_ms = point.coordinate.open_ms;
    }
    tick_context.decision.sub_index = 0;
    tick_context.decision.sub_count = 1;
    tick_context.decision.is_terminal_sub_bar = true;
    tick_context.decision.sub_bar_open_ms = tick.timestamp;
    tick_context.decision.driver_statistics = driver_statistics_;
    present_session_day(tick_context.decision, tick_context.decision.script_bar_open_ms);
    tick_context.sequence = tick.sequence;
    const Bar tick_bar{tick.price, tick.price, tick.price, tick.price,
                       tick.quantity, tick.timestamp};
    calculating_bar_ = tick_bar;
    calculating_bar_has_ = true;
    // A closed slot has no bar in progress. Its prints still reach the
    // observation hook, the book and the stream's time and sequence floors.
    const auto* spec = spec_ptr();
    const auto step = spec ? spec->quantity_grid : std::optional<double>{};
    const int64_t script_open_ms = tick_context.decision.script_bar_open_ms;
    const bool opens_script_bar = !closed && (!partial_has_ || partial_script_open_ms_ != script_open_ms);
    if (!closed) {
        select_equity_window(engine, script_open_ms);
        if (opens_script_bar) partial_tick_volume_.reset(step);
        note_partial_point(script_open_ms, tick.price, 0.0);
        partial_tick_volume_.add(tick.quantity);
        partial_.volume = partial_tick_volume_.value();
    }
    std::uint64_t newest_call = 0;
    if (opens_script_bar) {
        callback_context_ = tick_context.decision;
        callback_context_.sub_bar_open_ms = script_open_ms;
        const Bar open_bar{tick.price, tick.price, tick.price, tick.price, 0.0, script_open_ms};
        newest_call = deliver_bar_open_checks(engine, open_bar, point);
        if (failed()) {
            processing_input_ = false;
            return false;
        }
    }
    if (!invoke_tick_callback(engine, tick_bar, tick_context)) {
        processing_input_ = false;
        return false;
    }
    // The tick hook is an observation. A fill can earn a calculation
    // during matching, or the host can calculate at every print.
    order_machine::When when;
    if (!closed)
        when = {calculates_on(NativeCalculationTrigger::EachStopWithFills), calculates_on_points()};
    LivePrice(*this, engine, point, tick_bar, when, newest_call).walk(opens_script_bar);
    if (failed()) {
        processing_input_ = false;
        return false;
    }
    last_price_ = tick.price;
    has_last_price_ = true;
    last_print_time_ms_ = tick.timestamp;
    if (!closed) {
        if (!has_forming_) {
            forming_tick_volume_.reset(step);
            forming_ = Bar{tick.price, tick.price, tick.price, tick.price, 0.0,
                           interval->open_ms};
            has_forming_ = true;
        } else {
            forming_.high = std::max(forming_.high, tick.price);
            forming_.low = std::min(forming_.low, tick.price);
            forming_.close = tick.price;
        }
        forming_tick_volume_.add(tick.quantity);
        forming_.volume = forming_tick_volume_.value();
    }
    if (tick.sequence != 0) {
        last_tick_sequence_ = tick.sequence;
        has_tick_sequence_ = true;
    }
    processing_input_ = false;
    return !failed();
}

bool NativeExecutionConsumer::stream_push_tick(NativeStrategyHost& engine, const TradeTick& tick) {
    return push_stream_price(engine, tick, NativePriceProvenance::ObservedPrint);
}

bool NativeExecutionConsumer::stream_push_calculation(
        NativeStrategyHost& engine, double price, int64_t timestamp_ms) {
    return push_stream_price(engine, {timestamp_ms, 0, price, 0.0}, NativePriceProvenance::Calculation);
}

bool NativeExecutionConsumer::push_stream_price(
        NativeStrategyHost& engine, const TradeTick& tick, NativePriceProvenance origin) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        if (!preflight_ticks(engine, &tick, 1)) return false;
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        if (origin == NativePriceProvenance::Calculation) {
            if (stream_marks_ == NativeStreamMarks::Ignored) return true;
            // A valid mark identifies the feed even before its first print.
            has_stream_marks_ = true;
        }
        {
            PumpScope pump(*this);
            const bool delivered = origin == NativePriceProvenance::Calculation
                ? deliver_stream_calculation(engine, tick) : deliver_tick(engine, tick);
            if (!delivered) return false;
        }
        return check_abort_or_projection(engine, NativeFailureOperation::Input);
    } catch (const std::exception& e) {
        processing_input_ = false;
        fail_from_exception(engine, NativeFailureOperation::Input, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
        return false;
    }
}

bool NativeExecutionConsumer::stream_push_ticks(NativeStrategyHost& engine, const TradeTick* ticks, int n) {
    return push_tick_batch(engine, ticks, n);
}

bool NativeExecutionConsumer::stream_push_c_ticks(BacktestEngine& engine, const pf_trade_tick_t* ticks, int n) {
    return push_tick_batch(dynamic_cast<NativeStrategyHost&>(engine), ticks, n);
}

template<class Tick>
bool NativeExecutionConsumer::push_tick_batch(NativeStrategyHost& engine, const Tick* ticks, int n) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Input)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        if (!preflight_ticks(engine, ticks, n)) return false;
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        const auto deliver = [&](const auto& batch) {
            PumpScope pump(*this);
            for (int i = 0; i < n; ++i) {
                if (!deliver_tick(engine, batch[i])) return false;
                if (!check_abort(engine, NativeFailureOperation::Input)) return false;
            }
            return true;
        };
        if constexpr (std::is_same_v<Tick, TradeTick>) {
            if (!deliver(ticks)) return false;
        } else {
            // Snapshot the entire validated C batch before any callback. Only
            // the final chunk stays resident; earlier chunks use scratch.
            auto& owner = *requests_.instance_;
            detail::NativeRows<TradeTick> converted(owner.policy.tick_chunk_bytes,
                engine.report_scratch_directory(), scratch_io_policy_for_run(), &owner.peaks.ticks,
                detail::Store::ticks);
            for (int i = 0; i < n; ++i) {
                const auto& t = ticks[i];
                converted.push_back({t.timestamp, t.sequence, t.price, t.quantity});
            }
            if (!deliver(converted)) return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Input)) return false;
        return !failed();
    } catch (const std::exception& e) {
        processing_input_ = false;
        fail_from_exception(engine, NativeFailureOperation::Input, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Input);
        return false;
    }
}

bool NativeExecutionConsumer::stream_advance_time(NativeStrategyHost& engine, int64_t timestamp_ms) {
    const EntryExitGuard exit_scope(*this, engine, true);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Stream)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        const auto* running = std::get_if<NativeRunning>(&state_);
        if (!running || running->phase != NativeRunPhase::Realtime) {
            present_refusal(engine, "native stream_advance_time requires realtime");
            return false;
        }
        if (has_floor_ && timestamp_ms < told_until()) {
            present_refusal(engine, "native time advance regresses the decision floor");
            return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        // Behind a pushed bar the time says that nothing traded up to it, and makes no input.
        const bool by_bars = input_mode_ == InputMode::ConfirmedBars;
        {
            PumpScope pump(*this);
            processing_input_ = true;
            const bool ok = by_bars || finalize_elapsed_input(engine, timestamp_ms);
            processing_input_ = false;
            if (!ok || !end_traded_bar(engine, timestamp_ms, by_bars ? NativeCompletionKind::LazyComplete
                                                                     : NativeCompletionKind::Confirmed)) return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        told_ms_ = timestamp_ms < decision_floor_ms_ ? std::optional(timestamp_ms) : std::nullopt;
        raise_floor(timestamp_ms);
        time_said_ = input_mode_ != InputMode::ObservedTicks;
        return !failed();
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Stream, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Stream);
        return false;
    }
}

bool NativeExecutionConsumer::stream_end(NativeStrategyHost& engine, bool finalize_partial_input_bar) {
    const EntryExitGuard exit_scope(*this, engine, false);
    if (refuse_dispatch_reentry()) return false;
    if (!admit_public_stream_input(engine, NativeFailureOperation::Stream)) return false;
    clear_rendered(engine);
    engine.last_run_status_ = 0;
    try {
        if (!std::holds_alternative<NativeRunning>(state_)) {
            present_refusal(engine, "native stream_end requires a running host");
            return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        const bool heard = input_mode_ != InputMode::Unselected || time_said_;
        if (heard && !end_traded_bar(engine, told_until(), NativeCompletionKind::Confirmed, true)) return false;
        // Without finished bars the time last said has the word on a listed day, not the last input.
        const bool timed = heard && input_mode_ != InputMode::ConfirmedBars;
        const bool seal_session_tail = finalize_partial_input_bar || heard;
        if ((finalize_partial_input_bar && has_forming_)
            || (seal_session_tail && final_script_session_closed(!timed))) {
            PumpScope pump(*this);
            if (finalize_partial_input_bar && has_forming_) {
                auto forming_interval = native_calendar::interval_containing(
                    calendar_, input_tf_, forming_.timestamp, calendar_memo_);
                if (forming_interval) {
                    (void)open_input_slot(forming_.timestamp, *forming_interval);
                    if (!finalize_observed_tick_slot(engine, *forming_interval,
                                                     NativeCompletionKind::PartialFinalized)) {
                        return false;
                    }
                }
            }
            if (seal_session_tail && final_script_session_closed(!timed)) {
                processing_input_ = true;
                seal_script(engine, NativeCompletionKind::Confirmed);
                processing_input_ = false;
                if (failed()) return false;
                script_ = ScriptBucket{};
            }
        }
        if (failed()) return false;
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        if (partial_has_ && stream_marks_ != NativeStreamMarks::Ignored) {
            // Settle the running bar without requesting a script read.
            PumpScope pump(*this);
            const auto saved_time = engine.current_bar_.timestamp;
            const auto ordinal = callback_context_.coordinate.ordinal;
            enter_point_frame(engine, {callback_context_, partial_.close,
                              NativeCurrentQuoteKind::MarketDecision, last_driver_ordinal_},
                              CallbackPhase::Tick);
            engine.finish_stream_prices(partial_);
            finish_callback(engine, ordinal);
            if (!failed() && !applied_notifications_.empty()) release_fill_print();
            engine.current_bar_.timestamp = saved_time;
            if (failed()) return false;
        }
        record_open_position_report_rows(engine);
        auto* running = std::get_if<NativeRunning>(&state_);
        if (!running) {
            render(engine, "native stream_end lost running state");
            return false;
        }
        leave_running();
        NativeRunSpec spec = std::move(running->spec);
        state_.emplace<NativeCompleted>(NativeCompleted{std::move(spec), NativeCompletion::StreamEnded});
        engine.stream_phase_ = NativeStrategyHost::StreamPhase::IDLE;
        verify_closed_rows(engine);
        terminal_success(engine, NativeFailureOperation::Stream);
        return !failed();
    } catch (const std::exception& e) {
        fail_from_exception(engine, NativeFailureOperation::Stream, e);
        return false;
    } catch (...) {
        if (!selected_epoch_tracked()) throw;
        fail_unclassified(engine, NativeFailureOperation::Stream);
        return false;
    }
}

void NativeExecutionConsumer::place_installed(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        std::uint64_t previous, std::optional<NativeOrderLink::Quote>&& quoted) {
    // Its row stands behind all others now.
    const auto place = [&] {
        orders_->place(requests_.live_.back(), previous, quoted);
        if (orders_->market_.trail_counts_call) start_trail(engine, handle);
    };
    queue_installed(engine, std::cref(place));
}

void NativeExecutionConsumer::start_trail(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle) {
    const auto* here = current_point();
    if (!here) return;
    // In the notice of a fill the program stands at the price before the slippage.
    const auto& turn = requests_.instance_->windows->turn;
    const double price = turn ? turn->price : here->price;
    const auto started = orders_->start_trail(handle.incarnation, price);
    if (!started) return;
    NativeDriverPoint point;
    point.coordinate = current_execution_coordinate(take_ordinal(engine));
    point.raw_price = price;
    point.matching = true;
    record_driver(point);
    NativeOrderLink::Activations due(orders_->machine_.match_pool());
    due.push_back(*started);
    Turns turns(*this, engine, point);
    turns.open();
    start_orders(turns, due);
}

// The machine's side of a call.
template<class Change>
[[gnu::always_inline]] inline void NativeExecutionConsumer::queue_installed(
        NativeStrategyHost& engine, Change change) {
    try {
        change();
    } catch (const std::bad_alloc& error) {
        // The journal has accepted the command. A caller can catch the
        // throw, but the run cannot continue with an incomplete placement.
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, error);
        throw;
    } catch (const coded<std::runtime_error>& error) {
        // Record the failure before the caller can catch it or turn it
        // into a status.
        if (error.run_failure_code() != RunFailureCode::max_unfilled_orders_exceeded) throw;
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
        render_exception(engine, error);
        throw;
    }
}

[[gnu::always_inline]] inline void NativeExecutionConsumer::number_next(NativeStrategyHost& engine) {
    engine.next_order_incarnation_ = orders_->queue().called(engine.next_order_incarnation_);
}

native_order::SubmitResult NativeExecutionConsumer::submit_with_surface(
        NativeStrategyHost& engine, const native_order::Request& request,
        native_order::CommandSurface surface) {
    if (!commands_allowed()) {
        throw std::runtime_error("native submit refused outside allowed phase");
    }
    number_next(engine);
    std::optional<NativeOrderLink::Quote> quoted;
    auto ok = [&] {
        try {
            CommandOpeningObservations external(*this, engine, request);
            return requests_.apply_submit(
                request, make_command_context(engine, request, surface, external, quoted),
                engine.next_order_incarnation_, next_timeline_ordinal_,
                native_order::RequestOrigin::Host);
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
            render_exception(engine, e);
            throw;
        }
    }();
    note_numbers();
    catch_up_timeline();
    if (ok.result.status == native_order::SubmitStatus::Accepted) {
        ++engine.next_order_incarnation_;
        if (ok.result.handle)
            place_installed(engine, *ok.result.handle, 0, std::move(quoted));
    }
    return std::move(ok.result);
}

[[gnu::always_inline]] inline std::uint64_t NativeExecutionConsumer::move_request(
        NativeStrategyHost& engine, const native_order::RequestHandle& target,
        const native_order::Request& request, const native_order::ReplaceOptions& options,
        std::pair<int64_t, int>& at, std::size_t& row) {
    const auto* spec = spec_ptr();
    // The long way refuses a call that gets no units, and asks the money of an opening.
    if (!spec || !calls_have_units()
        || (spec->order_rules.money_at_call && !native_matching::closes_only(request))) return 0;
    try {
        // Mostly no order is about to have its turn.
        if (!requests_.instance_->windows->due.empty() && requests_.due(target)) return 0;
        auto* order = requests_.same_but_price(target, request, options, row);
        if (!order) return 0;
        double asked = 0.0;
        if (const auto* units = native_matching::named_units(request.intent)) {
            const double had = *native_matching::named_units(order->request().intent);
            const double rest = order->asked_units;
            // Asked for again, a size has the count and the rest that it had. Where no step is
            // declared, a count below ten million units is its own count, without a rest.
            if (rest != 0.0 && *units == std::copysign(rest, had)) {
                asked = rest;
            } else if (*units != had || spec->quantity_grid || std::abs(had) >= 1e7) {
                const auto whole = orders_->named_units(*units, spec->quantity_grid,
                                                        native_matching::closes_only(request));
                // The long way has a call for another size. It also asks the lots for a close
                // between two steps, which can still take whole lots.
                if (!whole || *whole != had || orders_->book_size(*units).steps.value_or(0) <= 0)
                    return 0;
                asked = asked_size(*units);
            }
        }
        at = {call_time(true), current_decision().second};
        return requests_.apply_reprice(*order, row, request, at.first, asked,
                                       engine.next_order_incarnation_, next_timeline_ordinal_, options);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

template<class Place>
void NativeExecutionConsumer::follow_replace(
        NativeStrategyHost& engine, const native_order::RequestHandle& target, std::uint64_t ordinal,
        std::pair<int64_t, int> at, bool kept_handle, Place place) {
    catch_up_timeline();
    // A re-price takes the number a successor would have been issued, so
    // the counter moves either way.
    ++engine.next_order_incarnation_;
    place();
    // The request a re-price kept is still the parent its waiting
    // children wait on.
    if (kept_handle) return;
    // The successor has its place among the closes. Only those that wait for this one are left.
    if (orders_->children().first(target.incarnation))
        end_children(engine, {requests_.identity(), ordinal}, at, NativeFailureOperation::Command, target);
    if (failed()) {
        throw std::runtime_error("native replace dependency cleanup failed");
    }
}

native_order::ReplaceResult NativeExecutionConsumer::replace_with_surface(
        NativeStrategyHost& engine, const native_order::RequestHandle& target,
        const native_order::Request& request, native_order::CommandSurface surface,
        const native_order::ReplaceOptions& options) {
    if (!commands_allowed()) {
        throw std::runtime_error("native replace refused outside allowed phase");
    }
    number_next(engine);
    std::pair<int64_t, int> at;
    // Mostly a program says of a stop or a limit what it said before, but for the price.
    if (surface == native_order::CommandSurface::General) {
        std::size_t row = 0;
        if (const auto event = move_request(engine, target, request, options, at, row)) {
            note_numbers();
            // Its row stands behind all others now. A copy of its handle, which was just
            // written, would wait for each part of it.
            const auto& order = requests_.live_.back();
            const native_order::RequestHandle successor{requests_.identity(), order.handle().incarnation};
            follow_replace(engine, target, event, at, options.keep_handle, [&] {
                queue_installed(engine, [&] { orders_->move_order(order, target.incarnation, row); });
            });
            return {native_order::ReplaceStatus::Replaced, event, successor, std::nullopt};
        }
    }
    native_order::CommandInstalled<native_order::ReplaceResult> ok;
    std::optional<NativeOrderLink::Quote> quoted;
    try {
        CommandOpeningObservations external(*this, engine, request);
        const auto ctx = make_command_context(engine, request, surface, external, quoted, target.incarnation);
        at = {ctx.decision_time_ms, ctx.decision_bar_index};
        ok = requests_.apply_replace(
            target, request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_,
            options, options.retain_trigger_state ? trail_now(target) : std::nullopt);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    note_numbers();
    if (ok.result.status != native_order::ReplaceStatus::Replaced) {
        catch_up_timeline();
        return std::move(ok.result);
    }
    follow_replace(engine, target, ok.result.event_ordinal, at, options.keep_handle, [&] {
        place_installed(engine, *ok.result.successor, target.incarnation, std::move(quoted));
    });
    return std::move(ok.result);
}

native_order::SubmitResult NativeExecutionConsumer::submit(NativeStrategyHost& engine,
                                                           const native_order::Request& request) {
    return submit_with_surface(engine, request, native_order::CommandSurface::General);
}

native_order::ReplaceResult NativeExecutionConsumer::replace(
        NativeStrategyHost& engine,
        const native_order::RequestHandle& target,
        const native_order::Request& request,
        native_order::ReplaceOptions options) {
    return replace_with_surface(engine, target, request, native_order::CommandSurface::General,
                                options);
}

native_order::ReplaceResult NativeExecutionConsumer::reprice(
        NativeStrategyHost& engine, const native_order::RequestHandle& target, double price) {
    if (!commands_allowed()) {
        throw std::runtime_error("native reprice refused outside allowed phase");
    }
    number_next(engine);
    std::pair<int64_t, int> at;
    std::size_t row = 0;
    native_order::ReplaceResult done;
    try {
        const auto kind = requests_.working_target(target, &row);
        at = {call_time(true), current_decision().second};
        done.event_ordinal = requests_.move_price(kind, row, price, at.first,
                                                  engine.next_order_incarnation_, next_timeline_ordinal_);
        if (done.event_ordinal) {
            done.status = native_order::ReplaceStatus::Replaced;
            done.successor = target;
        } else {
            done = requests_.apply_price(kind, row, target, price,
                                         call_moment(native_order::CommandSurface::General, true),
                                         engine.next_order_incarnation_, next_timeline_ordinal_).result;
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    if (done.status != native_order::ReplaceStatus::Replaced) {
        catch_up_timeline();
        return done;
    }
    const auto& order = *done.successor; // the target, also if that was read from the order
    follow_replace(engine, order, done.event_ordinal, at, true, [&] {
        // Its row stands behind all others now.
        queue_installed(engine, [&] { orders_->reprice(requests_.live_.back(), row); });
    });
    return done;
}

native_order::SubmitResult NativeExecutionConsumer::submit_market(
        NativeStrategyHost& engine, const native_order::Request& request) {
    return submit_with_surface(engine, request, native_order::CommandSurface::MarketOnly);
}

native_order::ReplaceResult NativeExecutionConsumer::replace_market(
        NativeStrategyHost& engine,
        const native_order::RequestHandle& target,
        const native_order::Request& request) {
    return replace_with_surface(engine, target, request, native_order::CommandSurface::MarketOnly);
}

std::size_t NativeExecutionConsumer::withdraw_others(
        NativeStrategyHost&, const NativeOrderLink::Queue::Wanted& wanted) {
    if (!running() || !orders_) return 0;
    if (commands_allowed()) return wanted ? orders_->queue().withdraw(wanted) : orders_->withdraw();
    std::vector<NativeWorkingRequest> others;
    list_others(others);
    if (others.empty()) return 0;
    throw std::runtime_error("native cancel refused outside allowed phase");
}

native_order::CancelResult NativeExecutionConsumer::cancel(
        NativeStrategyHost& engine, const native_order::RequestHandle& target) {
    // What stands beside the requests has handles, too: working_requests() hands them out.
    const auto named = [&](const NativeWorkingRequest& row) { return row.definition->handle == target; };
    const auto before = requests_.last_ordinal();
    if (!withdraw_others(engine, named)) return cancel_request(engine, target, true);
    const auto last = requests_.last_ordinal();
    return {native_order::CancelStatus::Cancelled, last != before ? last : 0};
}

native_order::CancelResult NativeExecutionConsumer::cancel_request(
        NativeStrategyHost& engine, const native_order::RequestHandle& target, bool alone) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cancel refused outside allowed phase");
    }
    native_order::CommandInstalled<native_order::CancelResult> ok;
    const auto at = current_decision();
    try {
        ok = requests_.apply_cancel(target, next_timeline_ordinal_,
                                    native_order::CancelReason::User, at.first, at.second);
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    const native_order::EventId predicted{requests_.identity(), ok.result.event_ordinal};
    const auto predicted_status = ok.result.status;
    catch_up_timeline();
    if (predicted_status == native_order::CancelStatus::Cancelled) {
        try {
            if (alone) orders_->cancel(target.incarnation);
            else orders_->leave_parent(target.incarnation); // this one may have waited itself
            if (orders_->children().first(target.incarnation))
                end_children(engine, predicted, at, NativeFailureOperation::Command, target);
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                       NativeFailureOperation::Command, predicted.ordinal});
            render_exception(engine, e);
            throw;
        }
        if (failed()) {
            throw std::runtime_error("native cancel dependency cleanup failed");
        }
    }
    return std::move(ok.result);
}

// L7b visibility. A PendingUntilArmed child is not a working order before its
// arm: it is out of the working enumeration while its authority is still
// Wait, and listed from its ArmedEvent on. Every handle-addressed reader
// (replace, cancel, trail_state), the bulk cancels, matching (a waiting leg
// never matches under either value) and the continuation identity keep
// seeing it: visibility governs enumeration, not addressing.
bool hidden_until_armed(const native_order::LiveRequest& live) noexcept {
    const auto* wait = std::get_if<native_order::WaitForApplied>(&live.request().owner);
    return wait != nullptr
        && wait->visibility == native_order::NativeArmVisibility::PendingUntilArmed
        && std::holds_alternative<native_order::Wait>(live.authority);
}

std::vector<NativeWorkingRequest> NativeExecutionConsumer::working_requests() const {
    // Owning value rows in live order. The projection spelling is deliberate:
    // an observer reads what is left to execute, never the matcher's own
    // Remaining state.
    std::vector<NativeWorkingRequest> out;
    out.reserve(requests_.live().size());
    std::size_t queued = 0;
    for (const auto& live : requests_.live()) {
        const auto ahead = queued;
        queued += in_queue(live);
        if (hidden_until_armed(live)) continue;
        NativeWorkingRequest row;
        row.definition = live.definition;
        row.remaining = project_live_remaining(live.remaining);
        row.trigger_state = trail_now(live, ahead);
        out.push_back(std::move(row));
    }
    const auto requests = out.size();
    list_others(out);
    if (out.size() == requests) return out;
    // One count numbers all that stands in a queue, so the numbers show the order in which it
    // was sent.
    const auto place = [](const NativeWorkingRequest& row) {
        return row.definition->priority ? row.definition->priority : row.definition->handle.incarnation;
    };
    std::stable_sort(out.begin(), out.end(), [&](const auto& a, const auto& b) { return place(a) < place(b); });
    return out;
}

std::size_t NativeExecutionConsumer::cancel_all(NativeStrategyHost& engine) {
    // Cancelling an owner ends its waiting children in the same command, so
    // the answer is how many requests left the working book: exactly one
    // CancelledEvent each. What stands beside them in the queue goes with them.
    const std::size_t before = requests_.live().size();
    const std::size_t others = withdraw_others(engine, {});
    if (before == 0) return others;
    detail::NativeHandles handles(requests_.instance_->policy.match_cache_bytes,
        engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
        &requests_.instance_->peaks.all);
    for (const auto& live : requests_.live()) handles.push_back(live.handle());
    for (std::size_t i = 0; i < handles.size(); ++i) {
        const auto handle = handles[i];
        if (requests_.find_live(handle)) cancel_request(engine, handle, false);
    }
    const std::size_t after = requests_.live().size();
    return others + (before > after ? before - after : 0);
}

std::size_t NativeExecutionConsumer::cancel_where(NativeStrategyHost& engine,
                                                  std::string_view text,
                                                  NativeRequestField field) {
    // Only the requests whose field matches are cancelled. A dependent child
    // still ends with a cancelled owner, but it is not counted unless its own
    // field matched and it was still live when the loop reached it.
    const auto matches = [&](const native_order::Request& request) {
        return std::string_view(field == NativeRequestField::Label ? request.label : request.comment) == text;
    };
    detail::NativeHandles handles(requests_.instance_->policy.match_cache_bytes,
        engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
        &requests_.instance_->peaks.named);
    for (const auto& live : requests_.live())
        if (matches(live.request())) handles.push_back(live.handle());
    std::size_t cancelled = withdraw_others(
        engine, [&](const NativeWorkingRequest& row) { return matches(row.definition->request); });
    if (commands_allowed() && orders_)
        orders_->cancel_requests(handles.size(), [&](std::size_t i) { return handles[i].incarnation; });
    for (std::size_t i = 0; i < handles.size(); ++i) {
        const auto handle = handles[i];
        if (!requests_.find_live(handle)) continue;
        if (cancel_request(engine, handle, false).status == native_order::CancelStatus::Cancelled) ++cancelled;
    }
    return cancelled;
}

native_order::CohortHandle NativeExecutionConsumer::cohort_open(NativeStrategyHost& engine) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cohort_open refused outside allowed phase");
    }
    try {
        return requests_.cohort_open();
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

void NativeExecutionConsumer::cohort_add(
        NativeStrategyHost& engine, native_order::CohortHandle cohort,
        native_order::RequestHandle origin) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cohort_add refused outside allowed phase");
    }
    try {
        requests_.cohort_add(cohort, origin);
        if (orders_) orders_->joined_roster(cohort, origin);
        note_cohort_receipts();
    } catch (const std::exception& e) {
        // The core may have appended the receipt before it refused.
        note_cohort_receipts();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

void NativeExecutionConsumer::cohort_remove(
        NativeStrategyHost& engine, native_order::CohortHandle cohort,
        native_order::RequestHandle origin) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cohort_remove refused outside allowed phase");
    }
    try {
        requests_.cohort_remove(cohort, origin);
        const auto first = requests_.canonical_cohort_origin(origin);
        if (first && orders_) orders_->left_roster(cohort, *first);
        note_cohort_receipts();
    } catch (const std::exception& e) {
        // The core may have appended the receipt before it refused.
        note_cohort_receipts();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

double NativeExecutionConsumer::marked(const NativeStrategyHost& engine, double price) const {
    return engine.marked_equity(price);
}

std::size_t NativeExecutionConsumer::first_command_after(uint64_t after_ordinal) const {
    const auto base = requests_.history_base();
    const auto size = requests_.history_end() - base;
    const auto ordinal = [&](std::size_t i) {
        std::optional<native_order::CommandEvent> transfer;
        return command_ordinal(requests_.history_row(base + i, &transfer));
    };
    // A reader's cursor is usually a few events behind the tail: walk back from it, and bisect only
    // a long suffix. The bisection reads spill pages back; a failed read throws to the caller.
    auto hi = size;
    while (hi && size - hi <= 32) {
        if (ordinal(hi - 1) <= after_ordinal) return hi;
        --hi;
    }
    std::size_t lo = 0;
    while (lo < hi) {
        const auto mid = lo + (hi - lo) / 2;
        if (ordinal(mid) <= after_ordinal) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

std::shared_ptr<detail::ScratchRun> NativeExecutionConsumer::scratch_run() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return windows ? windows->scratch : nullptr;
}

std::shared_ptr<detail::MapStoreHolder> NativeExecutionConsumer::script_store() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return windows ? windows->script : nullptr;
}

void NativeExecutionConsumer::release_run_results() noexcept {
    auto& rows = row_stores();
    rows.equity.clear();
    rows.hashes.clear();
    // Output times follow the independently readable series until its reset.
    requests_.release_run_history();
    if (requests_.instance_ && requests_.instance_->windows) {
        auto& windows = *requests_.instance_->windows;
        windows.drivers.release();
        windows.accounts.release();
        windows.order_reader.clear();
        windows.order_reader.pending.clear();
        windows.order_reader.published.clear();
        windows.script.reset();
        windows.scratch.reset();
    }
    std::vector<NativeDriverPoint>().swap(driver_log_);
    std::vector<NativeAccountObservation>().swap(account_log_);
    drop_presentation();
    if (host_results_release_) host_results_release_(host_cleanup_owner_);
}

std::vector<NativeMarketEvent> NativeExecutionConsumer::events_after(uint64_t after_ordinal) const {
    std::vector<NativeMarketEvent> out;
    merge_events_after(after_ordinal, [&](std::size_t count) { out.reserve(count); },
                       [&](const NativeMarketEvent& row) {
        out.push_back(row);
        return true;
    });
    return out;
}

bool NativeExecutionConsumer::visit_events_after(uint64_t after_ordinal, void* context,
        bool (*visit)(void*, const NativeMarketEvent&)) const {
    if (!visit) throw std::invalid_argument("missing event visitor");
    return merge_events_after(after_ordinal, [](std::size_t) {},
                              [&](const NativeMarketEvent& row) { return visit(context, row); });
}

template<class Reserve, class Visit>
bool NativeExecutionConsumer::merge_events_after(uint64_t after_ordinal, Reserve reserve, Visit visit) const {
    requests_.check_history_available();
    const auto emit = [&](const NativeMarketEvent& row) {
        requests_.instance_->peaks.event_export.observe(1, sizeof(row));
        return visit(row);
    };
    auto command = requests_.history_base() + first_command_after(after_ordinal);

    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    const detail::NativeRowPrefix empty;
    const auto& drivers = windows ? windows->drivers : empty;
    const auto& accounts = windows ? windows->accounts : empty;
    auto d = drivers.after(driver_log_, after_ordinal,
        [](const auto& row) { return row.coordinate.ordinal; });
    auto a = accounts.after(account_log_, after_ordinal,
        [](const auto& row) { return row.ordinal; });
    const auto driver_end = drivers.count + driver_log_.size();
    const auto account_end = accounts.count + account_log_.size();
    // Count each remaining row, including both rows at a shared ordinal.
    reserve((requests_.history_end() - command) + (driver_end - d) + (account_end - a));
    std::optional<native_order::CommandEvent> transfer;
    // Each source already has increasing ordinals. Break ties in event kind
    // order, in particular keeping an execution ahead of its account row.
    NativeDriverPoint point;
    NativeAccountObservation account;
    if (d < driver_end) point = drivers.at(driver_log_, d);
    if (a < account_end) account = accounts.at(account_log_, a);
    while (command != requests_.history_end() || d < driver_end || a < account_end) {
        const bool take_driver = d < driver_end
            && (a == account_end || point.coordinate.ordinal <= account.ordinal);
        if (command != requests_.history_end()) {
            // Keep a spanning command while earlier points take their turns.
            const auto& event = transfer ? *transfer : requests_.history_row(command, &transfer);
            const auto ordinal = command_ordinal(event);
            if ((d == driver_end && a == account_end)
                || ordinal <= (take_driver ? point.coordinate.ordinal : account.ordinal)) {
                if (!emit({NativeEventKind::Command, ordinal, event, {}, {}})) return false;
                transfer.reset();
                ++command;
                continue;
            }
        }
        if (take_driver) {
            if (!emit({NativeEventKind::Driver, point.coordinate.ordinal, {}, point, {}}))
                return false;
            if (++d < driver_end) point = drivers.at(driver_log_, d);
        } else {
            if (!emit({NativeEventKind::Account, account.ordinal, {}, {}, account}))
                return false;
            if (++a < account_end) account = accounts.at(account_log_, a);
        }
    }
    return true;
}

std::pair<std::size_t, std::size_t> NativeExecutionConsumer::placement_row_counts() const noexcept {
    if (!requests_.instance_ || !requests_.instance_->windows) return {};
    const auto& reader = requests_.instance_->windows->order_reader;
    return {reader.size() - reader.retired_receipts, reader.earlier.size()};
}

std::vector<NativeMarketEvent> NativeExecutionConsumer::order_events_after(uint64_t after) const {
    requests_.check_history_available();
    std::vector<NativeMarketEvent> out;
    if (!requests_.instance_ || !requests_.instance_->windows) return out;
    const auto& reader = requests_.instance_->windows->order_reader;
    after = std::max(after, order_event_window_start() - 1);
    // Start before any placements that straddle the cursor. A placement
    // takes one slot until its native receipt, which must not emit it again.
    auto start = after;
    auto pending = reader.pending.begin();
    if (pending != reader.pending.end()) start = std::min(start, pending->call.acceptance_ordinal - 1);
    detail::OrderReadback::Cursor calls(reader), receipts(reader);
    auto moved = reader.rewind(start, calls);
    const auto append = [&](const native_order::CommandEvent& event, uint64_t ordinal) {
        if (ordinal <= after) return;
        out.push_back({NativeEventKind::Command, ordinal, event, {}, {}});
        auto& copy = *out.back().command;
        if (ordinal == command_ordinal(copy)) return;
        std::visit([ordinal](auto& row) { row.ordinal = ordinal; }, copy);
        if (auto* accepted = std::get_if<native_order::AcceptedEvent>(&copy)) {
            auto definition = std::make_shared<native_order::RequestDefinition>(*accepted->definition);
            definition->birth.acceptance_ordinal = ordinal;
            accepted->definition = std::move(definition);
        }
    };
    auto receipt = moved;
    uint64_t offset = 0;
    visit_commands_after(start, [&](const native_order::CommandEvent& event) {
        const auto native = command_ordinal(event);
        while (moved != reader.size() && calls[moved].call <= native + offset) {
            const auto row = calls[moved];
            append(requests_.history_at(row.index), row.call);
            ++moved;
            ++offset;
        }
        if (receipt != reader.size() && receipts[receipt].receipt == native) {
            ++receipt;
            --offset;
            return false;
        }
        while (pending != reader.pending.end() && pending->call.acceptance_ordinal <= native + offset) {
            append(pending->read(), pending->call.acceptance_ordinal);
            ++pending;
            ++offset;
        }
        append(event, native + offset);
        return false;
    });
    for (; pending != reader.pending.end(); ++pending)
        append(pending->read(), pending->call.acceptance_ordinal);
    return out;
}

uint64_t NativeExecutionConsumer::order_event_window_start() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return windows ? std::max(event_window_start(), windows->order_reader.retired + 1)
                   : event_window_start();
}

void NativeExecutionConsumer::acknowledge_order_events(uint64_t through) noexcept {
    if (!running()) return;
    auto& reader = requests_.instance_->windows->order_reader;
    const auto high = reader.pending.empty() ? event_high_water()
        : next_timeline_ordinal_ - 1 + reader.pending.size();
    reader.acknowledged = std::max(reader.acknowledged.value_or(0), std::min(high, through));
    // The journal still has one retirement policy. An order reader may
    // stop between placements that have not yet reached that journal.
    auto native = *reader.acknowledged;
    if (!reader.pending.empty()) native = std::min(native, reader.pending.front().call.acceptance_ordinal - 1);
    acknowledge_events(native);
}

uint64_t NativeExecutionConsumer::event_high_water() const noexcept {
    // The newest event the run produced, retained or not: the core's last
    // committed ordinal, the last driver point and the last account row. A
    // retention changes what a read returns, never where the stream stands.
    return std::max({requests_.last_ordinal(), last_driver_ordinal_, last_account_ordinal_});
}

void NativeExecutionConsumer::acknowledge_events(uint64_t through_ordinal) noexcept {
    // Before its begin a run has no journal to acknowledge, and once it has
    // ended no boundary is left to retire at: both are no-ops.
    if (!std::holds_alternative<NativeRunning>(state_)) return;
    // A host can only have read what exists; an acknowledgement past the high
    // water must not reach the events that have not happened yet.
    const uint64_t bounded = std::min(through_ordinal, event_high_water());
    events_acknowledged_ = true;
    acknowledged_through_ = std::max(acknowledged_through_, bounded);
}

// At every install, fold new group receipts once, before retirement. Receipt indices are
// absolute. Only an execution leaves any.
void NativeExecutionConsumer::note_committed_events(const native_order::EventRange&) noexcept {
    note_numbers();
#ifndef NDEBUG
    if (group_receipts_.count < requests_.group_effect_receipt_base()) std::abort();
#endif
    const std::size_t receipts = requests_.group_effect_receipt_count();
    if (group_receipts_.count < receipts) {
        StateFold f;
        f.run_base = requests_.identity().run_number;
        f.h = group_receipts_.h;
        for (std::size_t index = group_receipts_.count; index < receipts; ++index) {
            hash_group_effect_receipt(f, requests_.group_effect_receipt(index));
        }
        group_receipts_.h = f.h;
        group_receipts_.count = receipts;
    }
}

// The broker-state hash's closed rows (pineforge-broker-state/v22): each
// row's (entry_time, exit_time, entry_price, exit_price, qty, pnl), in the
// canonical bytes of BrokerStateHashSink, chained over the rows in order.
// A row is final once the applied notification of the execution that booked
// it has returned (closed_rows_final_): its host may still amend it while that
// callback runs -- the source host dates an aggregated chart's exit at the
// chart bar there -- and afterwards only by naming the first row it changed
// (closed_rows_amended; a C++ host that writes the rows can do so). Rows
// removed from the end are found without that: the kernel only appends, so a
// read over fewer rows than the digest took, or a booking below the final mark
// (invoke_applied_callback), forgets the rows from there. A read folds the
// final rows it has not folded into the running digest, once each, and the
// rows past the mark, whose notification is still pending, into its answer
// only.
namespace {
#ifndef NDEBUG
thread_local std::uint64_t closed_row_fold_work = 0;
#endif
void fold_closed_row(BrokerStateHashSink& f, const Trade& row) noexcept {
#ifndef NDEBUG
    ++closed_row_fold_work;
#endif
    f.i(row.entry_time); f.i(row.exit_time);
    f.d(row.entry_price); f.d(row.exit_price);
    f.d(row.qty); f.d(row.pnl);
    // As for the open lot, fold a separate sample only when it
    // carries information beyond the booked pair.
    const bool sampled_up = !std::isnan(row.sampled_max_runup_pct) && row.sampled_max_runup_pct != row.max_runup;
    const bool sampled_down = !std::isnan(row.sampled_max_drawdown_pct)
                           && row.sampled_max_drawdown_pct != row.max_drawdown;
    if (sampled_up || sampled_down) {
        f.d(sampled_up ? row.sampled_max_runup_pct : row.max_runup);
        f.d(sampled_down ? row.sampled_max_drawdown_pct : row.max_drawdown);
    }
}
}  // namespace

#ifndef NDEBUG
std::uint64_t NativeExecutionConsumer::debug_closed_row_fold_work() noexcept {
    return closed_row_fold_work;
}

void NativeExecutionConsumer::reset_debug_closed_row_fold_work() noexcept {
    closed_row_fold_work = 0;
}
#endif

void NativeExecutionConsumer::advance_closed_rows_prefix(
        const TradeLedger& rows) const {
    if (rows.base() != closed_trade_prefix_.base
        || closed_rows_digested_ < rows.base()
        || closed_rows_final_ < rows.base())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "closed-row digest precedes the sealed prefix");
    const std::size_t final_rows = std::min(closed_rows_final_, rows.size());
    if (closed_rows_digested_ > final_rows) rewind_closed_rows(final_rows);
    BrokerStateHashSink f;
    f.h = closed_rows_digest_;
    for (std::size_t index = closed_rows_digested_; index < final_rows; ++index) {
        fold_closed_row(f, rows.numeric_at(index));
        if (closed_row_prefix_.size() == kClosedRowCheckpoints)
            closed_row_prefix_.erase(closed_row_prefix_.begin());
        closed_row_prefix_.push_back(f.h);
    }
    closed_rows_digest_ = f.h;
    closed_rows_digested_ = final_rows;
}

uint64_t NativeExecutionConsumer::closed_rows_digest(
        const TradeLedger& rows) const {
    advance_closed_rows_prefix(rows);
    BrokerStateHashSink f;
    f.h = closed_rows_digest_;
    for (std::size_t index = closed_rows_digested_; index < rows.size(); ++index) {
        fold_closed_row(f, rows.numeric_at(index));
    }
    return f.h;
}

void NativeExecutionConsumer::rewind_closed_rows(std::size_t first) const {
    const std::size_t base = closed_trade_prefix_.base;
    if (first < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "closed-row rewind precedes the sealed prefix");
    // A changed row can have another exit time.
    closed_rows_searched_ = 0;
    if (first >= closed_rows_digested_) return;
    const std::size_t checkpoint_base = closed_rows_digested_ - closed_row_prefix_.size();
    if (first > checkpoint_base) {
        closed_row_prefix_.resize(first - checkpoint_base);
        closed_rows_digest_ = closed_row_prefix_.back();
        closed_rows_digested_ = first;
    } else {
        // No per-trade checkpoint is kept for this part of the mutable tail.
        // The next digest read replays [base, first), then the amended suffix,
        // in the original fold order over the ledger's exact external values.
        closed_row_prefix_.clear();
        closed_rows_digest_ = closed_trade_prefix_.rows_digest;
        closed_rows_digested_ = base;
    }
}

bool NativeExecutionConsumer::closed_rows_digest_holds(
        const TradeLedger& rows) const {
    const std::size_t base = closed_trade_prefix_.base;
    if (rows.base() != base || closed_rows_digested_ < base
        || closed_rows_digested_ > rows.size()
        || closed_row_prefix_.size() > kClosedRowCheckpoints
        || closed_row_prefix_.size() > closed_rows_digested_ - base) return false;
    BrokerStateHashSink f;
    f.h = closed_trade_prefix_.rows_digest;
    for (std::size_t index = base; index < closed_rows_digested_; ++index) {
        fold_closed_row(f, rows.numeric_at(index));
    }
    return f.h == closed_rows_digest_;
}

void NativeExecutionConsumer::verify_closed_rows(const NativeStrategyHost& engine) const {
#ifndef NDEBUG
    // Debug builds re-fold the exact unsealed rows from base, seeded with the
    // immutable prefix digest: an amendment of a final row
    // without naming it aborts here instead of answering a digest no fresh
    // fold reproduces. Rows removed from the end are forgotten first, as a
    // read would.
    if (engine.trades_.size() < closed_rows_digested_)
        rewind_closed_rows(engine.trades_.size());
    if (!closed_rows_digest_holds(engine.trades_)) std::abort();
#else
    (void)engine;
#endif
}

// After every roster command: fold its receipt once, then retire its row
// under Window retention. Full/Commands keep their explicit history readback.
void NativeExecutionConsumer::note_cohort_receipts() noexcept {
    const auto receipts = requests_.cohort_receipt_view();
    const std::size_t base = requests_.cohort_receipt_base();
    const std::size_t total = requests_.cohort_receipt_count();
#ifndef NDEBUG
    if (cohort_receipts_.count < base || cohort_receipts_.count > total) std::abort();
#endif
    StateFold f;
    f.run_base = requests_.identity().run_number;
    f.h = cohort_receipts_.h;
    for (std::size_t index = cohort_receipts_.count; index < total; ++index) {
        hash_cohort_receipt(f, receipts[index - base]);
    }
    cohort_receipts_.h = f.h;
    cohort_receipts_.count = total;
    if (retention() == NativeEventRetention::Window) requests_.retire_cohort_receipts(total);
}

void NativeExecutionConsumer::reject_inherited_on_bar(NativeStrategyHost& engine) {
    try {
        refuse_source_mutation("on_bar");
    } catch (const std::exception& e) {
        render_exception(engine, e);
    }
}

NativeStrategyHost::~NativeStrategyHost() = default;

void NativeStrategyHost::on_bar(const Bar&) {
    NativeExecutionConsumer::bound(*this).reject_inherited_on_bar(*this);
}

namespace {

// A run reads its hours as written, where every comma starts a new grid. So the
// text of a program's hours says first where a comma joins its windows.
void join_windows(NativeRunSpec& spec) {
    spec.session = native_calendar::joined_windows(std::move(spec.session));
    for (auto& day : spec.session_corrections)
        day.second = native_calendar::joined_windows(std::move(day.second));
}

}  // namespace

NativeSetupResult NativeStrategyHost::configure_native(const NativeRunSpec& spec) {
    NativeRunSpec settings = spec;
    join_windows(settings);
    return NativeExecutionConsumer::bound(*this).configure(*this, std::move(settings));
}

NativeSetupResult NativeStrategyHost::configure_native_shared(std::shared_ptr<NativeRunSpec> spec) {
    if (spec) join_windows(*spec);
    return NativeExecutionConsumer::bound(*this).configure_shared(*this, std::move(spec));
}

NativeFxCurveSetupResult NativeStrategyHost::configure_native_fx_curve(
        const NativeFxCurve& curve) {
    return NativeExecutionConsumer::bound(*this).configure_fx_curve(curve);
}

NativeFxCurveSetupResult NativeStrategyHost::configure_native_fx_pairs(
        const std::int64_t* timestamps, const double* rates, std::size_t count) {
    return NativeExecutionConsumer::bound(*this).configure_fx_pairs(timestamps, count, rates, count);
}

std::optional<Bar> NativeStrategyHost::native_series_bar(std::size_t subscription) const {
    return NativeExecutionConsumer::Unmoved(*this).series_bar(subscription);
}

NativeSetupResult NativeStrategyHost::declare_timeframe_subscriptions_result(
        std::vector<NativeTimeframeSubscription> subscriptions) {
    return NativeExecutionConsumer::bound(*this)
        .declare_timeframe_subscriptions(std::move(subscriptions));
}

// The established spelling, kept exactly: same signature, same staging, and
// the same answer this call has always given.
bool NativeStrategyHost::declare_timeframe_subscriptions(
        std::vector<NativeTimeframeSubscription> subscriptions) {
    return declare_timeframe_subscriptions_result(std::move(subscriptions)).status
        == NativeSetupStatus::Applied;
}

NativeSetupResult NativeStrategyHost::declare_auxiliary_feed_result(
        std::optional<NativeAuxiliaryFeed> feed) {
    return NativeExecutionConsumer::bound(*this).declare_auxiliary_feed(std::move(feed));
}

bool NativeStrategyHost::declare_auxiliary_feed(std::optional<NativeAuxiliaryFeed> feed) {
    return declare_auxiliary_feed_result(std::move(feed)).status == NativeSetupStatus::Applied;
}

NativeAuxiliaryAppendResult NativeStrategyHost::append_auxiliary_bars_result(const Bar* bars,
                                                                             std::size_t n) {
    return NativeExecutionConsumer::bound(*this).append_auxiliary_bars(*this, bars, n);
}

// The established spelling, kept exactly.
bool NativeStrategyHost::append_auxiliary_bars(const Bar* bars, std::size_t n) {
    return append_auxiliary_bars_result(bars, n).status == NativeSetupStatus::Applied;
}

void NativeStrategyHost::declare_native_bar_open_hook(bool implemented) {
    as_native_consumer(execution_consumer()).declare_bar_open_hook(implemented);
}

void NativeStrategyHost::declare_native_tick_hook(bool implemented) {
    as_native_consumer(execution_consumer()).declare_tick_hook(implemented);
}

void NativeStrategyHost::declare_native_precommit_hook(bool implemented) {
    as_native_consumer(execution_consumer()).declare_precommit_hook(implemented);
}

std::optional<Bar> NativeStrategyHost::current_partial_bar() const {
    return NativeExecutionConsumer::bound(*this)
        .partial_bar();
}

std::uint64_t NativeStrategyHost::native_recalculation_count() const {
    return NativeExecutionConsumer::bound(*this)
        .recalculation_count();
}

std::uint64_t NativeStrategyHost::native_recalculations_skipped() const {
    return NativeExecutionConsumer::bound(*this)
        .recalculations_skipped();
}

NativeStateView NativeStrategyHost::native_state() const {
    return NativeExecutionConsumer::bound(*this).view();
}

native_order::SubmitResult NativeStrategyHost::submit(const native_order::Request& request) {
    return NativeExecutionConsumer::ordered(*this).submit(*this, request);
}

native_order::ReplaceResult NativeStrategyHost::replace(
        const native_order::RequestHandle& target, const native_order::Request& request) {
    return NativeExecutionConsumer::ordered(*this).replace(*this, target, request);
}

native_order::SubmitResult NativeStrategyHost::submit_market(const native_order::Request& request) {
    return NativeExecutionConsumer::ordered(*this).submit_market(*this, request);
}

native_order::ReplaceResult NativeStrategyHost::replace_market(
        const native_order::RequestHandle& target, const native_order::Request& request) {
    return NativeExecutionConsumer::ordered(*this).replace_market(*this, target, request);
}

native_order::ReplaceResult NativeStrategyHost::replace(
        const native_order::RequestHandle& target, const native_order::Request& request,
        native_order::ReplaceOptions options) {
    return NativeExecutionConsumer::ordered(*this).replace(*this, target, request, options);
}

native_order::ReplaceResult NativeStrategyHost::reprice(
        const native_order::RequestHandle& target, double price) {
    return NativeExecutionConsumer::ordered(*this).reprice(*this, target, price);
}

native_order::CancelResult NativeStrategyHost::cancel(const native_order::RequestHandle& target) {
    return NativeExecutionConsumer::ordered(*this).cancel(*this, target);
}

std::vector<NativeWorkingRequest> NativeStrategyHost::native_working_requests() const {
    return NativeExecutionConsumer::bound(*this)
        .working_requests();
}

std::size_t NativeStrategyHost::cancel_all() {
    return NativeExecutionConsumer::bound(*this).cancel_all(*this);
}

std::size_t NativeStrategyHost::cancel_where(std::string_view comment) {
    return NativeExecutionConsumer::bound(*this).cancel_where(*this, comment);
}

std::size_t NativeStrategyHost::cancel_where(std::string_view text, NativeRequestField field) {
    return NativeExecutionConsumer::bound(*this).cancel_where(*this, text, field);
}

native_order::CohortHandle NativeStrategyHost::cohort_open() {
    return NativeExecutionConsumer::bound(*this).cohort_open(*this);
}

void NativeStrategyHost::cohort_add(
        native_order::CohortHandle cohort, native_order::RequestHandle origin) {
    NativeExecutionConsumer::bound(*this).cohort_add(*this, cohort, std::move(origin));
}

void NativeStrategyHost::cohort_remove(
        native_order::CohortHandle cohort, native_order::RequestHandle origin) {
    NativeExecutionConsumer::bound(*this).cohort_remove(*this, cohort, std::move(origin));
}

std::optional<NativeCurrentPointView> NativeStrategyHost::current_execution_point() const {
    return NativeExecutionConsumer::bound(*this)
        .current_execution_point();
}

std::optional<NativeTrailState> NativeStrategyHost::trail_state(
        const native_order::RequestHandle& target) const {
    return NativeExecutionConsumer::bound(*this)
        .trail_state(target);
}

NativeCurrentExecutionPreview NativeStrategyHost::inspect_current_execution(
        const NativeCurrentExecution& command) const {
    return NativeExecutionConsumer::bound(*this)
        .inspect_current_execution(*this, command);
}

NativeCurrentExecutionPreview NativeStrategyHost::visit_current_execution_profits(
        const NativeCurrentExecution& command, void* context,
        void (*visit)(void*, const double*, std::size_t)) const {
    if (!visit) throw std::invalid_argument("missing profit visitor");
    detail::ScratchArray<double> profits;
    auto result = NativeExecutionConsumer::bound(*this).inspect_current_execution(*this, command, &profits);
    profits.discard_pages();
    visit(context, profits.data(), profits.size());
    return result;
}

NativeCurrentExecutionResult NativeStrategyHost::execute_current(const NativeCurrentExecution& command) {
    return NativeExecutionConsumer::bound(*this).execute_current(*this, command);
}

std::optional<NativeCurrentRefusal> NativeStrategyHost::activate_current_stop_limit(
        const native_order::RequestHandle& target) {
    return NativeExecutionConsumer::bound(*this).activate_current_stop_limit(*this, target);
}

bool NativeStrategyHost::mark_native_report_point(int64_t report_ts) {
    // The host sets the cadence: the run's extremes and its largest position
    // follow its points.
    if (!NativeExecutionConsumer::bound(*this).mark_script_report_point(*this, report_ts)) return false;
    update_equity_extremes();
    return true;
}

NativePhysicalPosition NativeStrategyHost::physical_position() const {
    return NativeExecutionConsumer::Unmoved(*this).position(*this);
}

// R5 gap lane N18: the book lot by lot. A read of what the engine already
// holds — the pyramid entries, their unconsumed entry fee and the excursion
// apply_excursion has sampled — marked at the caller's price with exactly the
// arithmetic of build_close_trade_with_costs(), so a row is the closed row
// before its exit fee. An account that adds lot by lot adds these rows up.
// Nothing is cached and nothing is written: this cannot move a hash.
std::vector<NativeOpenLot> NativeExecutionConsumer::open_lots(
        const NativeStrategyHost& engine, double mark) const {
    mark = engine.position_mark(mark);
    std::vector<NativeOpenLot> out;
    const auto n = engine.pyramid_entries_.size();
    if (n == 0) return out;
    out.reserve(n);
    const bool is_long = engine.position_side_ != PositionSide::SHORT;
    const double point_value = engine.syminfo_.pointvalue;
    const double fx = engine.active_account_currency_fx();
    for (std::size_t i = 0; i < n; ++i) {
        const PyramidEntry& lot = engine.pyramid_entries_[i];
        NativeOpenLot row;
        row.ordinal = i;
        row.entry_incarnation = lot.entry_incarnation;
        row.cycle = engine.position_cycle_seq_;
        row.side = is_long ? native_order::Side::Long : native_order::Side::Short;
        row.entry_label = lot.entry_id;
        row.entry_comment = lot.entry_comment;
        row.entry_time_ms = lot.time;
        row.entry_bar_index = lot.entry_bar_index;
        row.entry_price = lot.price;
        row.signed_units = is_long ? lot.qty : -lot.qty;
        row.entry_commission = engine.open_entry_commission(lot);
        row.mark = mark;
        // Price-points × units, the unit the sampler keeps the lot's extremes
        // in; scaled to account currency once, below, the way the accessors
        // and the closing row scale them.
        double favorable = lot.max_runup;
        double adverse = lot.max_drawdown;
        if (std::isfinite(mark)) {
            const double move = (is_long ? (mark - lot.price) : (lot.price - mark)) * lot.qty;
            row.unrealized_pnl = engine.lot_profit(lot.price, mark, lot.qty, is_long, fx)
                - row.entry_commission;
            favorable = std::max(favorable, move);
            adverse = std::max(adverse, -move);
        }
        row.favorable_excursion = favorable * point_value * fx;
        row.adverse_excursion = adverse * point_value * fx;
        out.push_back(std::move(row));
    }
    return out;
}

std::vector<NativeOpenLot> NativeStrategyHost::native_open_lots(double mark) const {
    return NativeExecutionConsumer::bound(*this)
        .open_lots(*this, mark);
}

NativeRiskState NativeExecutionConsumer::risk_state() const {
    NativeRiskState state;
    if (!risk_limits() || !orders_) return state;
    const auto& counted = limits().state();
    if (const auto stopped = limits().stopped()) {
        state.blocked = true;
        state.reason = static_cast<native_order::RiskLimitKind>(*stopped);
    }
    state.has_day = counted.day.has_value();
    state.day_ordinal = counted.day.value_or(0);
    state.fills_today = counted.fills;
    state.consecutive_loss_days = static_cast<std::uint32_t>(counted.losses.count());
    state.peak_equity = counted.peak.value_or(0.0);
    if (counted.day_open) state.day_open_equity = *counted.day_open;
    // The hook at a day's first opening asks before that opening is booked.
    else if (const auto* at = counted.day ? current_point() : nullptr)
        state.day_open_equity = marked(*downcast_host_, at->price);
    return state;
}

std::optional<double> NativeExecutionConsumer::host_liquidation_price(
        const NativeStrategyHost& engine) const {
    // A host query has no price of its own. It uses the account's current rate.
    if (!orders_) return std::nullopt;
    orders_->rate(engine.active_account_currency_fx());
    return orders_->liquidation_price();
}

std::optional<double> NativeExecutionConsumer::sized_units_preview(
        const native_order::Sized& sized, double price, double equity, double fx) const {
    const auto* spec = spec_ptr();
    if (!spec) return std::nullopt;
    return NativeOrderLink::budget(sized, *spec).units(price * spec->point_value * fx, equity);
}

double NativeStrategyHost::native_marked_equity(double mark) const {
    return NativeExecutionConsumer::Unmoved(*this).marked(*this, mark);
}

std::optional<double> NativeStrategyHost::native_sized_units(
        const native_order::Sized& sized, double price, double equity, double fx) const {
    return NativeExecutionConsumer::bound(*this)
        .sized_units_preview(sized, price, equity, fx);
}

std::optional<double> NativeStrategyHost::native_liquidation_price() const {
    return NativeExecutionConsumer::bound(*this)
        .host_liquidation_price(*this);
}

bool NativeStrategyHost::native_aggregates_input_bars() const {
    return NativeExecutionConsumer::bound(*this).aggregates_input();
}

NativeRiskState NativeStrategyHost::native_risk_state() const {
    return NativeExecutionConsumer::bound(*this)
        .risk_state();
}

std::vector<NativeMarketEvent> NativeStrategyHost::native_order_events(uint64_t after) const {
    return NativeExecutionConsumer::bound(*this).order_events_after(after);
}

uint64_t NativeStrategyHost::native_order_event_window_start() const {
    return as_native_consumer(execution_consumer()).order_event_window_start();
}

void NativeStrategyHost::native_acknowledge_order_events(uint64_t through) {
    as_native_consumer(execution_consumer()).acknowledge_order_events(through);
}

void NativeStrategyHost::native_acknowledge_events(uint64_t through_ordinal) {
    as_native_consumer(execution_consumer()).acknowledge_events(through_ordinal);
}

uint64_t NativeStrategyHost::native_event_window_start() const {
    return as_native_consumer(execution_consumer()).event_window_start();
}

uint64_t NativeStrategyHost::native_events_dropped(NativeEventKind kind) const {
    return as_native_consumer(execution_consumer()).events_dropped(kind);
}

std::vector<NativeMarketEvent> NativeStrategyHost::native_events(uint64_t after_ordinal) const {
    return NativeExecutionConsumer::bound(*this)
        .events_after(after_ordinal);
}

bool NativeStrategyHost::native_visit_events(uint64_t after_ordinal, void* context,
        bool (*visit)(void*, const NativeMarketEvent&)) const {
    return NativeExecutionConsumer::bound(*this).visit_events_after(after_ordinal, context, visit);
}

int64_t NativeStrategyHost::native_decision_floor() const {
    return NativeExecutionConsumer::bound(*this).decision_floor();
}

uint64_t NativeStrategyHost::native_consumed_high_water() const {
    return NativeExecutionConsumer::bound(*this).high_water();
}

uint64_t NativeStrategyHost::native_continuation_hash() const {
    const NativeExecutionConsumer& consumer = NativeExecutionConsumer::bound(*this);
    const uint64_t hash = consumer.calc_continuation_hash();
    // The fold cannot throw: a read of the book that failed inside it was
    // carried by the core, and this is the first reader that can throw it.
    consumer.request_core().rethrow_book_read_failure();
    return hash;
}

uint64_t NativeExecutionConsumer::order_fill_digest(const BacktestEngine& engine) const {
    OpeningMembershipFold<StateFold> f;
    f.run_base = requests_.identity().run_number;
    f.s("pineforge-order-fill-digest/v1");

    f.u(requests_.live().size());
    std::size_t queued = 0;
    try {
        for (const auto& live : requests_.live()) {
            hash_definition(f, live.definition);
            if (f.read_failure) break;
            hash_remaining(f, live.remaining);
            hash_authority(f, live.authority);
            if (f.read_failure) break;
            hash_trigger_state(f, trail_moved(live, queued));
            queued += in_queue(live);
            hash_pending(f, live.pending);
            f.b(live.sizing_units.has_value());
            if (live.sizing_units) f.d(*live.sizing_units);
            f.b(live.sizing_scope.has_value());
            if (live.sizing_scope) f.d(*live.sizing_scope);
            f.b(live.sizing_price.has_value());
            if (live.sizing_price) f.d(*live.sizing_price);
            if (live.asked_units != 0.0) { f.u(4); f.d(live.asked_units); }
        }
        if (!f.read_failure) hash_cohorts(f, requests_);
    } catch (...) {
        f.read_failure = std::current_exception();
    }
    if (f.read_failure) {
        requests_.carry_live_read_failure(std::move(f.read_failure));
        return 0;
    }

    f.u(cohort_receipts_.count);
    f.u(cohort_receipts_.h);
    f.u(requests_.last_incarnation());
    f.u(group_receipts_.count);
    f.u(group_receipts_.h);
    const auto& sums = requests_.event_digest();
    f.u(sums.count);
    f.u(sums.events);
    f.u(sums.fills);
    f.u(engine.broker_fill_event_seq_);

    f.i(static_cast<int64_t>(engine.position_side_));
    f.u(engine.pyramid_entries_.size());
    for (const auto& lot : engine.pyramid_entries_) {
        f.u(lot.entry_incarnation);
        f.i(static_cast<int64_t>(lot.entry_bar_index));
        f.i(lot.time);
        f.d(lot.price);
        f.d(lot.qty);
        f.s(lot.entry_id);
        f.s(lot.entry_comment);
        f.d(lot.entry_commission_paid);
        f.d(lot.entry_commission_count);
        f.d(lot.max_runup);
        f.d(lot.max_drawdown);
        if (lot.uncounted != 0.0) { f.s("lot-uncounted/v1"); f.d(lot.uncounted); }
    }

    f.u(engine.trades_.size());
    f.u(closed_rows_digest(engine.trades_));
    // Publication has always ended the detailed digest. Retirement may
    // now lag it by a partial batch. A completed trailer also counts open
    // rows and the mutable suffix, so only its ledger base is meaningful.
    const auto& receipt = engine.report_sink_state_.receipt;
    if (engine.trades_.base() == 0
        && !(streams_closed_rows(engine) && !receipt.complete && receipt.count_t > 0)) {
        for (std::size_t index = 0; index < engine.trades_.size(); ++index) {
            const Trade trade = engine.trades_.at(index);
            f.u(trade.entry_incarnation);
            f.b(trade.is_long);
            f.i(trade.entry_time);
            f.i(trade.exit_time);
            f.i(static_cast<int64_t>(trade.entry_bar_index));
            f.i(static_cast<int64_t>(trade.exit_bar_index));
            f.d(trade.entry_price);
            f.d(trade.exit_price);
            f.d(trade.qty);
            f.d(trade.pnl);
            f.d(trade.pnl_pct);
            f.d(trade.commission);
            if (trade.entry_commission != 0 || trade.exit_commission != 0) {
                f.d(trade.entry_commission);
                f.d(trade.exit_commission);
            }
            f.d(trade.max_runup);
            f.d(trade.max_drawdown);
            f.s(trade.entry_id);
            f.s(trade.exit_id);
            f.s(trade.entry_comment);
            f.s(trade.exit_comment);
        }
    }
    return f.h;
}

uint64_t NativeStrategyHost::native_order_fill_digest() const {
    return order_fill_digest();
}

void NativeStrategyHost::native_closed_rows_amended(std::size_t first_row) {
    auto& consumer = as_native_consumer(execution_consumer());
    consumer.closed_rows_amended(first_row);
    // Each row shows the result up to it, so that is added up again from here on.
    // The account keeps what its fills have booked.
    trades_.rebuild_close_totals(first_row);
}

// The host excursion and bracket-cause integration: the latch record_script_report_point takes at every
// kernel-recorded report point. Batch teardown moves the consumer into
// Completed after the last point, which would otherwise make the final scalar
// a different fold than the last recorded row.
std::uint64_t NativeStrategyHost::broker_state_hash_projection() const {
    const NativeExecutionConsumer& consumer = NativeExecutionConsumer::bound(*this);
    if (last_script_continuation_valid_) {
        const auto execution = consumer.script_hash(last_script_continuation_hash_);
        // A digest that has waited reads the orders in the file only now.
        if (consumer.digest_unread()) consumer.request_core().rethrow_book_read_failure();
        return broker_state_hash_from_execution_hash(execution);
    }
    const std::uint64_t execution = consumer.continuation_hash();
    // The fold cannot throw: a read of the book that failed inside it was
    // carried by the core and is thrown here, never folded as a hash it cut
    // short.
    consumer.request_core().rethrow_book_read_failure();
    return broker_state_hash_from_execution_hash(execution);
}

// The report gate (NativeStrategyHost::fill_report) answers the latest public run /
// stream_begin CALL. Every such call opens an AttemptScope first. With nothing
// live, it disowns retained rows until begin_ready's reset hands them back; a
// refusal before reset (not Ready, bad bars/option, calendar) reports empty.
// A begun failed run publishes partial rows except for report_sink_failed: later
// reads give empty ReportC, also after finish-time sink failure following run success;
// status, code, arguments and message stay in the run-failure latch. A call entered over
// a live attempt (stream between pushes, callback, input in flight) is refused; it owns
// no rows and leaves rows_current_ alone. Its exit clears batch_current_, so its wrapper
// reads empty. A nested call closes before the outer call, whose exit sets batch_current_
// from its own outcome. Bools only: nothing counts, so nothing wraps; nothing here is
// hashed or read by a run.
bool NativeExecutionConsumer::rows_are_current(const BacktestEngine& engine) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    return consumer == nullptr || consumer->batch_current_;
}

// The explicit snapshot reader: the same fill_report, the same gate, asked for
// the rows' own owner (rows_current_) instead of the latest call's outcome, so
// a live stream's snapshot survives a batch call refused over it.
void NativeExecutionConsumer::fill_snapshot_report(const BacktestEngine& engine,
                                                   ReportC* out) {
    auto* consumer = static_cast<NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (consumer == nullptr) {
        engine.fill_report(out);
        return;
    }
    const bool outcome = consumer->batch_current_;
    consumer->batch_current_ = consumer->rows_current_;
    try {
        engine.fill_report(out);
    } catch (...) {
        consumer->batch_current_ = outcome;
        throw;
    }
    consumer->batch_current_ = outcome;
}

// The selected-window query fence (include/pineforge/query_refusal.hpp). The
// slot's boolean keeps its inline bodies and canonical values: true is no
// selected-run provenance (the constructor's value, and every OFF path's), false
// is selected provenance, and a selected value is query-open only while its
// current consumer holds admitted-open evidence. The predicate reads the slot
// and that one flag in place, so it allocates nothing and no host can see or
// steer it; a null pointer (a copy, which discards the consumer) is closed.
bool NativeExecutionConsumer::selected_query_closed(const BacktestEngine& engine) noexcept {
    const auto& slot = engine.execution_consumer_slot_;
    if (slot.native) return false;
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(slot.ptr.get());
    return consumer == nullptr || !consumer->selected_open_;
}

// Called on the engine's own bound consumer, after admission has accepted the
// run and before its first execution hook: the slot's provenance and this
// consumer's evidence change together, here and nowhere else.
void NativeExecutionConsumer::selected_query_begin_admitted(NativeStrategyHost& engine,
                                                            bool selected) noexcept {
    engine.execution_consumer_slot_.native = !selected;
    selected_open_ = selected;
}

// The terminal seal (Completed, Failed or Aborted): the evidence closes and the
// provenance stays, so a selected engine keeps reading closed.
void NativeExecutionConsumer::selected_query_seal() noexcept {
    selected_open_ = false;
}

// The destructor frees the presentation capture, the only state this consumer
// owns outside its members' own destructors.
NativeExecutionConsumer::~NativeExecutionConsumer() {
    drop_presentation();
}

int NativeExecutionConsumer::report_cache_stats(
        const BacktestEngine& engine, std::uint64_t* resident_bytes,
        std::uint64_t* allocation_bypass_count) noexcept {
    if (!resident_bytes || !allocation_bypass_count || resident_bytes == allocation_bypass_count)
        return -1;
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    const auto bytes = consumer ? consumer->run_cache_diagnostics_.resident_bytes() : 0;
    const auto bypasses = consumer
        ? consumer->run_cache_diagnostics_.allocation_bypass_count() : 0;
    *resident_bytes = bytes;
    *allocation_bypass_count = bypasses;
    return 0;
}

// Frees through NativeStrategyHost::free_report, which deletes exactly what
// capture_presentation (and fill_trades_section before it) allocated, then
// zeroes what free_report leaves (the scalars, the metrics, the lengths of
// arrays that were never allocated) and the kept metric equity length, and
// closes both flags.
void NativeExecutionConsumer::drop_presentation() noexcept {
    NativeStrategyHost::free_report(&presentation_);
    presentation_ = ReportC{};
    presentation_open_trades_.reset();
    presentation_open_trades_len_ = 0;
    presentation_sink_trades_ = false;
    presentation_metric_equity_len_ = 0;
    presentation_metric_curve_.reset();
    presentation_ready_ = presentation_sink_equity_written_ = false;
    selected_results_open_ = false;
}

// A selected capture the engine's own records contradict is a call the engine
// got wrong -- a coded engine_invariant, the way a broken recorder contract is
// coded -- and not a strategy refusal. The five sites in capture_presentation
// (a trade or an open lot entered before T, a pre-T observation that is not the
// untouched account, observations that are not one run, a count that differs
// from the native window script count) use it until the final catalog supplies
// specialized codes for them.
[[noreturn]] static void refuse_selected_capture(const char* text) {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {}, text);
}

// The input NativeStrategyHost::present_report takes, and nothing past it: the same
// trade view, nine diagnostic scalars and equity copy, in the order
// fill_report and fill_metrics_section write them, then the one virtual call. A
// local report holds the work, so a throw (an allocation, or the host's own
// override) frees it and rethrows with presentation_ as it was; only the final
// move, which cannot throw, replaces the capture. The equity length the metrics
// will read is the recorded point count, taken before the one virtual call and
// held in a local the callback cannot reach; it is published beside the capture
// after the last step that can throw, never read back from the report.
//
// A selected generation uses the window's anchor and recorded observations in
// [T, E). Sink OFF keeps its full owned array. With a sink, the immutable prefix
// streams to scratch before the one hook; only a bounded independent tail is
// borrowed by the hook, which sees that window's length. The logical M + 1 and
// the published count remain capture bookkeeping, outside ReportC's C layout.
// Scratch retains all metric points, including any suffix hidden by a shrink.
// Before either build the engine's records are held to the window; a record that
// contradicts it is refused (refuse_selected_capture), never filtered into an
// apparent success: a trade or open lot entered before T, a pre-T observation
// that is not the untouched account, an observation run that is not contiguous,
// or an observation count that is not the native window script count.
void NativeExecutionConsumer::capture_presentation(BacktestEngine& engine) {
    ReportC local{};
    const auto& stores = row_stores();
    const auto recorded = stores.equity.view(engine.equity_curve_);
    const auto points = [&](std::size_t n) {
        return internal::ReportArray<pf_equity_point_t>(n, stores.bytes,
            engine.report_scratch_directory(), engine.scratch_io_policy_for_run());
    };
    int64_t metric_equity_len = 0;
    int64_t metric_observations = 0;
    const bool sink_window = selected_epoch_.admitted_selected
        && engine.report_sink_state_.enabled;
    const bool sink_trades = engine.report_sink_state_.enabled;
    TradeC* open_storage = nullptr;
    int open_count = 0;
    report::PresentationCaptureWindow tail;
    std::unique_ptr<report_sink::ScratchCurveWriter> metric_curve;
    try {
        engine.fill_account_trades(&local);
        if (sink_trades) {
            open_storage = local.trades;
            open_count = local.trades_len;
        }

        local.input_bars_processed = engine.diag_input_bars_processed_;
        local.script_bars_processed = engine.diag_script_bars_processed_;
        local.magnifier_sub_bars_total = engine.diag_magnifier_sub_bars_processed_;
        local.magnifier_sample_ticks_total = engine.diag_magnifier_sample_ticks_processed_;
        local.input_tf_seconds = internal::tf_to_clock_seconds(engine.input_tf_);
        local.script_tf_seconds = engine.script_tf_seconds_;
        local.script_tf_ratio = engine.diag_script_tf_ratio_;
        local.needs_aggregation = engine.diag_needs_aggregation_ ? 1 : 0;
        local.bar_magnifier_enabled = engine.bar_magnifier_enabled_ ? 1 : 0;

        if (selected_epoch_.admitted_selected) {
            const int64_t window_start = selected_epoch_.admitted_window.start_ms;
            const int64_t window_end = selected_epoch_.admitted_window.end_ms;
            if (closed_trade_report_
                && closed_trade_report_->first_entry_time < window_start)
                refuse_selected_capture(
                    "native selected report: a trade was entered before the window start");
            // No position, fill or account change may precede T: a trade row
            // (closed, or the range-end row of an open lot) or an open lot
            // entered before the window is a carry-in.
            for (auto i = engine.trades_.base(); i < engine.trades_.size(); ++i) {
                if (engine.trades_.numeric_at(i).entry_time < window_start)
                    refuse_selected_capture(
                        "native selected report: a trade was entered before the window start");
            }
            engine.range_end_trades_.visit_marks([&](const Trade& row) {
                if (row.entry_time < window_start)
                    refuse_selected_capture(
                        "native selected report: a trade was entered before the window start");
            });
            for (const auto& lot : engine.pyramid_entries_) {
                if (lot.time < window_start)
                    refuse_selected_capture(
                        "native selected report: a position was carried in before the window start");
            }
            // The observations labelled in [T, E), in recorded order, are one
            // contiguous run; every earlier one is the untouched account.
            std::size_t first = 0;
            int64_t observed = 0;
            auto& sink = engine.report_sink_state_;
            if (sink_window && sink.selected_equity_stream) {
                // All released points were judged only after their final
                // execution edit. Judge the still-editable tail on a copy so
                // failed capture never counts it twice or refuses mid-run.
                auto validation = *sink.selected_equity_stream;
                const auto* held = engine.last_equity_point();
                if (held) validation.write_point(*sink.writer, *held, false);
                validation.finish(*sink.writer, selected_epoch_.counts.window_script_bars, false);
                const uint64_t countable =
                    static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
                const uint64_t sizable = static_cast<uint64_t>(
                    std::numeric_limits<std::size_t>::max() / sizeof(pf_equity_point_t));
                if (validation.observations() >= std::min(countable, sizable))
                    refuse_selected_capture(
                        "selected report view: the observation count exceeds the largest curve");
                observed = static_cast<int64_t>(validation.observations());
            } else {
                // Validate final values, including edits to earlier batches.
                report::SelectedCaptureLatches validation(
                    window_start, window_end, engine.initial_capital_);
                recorded.visit(0, recorded.size(),
                    [&](const auto& point) { validation.observe_final(point); });
                validation.validate(selected_epoch_.counts.window_script_bars);
                first = static_cast<std::size_t>(validation.first_index());
                observed = static_cast<int64_t>(validation.observations());
            }
            metric_observations = observed;
            if (sink_window) {
                // Match the array builder's count/size refusal before M + 1.
                const uint64_t countable =
                    static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
                const uint64_t sizable = static_cast<uint64_t>(
                    std::numeric_limits<std::size_t>::max() / sizeof(pf_equity_point_t));
                if (static_cast<uint64_t>(observed) >= std::min(countable, sizable))
                    refuse_selected_capture(
                        "selected report view: the observation count exceeds the largest curve");
                metric_equity_len = observed + 1;
                const int64_t window_len =
                    std::min(metric_equity_len, kSelectedPresentationWindowPoints);
                const int64_t interior_len = metric_equity_len - window_len;
                if (sink.selected_equity_stream) {
                    tail.bind(metric_equity_len);
                    const auto prefix = engine.report_sink_equity_scratch_region();
                    const auto* held = engine.last_equity_point();
                    const bool held_in_window = held && held->time_ms >= window_start
                        && held->time_ms < window_end;
                    const int64_t prefix_tail = window_len - (held_in_window ? 1 : 0);
                    if (prefix.point_count + (held_in_window ? 1 : 0) != metric_equity_len)
                        refuse_selected_capture(
                            "native selected report: scratch metric point count differs from capture");
                    report_sink::read_scratch_points(
                        prefix, interior_len, tail.data(), prefix_tail);
                    if (held_in_window) tail[static_cast<std::size_t>(prefix_tail)] = *held;
                } else {
                    metric_curve = std::make_unique<report_sink::ScratchCurveWriter>(sink.scratch_dir);
                    const auto stage = [&](const pf_equity_point_t& point) {
                        tail.append_final(point, [&](const pf_equity_point_t& released) {
                            metric_curve->append(released);
                        });
                    };
                    stage({window_start, engine.initial_capital_, 0.0});
                    recorded.visit(first, observed, stage);
                }
                local.equity_curve = tail.data();
                local.equity_curve_len = window_len;
            } else {
                if (observed == std::numeric_limits<std::int64_t>::max()
                    || static_cast<std::uint64_t>(observed)
                        >= std::numeric_limits<std::size_t>::max() / sizeof(pf_equity_point_t))
                    refuse_selected_capture(
                        "selected report view: the observation count exceeds the largest curve");
                metric_equity_len = local.equity_curve_len = observed + 1;
                auto curve = points(metric_equity_len);
                curve.append({window_start, engine.initial_capital_, 0.0});
                curve.append_range(recorded, first, observed);
                local.equity_curve = curve.finish();
            }
        } else if (engine.report_sink_state_.equity_scratch) {
            const auto* held = engine.last_equity_point();
            metric_equity_len = engine.report_sink_equity_scratch_region().point_count
                + (held ? 1 : 0);
            metric_observations = metric_equity_len;
            local.equity_curve_len = held ? 1 : 0;
            auto curve = points(local.equity_curve_len);
            if (held) curve.append(*held);
            local.equity_curve = curve.finish();
        } else {
            const int64_t n = static_cast<int64_t>(recorded.size());
            metric_equity_len = n;
            metric_observations = n;
            local.equity_curve_len = n;
            auto curve = points(n);
            curve.append_range(recorded, 0, n);
            local.equity_curve = curve.finish();
        }
        if (sink_window) {
            const int64_t window_len = local.equity_curve_len;
            engine.present_report(&local);
#ifndef NDEBUG
            // The hook borrows this bounded window: it may edit or shrink it,
            // but may neither replace its storage nor expose additional points.
            if (local.equity_curve != tail.data() || local.equity_curve_len < 0
                || local.equity_curve_len > window_len)
                refuse_selected_capture(
                    "native selected report: presentation exceeded its tail window");
#endif
            local.equity_curve = nullptr; // borrowed stack storage is never freed
            local.equity_curve_len = tail.published_count(local.equity_curve_len);
            // Metrics keep the full pre-hook count and every edited slot, even
            // when the hook hides part or all of its window from publication.
            auto& sink = engine.report_sink_state_;
            if (sink.selected_equity_stream) {
                const auto* held = engine.last_equity_point();
                const auto& window = selected_epoch_.admitted_window;
                if (held && held->time_ms >= window.start_ms && held->time_ms < window.end_ms)
                    engine.stage_report_sink_equity_point(*held);
                sink.equity_scratch->replace_tail(
                    tail.data(), static_cast<std::size_t>(window_len));
                sink.equity_scratch->flush();
                // One file for recording and metrics. No replay/copy of the
                // immutable prefix, and no second writer batch at capture.
                metric_curve = std::move(sink.equity_scratch);
                sink.equity_tail_stored = false;
            } else {
                tail.emit_final_tail([&](const pf_equity_point_t& point) {
                    metric_curve->append(point);
                });
                metric_curve->flush();
            }
        } else if (selected_epoch_.admitted_selected) {
            engine.present_report(&local);
        } else {
            engine.present_report_equity_tail(&local);
            if (engine.report_sink_state_.equity_scratch)
                engine.stage_report_sink_equity_tail(&local);
        }
        if (sink_trades
            && (local.trades != open_storage || local.trades_len != open_count))
            refuse_selected_capture(
                "native sink report: presentation changed its open-lot view");
        // Freeze metrics with the final presentation. Reads copy this block;
        // they never walk the curve or consult mutable execution fields again.
        // Keep the pre-hook metric count, including a hidden presented suffix.
        if (report_every_look_) engine.take_points();
        const auto extremes = selected_epoch_.admitted_selected
            ? engine.report_sink_state_.equity_prefix : engine.taken_.best;
        const auto* path = report_every_look_ ? &extremes : nullptr;
        const bool counted = engine.range_end_trades_.counted();
        if (selected_epoch_.admitted_selected) {
            if (metric_curve) {
                const metrics::SpillCurve curve(metric_curve->region());
                const auto& window = selected_epoch_.admitted_window;
                report::SelectedCaptureLatches final_values(
                    window.start_ms, window.end_ms, engine.initial_capital_);
                if (closed_trade_report_)
                    final_values.note_trade(closed_trade_report_->first_entry_time);
                for (auto i = engine.trades_.base(); i < engine.trades_.size(); ++i)
                    final_values.note_trade(engine.trades_.numeric_at(i).entry_time);
                internal::ReportTradeRows::visit(local.trades, local.trades_len,
                    [&](const TradeC& row) { final_values.note_trade(row.entry_time); });
                for (const auto& lot : engine.pyramid_entries_)
                    final_values.note_open_lot(lot.time);
                // The anchor is not an observation. Judge every final metric
                // observation, including the suffix hidden by a shrink, before
                // a fold can encounter an invalid presented coordinate.
                for (int64_t i = 1; i < metric_equity_len; ++i)
                    final_values.observe_final(curve[i]);
                final_values.validate(selected_epoch_.counts.window_script_bars);
                internal::compute_selected_report_metrics(
                    local.metrics, local.trades, local.trades_len, curve, metric_equity_len,
                    local.net_profit, engine.initial_capital_, engine.chart_timezone_,
                    selected_first_open_, selected_last_close_,
                    engine.bars_in_market_, metric_observations, path,
                    internal::ReportTradeRows::window(local.trades), engine.closing_equity(), engine.first_fill(),
                    counted, engine.arithmetic());
                engine.observe_metrics_curve_v1(curve, metric_equity_len, &local.metrics.equity);
            } else {
                internal::compute_report_metrics(
                    local.metrics, local.trades, local.trades_len,
                    local.equity_curve, metric_equity_len, local.net_profit,
                    engine.initial_capital_, engine.chart_timezone_,
                    selected_first_open_, selected_last_close_,
                    engine.bars_in_market_, metric_observations, path,
                    internal::ReportTradeRows::window(local.trades), engine.closing_equity(), engine.first_fill(),
                    counted, engine.arithmetic());
                internal::visit_report_curve(local.equity_curve, metric_equity_len,
                    [&](const auto& curve) {
                        engine.observe_metrics_curve_v1(curve, metric_equity_len, &local.metrics.equity);
                    });
            }
        } else if (engine.report_sink_state_.equity_scratch) {
            engine.compute_report_sink_metrics(&local, metric_equity_len,
                engine.cache_policy_for_run().equity_curve_pages);
        } else {
            internal::compute_report_metrics(
                local.metrics, local.trades, local.trades_len,
                local.equity_curve, metric_equity_len, local.net_profit,
                engine.initial_capital_, engine.chart_timezone_,
                engine.first_bar_open_, engine.current_bar_.close, engine.bars_in_market_,
                metric_equity_len, path, internal::ReportTradeRows::window(local.trades),
                engine.closing_equity(), engine.first_fill(), counted, engine.arithmetic());
            internal::visit_report_curve(local.equity_curve, metric_equity_len,
                [&](const auto& curve) {
                    engine.observe_metrics_curve_v1(curve, metric_equity_len, &local.metrics.equity);
                });
        }
        if (sink_trades && (selected_epoch_.admitted_selected
            || !engine.report_sink_state_.equity_scratch)) {
            engine.compute_report_sink_trade_metrics(
                &local, open_storage, open_count);
        }
        engine.account_unmarked_entries(local);
        // Omitted rows must never publish empty trade metrics. Judge after
        // the sink fold, which supplies trade metrics without resident rows.
        if (engine.report_mode_ != ReportMode::FULL
            && local.metrics.all.num_trades != local.total_trades - engine.uncounted_open_rows())
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "summary trade metrics differ from the logical trade count");
        if (sink_trades) {
            // The sink view is borrowed for in-place range-end edits only.
            // Its count is bounded by the open lots; no history may be exposed.
            if (!sink_window && engine.report_sink_state_.equity_scratch) {
                internal::ReportArray<pf_equity_point_t>::release(local.equity_curve);
                local.equity_curve = nullptr;
            }
        }
    } catch (...) {
        if (sink_trades) local.trades = open_storage;
        if (sink_window) local.equity_curve = nullptr;
        NativeStrategyHost::free_report(&local);
        throw;
    }
    drop_presentation();
    if (sink_trades) {
        presentation_open_trades_.reset(local.trades);
        presentation_open_trades_len_ = local.trades_len;
        presentation_sink_trades_ = true;
        local.trades = nullptr;
        local.trades_len = 0;
    }
    presentation_ = local;
    presentation_metric_equity_len_ = metric_equity_len;
    presentation_metric_curve_ = std::move(metric_curve);
    presentation_ready_ = true;
}

// The report read's reentry barrier (declared beside rows_are_current): asked
// before the row gate. The slot is read in place and nothing is created; a read
// from inside a capture or an observer call is refused whole, latched for the
// terminal helper, and never reaches present_report again.
bool NativeExecutionConsumer::refuse_report_in_dispatch(const BacktestEngine& engine,
                                                        ReportC* out) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (consumer == nullptr || !consumer->selected_epoch_.dispatching) return false;
    consumer->selected_epoch_.dispatch_reentry_refused = true;
    *out = ReportC{};
    return true;
}

// A generation admitted with an observer that has closed: Sealed (it failed, or
// the observer or the receipt did) or Results. Its boundary is behind it, so a
// report read must never dispatch the host's present_report again, selected
// window or not.
bool NativeExecutionConsumer::observed_epoch_sealed() const noexcept {
    const std::uint32_t phase = selected_epoch_.observation.phase;
    return selected_epoch_.phase_observed && (phase == kEpochSealed || phase == kEpochResults);
}

// The capture may be published only for the generation that opened its results:
// phase Results with no fault, the capture ready and its results open. A
// failed, aborted or observer-faulted generation is Sealed and holds neither.
bool NativeExecutionConsumer::capture_readable() const noexcept {
    return presentation_ready_ && selected_results_open_
        && selected_epoch_.observation.phase == kEpochResults
        && selected_epoch_.observation.fault_stage == kEpochFaultNone;
}

bool NativeExecutionConsumer::report_sink_open_trades(
        const BacktestEngine& engine, const TradeC*& rows, int& count) noexcept {
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(
        engine.execution_consumer_slot_.ptr.get());
    if (!consumer || !consumer->capture_readable() || !consumer->presentation_sink_trades_)
        return false;
    rows = consumer->presentation_open_trades_.get();
    count = consumer->presentation_open_trades_len_;
    return true;
}

// The selected-window report (declared beside rows_are_current). The slot is
// read in place, as selected_query_closed reads it, and no consumer is ever
// created or asked for: a copied value has none and reads the empty report.
// Two engines are served from here: one with closed selected provenance, and one
// with no provenance (the OFF value of the slot) whose latest generation was
// admitted with an observer and has closed -- observer-only, whose state-hash
// queries stay open. Everything else, a handle that never opted in and a
// generation admitted with neither a window nor an observer included, returns
// false and reports exactly as it always did.
bool NativeExecutionConsumer::fill_selected_report(const BacktestEngine& engine,
                                                   ReportC* out) {
    const auto& slot = engine.execution_consumer_slot_;
    const auto* consumer = static_cast<const NativeExecutionConsumer*>(slot.ptr.get());
    if (slot.native) {
        if (consumer == nullptr) return false;
        if (!consumer->observed_epoch_sealed()) {
            if (!consumer->streams_closed_rows(engine)) return false;
            consumer->fill_streamed_report(engine, out);
            return true;
        }
    } else if (!selected_query_closed(engine)) {
        return false;
    }
    if (consumer == nullptr || !consumer->capture_readable()) {
        *out = ReportC{};
        return true;
    }

    // The capture's scalars come across by value; array pointers start null,
    // so a throw frees only storage this call allocated. A sink's E records
    // already exist; metrics were frozen at capture.
    // Sink-off reads copy both arrays; sink reads return the frozen scalars.
    // present_report is never called at read.
    const ReportC& captured = consumer->presentation_;
    const bool scratch_equity = consumer->presentation_sink_equity_written_;
    const bool sink_equity = scratch_equity
        && (engine.report_sink_state_.enabled || engine.report_sink_state_.receipt.complete);
    const bool ordinary_sink = !consumer->selected_epoch_.admitted_selected
        && engine.report_sink_state_.equity_scratch != nullptr;
    const bool captured_sink_trades = consumer->presentation_sink_trades_;
    const bool sink_trades = captured_sink_trades
        && (engine.report_sink_state_.enabled || engine.report_sink_state_.receipt.complete);
    const bool borrow_captured_trades = !captured_sink_trades && engine.report_sink_state_.enabled;
    // The presentation may publish a different length than metrics use.
    // Sink-off storage covers their maximum; a sink reads the presented
    // metric scratch region. The captured lengths keep their preexisting
    // roles even when a custom presentation shrinks the published curve.
    const int64_t metric_equity_len = consumer->presentation_metric_equity_len_;
    const int64_t equity_storage_len = std::max(captured.equity_curve_len, metric_equity_len);
    ReportC local = captured;
    local.trades = nullptr;
    local.security_diag = nullptr;
    local.trace = nullptr;
    local.trace_names = nullptr;
    local.equity_curve = nullptr;
    local.broker_state_hash = nullptr;
    try {
        if (captured_sink_trades && !sink_trades) {
            // Removing the sink explicitly requests an array again. Rebuild
            // closed rows from the ledger and preserve the one presented open
            // view without calling the hook a second time.
            engine.fill_trades_section(&local);
            if (consumer->presentation_open_trades_len_ > 0) {
                auto* first = local.trades + engine.trades_.size();
                auto* next = first;
                const auto window = internal::ReportTradeRows::window(local.trades);
                internal::ReportTradeRows::visit(consumer->presentation_open_trades_.get(),
                    consumer->presentation_open_trades_len_, [&](const TradeC& row) {
                        *next++ = row;
                        if (window && static_cast<std::size_t>(next - first) == window) {
                            internal::ReportTradeRows::drop(first, window);
                            first = next;
                        }
                    });
            }
            local.net_profit = captured.net_profit;
            local.total_trades = captured.total_trades;
        } else if (captured.trades != nullptr && captured.trades_len > 0) {
            // A sink installed AFTER a sink-off capture can use that immutable
            // array directly for metrics too. Only sink-off callers own a copy.
            if (borrow_captured_trades) local.trades = captured.trades;
            else {
                internal::ReportTradeRows copy(captured.trades_len,
                    engine.trade_cache_policy_for_run().report_trade_pages,
                    engine.report_scratch_directory(), engine.scratch_io_policy_for_run());
                internal::ReportTradeRows::visit(captured.trades, captured.trades_len,
                    [&](const TradeC& row) { copy.append(row); });
                local.trades = copy.finish();
            }
        }
        if (captured.equity_curve != nullptr && equity_storage_len > 0
            && !sink_equity && !ordinary_sink) {
            internal::ReportArray<pf_equity_point_t> copy(equity_storage_len,
                consumer->row_stores().bytes, engine.report_scratch_directory(),
                engine.scratch_io_policy_for_run());
            internal::visit_report_curve(captured.equity_curve, equity_storage_len,
                [&](const auto& curve) {
                    for (std::int64_t i = 0; i < equity_storage_len; ++i) copy.append(curve[i]);
                });
            local.equity_curve = copy.finish();
        }
        if (scratch_equity && !sink_equity && equity_storage_len > 0) {
            // Removing the sink explicitly requests the compatibility array.
            // The frozen metrics need no point source at report read.
            const auto curve = consumer->make_selected_metric_curve();
            if (equity_storage_len > curve.size())
                refuse_selected_capture("native selected report: published curve exceeds scratch storage");
            internal::ReportArray<pf_equity_point_t> copy(equity_storage_len,
                consumer->row_stores().bytes, engine.report_scratch_directory(),
                engine.scratch_io_policy_for_run());
            for (std::int64_t i = 0; i < equity_storage_len; ++i)
                copy.append(curve[i]);
            local.equity_curve = copy.finish();
        }
        if (borrow_captured_trades) {
            local.trades = nullptr;
            local.trades_len = 0;
        }
        engine.fill_security_diag_section(&local);
        engine.fill_trace_section(&local);
        engine.fill_recorded_hashes(&local);
    } catch (...) {
        if (borrow_captured_trades) local.trades = nullptr;
        NativeStrategyHost::free_report(&local);
        throw;
    }
    if (sink_equity || ordinary_sink) local.equity_curve_len = 0;
    *out = local;
    return true;
}

// The observer and selected-window accessors (declared beside
// fill_selected_report; pineforge/execution_observer.h and selected_window.h
// are their C faces). This is the storage and the four bridges, not the
// lifecycle: nothing here mints a counter, moves a phase, admits a run,
// captures, seals or calls an observer, so a consumer answers as a fresh one
// does until the lifecycle writes selected_epoch_.
//
// Whether a setter must refuse as nonquiescent: the barriers the begin and
// attempt paths already keep, the epoch's own dispatch flag, and the persisted
// phases that say a run is Executing (1) or Capturing (2). A Sealed (3) or
// Results (4) phase alone is not busy: that generation is over, and a setter
// writes only the pending state. A refusal on this answer is an ordinary
// accessor refusal -- it latches no failure and rewrites no outcome.
bool NativeExecutionConsumer::selected_epoch_busy() const noexcept {
    return preparing_begin_ || in_callback_ || processing_input_ || in_attempt_call_
        || running_spec_ != nullptr || std::holds_alternative<NativeRunning>(state_)
        || selected_epoch_.dispatching
        || selected_epoch_.observation.phase == 1 || selected_epoch_.observation.phase == 2;
}

// The setters' gate (declared with selected_epoch_). The consumer is looked up
// in the slot first; only a descriptor to store may bind a missing one, through
// the engine's own lazy path, and a throw there leaves the slot as it was.
int NativeExecutionConsumer::gate_selected_setter(BacktestEngine* engine, bool bind_missing,
                                                  NativeExecutionConsumer** out) noexcept {
    *out = nullptr;
    if (engine->execution_contract() != PF_EXECUTION_CONTRACT_NATIVE_MARKET_V1) return -2;
    auto* consumer =
        static_cast<NativeExecutionConsumer*>(engine->execution_consumer_slot_.ptr.get());
    if (consumer == nullptr) {
        if (!bind_missing) return 0;
        try {
            consumer = static_cast<NativeExecutionConsumer*>(&engine->execution_consumer());
        } catch (...) {
            return -4;
        }
    }
    if (consumer->selected_epoch_busy()) return -3;
    *out = consumer;
    return 0;
}

// Only a descriptor of exactly this layout is copied (size and version are read
// first), the copy is judged whole, and the stored descriptor is replaced by one
// assignment of that same copy after every refusal has been passed, so a refusal
// leaves the registration as it was. A null descriptor stores a zero one and
// clears the flag; it never touches phase_observed.
int NativeExecutionConsumer::set_execution_observer_v1(
    BacktestEngine* engine, const pf_execution_observer_v1* observer) noexcept {
    if (engine == nullptr) return -1;
    pf_execution_observer_v1 next{};
    if (observer != nullptr) {
        if (observer->struct_size != sizeof(pf_execution_observer_v1) || observer->version != 1)
            return -1;
        next = *observer;
        if (next.before_results == nullptr) return -1;
        // Refuse either SUMMARY_ONLY mode before binding or replacing an observer.
        // Only the pending legacy mode configures the next run.
        if (engine->report_mode_ == ReportMode::SUMMARY_ONLY
            || engine->pending_equity_report_mode() == ReportMode::SUMMARY_ONLY)
            return -2;
    }
    NativeExecutionConsumer* consumer = nullptr;
    const int refusal = gate_selected_setter(engine, observer != nullptr, &consumer);
    if (refusal != 0) return refusal;
    // No consumer and nothing to store: a clear of nothing, accepted as it is.
    if (consumer == nullptr) return 0;
    consumer->selected_epoch_.observer = next;
    consumer->selected_epoch_.observer_registered = observer != nullptr;
    return 0;
}

// The slot is read in place: a missing consumer reads as a fresh one, and no
// consumer is created. The snapshot is built in a local and assigned once.
int NativeExecutionConsumer::execution_observation_v1(
    const BacktestEngine* engine, pf_execution_observation_v1* out) noexcept {
    if (engine == nullptr || out == nullptr) return -1;
    if (out->struct_size != sizeof(pf_execution_observation_v1) || out->version != 1) return -1;
    pf_execution_observation_v1 local{};
    local.struct_size = static_cast<std::uint32_t>(sizeof local);
    local.version = 1;
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine->execution_consumer_slot_.ptr.get());
    if (consumer != nullptr) local = consumer->selected_epoch_.observation;
    *out = local;
    return 0;
}

// Same discipline as the observer setter, with the window's structural bounds
// (calendar alignment and supplied feeds are the harness's preflight). Only T
// and E are taken from the caller; the stored descriptor's header is the native
// one. Clearing never touches admitted_selected.
int NativeExecutionConsumer::set_selected_window_v1(
    BacktestEngine* engine, const pf_selected_window_config_v1* config) noexcept {
    if (engine == nullptr) return -1;
    pf_selected_window_config_v1 next{};
    if (config != nullptr) {
        if (config->struct_size != sizeof(pf_selected_window_config_v1) || config->version != 1)
            return -1;
        // JSON-safe integer milliseconds, T < E: 2^53 - 1 is the largest integer
        // a double, and so a JSON number, holds exactly.
        constexpr std::int64_t kJsonSafeMs = 9007199254740991LL;
        const std::int64_t start_ms = config->start_ms;
        const std::int64_t end_ms = config->end_ms;
        if (start_ms < -kJsonSafeMs || start_ms >= end_ms || end_ms > kJsonSafeMs) return -1;
        next.struct_size = static_cast<std::uint32_t>(sizeof next);
        next.version = 1;
        next.start_ms = start_ms;
        next.end_ms = end_ms;
    }
    NativeExecutionConsumer* consumer = nullptr;
    const int refusal = gate_selected_setter(engine, config != nullptr, &consumer);
    if (refusal != 0) return refusal;
    if (consumer == nullptr) return 0;
    consumer->selected_epoch_.pending_window = next;
    consumer->selected_epoch_.window_configured = config != nullptr;
    return 0;
}

// Latest-attempt access, not the explicit stream snapshot. The counts are
// readable only while the latest attempt owns successful selected results: the
// configuration was admitted, the capture is ready and open, the latest call
// began, and the observation reads phase Results with outcome ResultsOpen for a
// generation that is both the latest and this attempt's, under the serial that
// owns the epoch. Anything else is -2 with the caller's output untouched. The
// three identities are overwritten from the same observation that was judged,
// so the snapshot is one.
int NativeExecutionConsumer::selected_window_counts_v1(
    const BacktestEngine* engine, pf_selected_window_counts_v1* out) noexcept {
    if (engine == nullptr || out == nullptr) return -1;
    if (out->struct_size != sizeof(pf_selected_window_counts_v1) || out->version != 1) return -1;
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine->execution_consumer_slot_.ptr.get());
    if (consumer == nullptr) return -2;
    const NativeSelectedEpoch& epoch = consumer->selected_epoch_;
    const pf_execution_observation_v1& seen = epoch.observation;
    if (!epoch.admitted_selected || !consumer->selected_results_open_
        || !consumer->presentation_ready_ || !consumer->batch_current_
        || seen.phase != 4 || seen.attempt_outcome != 4
        || seen.run_generation == 0 || seen.attempt_generation != seen.run_generation
        || seen.attempt_serial != epoch.owner_serial) {
        return -2;
    }
    pf_selected_window_counts_v1 local = epoch.counts;
    local.run_generation = seen.run_generation;
    local.attempt_serial = seen.attempt_serial;
    local.attempt_generation = seen.attempt_generation;
    *out = local;
    return 0;
}

// The source adapter's read (declared with the accessors above). The slot is
// read in place; the configuration is copied only when its flag says it exists.
bool NativeExecutionConsumer::selected_window_pending(
    const BacktestEngine& engine, pf_selected_window_config_v1* out) noexcept {
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
    if (out == nullptr || consumer == nullptr || !consumer->selected_epoch_.window_configured)
        return false;
    *out = consumer->selected_epoch_.pending_window;
    return true;
}

// Walk the FINAL recorded values through the selected latches.
// Presentation edits only the capture's bounded independent tail; the full
// metric curve is already in private scratch. E emission reads it in bounded
// chunks; the engine's held point is never edited by presentation.

bool NativeExecutionConsumer::capture_selected_sink(NativeStrategyHost& engine) {
    auto& sink = engine.report_sink_state_;
    if (!selected_epoch_.admitted_selected || !sink.enabled) return false;
    if (!sink.writer || sink.receipt.complete)
        refuse_selected_capture("native selected report: no active report sink at capture");
    try {
        // Preserve the pre-hook refusal order and the single presentation.
        // The kernel recorder already owns the scratch prefix; capture stages
        // its edited suffix and transfers that writer to the metric snapshot.
        capture_presentation(engine);
        if (!presentation_metric_curve_)
            refuse_selected_capture("native selected report: scratch metric curve is missing");
        const auto region = presentation_metric_curve_->region();
        if (region.point_count != presentation_metric_equity_len_)
            refuse_selected_capture(
                "native selected report: scratch metric point count differs from capture");
        // One stack batch, independent of M. Avoid retaining a second heap
        // cache alongside the scratch writer during the measured capture.
        std::array<pf_equity_point_t, report_sink::kScratchWindowPoints> batch;
        int64_t batch_first = 0;
        int64_t batch_count = 0;
        const auto point_at = [&](int64_t index) {
            if (index < batch_first || index - batch_first >= batch_count) {
                batch_first = index;
                batch_count = std::min<int64_t>(
                    region.point_count - index, report_sink::kScratchWindowPoints);
                report_sink::read_scratch_points(region, batch_first, batch.data(), batch_count);
            }
            return batch[static_cast<std::size_t>(index - batch_first)];
        };
        const auto& window = selected_epoch_.admitted_window;
        report::SelectedReportStream stream(window.start_ms, window.end_ms,
                                            engine.initial_capital_);
        if (closed_trade_report_)
            stream.note_trade(closed_trade_report_->first_entry_time);
        for (auto i = engine.trades_.base(); i < engine.trades_.size(); ++i)
            stream.note_trade(engine.trades_.numeric_at(i).entry_time);
        internal::ReportTradeRows::visit(presentation_open_trades_.get(), presentation_open_trades_len_,
            [&](const TradeC& row) { stream.note_trade(row.entry_time); });
        for (const auto& lot : engine.pyramid_entries_)
            stream.note_open_lot(lot.time);

        // Pre-T/gap/count validation already finished before presentation.
        // Recheck the final presented observations as L17b did; only the
        // scratch metric points are needed, never the execution vector.
        for (int64_t i = 1; i < presentation_metric_equity_len_; ++i)
            stream.write_point(*sink.writer, point_at(i), false);
        stream.finish(*sink.writer, selected_epoch_.counts.window_script_bars, false);
        // Validation uses the final observations; publication uses the exact
        // presented prefix, including the anchor even for M = 0 or M = 1.
        for (int64_t i = 0; i < presentation_.equity_curve_len; ++i) {
            sink.writer->write_e(point_at(i));
            if (engine.report_replay_state()) engine.write_report_replay_equity(point_at(i));
            ++sink.receipt.count_e;
        }
        presentation_sink_equity_written_ = true;
        // L6b-1 finishes T and the trailer at the successful report fill. An
        // observer fault after this capture therefore cannot publish a trailer.
    } catch (const report_sink::WriterError& error) {
        sink.writer.reset();
        throw coded<std::runtime_error>(error.run_failure(), error.what());
    } catch (...) {
        sink.writer.reset();
        throw;
    }
    return true;
}

// The only source factory over the scratch owner.
// The region is the FINAL selected metric curve, independent of the sink's
// published E count. Its descriptor remains live across repeated report reads.
metrics::SpillCurve NativeExecutionConsumer::make_selected_metric_curve() const {
    if (!presentation_metric_curve_)
        refuse_selected_capture("native selected report: scratch metric curve is missing");
    const auto region = presentation_metric_curve_->region();
    if (region.point_count != presentation_metric_equity_len_)
        refuse_selected_capture("native selected report: scratch metric point count differs from capture");
    return metrics::SpillCurve(region);
}

namespace {
// Seal-time wire projection consumes the same TradeC view as the finalizer.
// Identity strings stay on Trade and are consumed by write_t.
template<class Result, class Row>
Result closed_trade_record(const Row& row) {
    Result result{};
    result.entry_time = row.entry_time;
    result.exit_time = row.exit_time;
    result.entry_price = row.entry_price;
    result.exit_price = row.exit_price;
    result.pnl = row.pnl;
    result.pnl_pct = row.pnl_pct;
    result.is_long = row.is_long ? 1 : 0;
    result.max_runup = row.max_runup;
    result.max_drawdown = row.max_drawdown;
    result.qty = row.qty;
    result.commission = row.commission;
    result.entry_bar_index = row.entry_bar_index;
    result.exit_bar_index = row.exit_bar_index;
    result.open_at_end = row.open_at_end ? 1 : 0;
    result.entry_commission = row.entry_commission;
    return result;
}
} // namespace

bool NativeExecutionConsumer::streams_closed_rows(const BacktestEngine& engine) const noexcept {
    return engine.report_sink_state_.enabled
        && engine.report_sink_state_.trade_history_streamable;
}

// The scratch directory the sink bound at setup (set_report_sink_v1
// resolves a null directory to the sink path's parent); the consumer is the
// friend that may read the private sink state.
const std::string& NativeExecutionConsumer::report_scratch_directory(
        const BacktestEngine& engine) const noexcept {
    return engine.report_sink_state_.scratch_dir;
}

std::size_t NativeExecutionConsumer::closed_rows_sealable(
        const TradeLedger& rows, std::int64_t script_bar_open) const {
    const std::size_t base = rows.base();
    if (closed_rows_final_ < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade seal fold mark precedes the resident base");
    std::size_t tail = rows.size();
    if (tail - base > 1) {
        --tail;
        const auto last_exit = rows.seal_time(tail);
        while (tail > base && rows.seal_time(tail - 1) == last_exit) --tail;
    }
    const std::size_t keep_from = tail > base ? tail - 1 : base;
    const std::size_t limit = std::min(keep_from, closed_rows_final_);
    std::size_t next = base;
    while (next < limit && rows.seal_time(next) < script_bar_open) ++next;
    // Only the last block and the row before it are left. They stay until another trade closes.
    if (next == keep_from) closed_rows_searched_ = rows.size();
    return next;
}

void NativeExecutionConsumer::write_streamed_trade(
        const BacktestEngine& engine, std::size_t global, const TradeC& row) const {
    auto& sink = engine.report_sink_state_;
    if (!sink.writer || sink.receipt.complete
        || global > static_cast<std::size_t>(std::numeric_limits<int>::max())
        || sink.receipt.count_t != static_cast<std::int64_t>(global))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade sink cursor does not match the global row");
    const Trade identity = engine.presented_closed_trade(global);
    auto wire = closed_trade_record<pf_trade_t>(row);
    wire.entry_bar_index = identity.entry_bar_index;
    wire.exit_bar_index = identity.exit_bar_index;
    try {
        sink.writer->write_t(static_cast<std::int64_t>(global) + 1, wire,
            identity.entry_incarnation, BacktestEngine::classify_report_close_cause(identity),
            identity.entry_id, identity.exit_id, identity.exit_comment);
        engine.write_trade_total(global, identity, row.pnl);
        if (engine.report_replay_state()) engine.write_report_replay_trade(global, false);
        ++sink.receipt.count_t;
    } catch (const report_sink::WriterError& error) {
        sink.writer.reset();
        const auto failure = coded<std::runtime_error>(error.run_failure(), error.what());
        auto& mutable_engine = const_cast<BacktestEngine&>(engine);
        mutable_engine.last_run_status_ = 1;
        note_run_failure(mutable_engine, failure.what(), classify_run_failure(failure));
        throw failure;
    }
}

void NativeExecutionConsumer::publish_closed_rows(BacktestEngine& engine,
                                                   std::size_t global_end) const {
    const auto written = static_cast<std::size_t>(engine.report_sink_state_.receipt.count_t);
    if (written < engine.trades_.base() || global_end < written
        || global_end > engine.trades_.size() || global_end > closed_rows_final_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade publication is outside the final resident prefix");
    for (std::size_t index = written; index < global_end; ++index)
        write_streamed_trade(engine, index, internal::report_trade_row(engine.trades_.numeric_at(index)));
}

void NativeExecutionConsumer::seal_closed_rows(BacktestEngine& engine, std::size_t global_end) {
    const std::size_t base = closed_trade_prefix_.base;
    if (!streams_closed_rows(engine) || !closed_trade_report_
        || engine.trades_.base() != base || global_end < base
        || global_end > engine.trades_.size() || global_end > closed_rows_final_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade seal is outside the final resident prefix");
    if (global_end == base) return;
    // Materialize the digest before any row disappears, including in Release.
    // Debug's notification folds and final re-walk use this same prefix seed.
    (void)closed_rows_digest(engine.trades_);
    // A seal need not fall in the bounded checkpoint window. Replay from the
    // previous sealed seed rather than retaining one checkpoint per row.
    BrokerStateHashSink prefix_fold;
    prefix_fold.h = closed_trade_prefix_.rows_digest;
    for (std::size_t index = base; index < global_end; ++index)
        fold_closed_row(prefix_fold, engine.trades_.numeric_at(index));
    const std::uint64_t rows_digest = prefix_fold.h;
    // A failed write leaves the logical prefix and all report folds at the
    // old base. Exact rows remain readable; the sink gets no valid trailer.
    publish_closed_rows(engine, global_end);
    internal::ProfitSums sums{closed_trade_prefix_.source_gains, closed_trade_prefix_.source_losses,
                              closed_trade_prefix_.pnl, engine.arithmetic()};
    for (std::size_t index = base; index < global_end; ++index) {
        const Trade row = engine.trades_.numeric_at(index);
        const auto record = internal::report_trade_row(row);
        closed_trade_report_->all.fold(record);
        closed_trade_report_->longs.fold(record);
        closed_trade_report_->shorts.fold(record);
        closed_trade_report_->summary.fold(record);
        closed_trade_report_->first_entry_time =
            std::min(closed_trade_report_->first_entry_time, row.entry_time);
        sums.add(row.pnl);
    }
    engine.trades_.seal(global_end);
    const std::size_t checkpoint_base = closed_rows_digested_ - closed_row_prefix_.size();
    if (global_end > checkpoint_base) {
        const auto retired = std::min(global_end - checkpoint_base, closed_row_prefix_.size());
        closed_row_prefix_.erase(closed_row_prefix_.begin(),
                                  closed_row_prefix_.begin() + retired);
    }
    closed_trade_prefix_.base = global_end;
    closed_trade_prefix_.rows_digest = rows_digest;
    closed_trade_prefix_.source_gains = sums.gains;
    closed_trade_prefix_.source_losses = sums.losses;
    closed_trade_prefix_.pnl = sums.net();
}

void NativeExecutionConsumer::finish_streamed_trade_metrics(
        const BacktestEngine& engine, ReportC* out,
        const TradeC* open_rows, int count) const {
    if (!closed_trade_report_ || engine.trades_.base() != closed_trade_prefix_.base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "streamed trade metrics have no matching sealed prefix");
    // Finish copies after present_report has re-marked the open rows.
    // Iteration visits [base, size()), in global order, without a TradeC array.
    // The sealed prefix, external/resident suffix and open rows enter once.
    auto all = closed_trade_report_->all;
    auto longs = closed_trade_report_->longs;
    auto shorts = closed_trade_report_->shorts;
    for (auto* block : {&all, &longs, &shorts})
        block->count_open_rows(engine.range_end_trades_.counted());
    const auto fold = [&](const TradeC& row) {
        all.fold(row);
        longs.fold(row);
        shorts.fold(row);
    };
    for (auto i = engine.trades_.base(); i < engine.trades_.size(); ++i)
        fold(internal::report_trade_row(engine.trades_.numeric_at(i)));
    if (open_rows != nullptr || engine.report_mode_ == ReportMode::FULL) {
        // FULL folds exactly the presented rows; a selected capture may
        // deliberately publish none of them even when lots are open.
        internal::ReportTradeRows::visit(open_rows, count, fold);
    } else {
        // O1 R12/R13: summary/streamed capture keeps no open-row array. The
        // terminal rows are rebuilt one at a time from their lots, in the same
        // report order, and folded once each.
        if (count != 0)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "streamed trade metrics lost their open rows");
        engine.range_end_trades_.visit_marks([&](const Trade& row) { fold(internal::report_trade_row(row)); });
    }
    out->metrics.all = all.finish();
    out->metrics.longs = longs.finish();
    out->metrics.shorts = shorts.finish();
}

void NativeExecutionConsumer::ReportTradeSummary::fold(const TradeC& row, bool counted) noexcept {
    // An extreme over a missing value, or over a sum too large for a double, is missing.
    const auto extreme = [](double a, double b, double chosen) {
        return std::isfinite(a) && std::isfinite(b) ? chosen : std::numeric_limits<double>::quiet_NaN();
    };
    ++value.count_t;
    if (row.open_at_end) ++value.open_count;
    if (counted) {
        // Keep the first counted P&L on ties, including either zero sign.
        if (!has_trade) {
            value.best_trade = value.worst_trade = row.pnl;
            has_trade = true;
        } else {
            value.best_trade = extreme(value.best_trade, row.pnl, std::max(value.best_trade, row.pnl));
            value.worst_trade = extreme(value.worst_trade, row.pnl, std::min(value.worst_trade, row.pnl));
        }
        if (row.pnl > 0.0) ++value.wins;
        else if (row.pnl < 0.0) ++value.losses;
    }
    // Keep the exact Python left-fold order over ORIGINAL report P&Ls.
    cumulative += row.pnl;
    peak = extreme(peak, cumulative, std::max(peak, cumulative));
    const double drawdown = cumulative - peak;
    value.max_drawdown = extreme(value.max_drawdown, drawdown, std::min(value.max_drawdown, drawdown));
}

pf_report_sink_summary_v1 NativeExecutionConsumer::finish_report_sink_summary(
        const BacktestEngine& engine, const TradeC* open_rows, int count,
        std::size_t trade_window) const {
    if (engine.trades_.base() != closed_trade_prefix_.base
        || (engine.trades_.base() != 0 && !closed_trade_report_)
        || count < 0 || (count > 0 && !open_rows))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report summary has no matching sealed prefix or open-lot view");
    // Retaining/non-streamable modules have no sealed report accumulator.
    // Both routes resume the same global sequence after presentation.
    auto summary = closed_trade_report_ ? closed_trade_report_->summary : ReportTradeSummary{};
    if (summary.value.count_t != static_cast<std::int64_t>(engine.trades_.base()))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "report summary count differs from the sealed trade base");
    for (auto i = engine.trades_.base(); i < engine.trades_.size(); ++i)
        summary.fold(internal::report_trade_row(engine.trades_.numeric_at(i)));
    internal::ReportTradeRows::visit(open_rows, count, trade_window,
        [&](const TradeC& row) { summary.fold(row, engine.range_end_trades_.counted()); });
    if (!summary.has_trade)
        summary.value.best_trade = summary.value.worst_trade = std::numeric_limits<double>::quiet_NaN();
    return summary.value;
}

void NativeExecutionConsumer::fill_streamed_report(
        const BacktestEngine& engine, ReportC* out) const {
    ReportC local{};
    try {
        engine.fill_account_trades(&local);
        local.input_bars_processed = engine.diag_input_bars_processed_;
        local.script_bars_processed = engine.diag_script_bars_processed_;
        local.magnifier_sub_bars_total = engine.diag_magnifier_sub_bars_processed_;
        local.magnifier_sample_ticks_total = engine.diag_magnifier_sample_ticks_processed_;
        local.input_tf_seconds = internal::tf_to_clock_seconds(engine.input_tf_);
        local.script_tf_seconds = engine.script_tf_seconds_;
        local.script_tf_ratio = engine.diag_script_tf_ratio_;
        local.needs_aggregation = engine.diag_needs_aggregation_ ? 1 : 0;
        local.bar_magnifier_enabled = engine.bar_magnifier_enabled_ ? 1 : 0;
        engine.fill_metrics_section(&local);
        engine.account_unmarked_entries(local);
        engine.fill_security_diag_section(&local);
        engine.fill_trace_section(&local);
        // finish_report_sink resumes T at its global cursor, then writes the
        // remaining hashes and trailer. Neither history needs an array copy.
    } catch (...) {
        NativeStrategyHost::free_report(&local);
        throw;
    }
    *out = local;
}

bool NativeExecutionConsumer::script_tail_open(std::int64_t final_input_ms) const {
    const auto input = input_interval_at(final_input_ms);
    const auto script = input ? script_interval_at(input->open_ms) : std::nullopt;
    return script
        && ScriptBucketCursor::includes_open(script_period_.source, script_period_.first_ms,
                                              script->open_ms)
        && !last_script_runs(*script, *input, final_input_ms);
}

bool NativeExecutionConsumer::include_batch_script_tail(std::int64_t final_input_ms) {
    batch_script_tail_ = false;
    const auto* running = std::get_if<NativeRunning>(&state_);
    batch_script_tail_ = running && running->phase == NativeRunPhase::Batch && !run_is_stream_
        && script_tail_open(final_input_ms);
    return batch_script_tail_;
}

std::optional<std::size_t> NativeExecutionConsumer::batch_script_population(
        const Bar* bars, std::size_t n) const {
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Batch || run_is_stream_
        || script_period_.source
        || !script_tf_.is_calendar() || (n != 0 && !bars)) return std::nullopt;
    std::size_t count = active_bar_views_.chart_only.size();
    std::optional<native_calendar::NativeInterval> input;
    std::optional<native_calendar::NativeInterval> script;
    for (std::size_t i = 0; i < n; ++i) {
        input = input_interval_at(bars[i].timestamp);
        if (!input) return std::nullopt;
        const auto next = script_interval_at(input->open_ms);
        if (!next) return std::nullopt;
        // A later interval seals the preceding aggregate even across a
        // missing input slot. Semantic aliases share the same native bounds.
        if (!script || script->open_ms != next->open_ms) ++count;
        script = next;
    }
    // A confirmed calendar input has its actual month/session close;
    // no fixed-seconds projection or request cursor can supply it.
    if (script && !last_script_runs(*script, *input, bars[n - 1].timestamp)) --count;
    return count;
}

std::optional<std::int64_t> NativeExecutionConsumer::last_script_open(
        const Bar* bars, std::size_t n) const {
    // The order of the pump: a chart bar without input comes before every later input.
    const auto& chart_only = active_bar_views_.chart_only;
    const auto own = chart_only.rbegin();
    std::optional<std::int64_t> unfinished;
    while (n != 0 && (own == chart_only.rend() || own->timestamp < bars[n - 1].timestamp)) {
        const Bar& bar = bars[--n];
        const auto input = input_interval_at(bar.timestamp);
        const auto script = input ? script_interval_at(input->open_ms) : std::nullopt;
        if (!script) return std::nullopt;
        if (!unfinished && !last_script_runs(*script, *input, bar.timestamp)) unfinished = script->open_ms;
        // The first input of an unfinished bar sealed the bar before it.
        if (unfinished != script->open_ms) return script->open_ms;
    }
    return own == chart_only.rend() ? std::nullopt : std::optional<std::int64_t>(own->timestamp);
}

void NativeExecutionConsumer::set_script_period_source(
        std::shared_ptr<TimeframeAggregator::PeriodSource> source,
        const Bar* bars, std::size_t n, std::int64_t first_ms) {
    script_period_ = {};
    clock_.clear();
    if (!source || !bars || n == 0) return;
    // Hash the partition's decisions once, without storing them or folding
    // mutable generator/cache positions. Its borrowed OHLCV stays with the
    // run. No bytes are added to the continuation of an ordinary calendar.
    StateFold fold;
    for (std::size_t i = 0; i < n; ++i) {
        std::int64_t open = 0;
        std::int64_t next = 0;
        if (!source->period_bounds(bars[i].timestamp, open, next))
            throw std::logic_error("chart period partition does not cover its input");
        fold.i(open);
        fold.i(next);
    }
    script_period_.source = std::move(source);
    script_period_.first_ms = first_ms;
    script_period_.last_ms = run_is_stream_ ? 0 : bars[n - 1].timestamp;
    script_period_.digest = fold.h;
}

ScriptBucketCursor::ScriptBucketCursor(const NativeRunSpec& spec,
        std::shared_ptr<TimeframeAggregator::PeriodSource> source,
        std::int64_t first_ms, std::optional<std::int64_t> last_ms, After after)
    : script_tf_(spec.script_tf), input_tf_(spec.input_tf), timezone_(spec.timezone),
      session_(spec.session),
      aggregator_(script_tf_, input_tf_, timezone_, session_, native_calendar::as_written),
      source_(std::move(source)), first_ms_(first_ms), last_ms_(last_ms), after_(after),
      several_(calendar_period_for(script_tf_) >= CalendarPeriod::WEEK && tf_multiplier(script_tf_) > 1) {
    if (spec.restart_periods_each_year) aggregator_.set_week_count(internal::WeekCount::each_year);
    if (source_) aggregator_.set_native_period_source(source_);
    if (spec.session_corrections.empty()) return;
    auto own = std::make_shared<OwnHours>();
    own->symbol.timezone = timezone_;
    own->symbol.session = session_;
    own->symbol.session_corrections = spec.session_corrections;
    own->calendar = native_calendar::parse_session(session_, timezone_, native_calendar::as_written);
    if (own->calendar) own->kept.hours = &*own->calendar;
    own_hours_ = std::move(own);
}

ScriptBucketCursor::Flags ScriptBucketCursor::next(const Bar& bar) {
    std::optional<internal::TradingCalendarScope> dates;
    if (own_hours_) dates.emplace(nullptr, nullptr, &own_hours_->symbol, nullptr, &own_hours_->kept);
    // A successor can resolve a break, but a later session only reveals
    // an unfinished chart bar when its first input arrives.
    const bool told = !source_ && after_.open && aggregator_.supports_fixed_completion();
    if (told) aggregator_.set_early_close_completes(false);
    const auto next_ms = told || (source_ && after_.open && (!last_ms_ || bar.timestamp < *last_ms_))
        ? after_.open(after_.holder, position_) : std::nullopt;
    // Between the first input of a bucket and its last ones nothing can end, so they
    // only merge. An input whose successor isn't known has to end in that time.
    static const internal::TradingSessions no_dates;
    const auto mark = internal::TradingCalendarScope::mark(no_dates);
    const bool followed = next_ms && *next_ms > bar.timestamp;
    if (mark.generation && mark == mark_ && bar.timestamp < merges_.until
        && aggregator_.merges(merges_, followed ? *next_ms : bar.timestamp + 1)) {
        aggregator_.merge(bar);
        ++position_;
        return last_ = {0U, 0U};
    }
    NativeCloseConfirmation confirmation;
    confirmation.waits_behind_the_close = true;
    // Only with the texts does the aggregator count several months. A bar of
    // several weeks or months that this input has ended is still the current one.
    const AggregatedBar aggregate = several_
        ? aggregator_.feed(bar, next_ms, std::nullopt, input_tf_, script_tf_, confirmation)
        : aggregator_.feed(bar, next_ms, std::nullopt, confirmation);
    merges_ = source_ || several_ ? MergeRange{} : aggregate.merges;
    mark_ = mark;
    const bool complete = aggregate.is_complete
        && includes_open(source_, first_ms_, aggregate.bar.timestamp);
    last_.complete = complete ? 1U : 0U;
    const native_calendar::CalendarUse use(calendar_, session_, timezone_);
    last_.boundary = complete
        && (several_ ? aggregate.bar.timestamp != aggregator_.current().timestamp
            : source_ ? aggregator_.period_changes(aggregate.bar.timestamp, bar.timestamp)
                      : internal::timeframe_changes(aggregate.bar.timestamp, bar.timestamp,
                                                    script_tf_, timezone_, session_))
            ? 1U : 0U;
    ++position_;
    return last_;
}

void ScriptBucketCursor::reset() {
    const auto weeks = aggregator_.week_count();
    aggregator_ = TimeframeAggregator(script_tf_, input_tf_, timezone_, session_,
                                      native_calendar::as_written);
    aggregator_.set_week_count(weeks);
    if (source_) aggregator_.set_native_period_source(source_);
    merges_ = {};
    position_ = 0;
    last_ = Flags{};
}

std::optional<std::int64_t> NativeExecutionConsumer::subscription_next_input_ms(int index) const noexcept {
    if (subscription_input_bars_ && index >= 0 && index < subscription_input_n_ - 1)
        return subscription_input_bars_[index + 1].timestamp;
    return std::nullopt;
}

}  // inline namespace engine_script_run_v23

// The portable run-spec digest lives here, in the one translation unit that
// owns `hash_spec` (see its definition above, beside the continuation fold),
// so the digest cannot drift from the fields the continuation identity folds
// for a spec. It is declared in native_run_spec_v4 and so must be defined
// there: a sibling inline namespace of pineforge, not a nested scope of the
// engine epoch. Nothing else belongs in this block.
inline namespace native_run_spec_v4 {

uint64_t native_run_spec_digest(const NativeRunSpec& spec) noexcept {
    Fnv f;
    f.run_base = spec.identity.run_number;
    hash_spec(f, spec);
    return f.h;
}

}  // inline namespace native_run_spec_v4

inline namespace native_bar_views_v1 {

std::uint64_t native_run_spec_digest(const NativeRunSpec& spec, const NativeBarViews& views) {
    NativeExecutionConsumer::SpecBarDigests digests;
    digests.intrabar = native_bar_views_v1::native_intrabar_path_digest(spec.intrabar, views.lower_path);
    if (!spec.subscriptions.empty())
        digests.subscriptions = native_timeframe_subscriptions_digest(spec.subscriptions);
    if (spec.auxiliary_feed)
        digests.auxiliary = native_auxiliary_feed_digest(*spec.auxiliary_feed);
    if (!spec.instrument_feeds.empty())
        digests.instruments = native_bar_views_v1::native_instrument_feeds_digest(spec.instrument_feeds, views);
    Fnv f;
    f.run_base = spec.identity.run_number;
    hash_spec(f, spec, &digests);
    return f.h;
}

} // inline namespace native_bar_views_v1
}  // namespace pineforge

namespace pineforge::engine_script_run_v23 {

// Mark a new generation for the next reader. Published strings stay borrowed.
void NativeExecutionConsumer::record_live_run_warning(
        int site_id, std::string code, std::string args_json) {
    record_live_run_warning(site_id, code, [&](const auto& write) { write(args_json); });
}

void NativeExecutionConsumer::record_live_run_warning(
        int site_id, const std::string& code, const RunWarningArguments& arguments) {
    const detail::ScratchRun::Scope scratch(scratch_run());
    auto& warnings = requests_.instance_->windows->warnings;
    if (!warnings.add(site_id, code, arguments)) return;
    warnings.finish();
}

// Subscriptions and host series use the same traded instant. A label in a
// break can still have traded time before the input's exclusive horizon.
std::int64_t NativeExecutionConsumer::fixed_clock_seat(
        std::int64_t stamp_ms, std::int64_t eligible_open_ms, std::int64_t horizon_ms) const {
    if (stamp_ms >= horizon_ms) return stamp_ms;
    const auto observed_ms = std::min(horizon_ms, std::max(stamp_ms, eligible_open_ms));
    if (observed_ms == horizon_ms || calendar_.all_day()
        || native_calendar::in_session(calendar_, observed_ms, calendar_memo_)) {
        return observed_ms;
    }
    const auto day = native_calendar::session_day_at(calendar_, observed_ms, calendar_memo_);
    if (day) {
        for (const auto& span : day->spans)
            if (span.first > observed_ms) return std::min(horizon_ms, span.first);
    }
    return horizon_ms;
}

// A new run has a new list. Hours that name no days and open both on Friday's
// evening and on Sunday's do not say which one trades, so the list says so.
void NativeExecutionConsumer::begin_run_warnings() noexcept {
    // Cleared twice: early in begin_ready, so that a start that fails on its way
    // here does not show the mark of the run before, and here with the new list.
    run_warnings_unavailable_ = false;
    if (!native_calendar::opens_both_evenings(calendar_)) return;
    try {
        std::string args = "{\"session\":";
        internal::canonical_json::append_json_string(args, calendar_.literal());
        args.push_back('}');
        record_run_warning(0, "session_days_not_named", std::move(args));
        finish_run_warnings();
    } catch (...) {
        run_warnings_unavailable_ = true;
    }
}

std::optional<NativeExecutionConsumer::LastBar> NativeExecutionConsumer::last_bar_before(
        const BacktestEngine& engine, std::int64_t stamp, std::optional<std::int64_t> previous) const {
    if (calendar_.all_day() && !calendar_.declared_days() && !calendar_.dated()) return std::nullopt;
    const bool within_day = input_tf_.is_fixed();
    const auto date_of = [&](std::int64_t label) {
        // A daily bar can carry a stamp from the break before its session.
        const auto at = within_day ? day_label_origin(label)
            : session_covered_instant_ms(label, engine.syminfo_.timezone, engine.syminfo_.session);
        return native_calendar::session_day_ordinal(calendar_, at, calendar_memo_);
    };
    const auto today = date_of(stamp);
    const auto before = [&](std::int64_t label) -> std::optional<LastBar> {
        const auto date = date_of(label);
        if (!date || !today || *date >= *today) return std::nullopt;
        const auto chart = script_calendar_interval(label);
        if (!chart) return std::nullopt;
        return LastBar{label, chart->last_traded_close_ms, *date};
    };
    if (previous) return before(*previous);
    // A request can read a bar before the run accepts it, or after that. Then the last
    // bar is the preceding one of the chart, which also keeps a daily bar's own stamp.
    const auto chart_bar = engine.prev_bar_timestamp_;
    if (last_accepted_input_ && (within_day || !chart_bar))
        if (const auto last = before(last_accepted_input_->open_ms)) return last;
    return chart_bar ? before(chart_bar) : std::nullopt;
}

void NativeExecutionConsumer::look_for_late_end(
        const BacktestEngine& engine, int site_id, const std::string& timeframe,
        const TimeframeAggregator& aggregator, std::int64_t stamp,
        std::optional<std::int64_t> previous) noexcept {
    try {
        // Otherwise the day's last bar ends its requested bars, or each day has its own close.
        // Only on the grid of a chart does the end of the chart's bar count, as below.
        if (!series_on_chart_grid() || !engine.requests_wait_for_close()
            || !engine.daily_stamp_calendar_.empty()) return;
        const auto last = last_bar_before(engine, stamp, previous);
        if (last && aggregator.close_ahead(last->open_ms, last->end_ms))
            count_late_end(site_id, timeframe, last->date);
    } catch (...) {
        run_warnings_unavailable_ = true;
    }
}

void NativeExecutionConsumer::count_late_end(int site_id, const std::string& timeframe,
                                             std::int64_t date) {
    auto& late = requests_.instance_->windows->late_ends[site_id];
    if (late.days && late.last == date) return;
    if (!late.days) {
        late.timeframe = timeframe;
        late.first = date;
    }
    late.last = date;
    ++late.days;
}

void NativeExecutionConsumer::tell_late_ends() {
    auto& windows = *requests_.instance_->windows;
    const auto two_digits = [](int n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    for (auto& [site, late] : windows.late_ends) {
        if (late.told == late.days) continue;
        const auto first = native_calendar::native_civil_date(late.first);
        std::string args = "{\"days\":" + std::to_string(late.days) + ",\"first_day\":\""
            + std::to_string(first.year) + '-' + two_digits(first.month) + '-' + two_digits(first.day)
            + "\",\"requested_tf\":";
        internal::canonical_json::append_json_string(args, late.timeframe);
        args += ",\"sec_id\":" + std::to_string(site) + '}';
        windows.warnings.add(site, "request_ended_next_day",
                             [&](const auto& write) { write(args); }, /*renew=*/true);
        windows.warnings.finish();
        late.told = late.days;
    }
}

}  // namespace pineforge::engine_script_run_v23

// How the driver's windows are saved: their state is known here only.
#include "save_windows.hpp"

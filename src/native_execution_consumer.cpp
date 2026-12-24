#include "native_execution_consumer.hpp"
#include "recorded_rows.hpp"
#include "native_feed_period.hpp"
#include "canonical_json.hpp"
#include "native_issued_range_state.hpp"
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
#include <pineforge/order_projection.hpp>
#include <pineforge/timeframe.hpp>
#include <pineforge/detail/scratch_defaults.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/script_store.hpp>
#include "report_scratch.hpp"
#include "command_scratch_production.hpp"
#include <algorithm>
#include <array>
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
#include "native_cohort_target_work.hpp"
#include "native_opening_membership.hpp"
#include "native_order_links.hpp"
#include "native_rows.hpp"
#include "native_run_spec_views.hpp"

namespace pineforge::order_machine {
double booked_average(EntryValue, double, std::size_t,
    const std::function<std::pair<double, double>(std::size_t)>&, double, double);
}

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
template class OutputColumn<order_action::BookLot>;

using NativeHandles = NativeRows<native_order::RequestHandle>;
struct DependencySeed {
    native_order::EventId cause;
    native_order::RequestHandle parent;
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
    std::deque<Placement> pending;
    std::map<std::uint64_t, Placement> published;
    std::optional<std::uint64_t> acknowledged;
    std::uint64_t retired = 0;

    std::uint64_t next(std::uint64_t native) const {
        if (native >= std::numeric_limits<std::uint64_t>::max() - pending.size())
            throw std::overflow_error("order journal ordinal exhausted");
        return native + pending.size();
    }
};

// The days on which a request's bar was still open after the chart's last bar, so that
// it came with the first bar of the next day. Dates count from 1 January 1970.
struct LateEnds {
    std::string timeframe;
    std::int64_t first = 0, last = 0;
    std::int64_t days = 0, told = 0; // `told`: as the list of warnings has it
};

struct NativeExecutionWindows {
    std::map<int, LateEnds> late_ends; // by the request's site
    LotTotals totals;
    std::uint64_t hash_prefix = 0;
    std::size_t hash_lots = 0;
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
    NativeHandles drain, trails, due, starts;
    NativeRows<std::array<std::uint64_t, 2>> skipped;
    NativeRowPrefix provenance, pre_open, activation;
    NativeRows<DependencySeed> seeds;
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
          drain(bytes, directory, io, &peaks.drain), trails(bytes, directory, io, &peaks.trails),
          due(bytes, directory, io, &peaks.due), starts(bytes, directory, io, &peaks.starts),
          skipped(bytes, directory, io, &peaks.skipped), seeds(bytes, directory, io, &peaks.seeds),
          ranges(series_bytes, directory, io, &peaks.ranges, Store::subscriptions),
          feeds(series_bytes, directory, io, &peaks.feeds, Store::subscriptions) {
        projection.peak = &peaks.projection;
        projection.configure(directory, io, Store::subscriptions);
        series.peak = &peaks.series;
        provenance.peak = &peaks.provenance;
        series.configure(directory, io, Store::subscriptions);
        provenance.configure(directory, io);
        pre_open.configure(directory, io, Store::order);
        activation.configure(directory, io, Store::order);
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
        [&](const auto& row) { return row == handle; });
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

// The continuation fold (native-consumer/v13) uses one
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
        if (at < n) {
            uint64_t w = 0;
            std::memcpy(&w, c + at, n - at);
            sink().word(w);
        }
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
    void s(const std::string& v) noexcept { u(v.size()); bytes(v.data(), v.size()); }
    void s(const char* value) noexcept {
        const std::size_t size = std::strlen(value);
        u(size); bytes(value, size);
    }

private:
    Sink& sink() noexcept { return static_cast<Sink&>(*this); }
};

constexpr uint64_t kStateFoldSeed = 1469598103934665603ULL;

struct StateFold : WordSink<StateFold> {
    uint64_t h = kStateFoldSeed;
    // As Fnv's: run generations fold relative to the run the digest describes.
    uint64_t run_base = 0;
    void word(uint64_t w) noexcept {
        h ^= w;
        h *= 0x9E3779B97F4A7C15ULL;
        h ^= h >> 32;
    }
};

template <class F>
void hash_coordinate(F& f, const NativeCoordinate& c) noexcept;
template <class F>
void hash_birth(F& f, const native_order::Birth& birth) noexcept;
template <class F>
void hash_optional_handle(F& f, const std::optional<native_order::RequestHandle>& handle) noexcept;

native_order::ActivationGrid activation_grid(const internal::PriceGrid& prices) noexcept {
    native_order::ActivationGrid grid;
    grid.price_tick = prices.tick;
    grid.move = prices.declared_move;
    grid.scale = prices.declared_scale;
    grid.unit = prices.unit;
    return grid;
}

// A request keeps the submitted values. Match, rank and publish the same working tick.
std::optional<double> level_for(const native_order::LiveRequest& live, bool buy,
                                const native_matching::GridThreshold& grid) {
    const auto& trigger = live.request().trigger;
    const auto& state = live.trigger_state;
    if (std::holds_alternative<native_order::LimitReady>(state)
        || std::holds_alternative<native_order::StopLimitLive>(state)) {
        if (const auto* limit = std::get_if<native_order::Limit>(&trigger))
            return native_matching::order_level(grid, live.request(), limit->price, !buy);
        if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&trigger)) {
            return native_matching::order_level(grid, live.request(), stop_limit->limit, !buy);
        }
    }
    if (std::holds_alternative<native_order::StopIdle>(state)
        || std::holds_alternative<native_order::StopActive>(state)) {
        if (const auto* stop = std::get_if<native_order::Stop>(&trigger))
            return native_matching::order_level(grid, live.request(), stop->price, buy);
    }
    if (std::holds_alternative<native_order::StopLimitPending>(state)) {
        if (const auto* stop_limit = std::get_if<native_order::StopLimit>(&trigger)) {
            return native_matching::order_level(grid, live.request(), stop_limit->stop, buy);
        }
    }
    if (std::holds_alternative<native_order::TrailWaitArm>(state)) {
        const auto* trail = std::get_if<native_order::Trail>(&trigger);
        if (trail && trail->arm_price)
            return grid.directional(*trail->arm_price, !buy);
    }
    if (const auto* tracking = std::get_if<native_order::TrailTrack>(&state)) {
        const auto* trail = std::get_if<native_order::Trail>(&trigger);
        double stop = 0.0;
        if (trail && native_matching::checked_trail_stop(
                tracking->best, trail->offset, buy, &stop, grid, &live.request().intent)) return stop;
    }
    if (const auto* active = std::get_if<native_order::TrailActive>(&state)) {
        const auto* trail = std::get_if<native_order::Trail>(&trigger);
        double stop = 0.0;
        if (trail && native_matching::checked_trail_stop(
                active->best_at_trigger, trail->offset, buy, &stop, grid, &live.request().intent)) return stop;
    }
    return std::nullopt;
}

double market_price(double price, double tick, bool buy, double slippage) noexcept {
    return order_action::nearest_tick(price, tick, buy ? slippage : -slippage).slipped;
}

// A bounded limit keeps its price. Apply ticks to a fill-through limit or
// when the matcher could not express the slippage distance in price units.
double turn_price(const order_machine::Fill& fill, double tick, double ticks,
                  const native_order::Limit* limit = nullptr) noexcept {
    const bool slip = fill.price_order.kind == order_machine::Price::Limit
        ? limit && limit->fill_through : !std::isfinite(ticks * tick);
    return slip ? market_price(fill.price, tick, fill.side == order_machine::Side::Buy, ticks)
                : fill.price;
}

bool bounded_by_limit(const native_order::LiveRequest& live) noexcept {
    if (const auto* limit = std::get_if<native_order::Limit>(&live.request().trigger))
        return !limit->fill_through;
    return std::holds_alternative<native_order::StopLimitLive>(live.trigger_state);
}

// Both the default quote and the host's terms use the working level
// already placed by level_for. A fill-through order has no price bound.
std::optional<double> grid_limit_cap(const native_order::LiveRequest& live,
                                     std::optional<double> level) noexcept {
    return bounded_by_limit(live) ? level : std::nullopt;
}

// L5 calculation timing. A spec that leaves both the trigger and the
// open-bar view at their defaults is exactly the pre-lane surface: no
// recalculation is driven, no bar is masked, and nothing of this block is
// folded into the continuation digest.
bool calc_timing_on(const NativeRunSpec& spec) noexcept {
    return spec.calculation != NativeCalculationTrigger::BarClose
        || spec.open_bar_view != NativeOpenBarView::Complete;
}

// When available, use the bar-array digests already computed for this spec
// by NativeExecutionConsumer::spec_bar_digests. The cache changes neither
// the order of the fields nor their contribution to the hash. A run leaves out
// the listed days here and folds those that count (past_listed_days).
template <class F>
void hash_spec(F& f, const NativeRunSpec& spec,
               const NativeExecutionConsumer::SpecBarDigests* cached = nullptr,
               bool listed_days = true) noexcept {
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
    hash_symbol_metadata(f, spec, listed_days);
    f.s(spec.timezone); f.s(spec.session); f.s(spec.chart_timezone);
    // No word and "regular" add nothing.
    if (!spec.session_kind.empty() && spec.session_kind != "regular") f.s(spec.session_kind);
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
    if (spec.restart_periods_each_year) f.u(0x594541525745454bULL);  // "YEARWEEK"
    // The unfilled order cap folds only off its default, so every spec at
    // the default keeps its digest; a tag word first keeps it distinct from
    // every other optional fold.
    if (spec.max_unfilled_orders != order_machine::kDefaultMaxUnfilledOrders) {
        f.u(0x554e46494c4c4544ULL);  // "UNFILLED"
        f.u(spec.max_unfilled_orders);
    }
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

// The host can choose the opening shape at either sizing time. An accepted
// quantity already lives in the working balance, net of group deductions.
void fill_terms(const native_order::Sized* sized, native_order::ExecutionTerms& terms,
                std::optional<double> kernel_units) noexcept {
    if (!terms.units || (sized && sized->time == native_order::SizeTime::AtAcceptance))
        terms.units = kernel_units;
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

bool explicit_reduction_units_representable(double units, double exposure,
                                            order_action::BookSteps book) noexcept {
    if (!std::isfinite(units) || !std::isfinite(exposure)
        || !(units > 0.0) || !(exposure > 0.0)) {
        return false;
    }
    const auto cut = order_action::plan(exposure, order_action::Reduce{units}, book);
    return cut && cut->close_units() == units;
}

// A request that settles all its units: no pending group deduction takes any
// -- an outstanding total `units` absorb takes none (the absorbed-deduction rule), so it
// settles them all (the stable group-recipient ordering). Only such a request's units can be
// the book's own quantity, closed as it stands (the representable-quantity refusal change).
bool settles_held_balance(const native_order::LiveRequest& live,
                          const native_order::ExecutionTerms& terms,
                          const NativeExecutionTermsFacts& facts, double step) noexcept {
    if (!terms.units) return false;
    const double units = *terms.units;
    // A full CloseOpposite resolves to Flatten. The existing lots, not
    // a new opening, supply its units even beyond the exact double grid.
    if (terms.shape == native_order::OpeningShape::CloseOpposite) {
        if (units != facts.opposite_book_units) return false;
    } else if (!native_matching::closes_only(live.request().intent)
               || units != facts.scope_exposure_units) {
        return false;
    }
    if (!std::holds_alternative<native_order::PendingDeferred>(live.pending)) return true;
    double deduction = 0.0;
    double after = 0.0;
    bool exhausted = false;
    return native_order::WorkingRequestCore::effective_host_units_at_step(
               live.pending, units, &deduction, &after, &exhausted, step)
        && !exhausted && deduction == 0.0;
}

// `own_quantity`: the answered units are the book's own -- a closing size,
// settled in one fill, equal to its scope's held total after capping the
// requested steps. The grid admits that exact balance.
std::optional<native_order::MatchRejectReason> execution_terms_refusal(
        const native_order::ExecutionTerms& terms,
        const native_order::HostSized* host_sized, bool unresolved,
        double scope_exposure_units, const NativeRunSpec* spec,
        bool own_quantity, order_action::BookSteps scope_steps,
        const order_action::SizeStep& unit) noexcept {
    using Reason = native_order::MatchRejectReason;
    if (!valid_execution_grid_policy(terms.grid_policy)) return Reason::InvalidTerms;
    // Count the request in the same units as the lots it will trade.
    if (terms.units && !order_action::whole_steps(*terms.units, unit))
        return Reason::UnrepresentableQuantity;
    if (terms.grid_policy == native_order::ExecutionGridPolicy::ExplicitUnits) {
        if (!unresolved || !host_sized || host_sized->kind != native_order::HostSizedKind::Close
            || terms.shape != native_order::OpeningShape::Transact || !terms.units
            || !explicit_reduction_units_representable(*terms.units, scope_exposure_units, scope_steps))
            return Reason::InvalidTerms;
    } else if (terms.units && *terms.units > 0.0
               && (!spec || (spec->quantity_grid && !own_quantity
                   && !native_order::quantity_on_grid(*terms.units, *spec->quantity_grid)))) {
        return Reason::InvalidTerms;
    }
    return {};
}

bool path_uses_high_first(const Bar& bar, NativePathOrder order) noexcept {
    switch (order) {
    case NativePathOrder::HighFirst:
        return true;
    case NativePathOrder::LowFirst:
        return false;
    case NativePathOrder::Auto:
        return std::abs(bar.high - bar.open) < std::abs(bar.open - bar.low);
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

bool same_allowance_bits(const native_order::Allowance& left,
                         const native_order::Allowance& right) noexcept {
    if (left.index() != right.index()) return false;
    if (const auto* a = std::get_if<native_order::AllowanceUnits>(&left)) {
        const auto& b = std::get<native_order::AllowanceUnits>(right);
        return a->point_ordinal == b.point_ordinal
            && same_double_bits(a->initial, b.initial)
            && same_double_bits(a->left, b.left);
    }
    if (const auto* a = std::get_if<native_order::AllowanceAllScope>(&left)) {
        return a->point_ordinal
            == std::get<native_order::AllowanceAllScope>(right).point_ordinal;
    }
    if (const auto* a = std::get_if<native_order::AllowanceDeferred>(&left)) {
        return a->point_ordinal
            == std::get<native_order::AllowanceDeferred>(right).point_ordinal;
    }
    return true;
}

// A positive share claims at least one step. Reserve the same whole steps
// that can trade, even when the caller left the grid unspecified. A share of
// everything takes the scope as it stands, on the grid or not.
std::optional<double> fraction_units(double units, double exposure, const std::optional<double>& grid,
                                     bool whole = true) {
    if (!std::isfinite(units) || units <= 0.0) {
        if (!std::isfinite(units)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::numeric_overflow);
        }
        return std::nullopt;
    }
    if (whole && units >= exposure) return exposure;
    const double step = grid.value_or(order_action::quantity_unit);
    const double snapped = order_machine::whole_step_size(std::max(units, step), step).units;
    if (!(snapped > 0.0) || (grid && !native_order::quantity_on_grid(snapped, step))) return std::nullopt;
    return std::min(exposure, snapped);
}

const native_order::Sized* sized_intent(const native_order::LiveRequest& live) noexcept {
    return std::get_if<native_order::Sized>(&live.request().intent);
}

const native_order::ScopeFraction* scope_fraction_intent(
        const native_order::LiveRequest& live) noexcept {
    const auto* reduce = std::get_if<native_order::Reduce>(&live.request().intent);
    return reduce ? std::get_if<native_order::ScopeFraction>(&reduce->size) : nullptr;
}

// Only installed membership is read here. A failed read cannot stand in for
// a different opening, or for an opening that is no longer live.
native_order::RequestHandle frozen_opening_at(const native_order::OpeningReadback& roster,
                                              std::uint64_t index) {
    native_order::RequestHandle handle;
    if (roster.opening_at(index, handle) != detail::ScratchStatus::ok)
        throw detail::ReportScratchIoError(EIO, "native opening readback");
    return handle;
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

void hash_owner(OpeningMembershipFold<StateFold>& f, const native_order::Owner& owner) noexcept {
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

void hash_request(OpeningMembershipFold<StateFold>& f, const native_order::Request& request) noexcept {
    hash_intent(f, request.intent);
    f.s(request.label);
    f.s(request.comment);
    if (request.fill_priority.open || request.fill_priority.path) {
        f.s("fill priority");
        f.u(request.fill_priority.open);
        f.u(request.fill_priority.path);
    }
    if (request.call_ordinal) f.u(request.call_ordinal);
    hash_trigger(f, request.trigger);
    hash_capacity(f, request.capacity);
    hash_owner(f, request.owner);
    hash_group(f, request.group);
    if (request.destination) {
        f.s("destination");
        f.i(request.destination->interval_index);
        f.i(request.destination->sub_index);
        f.i(request.destination->slot);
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

void hash_authority(OpeningMembershipFold<StateFold>& f, const native_order::Authority& authority) noexcept {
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
    for (const auto& roster : cohorts) {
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

// The compact record of one committed event: its kind, and the reason a
// refusal, a cancel, a rejected match, a terminal fill, an activation or a risk
// event carries. The live table, the core's counters and the receipts already
// fold whatever an event changed; this keeps the one difference that leaves no
// other trace -- why a request ended, or why a command was refused -- and
// nothing of an event's payload or timing, so two histories that reach one
// state through the same outcomes share a continuation.
template <class F>
void hash_event_record(F& f, const native_order::CommandEvent& event) noexcept {
    f.u(event.index());
    f.u(std::visit([](const auto& payload) -> std::uint64_t {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, native_order::RejectedEvent>
                      || std::is_same_v<T, native_order::ReplaceRejectedEvent>
                      || std::is_same_v<T, native_order::MatchRejectedEvent>) {
            return static_cast<std::uint64_t>(payload.reason);
        } else if constexpr (std::is_same_v<T, native_order::CancelledEvent>) {
            return static_cast<std::uint64_t>(payload.reason)
                | (payload.cause ? std::uint64_t{1} << 32 : std::uint64_t{0});
        } else if constexpr (std::is_same_v<T, native_order::ExecutionAppliedEvent>) {
            return (payload.terminal ? std::uint64_t{1} : std::uint64_t{0})
                | (payload.terminal_reason
                       ? (static_cast<std::uint64_t>(*payload.terminal_reason) + 1) << 8
                       : std::uint64_t{0});
        } else if constexpr (std::is_same_v<T, native_order::ActivatedEvent>
                             || std::is_same_v<T, native_order::NativeRiskEvent>) {
            return static_cast<std::uint64_t>(payload.kind);
        } else {
            return 0;
        }
    }, event));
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
void hash_allowance(F& f, const native_order::Allowance& allowance) noexcept {
    f.u(allowance.index());
    if (const auto* units = std::get_if<native_order::AllowanceUnits>(&allowance)) {
        f.u(units->point_ordinal);
        f.d(units->initial);
        f.d(units->left);
    }
    if (const auto* all = std::get_if<native_order::AllowanceAllScope>(&allowance)) {
        f.u(all->point_ordinal);
    }
    if (const auto* deferred = std::get_if<native_order::AllowanceDeferred>(&allowance)) {
        f.u(deferred->point_ordinal);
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

void hash_definition(
        OpeningMembershipFold<StateFold>& f,
        const native_order::DefinitionRef& definition) noexcept {
    f.b(static_cast<bool>(definition));
    if (!definition) return;
    hash_handle(f, definition->handle);
    hash_request(f, definition->request);
    hash_birth(f, definition->birth);
    hash_optional_handle(f, definition->predecessor);
    // Every host request is RequestOrigin::Host, so the authorship of the
    // established population folds nothing. Only a kernel-originated request
    // moves the digest, and only a run with a margin model has one.
    if (definition->origin != native_order::RequestOrigin::Host) {
        f.u(static_cast<uint64_t>(definition->origin));
    }
    // V19-D: a re-price's place in the queue and a carried binding fold where
    // a definition has them, each behind its own tag, so every definition a
    // replace without those options made keeps the digest it had.
    if (definition->priority != 0) {
        f.u(0xD1D0'0001ULL);
        f.u(definition->priority);
    }
    if (definition->kept_binding) {
        f.u(0xD1D0'0002ULL);
        f.i(definition->kept_binding->cycle);
        f.u(static_cast<uint64_t>(definition->kept_binding->side));
    }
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
void hash_interval(F& f, const native_calendar::NativeInterval& interval) noexcept {
    f.i(interval.open_ms);
    f.i(interval.eligible_open_ms);
    f.i(interval.last_traded_close_ms);
    f.i(interval.next_period_open_ms);
    f.i(interval.next_input_open_ms);
}

template <class F>
void hash_driver_statistics(F& f, const NativeDriverStatistics& statistics) noexcept {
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
void hash_bar(F& f, const Bar& bar) noexcept {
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

// The waiting call trades at the calculation's price. The ordinary
// orders get their own matching round only when requested.
NativeDriverPoint margin_reply(NativeCoordinate calculation, double price, NativePathPhase phase) {
    NativeDriverPoint point;
    point.coordinate = calculation;
    point.coordinate.provenance = NativePriceProvenance::AfterCalculationClose;
    point.coordinate.path_phase = phase;
    point.raw_price = price;
    return point;
}

// Keep only the part of the price range lost by flooring gross
// drawdown at zero. It is needed only for lots with an entry fee.
struct FeeBook final : NativeHostState {
    inline static const char tag = 0;
    FeeBook(std::size_t bytes, const std::string& directory, ScratchIoPolicy io,
            detail::NativeWindowPeak& peak)
        : NativeHostState(&tag), lots(bytes, directory, io, &peak, detail::Store::lot) {}
    std::unique_ptr<NativeHostState> host;
    // A look can retire the marks without removing the lot. Only physical
    // removal (including dust) shifts later slots to a lower index.
    using Marks = std::optional<NativeExecutionConsumer::FeeMarks>;
    detail::NativeRows<Marks> lots;
    Marks current;
};

FeeBook* fee_book(const std::unique_ptr<NativeHostState>& state) noexcept {
    auto* payload = state.get();
    return payload && payload->kind() == &FeeBook::tag ? static_cast<FeeBook*>(payload) : nullptr;
}

// L9: the risk block's own flatten, under the same engine-owned convention.
constexpr char kNativeRiskLabel[] = "__kernel_risk__";
constexpr char kNativeRiskComment[] = "Risk limit";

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
    return native_matching::closes_only(request.intent) ? execution::CloseCause::Bracket
                                       : execution::CloseCause::Unspecified;
}

uint64_t command_ordinal(const native_order::CommandEvent& event) {
    return std::visit([](const auto& payload) { return payload.ordinal; }, event);
}

std::unique_ptr<detail::ScratchBacking> make_book_scratch_backing(
    std::size_t page_size, CacheCapacity capacity);
}  // namespace

struct NativeExecutionConsumer::RunCommandScratch {
    // Fixed command geometry; Book defers its backing/cache until admission.
    static constexpr std::size_t page_size = 512;
    detail::StoreLease lease;
    std::unique_ptr<detail::ScratchBacking> backing;
    std::unique_ptr<detail::CommandScratchStore> store;
    detail::CommandScratchStore** borrower = nullptr;
    std::array<std::byte, page_size> digest_page{};
    CommandScratchSnapshot snapshot;

    RunCommandScratch(detail::ScratchKeyOrder order, detail::Store id, CacheCapacity capacity)
        : backing(id == detail::Store::book ? make_book_scratch_backing(page_size, capacity)
                       : detail::make_command_scratch_backing(page_size,
                             capacity.reserve_lines(lease, id, page_size))),
          store(std::make_unique<detail::CommandScratchStore>(
              detail::ScratchStoreConfig{2, page_size, 1, 1, order,
                                        detail::ScratchOpenMode::create_empty},
              backing.get())) {
        if (store->status() != detail::ScratchStatus::ok) {
            if (store->status() == detail::ScratchStatus::io_error) // the store carries a refused workspace allocation
                detail::rethrow_carried_scratch_failure(store->carried_failure() ? store->carried_failure() : backing->carried_failure());
            throw coded<std::logic_error>(
                store->status() == detail::ScratchStatus::io_error
                    ? RunFailureCode::scratch_io_failed : RunFailureCode::engine_invariant,
                {}, "run command scratch store failed to open");
        }
    }

    void release() noexcept {
        if (!store) return;
        snapshot.status = store->state_digest(
            {digest_page.data(), digest_page.size()}, snapshot.digest);
        if (snapshot.status == detail::ScratchStatus::io_error)
            if (const auto* failure = store->carried_failure()) snapshot.failure = *failure;
        if (borrower && *borrower == store.get()) *borrower = nullptr;
        borrower = nullptr;
        store.reset();
        backing.reset();
        lease.reset();
    }
    // Destruction during a live stream only destroys owned resources. The
    // derived host's borrowed slot may already have died with that host.
};

void NativeExecutionConsumer::provision_run_command_scratch(
        CommandScratchBinding binding, detail::ScratchKeyOrder order,
        detail::CommandScratchStore*& borrower) {
    const auto index = static_cast<std::size_t>(binding);
    if (index >= run_command_scratch_.size()
        || (run_command_scratch_[index] && run_command_scratch_[index]->store))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "run command scratch already provisioned or invalid binding");
    if (borrower && borrower->transaction_active())
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "run command scratch borrower has an active transaction");
    const auto& policy = cache_policy_for_run();
    const CacheCapacity capacities[] = {
        policy.trade_pages, policy.dependency_pages, policy.book_pages, policy.exit_pages};
    constexpr detail::Store stores[] = {detail::Store::trade, detail::Store::dependency,
                                       detail::Store::book, detail::Store::exit};
    auto run = std::make_shared<RunCommandScratch>(order, stores[index], capacities[index]);
    run->borrower = &borrower;
    borrower = run->store.get();
    run_command_scratch_[index] = std::move(run);
}

void NativeExecutionConsumer::release_run_command_scratch() noexcept {
    for (const auto& run : run_command_scratch_) if (run) run->release();
    match_book_rebind_scratch();
}

std::optional<NativeExecutionConsumer::CommandScratchSnapshot>
NativeExecutionConsumer::released_command_scratch(CommandScratchBinding binding) const noexcept {
    const auto index = static_cast<std::size_t>(binding);
    if (index >= run_command_scratch_.size()) return std::nullopt;
    const auto& run = run_command_scratch_[index];
    if (!run || run->store) return std::nullopt;
    return run->snapshot;
}

std::unique_ptr<IExecutionConsumer> make_native_execution_consumer() {
    return std::make_unique<NativeExecutionConsumer>();
}

detail::NativeHistoryRegistryStats NativeExecutionConsumer::managed_history_registry_stats() const {
    // All current/retained/nested cores, including UNSUPPLIED registrations
    // and older context snapshots. Private source facts, not physical fields.
    return detail::native_history_registry.stats();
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

void NativeExecutionConsumer::render_exception(NativeStrategyHost& engine,
                                               const std::exception& error) const {
    store_rendered(engine, error.what(), classify_run_failure(error));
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
    if (requests_.instance_) {
        requests_.instance_->staged_limit_penetration = {};
        requests_.instance_->staged_close_order.reset();
    }
    auto* host = downcast_host_;
    if (!host) return true;
    preparing_begin_ = true;
    try {
        detail::ListLimitsScope list_policy(*list_limits_);
        const int before_first_bar = -1;
        detail::MapBarContextScope map_bar(&before_first_bar);
        host->prepare_native_begin(args);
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
    if (failed()) return false;
    if (!run_sigterm_requested()) return true;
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

static void hash_opening(StateFold& f, const order_machine::Lot& lot) noexcept {
    f.u(lot.number); f.i(lot.steps); f.d(lot.opened_at);
}

// Appending preserves the earlier opening words, even if their storage
// moves. Only the recorder's own prefix can borrow those words.
std::uint64_t NativeExecutionConsumer::script_hash(std::uint64_t prefix) const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!windows || windows->hash_prefix != prefix || !windows->hash_lots) return prefix;
    StateFold f;
    f.h = prefix;
    const auto& lots = orders_->state().lots;
    for (std::size_t i = 0; i < windows->hash_lots; ++i) hash_opening(f, lots[i]);
    return f.h;
}

void NativeExecutionConsumer::finish_script_hash() const noexcept {
    auto& count = requests_.instance_->windows->hash_lots;
    if (!count) return;
    auto& hash = downcast_host_->last_script_continuation_hash_;
    hash = script_hash(hash);
    count = 0;
}

uint64_t NativeExecutionConsumer::continuation_hash() const noexcept {
    return continuation_prefix(0);
}

std::uint64_t NativeExecutionConsumer::continuation_prefix(std::size_t deferred) const noexcept {
    // The continuation (native-consumer/v13) folds what a
    // resume continues from -- the consumer's live state -- and nothing that
    // only records how the run got there: the command history, the driver log
    // and the account log are readbacks, never inputs, so a read costs the
    // live state, whatever the run's length, and two runs that reach one
    // state share one continuation. What the order core carries forward
    // beyond its live table and rosters folds as its two counters and three
    // running digests, each row folded once, at its commit: the group-effect
    // receipts, the cohort receipts, and the compact record of every
    // committed event (hash_event_record), which keeps visible a difference
    // that leaves no other trace, such as a Cancelled receipt's reason. The
    // spec folds as a digest taken once per applied spec and run
    // (spec_digest).
#ifndef NDEBUG
    // Debug builds hold the running digests to the rows they cover: every
    // committed event, group-effect receipt and cohort receipt is folded.
    if (event_records_.count != requests_.history_end()
        || group_receipts_.count != requests_.group_effect_receipt_count()
        || cohort_receipts_.count != requests_.cohort_receipt_count()) {
        std::abort();
    }
#endif
    OpeningMembershipFold<StateFold> f;
    f.run_base = requests_.identity().run_number;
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
    if (const auto* running = std::get_if<NativeRunning>(&state_)) {
        f.u(static_cast<uint64_t>(running->phase));
    }
    if (const auto* completed = std::get_if<NativeCompleted>(&state_)) {
        f.u(static_cast<uint64_t>(completed->completion));
    }
    if (const auto* failed_state = std::get_if<NativeFailed>(&state_)) {
        hash_failure(f, failed_state->failure);
    }
    f.s(bound_session_key_);
    f.i(decision_floor_ms_);
    f.b(has_floor_);
    f.u(next_timeline_ordinal_);
    f.b(in_callback_);
    f.u(static_cast<uint64_t>(callback_phase_));
    f.b(preparing_begin_);
    f.b(input_callback_context_.has_value());
    if (input_callback_context_) hash_input_context(f, *input_callback_context_);
    f.b(input_callback_bar_.has_value());
    if (input_callback_bar_) hash_bar(f, *input_callback_bar_);
    f.b(tick_callback_context_.has_value());
    if (tick_callback_context_) hash_tick_context(f, *tick_callback_context_);
    f.b(tick_callback_bar_.has_value());
    if (tick_callback_bar_) hash_bar(f, *tick_callback_bar_);
    hash_coordinate(f, callback_context_.coordinate);
    f.i(callback_context_.decision_floor_ms);
    hash_interval(f, callback_context_.input_interval);
    hash_interval(f, callback_context_.script_interval);
    f.i(callback_context_.sub_index);
    f.i(callback_context_.sub_count);
    f.b(callback_context_.is_terminal_sub_bar);
    f.i(callback_context_.sub_bar_open_ms);
    f.i(callback_context_.script_bar_open_ms);
    hash_driver_statistics(f, callback_context_.driver_statistics);
    // The four session-day facts are not folded, here or in the frames and
    // notifications below: each is a function of the label and calendar this
    // digest already folds and of the run's input around the bar (the kernel session-day integration,
    // present_session_day), so folding them would move every established
    // continuation value for nothing it does not already identify.
    f.b(consuming_request_);
    f.b(draining_notifications_);
    f.b(current_frame_.has_value());
    if (current_frame_) {
        hash_current_point(f, current_frame_->point);
        f.u(current_frame_->acceptance_cutoff);
    }
    f.u(pre_open_birth_point_ordinal_);
    f.i(pre_open_birth_time_ms_);
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    const auto fold_births = [&](const auto& tail, const detail::NativeRowPrefix* prefix) {
        const auto count = prefix ? prefix->count : 0;
        f.u(count + tail.size());
        for (std::size_t i = 0; i < count; ++i) hash_handle(f, prefix->at(tail, i));
        for (const auto& handle : tail) hash_handle(f, handle);
    };
    try {
        fold_births(pre_open_births_, windows ? &windows->pre_open : nullptr);
    // The open activation grants fold only while one is held, a tag word first
    // so their bits can never read as another optional fold's word: a run that
    // never opens the scope, and every state after the Open the grants were
    // recorded for, keeps its pre-scope continuation identity. The scope's own
    // open bit is call-stack state and never folds.
        if (!activation_births_.empty() || (windows && windows->activation.count)) {
            f.u(0x4f50454e41435456ULL);
            f.u(activation_birth_point_ordinal_);
            f.i(activation_birth_time_ms_);
            fold_births(activation_births_, windows ? &windows->activation : nullptr);
        }
        const auto queued = notification_count();
        f.u(queued - notification_head_);
        for (std::size_t i = notification_head_; i < queued; ++i) {
            const auto notification = windows ? windows->notifications.at(applied_notifications_, i)
                                              : applied_notifications_[i];
            f.u(notification.history_index);
            f.u(notification.ordinal);
            hash_current_point(f, notification.point);
            if (notification.margin_call_index) {
                f.u(1);
                f.u(*notification.margin_call_index);
            }
        }
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
        return 0;
    }
    f.b(processing_input_);
    f.u(static_cast<uint64_t>(input_mode_));
    if (time_said_) f.b(time_said_);
    f.i(next_interval_index_);
    f.i(next_script_index_);
    // Declared higher-timeframe series carry their own delivery cursors, and
    // a stream's warmup boundary is where its live phase starts -- neither is
    // recoverable from the input count alone. Folded only for a run that
    // declares a series, so every spec without one keeps the pre-subscription
    // continuation identity (the same rule hash_spec's digest follows).
    if (!subscriptions_.empty()) {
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
    if (auxiliary_tf_) {
        f.u(auxiliary_appended_.size()
            + (windows ? windows->auxiliary_base + windows->auxiliary.count : 0));
        f.u(auxiliary_appended_digest_);
    }
    const native_order::LimitPenetrationPolicy* penetration_policy = nullptr;
    if (const auto* spec = spec_ptr()) {
        f.u(spec_digest(*spec, f.run_base));
        try {
            if (const auto days = past_listed_days(*spec)) {
                f.s("listed-days/v1");
                f.u(*days);
            }
        } catch (...) {
            requests_.carry_live_read_failure(std::current_exception());
            return 0;
        }
        const auto& prices = requests_.instance_->prices;
        f.d(prices.tick);
        f.d(prices.declared_move);
        f.d(prices.declared_scale);
        if (requests_.instance_ && spec->limit_fill_penetration_ticks != 0u) {
            penetration_policy = &requests_.instance_->limit_penetration;
            if (penetration_policy->require_at_open || penetration_policy->for_activated_stop) {
                f.s("limit-penetration-policy/v1");
                f.b(penetration_policy->require_at_open);
                f.b(penetration_policy->for_activated_stop != nullptr);
            }
        }
        // L5: the recalculation cadence is durable decision state only for a
        // spec that opted into it. Folding it conditionally keeps a default
        // run's continuation identity byte-identical to the pre-lane tree.
        if (calc_timing_on(*spec)) {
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
    }
    f.b(staged_ingress_fx_);
    f.b(staged_fx_curve_.has_value());
    if (staged_fx_curve_) f.u(native_fx_curve_digest(*staged_fx_curve_));
    hash_tz_identity(f, tz_identity_);
    f.s(requests_.identity().session_key);
    f.u(requests_.live().size());
    // A resident opening list can require scratch I/O just like a spilled row.
    // Stop at the first failure, even if the authority shares the owner's reader.
    try {
        for (const auto& live : requests_.live()) {
            hash_definition(f, live.definition);
            if (f.read_failure) break;
            if (penetration_policy && penetration_policy->for_activated_stop
                && std::holds_alternative<native_order::StopLimit>(live.request().trigger)
                && penetration_policy->for_activated_stop(
                    penetration_policy->context, live.handle())) {
                f.s("activated-stop-limit-penetration/v1");
            }
            hash_remaining(f, live.remaining);
            hash_authority(f, live.authority);
            if (f.read_failure) break;
            hash_trigger_state(f, live.trigger_state);
            hash_allowance(f, live.allowance);
            hash_pending(f, live.pending);
            // L3b: a placement-time sizing measurement is durable decision
            // state only for the request that froze one. Folding it
            // conditionally keeps every pre-lane request table byte-identical.
            if (live.sizing_units) { f.u(1); f.d(*live.sizing_units); }
            if (live.sizing_scope) { f.u(2); f.d(*live.sizing_scope); }
            if (live.sizing_price) { f.u(3); f.d(*live.sizing_price); }
            if (live.opening_fx) {
                f.u(4);
                f.u(native_order::LiveRequest::format_version);
                f.d(*live.opening_fx);
            }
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
    // The order core's durable state beyond its tables: the two counters a
    // later command must exceed, the group-effect receipts a later drain
    // consults, and the committed events' compact records.
    f.u(requests_.last_ordinal());
    f.u(requests_.last_incarnation());
    f.u(group_receipts_.count);
    f.u(group_receipts_.h);
    f.u(event_records_.count);
    f.u(event_records_.h);
    // v19-B: the core's chain index, the cohort state the journal window no
    // longer carries. Every replace successor's root folds once, at its
    // commit (note_committed_events); a run that never replaced folds
    // nothing. The counter above already covers a dense range starting at
    // one. With gaps, fold the completed ranges' digest and the open range.
    if (chain_roots_.count != 0) {
        f.u(chain_roots_.count);
        f.u(chain_roots_.h);
    }
    if (const auto issued = requests_.issued_incarnations(); !issued.empty()) {
        const auto open = issued.back();
        const bool dense = issued.size() == 1 && open.first == 1
            && open.second == requests_.last_incarnation();
        if (!dense) {
            f.u(issued.size());
            f.u(issued_ranges_.h);
            f.u(open.first);
            f.u(open.second);
        }
    }
    f.b(current_input_open_.has_value());
    if (current_input_open_) f.i(*current_input_open_);
    f.b(observed_input_cursor_.has_value());
    if (observed_input_cursor_) f.i(*observed_input_cursor_);
    // Keep the continuation encoding for feeds without gaps. The synthesis
    // cursor is absent and only an accepted input can have been finalized.
    f.b(false);
    f.b(last_accepted_input_.has_value());
    if (last_accepted_input_) hash_interval(f, *last_accepted_input_);
    f.b(has_forming_ || last_accepted_input_.has_value());
    if (has_forming_) f.i(forming_.timestamp);
    else if (last_accepted_input_) f.i(last_accepted_input_->open_ms);
    f.b(last_accepted_input_.has_value());
    if (last_accepted_input_) hash_interval(f, *last_accepted_input_);
    f.b(has_tick_sequence_);
    f.u(last_tick_sequence_);
    f.i(script_.key);
    f.b(script_.has_data);
    f.b(script_.sealed);
    hash_interval(f, script_.interval);
    hash_bar(f, script_.agg);
    f.i(script_.first_open_ms);
    f.i(script_.first_source_time_ms);
    f.i(script_.latest_close_ms);
    f.i(script_.script_index);
    f.i(script_.first_index);
    f.i(script_.last_index);
    f.b(script_.modeled_ohlc);
    f.b(has_forming_);
    if (has_forming_) hash_bar(f, forming_);
    const auto has_tick_volume_extension = [](const TickVolume& volume, double published_volume) {
        return volume.units != 0 || (volume.sum != 0.0 && volume.sum != published_volume)
            || volume.compensation != 0.0 || volume.divisor != 1.0
            || volume.decimal_places != 0 || volume.exact;
    };
    if (input_mode_ == InputMode::ObservedTicks
        && (has_tick_volume_extension(forming_tick_volume_, has_forming_ ? forming_.volume : 0.0)
            || has_tick_volume_extension(partial_tick_volume_, partial_has_ ? partial_.volume : 0.0))) {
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
    f.b(has_last_price_);
    f.d(last_price_);
    f.i(last_print_time_ms_);
    if (const auto* book = fee_book(host_state_); book && !book->lots.empty()) {
        try {
            std::size_t count = 0;
            for (std::size_t i = 0; i < book->lots.size(); ++i)
                if (book->lots[i]) ++count;
            if (count != 0) {
                f.s("lot-fee-marks/v1");
                f.u(static_cast<uint64_t>(count));
                for (std::size_t index = 0; index < book->lots.size(); ++index) {
                    const auto marks = book->lots[index];
                    if (!marks) continue;
                    f.u(index);
                    f.d(marks->last);
                    f.d(marks->least_gain);
                }
            }
        } catch (...) {
            requests_.carry_live_read_failure(std::current_exception());
            return 0;
        }
    }
    hash_driver_statistics(f, driver_statistics_);
    f.u(static_cast<uint64_t>(pairing_.pairing));
    f.i(pairing_.group_factor);
    if (precommit_digest_.count != 0) {
        f.u(precommit_digest_.count);
        f.u(precommit_digest_.h);
    }
    if (orders_) {
        const auto& machine = orders_->state();
        const auto& account = orders_->balances();
        if (orders_->book_unit() != order_action::quantity_unit) f.d(orders_->book_unit());
        f.u(machine.tail); f.u(machine.margin_calls); f.d(machine.here);
        f.d(account.gain); f.d(account.loss);
        f.u(machine.orders.size());
        for (const auto& order : machine.orders) {
            f.u(order.place); f.s(order.terms.key); f.s(order.terms.lot_id);
            f.i(order.steps); f.b(order.armed); f.b(order.margin);
            f.u(static_cast<unsigned>(order.first_leg));
            if (order.terms.highest) f.d(*order.terms.highest);
        }
        for (const auto& cover : machine.cover) order_machine::hash_claim_sender(f, cover);
        for (std::size_t i = 0; i < machine.lots.size() - deferred; ++i) {
            const auto& lot = machine.lots[i];
            hash_opening(f, lot);
            for (const auto& exit : lot.exits) {
                f.u(exit.number); f.b(exit.asleep); f.i(exit.plan); f.i(exit.made);
                order_machine::hash_claim_sender(f, exit);
                if (exit.trail.best) f.d(*exit.trail.best);
                for (const auto& work : exit.work) {
                    f.u(work.place); f.i(work.steps);
                    if (work.level) f.d(*work.level);
                    order_machine::hash_price_history(f, lot, exit, work);
                }
            }
        }
        if (orders_->waiting()) {
            const auto& call = orders_->decision();
            f.d(call.equity); f.d(call.required);
        }
    }
    // L9 durable risk ledger. It exists only under declared risk limits, and
    // folds only there, so no pre-L9 continuation identity moves.
    if (risk_limits() != nullptr) {
        f.b(risk_.has_day);
        if (risk_.has_day) f.i(risk_.day_ordinal);
        f.u(risk_.fills_today);
        f.u(risk_.streak.count());
        f.b(risk_.has_peak);
        if (risk_.has_peak) f.d(risk_.peak_equity);
        f.b(risk_.day_open_equity.has_value());
        if (risk_.day_open_equity) f.d(*risk_.day_open_equity);
        f.d(risk_.streak.previous_close());
        f.d(risk_.day_close_equity);
        f.b(risk_.run_block.has_value());
        if (risk_.run_block) f.u(static_cast<uint64_t>(*risk_.run_block));
        f.b(risk_.day_block.has_value());
        if (risk_.day_block) {
            f.u(static_cast<uint64_t>(*risk_.day_block));
            f.i(risk_.day_block_day);
        }
    }
    if (downcast_host_) downcast_host_->price_tick_table().hash_into(f);
    if (downcast_host_) {
        BrokerStateHashSink clocks;
        if (downcast_host_->hash_fixed_security_clocks(clocks)) {
            f.s("native-fixed-security-clocks/v1");
            f.u(clocks.h);
        }
    }
    return f.h;
}

// The spec folds as one word: its digest, taken once per applied spec and run
// generation (the fold folds a run number relative to the run it describes).
// A pure cache of values the continuation folds; forget_spec_digests clears it
// wherever the applied spec changes.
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
// bar, because a list may not move the day that it is measured with.
std::optional<std::uint64_t> NativeExecutionConsumer::past_listed_days(const NativeRunSpec& spec) const {
    auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    if (!windows || !last_accepted_input_
        || (spec.session_corrections.empty() && spec.session_holidays.empty())) return std::nullopt;
    const internal::TradingCalendarScope usual_hours(nullptr, nullptr, nullptr);
    const auto today = native_calendar::session_day_ordinal(
        calendar_, last_accepted_input_->eligible_open_ms, calendar_memo_);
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
            calendar_, script_tf_, input_tf_, stamp, calendar_memo_);
    return script_interval_at(stamp);
}

namespace {
// An answer that is good for one instant only.
native_calendar::IntervalStretch single_answer(std::int64_t timestamp,
                                               const native_calendar::NativeInterval& interval) {
    return {interval, timestamp, timestamp, 0};
}
}  // namespace

// A question that went past the clock's answers. The whole stretch goes into
// the clock where every instant of it has the calendar's own answer. A run on
// raw labels asks for single instants, and so does one whose daily bars are
// labelled by a feed.
std::optional<native_calendar::NativeInterval>
NativeExecutionConsumer::input_interval_resolved(std::int64_t timestamp) const {
    ++clock_.asked;
    auto answer = native_calendar::interval_stretch(
        calendar_, input_tf_, input_tf_, day_label_origin(timestamp), calendar_memo_);
    if (!answer && legacy_tolerant_slot_labels())
        answer = single_answer(timestamp, timestamp_partition(timestamp));
    if (!answer) return std::nullopt;
    if (uses_raw_label_partition() || !day_labels_.empty())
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
                    calendar_, script_tf_, input_tf_, timestamp, bounds);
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
    // calendar's.
    if (!day_labels_.empty())
        answer->interval.open_ms = chart_label(day_labels_, answer->interval.open_ms);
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
        const auto period = native_calendar::interval_containing(calendar, chart, bar->timestamp, memo);
        if (!period) {
            ++bar;
            continue;
        }
        const auto label = native_calendar::first_day_open(calendar, symbol, *period, bar->timestamp);
        if (label != period->open_ms && (labels.empty() || labels.back().first < period->open_ms))
            labels.emplace_back(period->open_ms, label);
        bar = std::lower_bound(bar + 1, end, period->next_period_open_ms,
            [](const Bar& row, std::int64_t at) { return row.timestamp < at; });
    }
    return labels;
}

void NativeExecutionConsumer::label_live_bar(std::int64_t input_ms) {
    const auto* running = std::get_if<NativeRunning>(&state_);
    if (!running || running->phase != NativeRunPhase::Realtime || has_forming_
        || script_period_.source || uses_raw_label_partition()
        || !native_calendar::joins_days(input_tf_, script_tf_)) return;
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
    return resolve_day_labels(calendar, timeframe, input_bars, n_input, daily->size(),
                              [daily](std::size_t i) { return (*daily)[i].timestamp; });
}

NativeExecutionConsumer::DayLabels NativeExecutionConsumer::resolve_day_labels(
        const native_calendar::SessionCalendar& calendar, const native_calendar::Timeframe& timeframe,
        const Bar* input_bars, int n_input, std::size_t days,
        const std::function<std::int64_t(std::size_t)>& stamp) {
    DayLabels labels;
    native_calendar::SessionDayMemo memo;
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
    engine.slippage_ = 0;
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
    reset_calendar_memos();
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

namespace {

template <typename Word>
inline Word load_word(const char* p) noexcept {
    Word word;
    std::memcpy(&word, p, sizeof word);
    return word;
}

// At each input and callback boundary, compare the length and every byte
// of the projected text. The last word may overlap the previous one.
inline bool same_text(const std::string& a, const std::string& b) noexcept {
    const std::size_t n = a.size();
    if (n != b.size()) return false;
    const char* x = a.data();
    const char* y = b.data();
    if (n >= 8) {
        for (std::size_t i = 0; i + 8 < n; i += 8) {
            if (load_word<std::uint64_t>(x + i) != load_word<std::uint64_t>(y + i)) return false;
        }
        return load_word<std::uint64_t>(x + n - 8) == load_word<std::uint64_t>(y + n - 8);
    }
    if (n >= 4) {
        return load_word<std::uint32_t>(x) == load_word<std::uint32_t>(y)
            && load_word<std::uint32_t>(x + n - 4) == load_word<std::uint32_t>(y + n - 4);
    }
    // Three bytes or fewer: the first, the middle and the last are all of them.
    return n == 0 || (x[0] == y[0] && x[n / 2] == y[n / 2] && x[n - 1] == y[n - 1]);
}

}  // namespace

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
        render(engine, "native run spec rejected");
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
    reset_calendar_memos();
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
    // A finite tick count can still overflow the market's price distance.
    // Validate the effective symbol grid before consuming the run number.
    const auto symbol = engine.symbol_grid(spec.price_tick, engine.qty_step_);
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
    const auto grid = order_machine::fill_run_grid(symbol.tick,
        spec.quantity_grid.value_or(order_action::quantity_unit), symbol.prices.scale, symbol.prices.move);
    if (!std::isfinite(spec.limit_fill_penetration_ticks * grid.tick)) {
        present_refusal(engine, "native limit distance is not finite",
                        RunFailureCode::strategy_settings_rejected, {{"field", "price_grid"}});
        return false;
    }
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
        decltype(cohort_opening_index_){}.swap(cohort_opening_index_);
        cohort_opening_index_valid_ = false;
        cohort_opening_index_attempted_ = false;
        for (auto& slot : certified_cycles_) slot = CertifiedCycle{};
    }
    trade_cache_run_ = attempt_->trade;
    *link_run_ = attempt_->link;
    scratch_io_policy_run_ = scratch_io_policy_attempt_;
    release_run_command_scratch();
    for (auto& run : run_command_scratch_) run.reset();
    dependency_scratch_stats_ = {};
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
    engine.reset_trade_percent_prefix();
    closed_trade_prefix_ = {};
    closed_trade_seal_bar_ = std::numeric_limits<std::int64_t>::min();
    closed_rows_searched_ = 0;
    closed_trade_report_.reset();
    for (std::size_t index = 0; index < sealed_exit_phase_basis_.size(); ++index)
        sealed_exit_phase_basis_[index] = index;
    exit_phases_restarted_ = false;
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
        && (spec.report_policy == NativeReportPolicy::KernelRecordedAtHostMarks
            || spec.report_policy == NativeReportPolicy::KernelRecorded)
        && (spec.calculation == NativeCalculationTrigger::BarClose
            || spec.calculation == NativeCalculationTrigger::BarCloseAndFills)
        && spec.intrabar.is_none() && spec.subscriptions.empty()
        && !selected_epoch_.window_configured && !selected_epoch_.admitted_selected;
    engine.begin_metrics_streaming_v1(metrics_shape);
    if (phase != NativeRunPhase::Batch)
        engine.metrics_streaming_.receipt.route_reason =
            metrics::MetricsRouteReasonV1::LiveSnapshot;
    engine.begin_report_sink();
    // RULING A48: the host's closing-row excursion capability is wired once
    // per run; the kernel then keeps no excursion model of its own.
    if (auto* excursion_owner = native_host(engine)) {
        if (excursion_owner->owns_lot_excursions()) {
            engine.lot_excursion_hook_ =
                [excursion_owner](const ClosedLotExcursionFacts& facts) {
                    return excursion_owner->closed_lot_excursion(facts);
                };
        }
    }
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
    const auto limit_penetration_policy = requests_.instance_
        ? std::exchange(requests_.instance_->staged_limit_penetration, {})
        : native_order::LimitPenetrationPolicy{};
    const auto close_order = requests_.instance_
        ? requests_.instance_->staged_close_order : std::nullopt;
    // The preceding run's feed names and evaluator identities live in its
    // own scratch files. Retire them before releasing that binding.
    clear_timeframe_subscriptions(engine);
    match_target_ = {};
    for (auto& entry : cohort_target_cache_) entry.target = {};
    auto shared_spec = requests_.instance_->shared_spec;
    requests_ = native_order::WorkingRequestCore(spec.identity,
        cache_policy_run_.successor_root_pages,
        cache_policy_run_.receipt_tail_pages,
        cache_policy_run_.chain_segment_pages);
    requests_.instance_->shared_spec = std::move(shared_spec);
    requests_.instance_->limit_penetration = limit_penetration_policy;
    requests_.instance_->configured = requests_.instance_->policy = native_windows;
    requests_.instance_->windows = std::make_shared<detail::NativeExecutionWindows>(
        engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
        native_windows.match_cache_bytes, native_windows.subscription_cache_bytes,
        native_windows.diagnostic_cache_bytes, requests_.instance_->peaks);
    begin_run_warnings();
    requests_.instance_->order_transfer_bytes = native_windows.order_cache_bytes;
    requests_.configure_cohort_storage(engine.report_sink_state_.scratch_dir, scratch_io_policy_run_);
    requests_.set_journal_cache_bytes(native_windows.event_cache_bytes);
    requests_.instance_->quantity_step = spec.quantity_grid.value_or(0.0);
    requests_.instance_->windows->totals = detail::LotTotals(requests_.instance_->quantity_step);
    requests_.set_close_order(close_order);
    requests_.instance_->prices = symbol.prices.grid(symbol.tick);
    const auto& slab = engine.scratch_table_run_.slab;
    run_live_order_ids_limit_ = slab ? slab->live_order_ids_limit() : 0;
    requests_.bind_scratch_slab(slab);
    host_cache_.reset();
    clear_cohort_target_cache();
    terminal_receipt_high_water_ = 0;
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
    current_frame_.reset();
    callback_phase_ = CallbackPhase::None;
    pre_open_birth_point_ordinal_ = 0;
    pre_open_birth_time_ms_ = 0;
    decltype(pre_open_births_){}.swap(pre_open_births_);
    open_activation_scope_ = false;
    activation_birth_point_ordinal_ = 0;
    activation_birth_time_ms_ = 0;
    decltype(activation_births_){}.swap(activation_births_);
    decltype(applied_notifications_){}.swap(applied_notifications_);
    notification_head_ = 0;
    consuming_request_ = false;
    draining_notifications_ = false;
    next_interval_index_ = 0;
    next_script_index_ = 0;
    current_input_open_.reset();
    observed_input_cursor_.reset();
    last_accepted_input_.reset();
    last_tick_sequence_ = 0;
    has_tick_sequence_ = false;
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
    last_place_before_calculation_ = 0;
    running_calculations_.reset();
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
    driver_marks_ = {};
    driver_mark_count_ = 0;
    applied_events_ = 0;
    // The running digests restart with the request core they cover and
    // with the closed rows reset_run_state cleared above.
    event_records_.reset();
    group_receipts_.reset();
    cohort_receipts_.reset();
    chain_roots_.reset();
    issued_ranges_.reset();
    closed_rows_digest_ = BrokerStateHashSink{}.h;
    closed_rows_digested_ = 0;
    closed_rows_final_ = 0;
    if (streams_closed_rows(engine)) {
        closed_row_prefix_.clear();
        closed_trade_report_ = std::make_unique<ClosedTradeReport>(engine.initial_capital_);
    } else {
        closed_row_prefix_.clear();
    }
    engine.trades_.set_scratch_directory(engine.report_sink_state_.scratch_dir);
    // Reset above closed the previous generation before its new allowance is
    // applied. Sink and array runs share the same internal default.
    cache_policy_run_.apply_ledger_cache(engine.trades_);
    precommit_digest_.reset();
    const auto access = [this] {
        return NativeOrderLink::RequestAccess{
            [this](std::uint64_t incarnation, double price, bool sells, bool opens, bool closes) {
                if (closes) finish_script_hash();
                return !admission(incarnation, price, sells, opens, closes);
            }, &requests_};
    };
    orders_ = std::make_unique<NativeOrderLink>(access, spec, grid);
    engine.bind_trade_account(orders_->account_);
    orders_->set_order_cache_policy(cache_policy_run_, engine.report_sink_state_.scratch_dir, scratch_io_policy_run_);
    risk_ = RiskLedger{};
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
    reset_match_counters();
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
    // The host can say otherwise in on_native_run_begin.
    type_ends_short_periods_ = true;
    first_bar_dates_periods_ = true;
    fills_raise_position_peaks_ =
        spec_ptr()->report_policy != NativeReportPolicy::KernelRecordedAtHostMarks;
    // The host's opaque state is dropped here: after the final pre-host check has
    // passed and before the run-begin callback, so state the host adopts from
    // on_native_run_begin or later survives this run. A begin that returns before
    // this line never reaches it. Not hashed; no switch.
    host_state_.reset();
    hours_end_series_bars_ = true; // The host can say otherwise in on_native_run_begin.
    provision_run_command_scratch_for_run(); // Both command stores are run-owned before the callback.
    // The host's begin asks how many chart bars run and when the last one opens.
    // No feed that it hands in dates a week or a month.
    const bool weeks = script_tf_.is_calendar() && script_tf_.unit() != native_calendar::TimeframeUnit::Day;
    if (weeks) prepare_day_labels(engine, begin_bars, begin_n);
    if (auto* host = native_host(engine)) {
        in_callback_ = true;
        in_run_begin_ = true;
        try {
            detail::ListLimitsScope list_policy(*list_limits_);
            const int before_first_bar = -1;
            detail::MapBarContextScope map_bar(&before_first_bar);
            host->on_native_run_begin();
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
    }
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
        if (running->fee_value > 0 && !engine.lot_excursion_hook_) {
            auto book = std::make_unique<FeeBook>(native_windows.lot_cache_bytes,
                engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
                requests_.instance_->peaks.fees);
            book->host = std::move(host_state_);
            host_state_ = std::move(book);
        }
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
    case NativeInputPreflightError::InSessionGap:
        timestamped(warmup_gap_text(" follows an in-session gap", *spec, bars[result.index - 1].timestamp,
                                    bars[result.index].timestamp).c_str(), "in_session_gap"); break;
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
    // FX rolls compare successive walked path points. A synchronous current
    // execution has its own cursor (sometimes at the decision floor ahead of
    // this path point), so it cannot become the path's FX predecessor.
    if (point.coordinate.provenance != NativePriceProvenance::CurrentExecution) {
        driver_marks_[0] = driver_marks_[1];
        driver_marks_[1] = DriverMark{point.coordinate.ordinal, fx_time(point.coordinate)};
        if (driver_mark_count_ < 2) ++driver_mark_count_;
    }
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
    uint64_t through = events_acknowledged_ ? acknowledged_through_
                                            : std::numeric_limits<uint64_t>::max();
    auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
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

const NativeExecutionConsumer::FeeMarks* NativeExecutionConsumer::fee_marks(
        std::size_t index) const noexcept {
    auto* book = fee_book(host_state_);
    if (!book || index >= book->lots.size()) return nullptr;
    try {
        book->current = book->lots[index];
        return book->current ? &*book->current : nullptr;
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
        return nullptr;
    }
}

void NativeExecutionConsumer::clear_fee_marks() noexcept {
    if (auto* book = fee_book(host_state_)) book->lots.clear();
}

void NativeExecutionConsumer::forget_fee_marks(std::size_t index) noexcept {
    auto* book = fee_book(host_state_);
    if (!book || index >= book->lots.size()) return;
    try {
        for (std::size_t i = index + 1; i < book->lots.size(); ++i)
            book->lots.set(i - 1, book->lots[i]);
        book->lots.shrink(book->lots.size() - 1);
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
    }
}

void NativeExecutionConsumer::observe_halt(
        NativeStrategyHost& engine, const NativeDriverPoint& point) const {
    engine.observe_native_halt(point.raw_price, decision_rate(fx_time(point.coordinate)));
}

void NativeExecutionConsumer::apply_excursion(
        NativeStrategyHost& engine, double price, Mark kind) {
    // RULING A48: a host that declared ownership of per-lot excursion
    // accounting samples its own lots, so the kernel keeps no excursion
    // model for this run — neither at a matched trigger price nor at any
    // point of the delivered path.
    if (engine.pyramid_entries_.empty() || engine.lot_excursion_hook_) return;
    const bool fill = kind == Mark::Fill || kind == Mark::OpeningFill;
    if (!fill) price = native_matching::grid_round_half_up(price, requests_.instance_->prices.tick);
    if (!std::isfinite(price)) return;
    const bool is_long = engine.position_side_ == PositionSide::LONG;
    auto& lots = engine.pyramid_entries_;
    auto* book = fee_book(host_state_);
    const std::size_t end = lots.size() - (kind == Mark::OpeningFill ? 1 : 0);
    if (book && kind == Mark::OpeningFill && lots.back().entry_commission_account > 0) {
        while (book->lots.size() < lots.size()) book->lots.push_back(std::nullopt);
        book->lots.set(end, FeeMarks{lots.back().price});
    }
    for (std::size_t i = kind == Mark::NewestLook ? end - 1 : 0; i < end; ++i) {
        auto& lot = lots[i];
        const double move = is_long ? price - lot.price : lot.price - price;
        auto marks = book && i < book->lots.size() ? book->lots[i] : std::nullopt;
        if (marks) {
            if (fill && price == marks->last) continue;
            if (move > 0.0) {
                marks->last = price;
                marks->least_gain = std::min(marks->least_gain, move);
            } else {
                // The gross adverse extreme now gives the exact loss
                // before fees. No positive price floor is needed.
                marks.reset();
            }
            book->lots.set(i, marks);
        }
        const double fav = move * lot.qty;
        lot.max_runup = std::max(lot.max_runup, std::max(0.0, fav));
        lot.max_drawdown = std::max(lot.max_drawdown, std::max(0.0, -fav));
    }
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
    native_order::MatchCursor cursor;
    cursor.point = point.coordinate;
    cursor.t = t;
    return cursor;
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

native_order::OpeningObservation NativeExecutionConsumer::read_opening(
        const NativeStrategyHost& engine, const native_order::RequestHandle& opening,
        int64_t cycle) const {
    native_order::OpeningObservation out;
    out.queried_opening = opening;
    out.queried_cycle = cycle;
    out.current_position = read_position(engine);
    out.has_live_matching_lot = false;
    if (opening.run != requests_.identity()) return out;
    if (cycle != engine.position_cycle_seq_ || engine.position_cycle_seq_ <= 0) return out;
    if (engine.position_side_ == PositionSide::FLAT) return out;
    for (const auto& lot : engine.pyramid_entries_) {
        if (lot.entry_incarnation == opening.incarnation) {
            out.has_live_matching_lot = true;
            break;
        }
    }
    return out;
}

namespace {
class TargetRows final : public native_order::RetainedObservations {
    struct Member {
        native_order::OpeningObservation row;
        bool operator<(const Member& other) const noexcept {
            return row.queried_opening.incarnation < other.row.queried_opening.incarnation;
        }
        bool operator==(const Member& other) const noexcept {
            return row.queried_opening == other.row.queried_opening;
        }
    };
    mutable detail::NativeRows<Member> rows_;
public:
    TargetRows(std::size_t bytes, const std::string& directory, ScratchIoPolicy io,
               detail::NativeWindowPeak& peak)
        : rows_(bytes, directory, io, &peak) {}
    void add(const native_order::OpeningObservation& row) {
        rows_.insert_sorted({row}, true);
    }
    std::uint64_t count() const noexcept override { return rows_.size(); }
    detail::ScratchStatus observation_at(std::uint64_t index,
            native_order::OpeningObservation& out) const noexcept override {
        if (index >= count()) return detail::ScratchStatus::not_found;
        try {
            out = rows_[static_cast<std::size_t>(index)].row;
            return detail::ScratchStatus::ok;
        } catch (...) {
            return detail::ScratchStatus::io_error;
        }
    }
    template<class Read>
    void refresh(Read read) const {
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto row = rows_[i].row;
            rows_.set(i, {read(row.queried_opening, row.queried_cycle)});
        }
    }
};

native_order::OpeningObservation target_row(const native_order::TargetObservation& target,
                                             std::uint64_t index) {
    native_order::OpeningObservation row;
    if (native_order::opening_observation_at(target, index, row) != detail::ScratchStatus::ok)
        throw detail::ScratchIoError(EIO, "native target observation");
    return row;
}
} // namespace

native_order::TargetObservation NativeExecutionConsumer::read_target(
        const NativeStrategyHost& engine, const native_order::LiveRequest* live) const {
    native_order::TargetObservation out;
    std::vector<native_order::RequestHandle> handles;
    read_target_into(engine, live, out, handles);
    return out;
}

// A cohort scan already visits the matching lots. Build each observation
// there, without a second list of handles or another pass to mark it live.
void NativeExecutionConsumer::read_target_into(
        const NativeStrategyHost& engine, const native_order::LiveRequest* live,
        native_order::TargetObservation& out,
        std::vector<native_order::RequestHandle>&) const {
    PF_COHORT_WORK(Target); out.current_position = read_position(engine);
    out.opening.reset();
    out.openings.clear();
    out.external_openings = nullptr;
    if (!live) return;
    const auto bytes = requests_.instance_->policy.match_cache_bytes;
    const auto limit = bytes / sizeof(native_order::OpeningObservation);
    if (out.openings.capacity() > limit)
        decltype(out.openings){}.swap(out.openings);
    const auto stage = [&] {
        auto rows = std::make_unique<TargetRows>(bytes,
            engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
            requests_.instance_->peaks.targets);
        auto* result = rows.get();
        out.external_openings.retain(std::move(rows));
        return result;
    };
    const auto bound = [&](const auto& owner) {
        const auto* frozen = owner.external_openings.get();
        const auto count = native_order::opening_count(owner.openings, frozen);
        if (count <= limit) {
            read_openings_into(engine, owner.openings, owner.cycle, out.openings, frozen);
            return;
        }
        auto rows = stage();
        for (std::uint64_t i = 0; i < count; ++i) {
            const auto handle = frozen ? frozen_opening_at(*frozen, i)
                                       : owner.openings[static_cast<std::size_t>(i)];
            rows->add(read_opening(engine, handle, owner.cycle));
        }
    };
    if (const auto* opening = std::get_if<native_order::OpeningClose>(&live->authority)) {
        out.opening = read_opening(engine, opening->opening, opening->cycle);
    } else if (const auto* openings = std::get_if<native_order::OpeningsClose>(&live->authority)) {
        bound(*openings);
    } else if (const auto* cohort = std::get_if<native_order::CohortClose>(&live->authority)) {
        const auto cohort_handle = cohort->cohort;
        const auto* position = std::get_if<native_order::PositionNonflat>(&out.current_position);
        if (!position) return;
        // The index budgets pairs for the book, but the observation window
        // only needs room for the openings selected by this roster.
        if (read_indexed_cohort_target(engine, cohort_handle, *position, limit, out.openings)) return;
        if (engine.pyramid_entries_.size() > limit) {
            auto rows = stage();
            for (const auto& lot : engine.pyramid_entries_) {
                PF_COHORT_WORK(TargetLot);
                native_order::RequestHandle handle{requests_.identity(), lot.entry_incarnation};
                if (requests_.cohort_contains(cohort_handle, handle))
                    rows->add({handle, position->cycle, out.current_position, true});
            }
            return;
        }
        for (const auto& lot : engine.pyramid_entries_) { PF_COHORT_WORK(TargetLot);
            native_order::RequestHandle handle{requests_.identity(), lot.entry_incarnation};
            if (requests_.cohort_contains(cohort_handle, handle)) {
                native_order::OpeningObservation row;
                row.queried_opening = handle;
                row.queried_cycle = position->cycle;
                row.current_position = out.current_position;
                row.has_live_matching_lot = true;
                // The last growth must fit even when the row limit is odd.
                if (out.openings.size() == out.openings.capacity() && out.openings.size() > limit / 2)
                    out.openings.reserve(limit);
                out.openings.push_back(std::move(row));
            }
        }
        std::sort(out.openings.begin(), out.openings.end(), [](const auto& a, const auto& b) {
            return a.queried_opening.incarnation < b.queried_opening.incarnation;
        });
        // An opening that filled in several slices holds one lot per slice.
        // The roster selects each opening once -- settlement closes all of its
        // lots and refuses an opening named twice -- and the rows arrive in
        // incarnation order, so one opening's rows sit together.
        out.openings.erase(std::unique(out.openings.begin(), out.openings.end(),
                                       [](const auto& a, const auto& b) {
                                           return a.queried_opening == b.queried_opening;
                                       }),
                           out.openings.end());
    } else if (const auto* bind = std::get_if<native_order::BindOpenings>(&live->request().owner)) {
        bound(*bind);
    } else if (const auto* bind = std::get_if<native_order::BindOpening>(&live->request().owner)) {
        out.opening = read_opening(engine, bind->opening, bind->cycle);
    }
}

// The closing side comes from the whole book or the cohort's live
// members. Read the latter into scratch instead of building a target per read.
// match_path and observe_trails are the only callers, and neither holds the
// scratch across a call to either.
std::optional<native_order::Side> NativeExecutionConsumer::scratch_cohort_side(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live) {
    if (!std::holds_alternative<native_order::CohortClose>(live.authority)) {
        const auto book = read_position(engine);
        const auto* held = std::get_if<native_order::PositionNonflat>(&book);
        return held ? std::optional{held->side} : std::nullopt;
    }
    read_target_into(engine, &live, match_target_, match_target_handles_);
    for (std::uint64_t i = 0; i < native_order::opening_observation_count(match_target_); ++i) {
        const auto opening = target_row(match_target_, i);
        if (!opening.has_live_matching_lot) continue;
        if (const auto* position = std::get_if<native_order::PositionNonflat>(
                &opening.current_position)) {
            return position->side;
        }
    }
    return std::nullopt;
}

bool NativeExecutionConsumer::scratch_request_is_buy(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live) {
    if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        const auto side = scratch_cohort_side(engine, live);
        return side && *side == native_order::Side::Short;
    }
    return request_is_buy(engine, live);
}

const native_order::TargetObservation* NativeExecutionConsumer::cached_cohort_target(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live) {
    const auto* spec = spec_ptr();
    if (!spec || !spec->intrabar.is_none()
        || !std::holds_alternative<native_order::CohortClose>(live.authority)) {
        return nullptr;
    }
    for (std::size_t index = 0; index < cohort_target_cache_size_; ++index) {
        if (cohort_target_cache_[index].handle == live.handle())
            return &cohort_target_cache_[index].target;
    }
    if (cohort_target_cache_size_ == cohort_target_cache_.size()) return nullptr;
    auto& entry = cohort_target_cache_[cohort_target_cache_size_++];
    entry.handle = live.handle();
    entry.target = read_target(engine, &live);
    return &entry.target;
}

void NativeExecutionConsumer::clear_cohort_target_cache() noexcept {
    cohort_target_cache_size_ = 0; cohort_opening_index_valid_ = false; cohort_opening_index_attempted_ = false; cohort_opening_index_.clear();
}

void NativeExecutionConsumer::retarget_cohort_target_cache(
        const native_order::RequestHandle& predecessor,
        const native_order::RequestHandle& successor) noexcept {
    for (std::size_t index = 0; index < cohort_target_cache_size_; ++index) {
        if (cohort_target_cache_[index].handle == predecessor)
            cohort_target_cache_[index].handle = successor;
    }
}

std::optional<native_order::Side> NativeExecutionConsumer::cohort_side(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live) const {
    if (!std::holds_alternative<native_order::CohortClose>(live.authority)) {
        return std::nullopt;
    }
    const auto target = read_target(engine, &live);
    for (std::uint64_t i = 0; i < native_order::opening_observation_count(target); ++i) {
        const auto opening = target_row(target, i);
        if (!opening.has_live_matching_lot) continue;
        if (const auto* position = std::get_if<native_order::PositionNonflat>(
                &opening.current_position)) {
            return position->side;
        }
    }
    return std::nullopt;
}

bool NativeExecutionConsumer::request_is_buy(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live) const {
    // Preview the side that evaluation will bind from the current book.
    if (std::holds_alternative<native_order::UnboundBookClose>(live.authority))
        return engine.position_side_ == PositionSide::SHORT;
    if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        const auto side = cohort_side(engine, live);
        return side && *side == native_order::Side::Short;
    }
    return requests_.working_is_buy(live);
}

// The command core may reread a member while validating and freezing the
// selection. This view belongs to that submit/replace call, including nested
// calls; it never becomes part of the accepted definition or a match target.
class NativeExecutionConsumer::CommandOpeningObservations final
        : public native_order::OpeningObservationReadback {
public:
    CommandOpeningObservations(NativeExecutionConsumer& consumer, NativeStrategyHost& engine,
                               const native_order::Request& request)
        : consumer_(consumer), engine_(engine),
          bind_(std::get_if<native_order::BindOpenings>(&request.owner)) {}

    NativePrecommitVerdict precommit(const NativePrecommitView& view) const {
        const auto ordinal = view.cursor.point.ordinal;
        const auto operation = NativeFailureOperation::Command;
        const auto* host = consumer_.native_host(engine_);
        if (!host) throw std::logic_error("native precommit requires a native host");
        NativePrecommitVerdict verdict;
        consumer_.consuming_request_ = true;
        try {
            verdict = host->validate_execution_precommit(view);
        } catch (...) {
            consumer_.consuming_request_ = false;
            consumer_.fail(engine_, NativeFailure{NativeFailureCode::CallbackException, operation, ordinal});
            throw;
        }
        consumer_.consuming_request_ = false;
        if (consumer_.failed() || !consumer_.check_abort_or_projection(engine_, operation, ordinal))
            throw coded<std::runtime_error>(consumer_.recorded_cause(engine_), "native opening admission failed");
        return verdict;
    }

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
    NativeExecutionConsumer& consumer_;
    NativeStrategyHost& engine_;
    const native_order::BindOpenings* bind_;
};

static double opening_quote(const internal::PriceGrid& prices, const NativeRunSpec& spec,
                            bool buy, const native_order::Trigger& trigger, double price) noexcept;

execution::Result NativeExecutionConsumer::import_settlement(
        const BacktestEngine& engine, execution::Result result) {
    if (result.status != execution::Status::Applied || !engine.execution_consumer_slot_.ptr)
        return result;
    auto& consumer = bound(engine);
    if (consumer.running() && consumer.orders_) {
        consumer.finish_script_hash();
        consumer.orders_->seed(engine.pyramid_entries_, engine.position_side_,
                               engine.gross_profit_sum_, engine.gross_loss_sum_);
        // Seeding can change the book unit, so recount only after it has been chosen.
        consumer.update_lot_totals(engine, detail::LotTotals(consumer.requests_.instance_->quantity_step));
    }
    return result;
}

// While a risk limit blocks openings, an order that would open any units is
// refused whole at the call. What the call cannot judge is left to the match.
bool NativeExecutionConsumer::opens_under_block(
        const NativeStrategyHost& engine, const native_order::Request& request,
        double units, const native_order::CommandContext& ctx) const {
    if (!risk_blocked() || native_matching::closes_only(request.intent)
        || !std::holds_alternative<native_order::Independent>(request.owner)
        || !std::holds_alternative<native_order::NoGroup>(request.group)
        || !NativeOrderLink::can_quote(request.trigger)) return false;
    // Leave invalid requests to the ordinary command checks.
    const auto* tx = std::get_if<native_order::Transact>(&request.intent);
    if (ctx.surface == native_order::CommandSurface::MarketOnly && !tx) return false;
    if (native_order::has_explicit_units(request.intent)
        && (!std::isfinite(units) || units == 0.0
            || (ctx.quantity_grid && !native_order::quantity_on_grid(units, *ctx.quantity_grid)))) return false;
    // A target always opens its new size.
    if (std::holds_alternative<native_order::ReverseTo>(request.intent)) return true;
    const double held = position(engine).signed_units;
    // A size that is known only at the fill can close only against the position.
    if (const auto side = native_order::LiveRequest::deferred_opening_side(request))
        return held == 0.0 || (held > 0.0) == (*side == native_order::Side::Long);
    const auto change = order_action::plan(held, tx ? *tx : order_action::Transact{units},
                                           ctx.quantity_grid.value_or(0.0));
    return !change || change->open_units() != 0.0 || change->close_units() == 0.0;
}

native_order::CommandContext NativeExecutionConsumer::make_command_context(
        const NativeStrategyHost& engine, const native_order::Request& request,
        native_order::CommandSurface surface, CommandOpeningObservations& external,
        std::optional<NativeOrderLink::Quote>& quoted, std::uint64_t previous) const {
    native_order::CommandContext ctx;
    ctx.surface = surface;
    const auto [time, bar] = current_decision();
    ctx.decision_time_ms = decision_floor();
    ctx.decision_bar_index = bar;
    if (current_frame_) {
        const auto& at = current_frame_->point.decision.coordinate;
        ctx.decision_event_time_ms = time;
        // A price placed by a fill works on the remaining path, including
        // the first leg out of the open. A synchronous market request still
        // observes the floor already reached by the input.
        const bool remaining_leg = at.path_phase != NativePathPhase::None
            && !std::holds_alternative<native_order::Market>(request.trigger);
        const bool bucket_open = aggregates_input()
            && at.provenance == NativePriceProvenance::ModeledOHLCOpen
            && at.path_phase == NativePathPhase::Open
            && at.completion == NativeCompletionKind::Confirmed
            && decision_floor() <= at.next_period_open_ms;
        // A decision at a modeled halt can trade in its second round,
        // even when the input has already supplied the entire bar.
        if (callback_phase_ == CallbackPhase::PreOpen
            || (at.path_phase != NativePathPhase::None
                && current_frame_->point.quote_kind == NativeCurrentQuoteKind::MarketDecision)
            || (callback_phase_ == CallbackPhase::Applied
                && (request.destination || time >= decision_floor() || bucket_open || remaining_leg)))
            ctx.decision_time_ms = time;
    }
    if (const auto* spec = spec_ptr()) {
        ctx.quantity_grid = spec->quantity_grid;
        if (!ctx.quantity_grid && orders_->book_unit() != order_action::quantity_unit)
            ctx.quantity_grid = orders_->book_unit();
        // A signal fixes the price independently of the conversion time.
        const auto* native_sized = std::get_if<native_order::Sized>(&request.intent);
        double units = 0.0;
        if (native_sized && requests_.valid_size_basis(native_sized->basis)) {
            if (const auto point = current_execution_point()) {
                const double price = sizing_point_price(*spec, *native_sized, request.trigger, point->price);
                if (native_sized->price != native_order::SizePrice::Resolved) {
                    ctx.sizing_price = price;
                }
                if (native_sized->time == native_order::SizeTime::AtAcceptance) {
                    const double fx = decision_rate(fx_time(point->decision.coordinate));
                    orders_->rate(fx);
                    const double equity = orders_->equity(point->price);
                    const double cost = order_action::sizing_unit_value(price, spec->point_value, fx);
                    const auto [requested, lots] =
                        NativeOrderLink::sized_quantities(*native_sized, cost, equity, *spec);
                    ctx.sizing_admissible = requested.has_value();
                    ctx.sizing_units = lots;
                    // A sub-lot request can be quoted without a frozen balance.
                    const double amount = lots.value_or(requested.value_or(0.0));
                    units = native_sized->side == native_order::Side::Long ? amount : -amount;
                }
            }
        } else if (const auto* flow = std::get_if<native_order::Transact>(&request.intent)) {
            units = flow->signed_units;
        } else if (const auto* target = std::get_if<native_order::ReverseTo>(&request.intent)) {
            units = target->signed_units;
        }

        if (opens_under_block(engine, request, units, ctx)) ctx.sizing_admissible = false;
        if (const auto* reduce = std::get_if<native_order::Reduce>(&request.intent)) {
            if (const auto* explicit_size = std::get_if<native_order::ExplicitUnits>(&reduce->size)) {
                // A FIFO boundary of the scope is on the grid as it stands.
                if (ctx.quantity_grid && engine.position_side_ != PositionSide::FLAT)
                    ctx.units_are_scope_boundary =
                        scope_boundary_units(engine, request, explicit_size->units, false);
                const auto tolerance = ctx.quantity_grid ? 0.0 : engine.native_quantity_tolerance_;
                const auto magnitude = order_action::quantity_before_cut(std::abs(explicit_size->units), tolerance);
                const auto size = orders_->book_size(magnitude);
                if (!ctx.quantity_grid) ctx.sizing_units = size.units;
                if (!size.steps) {
                    ctx.sizing_admissible = false;
                    ctx.sizing_refusal = native_order::RequestRejectReason::InvalidQuantity;
                }
            }
            // A ScopeBasis::AtAcceptance fraction freezes the exposure of the
            // scope it is about to bind to, measured exactly as the candidate
            // would measure it.
            const auto* fraction = std::get_if<native_order::ScopeFraction>(&reduce->size);
            if (fraction && fraction->basis == native_order::ScopeBasis::AtAcceptance) {
                ctx.sizing_scope = placement_scope_units(engine, request);
            }
        }
        if (ctx.sizing_admissible && std::holds_alternative<native_order::Independent>(request.owner)) {
            const auto* point = current_point();
            // Between callbacks the decision floor can be in the next bar.
            // The quote and conversion rate belong to the bar already presented.
            const double price = point ? point->price
                : input_callback_bar_ ? input_callback_bar_->close
                : has_last_price_ ? last_price_ : orders_->state().here;
            auto at = point ? point->decision.coordinate : callback_context_.coordinate;
            if (!point) {
                at.interval_index = bar;
                at.effective_time_ms = time;
                at.open_ms = active_fx_time(has_last_price_ ? at.open_ms : time);
            }
            if (const auto side = native_order::LiveRequest::deferred_opening_side(request)) {
                orders_->rate(decision_rate(fx_time(at)));
                orders_->measure_opening(*side, price, ctx);
            }
            if (std::isfinite(units) && units != 0.0 && NativeOrderLink::can_quote(request.trigger)) {
                // Explicit orders are quoted before the journal stages them.
                const double tolerance = native_sized || ctx.quantity_grid ? 0.0 : engine.native_quantity_tolerance_;
                units = order_action::quantity_before_cut(units, tolerance);
                const auto& prices = requests_.instance_->prices;
                const double mark = order_action::nearest_tick(price, prices.tick, 0).mark;
                const double fx = decision_rate(fx_time(at));
                orders_->rate(fx);
                NativeOrderLink::Steps before_funds{};
                quoted = orders_->quote(request, units, mark, previous, before_funds);
                auto& order = quoted->order;
                ctx.opening_fx = fx;
                ctx.sizing_admissible = quoted->why == order_machine::Outcome::Why::None && order.steps > 0;
                if (quoted->why == order_machine::Outcome::Why::Money && precommit_hook_) {
                    const auto book = position(engine);
                    const double quote = opening_quote(prices, *spec, units > 0, request.trigger, price);
                    const bool target = std::holds_alternative<native_order::ReverseTo>(request.intent);
                    const auto change = order_action::plan(book.signed_units, order_action::Transact{units},
                                                          spec->quantity_grid.value_or(0.0));
                    if (!change) return ctx;
                    const double opened = target ? units : change->open_units();
                    NativePrecommitView view{};
                    view.phase = NativePrecommitPhase::Call;
                    view.cursor.point = at;
                    view.raw_price = view.resolved_price =
                        std::holds_alternative<native_order::Market>(request.trigger) ? mark : quote;
                    view.plan = order_action::Transact{units};
                    if (std::holds_alternative<native_order::ReverseTo>(request.intent))
                        view.plan = execution::ReverseTo{units};
                    view.inspected_opened_units = opened;
                    auto& account = view.account;
                    account.would_open = opened != 0;
                    account.incoming_short = units < 0;
                    account.opened_units = opened;
                    account.signed_units_after = target ? units : change->after();
                    account.resulting_abs_units = std::abs(account.signed_units_after);
                    account.resulting_lot_count = book.signed_units != 0
                        && (book.signed_units < 0) == account.incoming_short ? book.lot_count + 1 : 1;
                    account.resulting_abs_notional =
                        account.resulting_abs_units * view.resolved_price * spec->point_value * fx;
                    account.marked_equity = orders_->equity(mark);
                    if (external.precommit(view) == NativePrecommitVerdict::AdmitWithHostMargin) {
                        ctx.sizing_admissible = true;
                        order.terms.highest = quote;
                        order.steps = before_funds;
                        quoted->why = order_machine::Outcome::Why::None;
                    }
                }
                if (ctx.sizing_units && order.steps) ctx.sizing_units = orders_->units(order.steps);
                // A fill at the quoted ceiling fits. Keep that price in quote
                // currency: converting it to account money and back can lose a tie.
                ctx.sizing_scope = order.terms.highest;
            }
            if (quoted && quoted->why == order_machine::Outcome::Why::UnrepresentableQuantity) {
                ctx.sizing_admissible = false;
                ctx.sizing_refusal = native_order::RequestRejectReason::InvalidQuantity;
            }
        }
        ctx.price_tick = requests_.instance_->prices.tick;
    }
    if (const auto* bind = std::get_if<native_order::BindOpening>(&request.owner)) {
        ctx.opening = read_opening(engine, bind->opening, bind->cycle);
    } else if (std::holds_alternative<native_order::BindOpenings>(request.owner)) {
        ctx.external_openings = &external;
    }
    return ctx;
}

void NativeExecutionConsumer::refresh_target_scalars(
        const NativeStrategyHost& engine, native_order::TargetObservation& target) const noexcept {
    target.current_position = read_position(engine);
    if (auto* rows = dynamic_cast<const TargetRows*>(target.external_openings.get())) {
        try {
            rows->refresh([&](const auto& handle, auto cycle) {
                return read_opening(engine, handle, cycle);
            });
        } catch (...) {
            requests_.carry_live_read_failure(std::current_exception());
        }
    }
    refresh_openings(engine, target.openings);
    if (!target.opening) return;
    target.opening->current_position = target.current_position;
    target.opening->has_live_matching_lot = false;
    const auto& opening = target.opening->queried_opening;
    if (opening.run != requests_.identity()) return;
    if (target.opening->queried_cycle != engine.position_cycle_seq_
        || engine.position_cycle_seq_ <= 0) {
        return;
    }
    if (engine.position_side_ == PositionSide::FLAT) return;
    for (const auto& lot : engine.pyramid_entries_) {
        if (lot.entry_incarnation == opening.incarnation) {
            target.opening->has_live_matching_lot = true;
            break;
        }
    }
}

bool NativeExecutionConsumer::admit_opening_inspect(
        const execution::SettlementInspection& inspect,
        native_order::MatchRejectReason* reason) const {
    const auto* spec = spec_ptr();
    if (!spec) return true;
    if (!inspect.would_open) return true;
    if (risk_blocked()) {
        if (reason) *reason = native_order::MatchRejectReason::RiskLimit;
        return false;
    }
    const auto mask = static_cast<uint32_t>(spec->allowed_open_directions);
    if (inspect.incoming_short && (mask & 2u) == 0) {
        if (reason) *reason = native_order::MatchRejectReason::OpeningDirection;
        return false;
    }
    if (!inspect.incoming_short && (mask & 1u) == 0) {
        if (reason) *reason = native_order::MatchRejectReason::OpeningDirection;
        return false;
    }
    return true;
}

// The one admission the order machine asks before it trades a fill
// (NativeOrderLink::admits), on the machine's book at that fill, which is the
// host's: the refusals consume_matched_request would otherwise make after the
// trade, in its order.
std::optional<native_order::MatchRejectReason> NativeExecutionConsumer::admission(
        std::uint64_t incarnation, double price, bool sells, bool opens, bool closes) const {
    const auto* live = requests_.find_live(native_order::RequestHandle{requests_.identity(), incarnation});
    if (live && std::holds_alternative<native_order::ReverseTo>(live->request().intent) && !closes)
        return native_order::MatchRejectReason::NoOppositeExposure;
    // Only an opening without stated units needs a positive price.
    if (!std::isfinite(price)
        || (opens && price <= 0.0 && live && !native_order::has_explicit_units(live->request().intent)))
        return native_order::MatchRejectReason::NonpositivePrice;
    execution::SettlementInspection inspect;
    inspect.would_open = opens;
    inspect.incoming_short = sells;
    native_order::MatchRejectReason reason{};
    if (!admit_opening_inspect(inspect, &reason)) return reason;
    return std::nullopt;
}

double NativeExecutionConsumer::decision_rate(std::int64_t at) const {
    if (!downcast_host_) throw std::logic_error("missing native rate provider");
    return downcast_host_->account_currency_fx_at(at);
}

bool NativeExecutionConsumer::submit_account_order(
        NativeStrategyHost& engine, const native_order::Request& request, const NativeCoordinate& at,
        native_order::RequestHandle& handle, native_order::RequestOrigin origin) {
    native_order::CommandContext ctx;
    ctx.decision_time_ms = at.effective_time_ms;
    ctx.decision_bar_index = at.interval_index;
    // The account has already counted the fill. Its receipt can exceed
    // the range where a double can prove membership on the declared grid.
    if (orders_->book_unit() == order_action::quantity_unit)
        ctx.quantity_grid = spec_ptr()->quantity_grid;
    ctx.surface = native_order::CommandSurface::General;
    native_order::PreparedSubmit prepared;
    native_order::CommandInstalled<native_order::SubmitResult> ok;
    try {
        if (direct_mutation_) {
            ok = requests_.apply_submit(request, ctx, engine.next_order_incarnation_,
                                        next_timeline_ordinal_, origin);
        } else {
            prepared = requests_.prepare_submit(request, ctx, engine.next_order_incarnation_,
                                                next_timeline_ordinal_, origin);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement});
        render_exception(engine, e);
        return false;
    }
    if (!direct_mutation_) {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Settlement});
            render(engine, "native liquidation submit produced no preparation");
            return false;
        }
        auto installed = requests_.install_submit(std::move(prepared));
        if (const auto* error = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Settlement, 0,
                                       static_cast<uint32_t>(*error)});
            render(engine, "native liquidation submit install failed");
            return false;
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::SubmitResult>>(
                installed));
    }
    note_install(ok.events);
    if (ok.result.status != native_order::SubmitStatus::Accepted || !ok.result.handle) {
        return false;
    }
    ++engine.next_order_incarnation_;
    record_pre_open_birth(request, *ok.result.handle);
    handle = *ok.result.handle;
    return true;
}

NativeHostState* NativeExecutionConsumer::host_state() const noexcept {
    if (auto* book = fee_book(host_state_)) return book->host.get();
    return host_state_.get();
}

NativeHostState* NativeExecutionConsumer::adopt_host_state(std::unique_ptr<NativeHostState> state) noexcept {
    auto* result = state.get();
    if (auto* book = fee_book(host_state_)) book->host = std::move(state);
    else host_state_ = std::move(state);
    return result;
}

void NativeExecutionConsumer::look_at_point(const NativeDriverPoint& point) {
    if (!orders_ || failed()) return;
    orders_->rate(decision_rate(fx_time(point.coordinate)));
    orders_->look_at(point.raw_price, point.coordinate);
}

NativeDriverPoint NativeExecutionConsumer::live_close_point(
        NativeStrategyHost& engine, NativeCoordinate at, NativePriceProvenance provenance, double price) {
    NativeDriverPoint point;
    point.coordinate = at;
    point.coordinate.ordinal = take_ordinal(engine);
    point.coordinate.provenance = provenance;
    point.raw_price = price;
    point.matching = true;
    record_driver(point);
    return point;
}

std::optional<std::size_t> NativeExecutionConsumer::record_margin_call(
        NativeStrategyHost& engine, const native_order::ExecutionAppliedEvent& applied,
        const native_order::MarginCallEvent& call) {
    native_order::MarginCallReceipt event;
    event.definition = applied.definition;
    event.applied = {applied.handle().run, applied.ordinal};
    event.cursor = applied.cursor;
    event.call = call;
    event.call.bar_time_ms = applied.cursor.point.open_ms;
    const std::size_t index = requests_.history_end();
    CoreStep step = direct_mutation_
        ? core_step(requests_.apply_margin_call(event, next_timeline_ordinal_))
        : core_step(requests_.prepare_margin_call(event, next_timeline_ordinal_));
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return std::nullopt;
    }
    if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                     event.applied.ordinal)) {
        return std::nullopt;
    }
    return index;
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

// ── L9 generic risk limits ───────────────────────────────────────────────
// Everything below is inert for a spec that leaves NativeRunSpec::risk unset,
// which is every source-projected spec: risk_limits() answers nullptr, the
// ledger stays at its zero, no event is appended and admission is unchanged.

bool NativeExecutionConsumer::risk_blocked() const noexcept {
    if (risk_limits() == nullptr) return false;
    if (risk_.run_block) return true;
    return risk_.day_block.has_value() && risk_.has_day
        && risk_.day_ordinal == risk_.day_block_day;
}

std::optional<std::int64_t> NativeExecutionConsumer::risk_day(
        std::int64_t timestamp_ms) const {
    const auto* risk = risk_limits();
    if (!risk) return std::nullopt;
    const bool civil = risk->day_basis == NativeRiskDay::CalendarDayInTimezone;
    if (civil && !risk_day_calendar_) return std::nullopt;
    const auto& calendar = civil ? *risk_day_calendar_ : calendar_;
    return calendar_answer([&] {
        return native_calendar::session_day_ordinal(calendar, day_label_origin(timestamp_ms));
    });
}

namespace {
double risk_threshold(const NativeLossLimit& loss, double basis) {
    return loss.percent ? basis * loss.value / 100.0 : loss.value;
}
} // namespace

std::optional<native_order::NativeRiskEvent> NativeExecutionConsumer::RiskLedger::loss(
        const NativeRiskLimits& limits, double equity) const {
    if (!limits.max_intraday_loss || !day_open_equity || run_block
        || (day_block && day_ordinal == day_block_day)) return {};
    const double limit = risk_threshold(*limits.max_intraday_loss, *day_open_equity);
    const double observed = *day_open_equity - equity;
    if (limit > 0.0 && observed >= limit)
        return native_order::NativeRiskEvent{0, native_order::RiskLimitKind::MaxIntradayLoss,
                                             limit, observed, day_ordinal};
    return {};
}

std::optional<native_order::NativeRiskEvent> NativeExecutionConsumer::RiskLedger::drawdown(
        const NativeRiskLimits& limits, double equity) {
    if (std::isfinite(equity) && (!has_peak || equity > peak_equity)) {
        peak_equity = equity;
        has_peak = true;
    }
    if (!limits.max_drawdown || !has_peak || run_block) return {};
    const double limit = risk_threshold(*limits.max_drawdown, peak_equity);
    const double observed = peak_equity - equity;
    if (limit > 0.0 && observed >= limit)
        return native_order::NativeRiskEvent{0, native_order::RiskLimitKind::MaxDrawdown,
                                             limit, observed, has_day ? day_ordinal : 0};
    return {};
}

std::optional<native_order::NativeRiskEvent> NativeExecutionConsumer::RiskLedger::reached(
        const NativeRiskLimits& limits, double equity) {
    using Kind = native_order::RiskLimitKind;
    // Declaration order breaks ties at one mark.
    if (auto event = drawdown(limits, equity)) return event;
    if (run_block) return {};
    const bool blocked = day_block && has_day && day_ordinal == day_block_day;
    const auto breach = [&](Kind kind, double limit, double observed) {
        return native_order::NativeRiskEvent{0, kind, limit, observed, has_day ? day_ordinal : 0};
    };
    if (auto event = loss(limits, equity)) return event;
    if (limits.max_fills_per_day && has_day && !blocked && fills_today >= *limits.max_fills_per_day)
        return breach(Kind::MaxFillsPerDay, *limits.max_fills_per_day, static_cast<double>(fills_today));
    return {};
}

bool NativeExecutionConsumer::record_breach(NativeStrategyHost& engine,
                                            const native_order::NativeRiskEvent& event) {
    const auto kind = event.kind;
    const bool day_scope = kind == native_order::RiskLimitKind::MaxIntradayLoss
        || kind == native_order::RiskLimitKind::MaxFillsPerDay;
    if (day_scope) {
        risk_.day_block = kind;
        risk_.day_block_day = risk_.day_ordinal;
    } else {
        risk_.run_block = kind;
    }
    CoreStep step = direct_mutation_
        ? core_step(requests_.apply_risk_event(event, next_timeline_ordinal_))
        : core_step(requests_.prepare_risk_event(event, next_timeline_ordinal_));
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return false;
    }
    return settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                       event.cursor.point.ordinal);
}

native_order::RequestHandle NativeExecutionConsumer::risk_close(
        const native_order::NativeRiskEvent& event) {
    native_order::RequestHandle handle;
    const native_order::Request request{native_order::Flatten{}, kNativeRiskLabel, kNativeRiskComment};
    if (!submit_account_order(*downcast_host_, request, event.cursor.point, handle,
                              native_order::RequestOrigin::KernelRisk))
        throw coded<std::runtime_error>(recorded_cause(*downcast_host_), "risk order receipt refused");
    return handle;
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

bool NativeExecutionConsumer::install_mutation(
        NativeStrategyHost& engine, native_order::PreparedMutation&& prepared,
        NativeFailureOperation operation, uint64_t ordinal) {
    if (!prepared) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, operation, ordinal});
        render(engine, "native mutation install missing preparation");
        return false;
    }
    return install_result(engine, requests_.install_mutation(std::move(prepared)), operation, ordinal);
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

bool NativeExecutionConsumer::apply_execution(
        NativeStrategyHost& engine, const native_order::RequestHandle& target,
        const native_order::ExecutionProposal& proposal,
        const native_order::CommittedExecutionFacts& facts, uint64_t ordinal,
        bool open_activation_grant) {
    const auto result = requests_.apply_execution(target, proposal, facts, next_timeline_ordinal_,
                                                  open_activation_grant);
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

void NativeExecutionConsumer::note_install(const native_order::EventRange& events) noexcept {
    note_committed_events(events);
    clear_cohort_target_cache();
    catch_up_timeline();
}

NativeExecutionConsumer::CoreStep NativeExecutionConsumer::core_step(
        native_order::Preparation<native_order::PreparedMutation>&& prepared) {
    if (auto* token = std::get_if<native_order::PreparedMutation>(&prepared)) {
        return std::move(*token);
    }
    if (const auto* none = std::get_if<native_order::NoChange>(&prepared)) return *none;
    return std::get<native_order::PreparationError>(prepared);
}

NativeExecutionConsumer::CoreStep NativeExecutionConsumer::core_step(
        native_order::Preparation<native_order::Installed>&& applied) {
    if (const auto* done = std::get_if<native_order::Installed>(&applied)) return *done;
    if (const auto* none = std::get_if<native_order::NoChange>(&applied)) return *none;
    return std::get<native_order::PreparationError>(applied);
}

bool NativeExecutionConsumer::settle_step(NativeStrategyHost& engine, CoreStep&& step,
                                          NativeFailureOperation operation, uint64_t ordinal) {
    if (const auto* done = std::get_if<native_order::Installed>(&step)) {
        note_install(done->events);
    } else {
        auto* token = std::get_if<native_order::PreparedMutation>(&step);
        if (!token || !install_mutation(engine, std::move(*token), operation, ordinal)) return false;
    }
    // Arming a limit can take a new queue place without issuing a handle.
    if (requests_.last_incarnation() >= engine.next_order_incarnation_)
        engine.next_order_incarnation_ = requests_.last_incarnation() + 1;
    return true;
}

NativeExecutionConsumer::CoreStep NativeExecutionConsumer::trigger_step(
        const native_order::RequestHandle& target,
        const native_order::TriggerTransition& transition,
        const native_order::EvaluationContext& context, bool open_grant,
        std::optional<double> working_level) {
    const native_order::ActivationGrid trigger_grid = activation_grid(requests_.instance_->prices);
    return direct_mutation_
        ? core_step(requests_.apply_matched_trigger(target, transition, context,
                                                    next_timeline_ordinal_, trigger_grid, open_grant, working_level))
        : core_step(requests_.prepare_matched_trigger(target, transition, context,
                                                      next_timeline_ordinal_, trigger_grid, open_grant, working_level));
}

bool NativeExecutionConsumer::install_execution(
        NativeStrategyHost& engine, native_order::PreparedExecution&& prepared,
        const native_order::CommittedExecutionFacts& facts, uint64_t ordinal) {
    if (!prepared) {
        fail(engine, NativeFailure{NativeFailureCode::Contract,
                                   NativeFailureOperation::Settlement, ordinal});
        render(engine, "native execution install missing preparation");
        return false;
    }
    const auto result = requests_.install_execution(std::move(prepared), facts);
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

namespace {
using DependencyScratchKey = std::array<std::uint64_t, 4>;
enum : std::uint64_t { dependency_pending = 1 };

detail::ScratchBytes dependency_bytes(const void* data, std::size_t size) noexcept {
    return {static_cast<const std::byte*>(data), size};
}

detail::ScratchBuffer dependency_buffer(void* data, std::size_t size) noexcept {
    return {static_cast<std::byte*>(data), size};
}

detail::ScratchStatus compare_dependency_scratch(
        void*, const detail::ScratchByteSource& a, const detail::ScratchByteSource& b,
        int& order) noexcept {
    DependencyScratchKey ka{}, kb{};
    if (a.size() != sizeof ka || b.size() != sizeof kb)
        return detail::ScratchStatus::programming_error;
    auto status = a.read(0, dependency_buffer(ka.data(), sizeof ka));
    if (status != detail::ScratchStatus::ok) return status;
    status = b.read(0, dependency_buffer(kb.data(), sizeof kb));
    if (status != detail::ScratchStatus::ok) return status;
    order = ka < kb ? -1 : kb < ka ? 1 : 0;
    return detail::ScratchStatus::ok;
}

void require_dependency_scratch(detail::ScratchStatus status, const detail::ScratchReadback& store) {
    if (status != detail::ScratchStatus::ok) {
        if (status == detail::ScratchStatus::io_error) detail::rethrow_carried_scratch_failure(store.carried_failure());
        if (status == detail::ScratchStatus::io_error) throw coded<std::logic_error>(RunFailureCode::scratch_io_failed, {}, "dependency scratch contract operation failed");
        throw std::logic_error("dependency scratch contract operation failed");
    }
}

class DependencyScratchTransaction {
public:
    explicit DependencyScratchTransaction(detail::CommandScratchStore& store) : store_(store) {
        require_dependency_scratch(store_.begin(), store_);
    }
    ~DependencyScratchTransaction() {
        if (store_.transaction_active()) (void)store_.rollback();
    }
    void finish() { require_dependency_scratch(store_.rollback(), store_); }
private:
    detail::CommandScratchStore& store_;
};
} // namespace

detail::ScratchKeyOrder NativeExecutionConsumer::dependency_scratch_order() noexcept {
    return {0x5830380000000001ULL, nullptr, compare_dependency_scratch};
}

void NativeExecutionConsumer::set_dependency_scratch(detail::CommandScratchStore& store) {
    require_dependency_scratch(store.status(), store);
    if (store.transaction_active() || store.record_count() != 0
        || (dependency_scratch_ && dependency_scratch_->transaction_active()))
        throw std::logic_error("dependency scratch must be exclusively owned and empty");
    dependency_scratch_ = &store;
}

void NativeExecutionConsumer::drain_dependency_queue(
        NativeStrategyHost& engine,
        const std::vector<std::pair<native_order::EventId, native_order::RequestHandle>>& seeds,
        NativeFailureOperation operation, std::size_t pending_count) {
    if (failed() || seeds.empty()) return;
    try {
        if (!dependency_scratch_)
            throw std::logic_error("run owner did not provision dependency scratch");
        auto& scratch = *dependency_scratch_;
        DependencyScratchTransaction transaction(scratch);
        auto& census = dependency_scratch_stats_;
        census = {};
        const auto put = [&](const DependencyScratchKey& key, detail::ScratchBytes value) {
            detail::ScratchSpanSource k(dependency_bytes(key.data(), sizeof key)), v(value);
            detail::ScratchHandle handle = detail::scratch_no_handle;
            require_dependency_scratch(scratch.put(k, v, handle), scratch);
        };
        const auto key_at = [&](detail::ScratchHandle handle) {
            DependencyScratchKey key{};
            require_dependency_scratch(scratch.read(handle, detail::ScratchField::key, 0,
                dependency_buffer(key.data(), sizeof key)), scratch);
            return key;
        };
        const auto seek = [&](const DependencyScratchKey& key) {
            detail::ScratchSpanSource probe(dependency_bytes(key.data(), sizeof key));
            detail::ScratchHandle result = detail::scratch_no_handle;
            const auto before = scratch.stats().page_reads;
            const auto status = scratch.lower_bound(probe, result);
            ++census.lookups;
            census.max_lookup_reads = std::max(census.max_lookup_reads,
                                               scratch.stats().page_reads - before);
            if (status != detail::ScratchStatus::end) require_dependency_scratch(status, scratch);
            return result;
        };
        // Parent-terminal settlement only erases live rows, without callbacks.
        // The book lists each parent's children in queue order, so an enqueue
        // reads no row. Every accepted Wait parent belongs to this run.
        std::uint64_t sequence = 0;
        const auto enqueue = [&](const native_order::EventId& cause,
                                 const native_order::RequestHandle& parent,
                                 std::size_t seed) {
            if (parent.run != requests_.identity()) return;
            requests_.book_links().each(detail::BookLinks::Kind::Child, parent.incarnation,
                                        [&](const detail::BookLinks::Link& child) {
                ++census.edge_rows;
                // The cause's run identity is borrowed from the original
                // seed, including for descendants. No identity bytes or
                // request payload are copied into queue scratch.
                const std::array<std::uint64_t, 2> item{seed, child.order};
                put({dependency_pending, cause.ordinal, child.priority, sequence++},
                    dependency_bytes(item.data(), sizeof item));
                ++census.queued_rows;
                return true;
            });
        };
        // Only settlement can prepend a window of other terminal parents.
        // A standalone core supplies the complete sequence in seeds.
        const auto seed_at = [&](std::size_t i) {
            if (i < pending_count) return requests_.instance_->windows->seeds[i];
            const auto& pair = seeds.at(i - pending_count);
            return detail::DependencySeed{pair.first, pair.second};
        };
        for (std::size_t seed = 0; seed < pending_count + seeds.size(); ++seed) {
            ++census.seed_rows;
            const auto row = seed_at(seed);
            enqueue(row.cause, row.parent, seed);
        }
        while (!failed()) {
            const auto handle = seek({dependency_pending, 0, 0, 0});
            if (handle == detail::scratch_no_handle) break;
            const auto key = key_at(handle);
            std::array<std::uint64_t, 2> item{};
            require_dependency_scratch(scratch.read(handle, detail::ScratchField::value, 0,
                dependency_buffer(item.data(), sizeof item)), scratch);
            ++census.popped_rows;
            auto cause = seed_at(static_cast<std::size_t>(item[0])).cause;
            cause.ordinal = key[1];
            const native_order::RequestHandle child{requests_.identity(), item[1]};
            require_dependency_scratch(scratch.erase(handle), scratch);
            const auto [fallback_time, fallback_bar] = current_decision();
            CoreStep step = direct_mutation_
                ? core_step(requests_.apply_parent_terminal(
                      cause, child, next_timeline_ordinal_, fallback_time, fallback_bar))
                : core_step(requests_.prepare_parent_terminal(
                      cause, child, next_timeline_ordinal_, fallback_time, fallback_bar));
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, operation);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) continue;
            ++census.book_rows;
            ++census.waiting_rows;
            if (!settle_step(engine, std::move(step), operation, cause.ordinal)) return;
            if (!requests_.find_live(child) && requests_.last_ordinal() != 0) {
                if (orders_) orders_->cancel(child.incarnation);
                cause.ordinal = requests_.last_ordinal();
                enqueue(cause, child, static_cast<std::size_t>(item[0]));
            }
        }
        transaction.finish();
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, operation,
                                   seeds.empty() ? 0 : seeds.front().first.ordinal});
        render_exception(engine, e);
    }
}

void NativeExecutionConsumer::drain_parent_terminal(
        NativeStrategyHost& engine, const native_order::EventId& cause,
        const native_order::RequestHandle& parent,
        NativeFailureOperation operation) {
    // Record every withdrawn peer before ending any waiting children.
    std::size_t peers = 0;
    try {
        auto& windows = *requests_.instance_->windows;
        if (!windows.due.empty()) {
            windows.seeds.clear();
            drain_group(engine, cause, operation);
            if (failed()) return;
            peers = windows.seeds.size();
        }
        if (!peers && !requests_.has_waiting_children(parent)) return;
        drain_seeds_.assign(1, {cause, parent});
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, operation, cause.ordinal});
        render_exception(engine, e);
        return;
    }
    drain_dependency_queue(engine, drain_seeds_, operation, peers);
}

void NativeExecutionConsumer::queue_group_member(std::uint64_t incarnation) {
    const native_order::RequestHandle handle{requests_.identity(), incarnation};
    const auto* live = requests_.find_live(handle);
    if (!live) return;
    // Fills and withdrawals notify each member once in queue order. A
    // replacement may keep its handle while moving behind its peers.
    const auto priority = live->priority();
    auto& due = requests_.instance_->windows->due;
    const auto end = due.size();
    auto pos = end;
    while (pos) {
        const auto prior = due[pos - 1];
        if (prior == handle) return;
        const auto* sibling = requests_.find_live(prior);
        if (!sibling || sibling->priority() < priority) break;
        --pos;
    }
    due.push_back(handle);
    for (auto i = end; i > pos; --i) due.set(i, due[i - 1]);
    if (pos < end) due.set(pos, handle);
}

void NativeExecutionConsumer::drain_group(NativeStrategyHost& engine, const native_order::EventId& cause,
                                          NativeFailureOperation operation,
                                          std::optional<native_order::Side> closed) {
    // The machine chose the recipients. Record each handle once, even
    // when several reservations ended together.
    auto& recipients = requests_.instance_->windows->due;
    for (std::size_t i = 0; i < recipients.size(); ++i) {
        const auto recipient = recipients[i];
        if (failed()) return;
        CoreStep step = direct_mutation_
            ? core_step(requests_.apply_group_receipt(cause, recipient, next_timeline_ordinal_, {true, closed}))
            : core_step(requests_.prepare_group_receipt(cause, recipient, next_timeline_ordinal_, {true, closed}));
        if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *err, operation);
            return;
        }
        if (std::holds_alternative<native_order::NoChange>(step)) continue;
        if (!settle_step(engine, std::move(step), operation, cause.ordinal))
            return;
        if (const auto* live = requests_.find_live(recipient)) {
            orders_->keep_cut(*live);
        } else {
            orders_->cancel(recipient.incarnation);
            revoke_activation_birth(recipient);
            requests_.instance_->windows->seeds.push_back(
                {{cause.run, requests_.last_ordinal()}, recipient});
        }
    }
    recipients.clear();
}

// A priced close of the whole book that no position has bound yet.
static bool resting_close(const native_order::LiveRequest& live) {
    return std::holds_alternative<native_order::UnboundBookClose>(live.authority)
        && !std::holds_alternative<native_order::Market>(live.request().trigger);
}

// The orders of one kind, in the order of the queue. No row is read.
static void list_kind(const native_order::WorkingRequestCore& requests,
                      detail::BookLinks::Kind kind, detail::NativeHandles& out) {
    out.clear();
    requests.book_links().all(kind, kind, [&](std::uint64_t order) {
        out.push_back({requests.identity(), order});
    });
}

// Every waiting close takes the new position's side at once. Only those
// born by this print bind to it, even when the fill is immediate.
void NativeExecutionConsumer::cover_position(
        NativeStrategyHost& engine, native_order::EvaluationContext eval) {
    const auto position = read_position(engine);
    const auto* book = std::get_if<native_order::PositionNonflat>(&position);
    if (!book) return;
    auto& closes = requests_.instance_->windows->starts;
    list_kind(requests_, detail::BookLinks::Kind::Resting, closes);
    const bool walking = eval.driver_class == native_order::DriverEligibilityClass::ConfirmedExcursion;
    for (std::size_t i = 0; i < closes.size() && !failed(); ++i) {
        const auto handle = closes[i];
        const auto live = requests_.hold_live(handle);
        if (!live) continue;
        orders_->take_side(*live);
        eval.pre_open_birth_eligible = walking
            && live->birth().acceptance_ordinal > eval.cursor.point.ordinal;
        const auto& at = eval.cursor.point;
        if (!requests_.eligibility_facts(*live, eval, open_activation_granted(handle, at)).birth_ok)
            continue;
        install_turn_step(engine, core_step(requests_.prepare_book_binding(
            handle, eval, *book, next_timeline_ordinal_)), at.ordinal);
    }
}

void NativeExecutionConsumer::drain_after_applied(
        NativeStrategyHost& engine, const native_order::EventId& applied,
        const native_order::ExecutionAppliedEvent& fill, const NativeOrderLink::Delivery& delivery,
        const native_order::PositionIdentity& before,
        const native_order::EvaluationContext& evaluation) {
    const auto& filler = fill.handle();
    try {
        // A waiting price may be outside the queue or already collected
        // without its side. Include it once, before binding changes its
        // authority, then let the group see the side of the new position.
        auto& members = requests_.instance_->windows->starts;
        members.clear();
        requests_.visit_group_recipients(applied, &members, detail::NativeHandles::collect, true);
        for (std::size_t i = 0; i < members.size(); ++i) {
            const auto* live = requests_.find_live(members[i]);
            if (live && NativeOrderLink::can_quote(live->request().trigger)
                && orders_->bookable(*live))
                queue_group_member(live->handle().incarnation);
        }
        auto& seeds = requests_.instance_->windows->seeds;
        seeds.clear();
        auto note_absent = [&](const native_order::RequestHandle& parent) {
            if (requests_.find_live(parent) != nullptr || requests_.last_ordinal() == 0) return;
            orders_->cancel(parent.incarnation);
            native_order::EventId cause = applied;
            cause.ordinal = requests_.last_ordinal();
            seeds.push_back({std::move(cause), parent});
        };

        // A price on the whole book covers the departing lots even if
        // it could not yet trade. It cannot follow them into a new cycle.
        if (fill.cycle_before != 0 && fill.cycle_after != fill.cycle_before) {
            list_kind(requests_, detail::BookLinks::Kind::Resting, members);
            for (std::size_t i = 0; i < members.size(); ++i) {
                const auto handle = members[i];
                std::size_t index = 0;
                if (requests_.classify(handle, &index) != native_order::WorkingRequestCore::TargetKind::Live)
                    continue;
                const auto& live = requests_.live_[index];
                auto plan = requests_.begin_plan();
                plan.events.emplace_back(native_order::CancelledEvent{
                    requests_.usable_ordinal(next_timeline_ordinal_), live.definition,
                    native_order::CancelReason::OwnerGone, applied, live.authority,
                    project_live_remaining(live.remaining), live.pending,
                    fill.interval_index(), fill.effective_time_ms()});
                plan.live_change = 2; // erase
                plan.live_index = index;
                if (!install_mutation(engine, requests_.finish_mutation(std::move(plan)),
                                      NativeFailureOperation::Settlement, applied.ordinal)) return;
                note_absent(handle);
            }
        }
        if (fill.cycle_after != fill.cycle_before) cover_position(engine, evaluation);
        if (failed()) return;
        // The event of a pure close has no side; the position it closed has one.
        std::optional<native_order::Side> closed;
        if (const auto* held = std::get_if<native_order::PositionNonflat>(&before)) closed = held->side;
        drain_group(engine, applied, NativeFailureOperation::Settlement, closed);
        if (failed()) return;

        auto& children = requests_.instance_->windows->drain;
        children.clear();
        requests_.visit_waiting_children(filler, &children, detail::NativeHandles::collect);
        // The arm of an anchored leg reads the run's price tick (the ladder a
        // rounded anchor snaps to) exactly as acceptance does through
        // CommandContext::price_tick, and offers the host its one level
        // restatement; the core itself stays host-free and sees both as
        // values. A throwing hook latches CallbackException exactly like
        // resolve_execution_terms and the arm below is not installed. Only an
        // anchored leg's arm reads either, so the hook is built only when a
        // waiting child is anchored.
        native_order::ArmContext arm;
        arm.price_tick = requests_.instance_->prices.tick;
        auto* host = native_host(engine);
        const bool anchored_child = children.any([this](const native_order::RequestHandle& child) {
                const auto* waiting = requests_.find_live(child);
                return waiting && std::holds_alternative<native_order::FromOwnerFill>(
                                      waiting->request().anchor);
            });
        if (host && anchored_child) {
            arm.resolve_level = [this, &engine, host, &applied](
                    const native_order::LiveRequest& leg,
                    const native_order::ExecutionAppliedEvent& owner_fill,
                    native_order::Side leg_side, double offset,
                    double kernel_level) -> std::optional<double> {
                NativeAnchoredLevelView view;
                view.owner = owner_fill.handle();
                view.owner_applied_ordinal = applied.ordinal;
                view.owner_lot_incarnation = owner_fill.opened_lot_incarnation;
                view.owner_fill_price = owner_fill.resolved_price;
                view.owner_cursor = owner_fill.cursor;
                view.leg = leg.handle();
                view.leg_side = leg_side;
                view.trigger = std::holds_alternative<native_order::Stop>(leg.request().trigger)
                    ? NativeAnchoredTrigger::Stop
                    : std::holds_alternative<native_order::Trail>(leg.request().trigger)
                        ? NativeAnchoredTrigger::TrailArm
                        : NativeAnchoredTrigger::Limit;
                view.offset = offset;
                view.price_tick = requests_.instance_->prices.tick;
                view.kernel_level = kernel_level;
                try {
                    return host->resolve_anchored_level(view);
                } catch (const std::exception& e) {
                    fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                               NativeFailureOperation::Settlement,
                                               applied.ordinal});
                    render_exception(engine, e);
                } catch (...) {
                    fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                               NativeFailureOperation::Settlement,
                                               applied.ordinal});
                    render_unclassified(engine, "native anchored level callback exception");
                }
                return std::nullopt;
            };
        }
        for (std::size_t i = 0; i < children.size(); ++i) {
            const auto child = children[i];
            if (failed()) return;
            std::optional<native_order::OpeningObservation> observation;
            if (requests_.find_live(child)) {
                observation = read_opening(engine, filler, engine.position_cycle_seq_);
            }
            // An anchored leg's arm consults the host's restatement, and a
            // hook that fails the run leaves the arm uninstalled: that arm is
            // prepared, and installed only if the run is still going. Every
            // other arm consults nothing and is applied at once.
            const auto* waiting = requests_.find_live(child);
            const bool restated = arm.resolve_level && waiting
                && std::holds_alternative<native_order::FromOwnerFill>(
                       waiting->request().anchor);
            CoreStep step;
            if (direct_mutation_ && !restated) {
                step = core_step(requests_.apply_owner_applied(applied, child, observation,
                                                               next_timeline_ordinal_, arm));
            } else {
                auto prep = requests_.prepare_owner_applied(applied, child, observation,
                                                            next_timeline_ordinal_, arm);
                step = core_step(std::move(prep));
            }
            if (failed()) return;
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, NativeFailureOperation::Settlement);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) continue;
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                             applied.ordinal)) {
                return;
            }
            if (const auto armed = requests_.hold_live(child);
                armed && (NativeOrderLink::place_at_arm(*armed) || !orders_->bookable(*armed))
                && !NativeOrderLink::after_arm_print(armed->request()))
                orders_->place(*armed);
            note_absent(child);
        }

        auto& bound = requests_.instance_->windows->drain;
        bound.clear();
        const auto& totals = requests_.instance_->windows->totals;
        // The hook for a child's level can have taken lots out.
        if (totals.count != engine.pyramid_entries_.size()) lot_totals(engine);
        requests_.book_links().ended(fill, delivery, totals.lots, [&](std::uint64_t close) {
            bound.push_back({requests_.identity(), close});
        });
        for (std::size_t i = 0; i < bound.size(); ++i) {
            const auto handle = bound[i];
            if (failed()) return;
            // Held: the target read may read other spilled rows.
            const auto held = requests_.hold_live(handle);
            const auto* live = held.get();
            auto target = read_target(engine, live);
            CoreStep step = direct_mutation_
                ? core_step(requests_.apply_bound_expiry(applied, handle, target,
                                                         next_timeline_ordinal_))
                : core_step(requests_.prepare_bound_expiry(applied, handle, target,
                                                           next_timeline_ordinal_));
            if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *err, NativeFailureOperation::Settlement);
                return;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) continue;
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                             applied.ordinal)) {
                return;
            }
            note_absent(handle);
        }

        // The queue drains the waiting children of its seeds: with no other
        // seed and none waiting on the filler it would drain nothing, so the
        // filler's seed is not built (the trigger-band and scratch reuse), as drain_parent_terminal
        // already does for a single parent.
        if (seeds.empty() && !requests_.has_waiting_children(filler)) return;
        drain_seeds_.assign(1, {applied, filler});
        drain_dependency_queue(engine, drain_seeds_, NativeFailureOperation::Settlement, seeds.size());
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement, applied.ordinal});
        render_exception(engine, e);
    }
}

void NativeExecutionConsumer::observe_trails(
        NativeStrategyHost& engine, const NativeDriverPoint& point,
        const native_order::MatchCursor& cursor, bool continuous, double price) {
    if (!std::isfinite(price) || failed()) return;
    const auto* spec = spec_ptr();
    if (!spec) return;
    // A path with only market/limit/stop requests has no trailing state to
    // advance. The collector checks resident active rows when every spilled
    // row is dormant; it otherwise makes the same eager entry snapshot.
    const bool has_trails = collect_match_trails(point, cursor, continuous);
    if (!has_trails) {
        return;
    }
    // A look follows the whole round. Use the same timeline frontier
    // for every order in the snapshot, including orders just accepted.
    native_order::EvaluationContext evaluation;
    evaluation.cursor = cursor;
    evaluation.cursor.point.ordinal = next_timeline_ordinal_;
    evaluation.driver_class = classify_driver(point, continuous);
    evaluation.existing_matching_bit = point.matching;
    // The book as it stood on entry, in the consumer's scratch: match_path is
    // the only caller, and nothing below reaches either function again.
    const auto& handles = requests_.instance_->windows->trails;
    // The collector reuses this buffer's capacity without decoding spilled
    // dormant rows. Active rows retain priority order and every active trail
    // is included, so the mutation loop below is the eager loop.
    for (std::size_t index = 0; index < handles.size(); ++index) {
        const auto handle = handles[index];
        if (failed()) return;
        // Held: the cohort side read below may read other spilled rows.
        const auto held = requests_.hold_live(handle);
        const auto* live = held.get();
        if (!live) continue;
        evaluation.cohort_side = scratch_cohort_side(engine, *live);
        if (std::holds_alternative<native_order::CohortClose>(live->authority)
            && !evaluation.cohort_side) {
            continue;
        }
        if (!requests_.evaluation_eligible(*live, evaluation)) continue;
        const auto* track = std::get_if<native_order::TrailTrack>(&live->trigger_state);
        if (!track) continue;
        const bool buy = scratch_request_is_buy(engine, *live);
        if (!native_matching::trail_best_improves(track->best, price, buy)) continue;
        CoreStep step;
        try {
            const native_order::TriggerTransition extremum =
                native_order::ObserveTrailExtremum{evaluation.cursor, price};
            const native_order::ActivationGrid trigger_grid = activation_grid(requests_.instance_->prices);
            step = direct_mutation_
                ? core_step(requests_.apply_matched_trigger(
                      handle, extremum, evaluation, next_timeline_ordinal_, trigger_grid, false))
                : core_step(requests_.prepare_matched_trigger(
                      handle, extremum, evaluation, next_timeline_ordinal_, trigger_grid, false));
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                       NativeFailureOperation::Settlement, cursor.point.ordinal});
            render_exception(engine, e);
            return;
        }
        if (const auto* err = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *err, NativeFailureOperation::Settlement);
            return;
        }
        if (std::holds_alternative<native_order::NoChange>(step)) continue;
        if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                         cursor.point.ordinal)) {
            return;
        }
    }
}

// Only the last smaller return is transit. A confirmed bar without
// smaller bars reaches the chart quote on its own return.
static bool closing_stretch(const NativeDecisionContext& context,
                            const NativeCoordinate& at) noexcept {
    return context.is_terminal_sub_bar && at.provenance == NativePriceProvenance::ModeledOHLCClose;
}

// The closing calculation owns the final leg and its reply.
static bool chart_close(const NativeDecisionContext& context, const NativeCoordinate& at) noexcept {
    return at.provenance == NativePriceProvenance::Calculation
        || at.provenance == NativePriceProvenance::AfterCalculationClose
        || (context.is_terminal_sub_bar && at.path_phase == NativePathPhase::Close);
}

static bool closing_calculation(const NativeDecisionContext& context, const NativeCoordinate& at) noexcept {
    // Distribution samples carry their waypoint in the sample number.
    return chart_close(context, at) || (context.is_terminal_sub_bar && at.distribution_point == 4);
}

bool NativeExecutionConsumer::install_turn_step(
        NativeStrategyHost& engine, CoreStep step, uint64_t ordinal) {
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return false;
    }
    return std::holds_alternative<native_order::NoChange>(step)
        || settle_step(engine, std::move(step), NativeFailureOperation::Settlement, ordinal);
}

bool NativeExecutionConsumer::evaluate_turn(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        native_order::EvaluationContext& eval, const NativeOrderLink::Delivery* delivery) {
    const auto row = requests_.hold_live(handle);
    if (!row) return false;
    eval.cohort_side = cohort_side(engine, *row);
    const auto& at = eval.cursor.point;
    const bool grant = open_activation_granted(handle, at);
    if (!requests_.eligibility_facts(*row, eval, grant).ready_to_match) return false;
    if (std::holds_alternative<native_order::CohortClose>(row->authority) && !eval.cohort_side) return false;
    // A priced close keeps its collected side. If those lots are gone,
    // end it before binding. A market close takes what is held at its turn.
    if (delivery && delivery->incarnation == handle.incarnation
        && !std::holds_alternative<native_order::Market>(row->request().trigger)
        && native_matching::closes_only(row->request().intent)
        && (engine.position_side_ == PositionSide::FLAT
            || (delivery->fill.side == order_machine::Side::Buy)
                != (engine.position_side_ == PositionSide::SHORT))) {
        orders_->cancel(handle.incarnation);
        finish_without_fill(engine, handle, eval, std::nullopt);
        return false;
    }
    const auto target = read_target(engine, row.get());
    if (!install_turn_step(engine, direct_mutation_
            ? core_step(requests_.apply_evaluation(handle, eval, target, next_timeline_ordinal_, grant))
            : core_step(requests_.prepare_evaluation(handle, eval, target, next_timeline_ordinal_, grant)),
            at.ordinal)) return false;
    if (requests_.find_live(handle)) return true;
    // An empty turn ends the parent and its waiting children together.
    terminal_from_history(engine, handle, NativeFailureOperation::Settlement);
    return false;
}

auto NativeExecutionConsumer::receive_turn(
        NativeStrategyHost& engine, const NativeDriverPoint& point, double from, bool continuous,
        BeforeApplied before) {
    return [this, &engine, &point, from, continuous, before = std::move(before)](
            NativeOrderLink::Activations& activations,
            const NativeOrderLink::Delivery* row, const NativeOrderLink::Take& take,
            const order_machine::Machine::Preferred& first, std::size_t) {
        if (!row) {
            deliver_turn(engine, point, from, continuous, activations, nullptr, {});
            return;
        }
        const auto start = notification_count();
        const native_order::RequestHandle handle{requests_.identity(), row->incarnation};
        const auto live = requests_.hold_live(handle);
        if (live && (native_matching::closes_only(live->request().intent)
                     || NativeOrderLink::needs_terms(*live)
                     || (!row->fill.steps && !orders_->bookable(*live)))) {
            deliver_turn(engine, point, from, continuous, activations, row, take);
        } else if (row->fill.margin && row->fill.steps) {
            finish_script_hash();
            // Use the booking price for each lot the account takes here.
            const double price = turn_price(row->fill, requests_.instance_->prices.tick,
                                            spec_ptr()->slippage_ticks);
            auto fill = take(row->fill.steps, price, first,
                             row->fill.terms.highest, {});
            // Tag any opening with the same incarnation the account is about to submit.
            fill.terms.key = std::to_string(engine.next_order_incarnation_);
            const auto booked = orders_->delivery(std::move(fill), row->at);
            deliver_turn(engine, point, from, continuous, activations, &booked, {});
        } else if (live && row->fill.steps) {
            const auto proposed = orders_->allocation(*row, first);
            // The working record can have recovered its ceiling since placement.
            const auto working = live->opening_price_limit();
            const auto limit = working ? working : row->fill.terms.highest;
            const auto settle = [&](auto units, auto price, const auto&, auto, const auto& exits) {
                return take(units, price, first, limit, exits);
            };
            const auto allowed = [&](auto units, auto price, auto) { return take.can_fill(units, price, limit); };
            deliver_turn(engine, point, from, continuous, activations, &proposed,
                         {std::cref(settle), std::cref(allowed)});
        } else {
            deliver_turn(engine, point, from, continuous, activations, nullptr, {});
        }
        // Removing a terminal order's other claims can start a waiting trail.
        if (!failed() && row->incarnation && !requests_.find_live(handle)
            && !orders_->state().cover.empty()) orders_->cancel(row->incarnation);
        if (!failed() && !activations.empty())
            deliver_turn(engine, point, from, continuous, activations, nullptr, {});
        // The next turn needs its allowances and any newly working legs.
        // The host's reply waits for the whole round and the account look.
        finish_turn(engine, start, before);
        if (failed()) {
            // The run boundary renders this exception again. Carry the
            // original diagnostic along with its code and arguments. A
            // recorded text can be empty, so ask for the record itself.
            const bool recorded = failure_value_of(engine).code != RunFailureCode::none;
            throw coded<std::runtime_error>(recorded_cause(engine),
                recorded ? engine.last_error() : "native order turn failed");
        }
    };
}

void NativeExecutionConsumer::collect_waiting_margin(
        NativeStrategyHost& engine, const NativeDriverPoint& point) {
    orders_->rate(decision_rate(fx_time(point.coordinate)));
    const auto receive = receive_turn(engine, point, point.raw_price, false);
    orders_->margin_call(point.raw_price, std::cref(receive));
}

void NativeExecutionConsumer::trade_waiting_margin(
        NativeStrategyHost& engine, const NativeDriverPoint& point, FillReceipt* last) {
    if (failed() || !orders_ || !orders_->waiting()) return;
    const auto first = notification_count();
    collect_waiting_margin(engine, point);
    if (first < notification_count() && risk_limits()) look_at_point(point);
    notify_applied(engine, notification_count());
    if (!last && point.coordinate.path_phase != NativePathPhase::Close)
        drain_queued_notifications(engine, first);
    finish_fill_print(engine, last);
}

// The machine picked this turn. A fixed order has its proposed allocation;
// a request needing terms has only the quote. Only a margin call has traded.
void NativeExecutionConsumer::deliver_turn(NativeStrategyHost& engine, const NativeDriverPoint& point,
        double from, bool continuous, NativeOrderLink::Activations& activations,
        const NativeOrderLink::Delivery* delivery, const NativeOrderLink::Take& take,
        std::size_t first_activation) {
    using namespace native_order;
    const auto& at = point.coordinate;
    const auto cursor = [&](double price) {
        if (!continuous) return make_cursor(point, 0.0);
        // Measure the crossing on the same ladder the machine walked.
        const native_matching::GridThreshold grid{requests_.instance_->prices};
        const double start = grid.position(from);
        const double end = grid.position(point.raw_price);
        const double t = start == end ? 1.0 : (grid.position(price) - start) / (end - start);
        return make_cursor(point, std::clamp(t, 0.0, 1.0));
    };
    const auto context = [&](const RequestHandle& handle, double price) {
        EvaluationContext eval;
        eval.cursor = cursor(price);
        eval.driver_class = classify_driver(point, continuous);
        eval.existing_matching_bit = true;
        const auto* live = requests_.find_live(handle);
        eval.pre_open_birth_eligible = (!continuous && pre_open_birth_eligible(handle, point))
            || (continuous && live && live->birth().acceptance_ordinal > at.ordinal);
        return eval;
    };
    // A child can await its parent's receipt, or a callback's order can
    // await its first eligible point. Keep those activations in encounter
    // order: the machine reports the start only once.
    const auto activate = [&] {
        std::size_t kept = first_activation;
        for (auto i = first_activation; i < activations.size(); ++i) {
            const auto activation = activations[i];
            const RequestHandle handle{requests_.identity(), activation.incarnation};
            // A live leg reports the print, even when the machine met
            // a trail start between prints. Historical crossings stand alone.
            const auto price = at.provenance == NativePriceProvenance::ObservedPrint
                ? point.raw_price : activation.at;
            auto eval = context(handle, price);
            // A start belongs to the side that met the price. Don't bind a
            // close to a book that has turned since: its order takes the
            // new side first, or the book turns back.
            const bool buy = activation.side == order_machine::Side::Buy;
            const auto* waiting = requests_.find_live(handle);
            if (waiting && std::holds_alternative<UnboundBookClose>(waiting->authority)
                && engine.position_side_ != PositionSide::FLAT
                && buy != (engine.position_side_ == PositionSide::SHORT)) {
                activations.set(kept++, activation);
                continue;
            }
            if (!evaluate_turn(engine, handle, eval, delivery)) {
                if (failed()) return false;
                if (requests_.find_live(handle)) activations.set(kept++, activation);
                continue;
            }
            const auto row = requests_.hold_live(handle);
            // The close now covers other lots. They start it themselves.
            if (buy != request_is_buy(engine, *row)) continue;
            const auto level = level_for(*row, buy, requests_.instance_->prices);
            TriggerTransition transition = activation.kind == order_machine::Price::Trail
                ? TriggerTransition{BeginTrailTracking{eval.cursor, price}}
                : TriggerTransition{ActivateStopLimit{eval.cursor, price}};
            if (!install_turn_step(engine, trigger_step(handle, transition, eval,
                    open_activation_granted(handle, at), level), at.ordinal))
                return false;
        }
        activations.resize(kept);
        return true;
    };
    if (failed() || !activate() || !delivery) return;
    {
        const auto& row = *delivery;
        const auto& fill = row.fill;
        RequestHandle handle{requests_.identity(), row.incarnation};
        if (row.call) {
            if (fill.refused) return;
            // The collected order keeps its side and size even if an older
            // order has already spent some or all of the opposite position.
            const double units = row.call->units;
            Request request{Transact{fill.side == order_machine::Side::Buy ? units : -units},
                            row.call->id, order_machine::margin_call_comment};
            if (fill.opened) request.call_ordinal = fill.place;
            if (!submit_account_order(engine, request, at, handle, RequestOrigin::KernelLiquidation))
                throw std::logic_error("margin order receipt refused");
            grant_delivery(engine, handle, at);
        }
        auto eval = context(handle, row.at);
        // An account order can have been made at this very halt.
        const auto* order = requests_.find_live(handle);
        if (order && order->definition->origin != RequestOrigin::Host) {
            eval.pre_open_birth_eligible = true;
            eval.cursor.point.ordinal = take_ordinal(engine);
        }
        if (!evaluate_turn(engine, handle, eval, delivery)) return;
        const auto live = requests_.hold_live(handle);
        const auto& state = live->trigger_state;
        if (std::holds_alternative<StopIdle>(state) || std::holds_alternative<TrailTrack>(state)) {
            // The collected stop belongs to this lot. Its trail may have
            // moved at this very print, before the journal's end-of-leg look.
            // Even at the endpoint a continuous crossing reaches a tick,
            // while the cursor above still identifies the chart print.
            const double reached = continuous ? fill.raw_price : row.at;
            TriggerTransition transition = std::holds_alternative<TrailTrack>(state)
                ? TriggerTransition{ActivateTrail{eval.cursor, reached}}
                : TriggerTransition{ActivateStop{eval.cursor, reached}};
            if (!install_turn_step(engine, trigger_step(handle, transition, eval,
                    open_activation_granted(handle, at), fill.price_order.level), at.ordinal))
                return;
        }
        // A crossing quotes the working level itself. An order placed
        // after that crossing can only take the next point's price.
        const auto kind = continuous && fill.price_order.kind != order_machine::Price::Market
                && fill.raw_price == fill.price_order.level
            ? NativeCandidatePriceKind::TriggerLevel : NativeCandidatePriceKind::PointPrice;
        // The raw price is the print as it came in. Only a crossing inside
        // a leg, which has no print of its own, reports the machine's
        // price before slippage.
        const double raw = kind == NativeCandidatePriceKind::TriggerLevel ? fill.raw_price : row.at;
        const auto* limit = std::get_if<Limit>(&live->request().trigger);
        // A completed turn already carries its booking price.
        const double quote = take
            ? turn_price(fill, requests_.instance_->prices.tick, spec_ptr()->slippage_ticks, limit)
            : fill.price;
        const auto anchor = execution_anchor(eval.cursor, quote, callback_context_);
        consuming_request_ = true;
        consume_matched_request(engine, handle, eval, raw, quote, anchor, kind,
                                NativeCurrentPriceRule::AsPresented, false, &row, take);
        consuming_request_ = false;
    }
}

void NativeExecutionConsumer::match_point(NativeStrategyHost& engine, const NativeDriverPoint& point) {
    match_discrete(engine, point, point.coordinate.path_phase == NativePathPhase::Open);
}

bool NativeExecutionConsumer::match_discrete(
        NativeStrategyHost& engine, const NativeDriverPoint& point, bool opening) {
    const auto first = notification_head_;
    const auto print_start = match_path(engine, point, opening, point.raw_price);
    if (pre_open_birth_point_ordinal_ == point.coordinate.ordinal) {
        pre_open_birth_point_ordinal_ = 0;
        pre_open_birth_time_ms_ = 0;
        requests_.instance_->windows->pre_open.clear();
        pre_open_births_.clear();
    }
    // The open activation grants end with the match of the Open they were
    // recorded for, exactly as the pre-open births above do.
    if (activation_birth_point_ordinal_ == point.coordinate.ordinal) {
        activation_birth_point_ordinal_ = 0;
        activation_birth_time_ms_ = 0;
        requests_.instance_->windows->activation.clear();
        activation_births_.clear();
    }
    // A delivered print gets its account look after the fills, including
    // a fill that just found a shortage. Age matters only at collection.
    if (opening && risk_limits() && !failed()
        && risk_.has_day && !risk_.day_open_equity)
        risk_.day_open_equity = engine.marked_equity(point.raw_price);
    look_at_point(point);
    if (!applied_notifications_.empty() && !failed()) {
        // The final lower leg can end in a jump to the chart's own close.
        if (first < print_start) {
            finish_leg(engine, point, print_start);
        } else {
            notify_applied(engine, notification_count());
            if (!closing_calculation(callback_context_, point.coordinate))
                drain_queued_notifications(engine, first);
            finish_fill_print(engine);
        }
    }
    return !failed();
}

bool NativeExecutionConsumer::pre_open_birth_eligible(
        const native_order::RequestHandle& handle, const NativeDriverPoint& point) const noexcept {
    if (pre_open_birth_point_ordinal_ != point.coordinate.ordinal
        || pre_open_birth_time_ms_ != point.coordinate.effective_time_ms
        || (point.coordinate.path_phase != NativePathPhase::Open
            && point.coordinate.provenance != NativePriceProvenance::ObservedPrint)) {
        return false;
    }
    try {
        return requests_.instance_->windows->pre_open.contains(pre_open_births_, handle);
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
        return false;
    }
}

void NativeExecutionConsumer::record_pre_open_birth(
        const native_order::Request& request, const native_order::RequestHandle& handle) {
    if (callback_phase_ != CallbackPhase::PreOpen || !current_frame_
        || !std::holds_alternative<native_order::Market>(request.trigger)) {
        return;
    }
    const auto& coordinate = current_frame_->point.decision.coordinate;
    if (coordinate.path_phase != NativePathPhase::Open
        && coordinate.provenance != NativePriceProvenance::ObservedPrint) return;
    grant_opening(coordinate, handle);
}

void NativeExecutionConsumer::grant_opening(
        const NativeCoordinate& coordinate, const native_order::RequestHandle& handle) {
    pre_open_birth_point_ordinal_ = coordinate.ordinal;
    pre_open_birth_time_ms_ = coordinate.effective_time_ms;
    auto& prefix = requests_.instance_->windows->pre_open;
    if (!prefix.contains(pre_open_births_, handle)) {
        prefix.prepare(pre_open_births_, requests_.instance_->policy.order_cache_bytes);
        pre_open_births_.push_back(handle);
        requests_.instance_->peaks.pre_open.observe(pre_open_births_.size(), sizeof(handle));
    }
}

bool NativeExecutionConsumer::begin_open_activation(NativeStrategyHost& engine) {
    // Every refusal is made before anything is written; the caller owns the
    // typed failure. `current_point` is non-null exactly for a running
    // consumer inside a callback with a frame, and the engine must be the one
    // this run began on. Nothing here reaches the host.
    const auto* point = current_point();
    // One scope per Open: the first begin at this point set the marker, even when
    // no command followed, and end_open_activation leaves it, so a second begin
    // at the same Open is refused here -- before anything is written -- and the
    // first scope's grants stay for the match of this Open, which clears the
    // marker with them (match_discrete; begin_ready resets both for a new run).
    // A later Open has another ordinal and begins normally.
    if (open_activation_scope_ || point == nullptr || &engine != downcast_host_
        || callback_phase_ != CallbackPhase::PreOpen
        || point->decision.coordinate.path_phase != NativePathPhase::Open
        || activation_birth_point_ordinal_ == point->decision.coordinate.ordinal) {
        return false;
    }
    // The grants of any earlier scope end here; the point is the one the open
    // match will present, so the helper can match it exactly.
    requests_.instance_->windows->activation.clear();
    activation_births_.clear();
    activation_birth_point_ordinal_ = point->decision.coordinate.ordinal;
    activation_birth_time_ms_ = point->decision.coordinate.effective_time_ms;
    open_activation_scope_ = true;
    return true;
}

void NativeExecutionConsumer::end_open_activation() noexcept {
    // The capture scope alone. The grants it recorded stay for the Open match
    // that follows (match_discrete clears them at its end).
    open_activation_scope_ = false;
}

bool NativeExecutionConsumer::open_activation_granted(
        const native_order::RequestHandle& handle, const NativeCoordinate& at) const noexcept {
    if (activation_birth_point_ordinal_ != at.ordinal
        || activation_birth_time_ms_ != at.effective_time_ms) {
        return false;
    }
    try {
        return requests_.instance_->windows->activation.contains(activation_births_, handle);
    } catch (...) {
        requests_.carry_live_read_failure(std::current_exception());
        return false;
    }
}

void NativeExecutionConsumer::record_activation_birth(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle) {
    if (!open_activation_scope_) return;
    try {
        auto& prefix = requests_.instance_->windows->activation;
        if (prefix.contains(activation_births_, handle)) return;
        prefix.prepare(activation_births_, requests_.instance_->policy.order_cache_bytes);
        activation_births_.push_back(handle);
        requests_.instance_->peaks.activation.observe(activation_births_.size(), sizeof(handle));
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
}

void NativeExecutionConsumer::grant_delivery(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const NativeCoordinate& at) {
    if (activation_birth_point_ordinal_ != at.ordinal
        || activation_birth_time_ms_ != at.effective_time_ms) {
        requests_.instance_->windows->activation.clear();
        activation_births_.clear();
        activation_birth_point_ordinal_ = at.ordinal;
        activation_birth_time_ms_ = at.effective_time_ms;
    }
    try {
        auto& prefix = requests_.instance_->windows->activation;
        if (prefix.contains(activation_births_, handle)) return;
        prefix.prepare(activation_births_, requests_.instance_->policy.order_cache_bytes);
        activation_births_.push_back(handle);
        requests_.instance_->peaks.activation.observe(activation_births_.size(), sizeof(handle));
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                   NativeFailureOperation::Settlement});
        render_exception(engine, e);
    }
}

void NativeExecutionConsumer::revoke_activation_birth(const native_order::RequestHandle& handle) {
    detail::NativeHandles grants(requests_.instance_->policy.order_cache_bytes,
        requests_.instance_->windows->activation, activation_births_);
    grants.erase_if([&](const auto& row) { return row == handle; });
}

NativeExecutionConsumer::FillReceipt NativeExecutionConsumer::match_segment(
        NativeStrategyHost& engine, const NativeDriverPoint& dest, double from_price, ReplyRange reply) {
    FillReceipt last;
    const auto at_destination = match_path(engine, dest, std::nullopt, from_price, reply, &last);
    if (failed()) return last;
    note_partial_point(dest.coordinate.open_ms, dest.raw_price, 0.0);
    if (closing_stretch(callback_context_, dest.coordinate)) {
        // The last smaller return is transit. The chart's own quote owns the look.
        if (at_destination < notification_count()) end_crossing(engine);
        return last;
    }
    look_at_point(dest);
    finish_leg(engine, dest, at_destination, &last);
    return last;
}

std::vector<native_order::OpeningObservation> NativeExecutionConsumer::read_openings(
        const NativeStrategyHost& engine, const std::vector<native_order::RequestHandle>& handles,
        int64_t cycle) const {
    std::vector<native_order::OpeningObservation> out;
    read_openings_into(engine, handles, cycle, out);
    return out;
}

// read_openings, written over `out` so a caller that keeps it reuses its
// capacity. The rows are ordered by incarnation, ties in handle order: a
// stable sort, whose result is unique. A short list is sorted by stable
// insertion instead of std::stable_sort, whose libstdc++ spelling allocates
// a merge buffer on every call; a long one keeps std::stable_sort.
void NativeExecutionConsumer::read_openings_into(
        const NativeStrategyHost& engine, const std::vector<native_order::RequestHandle>& handles,
        int64_t cycle, std::vector<native_order::OpeningObservation>& out,
        const native_order::OpeningReadback* frozen) const {
    out.clear();
    if (frozen) {
        const auto count = frozen->count();
        if (count > out.max_size()) throw std::length_error("native opening observations too large");
        out.reserve(static_cast<std::size_t>(count));
        // The freeze already sorted the handles. Keep one owned observation
        // per member so prepare and the post-settlement refresh see the same set.
        for (std::uint64_t i = 0; i != count; ++i) {
            native_order::OpeningObservation row;
            row.queried_opening = frozen_opening_at(*frozen, i);
            row.queried_cycle = cycle;
            out.push_back(std::move(row));
        }
        refresh_openings(engine, out);
        return;
    }
    out.reserve(handles.size());
    for (const auto& handle : handles) {
        native_order::OpeningObservation row;
        row.queried_opening = handle;
        row.queried_cycle = cycle;
        out.push_back(std::move(row));
    }
    const auto by_incarnation = [](const native_order::OpeningObservation& a,
                                   const native_order::OpeningObservation& b) {
        return a.queried_opening.incarnation < b.queried_opening.incarnation;
    };
    constexpr std::size_t kInsertionSortRows = 32;
    if (out.size() <= kInsertionSortRows) {
        for (std::size_t i = 1; i < out.size(); ++i) {
            if (!by_incarnation(out[i], out[i - 1])) continue;
            native_order::OpeningObservation row = std::move(out[i]);
            std::size_t j = i;
            for (; j > 0 && by_incarnation(row, out[j - 1]); --j) out[j] = std::move(out[j - 1]);
            out[j] = std::move(row);
        }
    } else {
        std::stable_sort(out.begin(), out.end(), by_incarnation);
    }
    refresh_openings(engine, out);
}

void NativeExecutionConsumer::refresh_openings(const NativeStrategyHost& engine,
        std::vector<native_order::OpeningObservation>& openings) const noexcept {
    PF_COHORT_WORK(Refresh); const auto position = read_position(engine);
    for (auto& row : openings) {
        row.current_position = position;
        row.has_live_matching_lot = false;
    }
    if (openings.empty() || engine.position_side_ == PositionSide::FLAT || engine.position_cycle_seq_ <= 0) return;
    for (const auto& lot : engine.pyramid_entries_) { PF_COHORT_WORK(RefreshLot);
        auto it = std::lower_bound(openings.begin(), openings.end(), lot.entry_incarnation,
            [](const auto& row, uint64_t incarnation) {
                return row.queried_opening.incarnation < incarnation;
            });
        for (; it != openings.end()
               && it->queried_opening.incarnation == lot.entry_incarnation; ++it) {
            if (it->queried_opening.run == requests_.identity()
                && it->queried_cycle == engine.position_cycle_seq_)
                it->has_live_matching_lot = true;
        }
    }
}

NativePhysicalPosition NativeExecutionConsumer::position(const BacktestEngine& engine) const {
    if (engine.pyramid_entries_.size() < 2) return position_from_totals(engine, 0, {});
    const auto read = [&](const order_action::SizeStep& unit) -> std::optional<NativePhysicalPosition> {
        const auto* spec = unit ? nullptr : spec_ptr();
        order_action::BookSteps fallback{spec ? spec->quantity_grid.value_or(0.0) : 0.0};
        detail::LotTotals::Balance balance;
        order_machine::EntryValue entries;
        order_action::count_work(&order_action::TradeWork::listed, engine.pyramid_entries_.size());
        for (const auto& lot : engine.pyramid_entries_) {
            if (!balance.try_add(lot.qty, unit).steps) return std::nullopt;
            entries.add(lot.price, lot.qty);
            if (!unit) fallback.add(lot.qty);
        }
        return position_from_totals(engine, balance.units(unit, fallback), entries);
    };
    const auto unit = orders_ ? orders_->book_unit() : order_action::SizeStep{};
    if (auto held = read(unit)) return *held;
    // A host can settle on a coarser grid than the matcher. Recount the
    // entire position in that unit without changing the working book.
    const auto* spec = spec_ptr();
    if (spec && spec->quantity_grid && *spec->quantity_grid > unit) {
        if (auto held = read(*spec->quantity_grid)) return *held;
    }
    throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                     "position exceeds the whole step count");
}

void NativeExecutionConsumer::update_lot_totals(
        const BacktestEngine& engine, detail::LotTotals totals) const {
    for (auto i = totals.count; i < engine.pyramid_entries_.size(); ++i) {
        const auto& lot = engine.pyramid_entries_[i];
        totals.add(lot, engine.accounting_price(lot.price), orders_->book_unit());
        totals.lots += detail::BookLinks::mark(lot.entry_incarnation);
    }
    requests_.instance_->windows->totals = totals;
}

detail::LotTotals NativeExecutionConsumer::lot_totals(const BacktestEngine& engine) const {
    // A host can edit any lot through a retained reference without touching
    // the installed position. Start each observation in physical lot order.
    update_lot_totals(engine, detail::LotTotals(requests_.instance_->quantity_step));
    return requests_.instance_->windows->totals;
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
    out.allowance = live.allowance;
    out.is_buy = request_is_buy(engine, live);
    out.price_kind = price_kind;
    out.shared_cursor_collision = shared_cursor_collision;
    out.raw_price = raw_price;
    out.default_resolved_price = default_resolved_price;
    out.price_rule = price_rule;
    out.quote_kind = evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution
        && current_frame_ ? current_frame_->point.quote_kind
        : NativeCurrentQuoteKind::MarketDecision;
    out.fx_effective_time_ms = fx_time(evaluation.cursor.point);
    out.active_fx = decision_rate(out.fx_effective_time_ms);
    if (const auto* pending = std::get_if<native_order::PendingDeferred>(&live.pending)) {
        out.pending_group_deduction = pending->total;
    }

    const double step = requests_.instance_->quantity_step;
    const auto totals = lot_totals(engine);
    books.position = totals.steps;
    const auto& unit = orders_->book_unit();
    const double roster_units = totals.balance.units(unit);
    if (!std::isfinite(roster_units))
        throw std::logic_error("native terms roster units are not finite");
    out.position = position_from_totals(engine, roster_units, totals.prices);
    const bool opposite = (out.is_buy && engine.position_side_ == PositionSide::SHORT)
        || (!out.is_buy && engine.position_side_ == PositionSide::LONG);
    out.opposite_book_units = opposite ? roster_units : 0.0;

    books.scope = {step};
    detail::LotTotals::Balance exposure;
    const auto include = [&](double qty) {
        exposure.add(qty, unit);
        books.scope.add(qty);
    };
    const auto target = read_target(engine, &live);
    if (const auto* opening = std::get_if<native_order::OpeningClose>(&live.authority)) {
        const execution::OpeningExposure scope{opening->opening.incarnation, opening->cycle};
        out.scope = scope;
        for (const auto& lot : engine.pyramid_entries_) {
            if (lot.entry_incarnation == opening->opening.incarnation) {
                include(lot.qty);
            }
        }
    } else if (const auto* openings = std::get_if<native_order::OpeningsClose>(&live.authority)) {
        auto& scope = out.scope.emplace<native_order::SelectedExposure>();
        scope.cycle = openings->cycle;
        for (std::uint64_t i = 0; i < native_order::opening_observation_count(target); ++i) {
            const auto row = target_row(target, i);
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        for (const auto& lot : engine.pyramid_entries_) {
            if (std::find(scope.incarnations.begin(), scope.incarnations.end(),
                          lot.entry_incarnation) != scope.incarnations.end()) {
                include(lot.qty);
            }
        }
    } else if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        auto& scope = out.scope.emplace<native_order::SelectedExposure>();
        if (const auto* position = std::get_if<native_order::PositionNonflat>(
                &target.current_position)) {
            scope.cycle = position->cycle;
        }
        for (std::uint64_t i = 0; i < native_order::opening_observation_count(target); ++i) {
            const auto row = target_row(target, i);
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        for (const auto& lot : engine.pyramid_entries_) {
            if (std::find(scope.incarnations.begin(), scope.incarnations.end(),
                          lot.entry_incarnation) != scope.incarnations.end()) {
                include(lot.qty);
            }
        }
    } else {
        out.scope = execution::Book{};
        exposure = totals.balance;
        books.scope = books.position;
    }
    out.scope_exposure_units = exposure.units(unit);

    out.trigger_level = level_for(live, out.is_buy, requests_.instance_->prices);
    if (!out.trigger_level && !std::holds_alternative<native_order::MarketReady>(live.trigger_state))
        throw std::logic_error("native nonfillable state reached terms coordinator");
    return out;
}

native_order::ExecutionPlan NativeExecutionConsumer::plan_from_terms(
        native_order::HostSizedKind kind, std::optional<native_order::Side> side,
        native_order::OpeningShape shape, double after,
        double opposite_book_units) {
    if (kind == native_order::HostSizedKind::Close) {
        return order_action::Reduce{after};
    }
    if (!side) throw std::logic_error("native host-sized opening has no side");
    const double signed_after = *side == native_order::Side::Long ? after : -after;
    switch (shape) {
    case native_order::OpeningShape::Transact:
        return order_action::Transact{signed_after};
    case native_order::OpeningShape::ReverseTo:
        return execution::ReverseTo{signed_after};
    case native_order::OpeningShape::CloseOpposite:
        if (after == opposite_book_units) return execution::Flatten{};
        return order_action::Reduce{after};
    }
    throw std::logic_error("native host-sized opening shape is unknown");
}

// Preview and commit use the same cuts in machine order. In particular a
// book exit can spend a younger lot if an older claim reserved the first.
NativeExecutionConsumer::FillStage NativeExecutionConsumer::stage_cuts(
        const NativeStrategyHost& host, const NativeOrderLink::Delivery& row,
        const native_order::ExecutionPlan& plan, double fx) const {
    const auto& trade = row.fill;
    FillStage stage;
    stage.fx = fx;
    stage.was_long = host.position_side_ == PositionSide::LONG;
    stage.incoming = trade.side == order_machine::Side::Buy ? PositionSide::LONG : PositionSide::SHORT;
    stage.opening = orders_->units(trade.opened);
    stage.closed = orders_->units(trade.steps - trade.opened);
    stage.closes = stage.closed != 0;
    const auto& lots = host.pyramid_entries_;
    // Both inspection and settlement use this candidate's terms snapshot.
    stage.prefix = row.taken.empty() ? requests_.instance_->windows->totals
                                     : detail::LotTotals(requests_.instance_->quantity_step);
    const auto staged = lots.size() - stage.prefix.count;
    stage.prepare(host, staged, row.taken.size());
    std::size_t first_empty = staged;
    for (auto i = stage.prefix.count; i < lots.size(); ++i) {
        if (lots[i].qty == 0) first_empty = std::min(first_empty, i);
        stage.survivors.push_back(detail::StagedLot::capture(i, lots[i]));
    }
    double extra = 0.0;
    for (const auto& cut : row.taken) {
        const auto booked = trade.taken[stage.closing_indices.size()];
        const auto index = booked.index;
        if (index >= lots.size() || lots[index].entry_incarnation != cut.incarnation) {
            stage.status = execution::Status::InvalidBook;
            return stage;
        }
        auto& lot = stage.survivors[index];
        const double counted = orders_->units(cut.steps);
        // A whole lot takes its last fraction with it. Add only that
        // fraction to the fill's count times the book unit.
        double quantity = counted;
        if (quantity != lot.qty
            && order_machine::whole_step_size(lot.qty, orders_->book_unit()).steps == cut.steps)
            quantity = lot.qty;
        extra += quantity - counted;
        stage.closing_indices.push_back(index);
        stage.closing_quantities.push_back(quantity);
        const double rest = orders_->units(std::abs(booked.remaining));
        lot.price = booked.opened_at;
        lot.reduce(rest);
        if (rest == 0) first_empty = std::min(first_empty, lot.index);
    }
    stage.closed += extra;
    // The rows record the whole lots taken at a nearby boundary. The
    // order pays for its requested quantity at the host's resolution.
    if (host.native_quantity_tolerance_ > 0 && !requests_.instance_->quantity_step
        && stage.closes && !stage.opening) {
        const auto* cut = std::get_if<order_action::Reduce>(&plan);
        const auto* flow = std::get_if<order_action::Transact>(&plan);
        const double asked = cut ? cut->units : flow ? std::abs(flow->signed_units) : stage.closed;
        if (std::abs(asked - stage.closed) <= host.native_quantity_tolerance_) stage.closed = asked;
    }
    auto& kept = stage.survivors;
    // Only lots after the first empty slot can move.
    std::size_t remaining = first_empty;
    for (std::size_t i = first_empty; i < kept.size(); ++i)
        if (kept[i].qty != 0) kept[remaining++] = kept[i];
    kept.resize(remaining);
    stage.status = execution::Status::Applied;
    return stage;
}

void NativeExecutionConsumer::mark_fill(FillStage& stage, const NativeStrategyHost& host,
        const NativeOrderLink::Delivery& row, const native_order::ExecutionPlan& plan,
        const execution::Fill& fill) const {
    const auto* flow = std::get_if<order_action::Transact>(&plan);
    const double units = flow ? std::abs(flow->signed_units)
        : row.fill.opened ? orders_->units(row.fill.steps) : stage.closed;
    stage.ticket = order_action::commission_basis(host.execution_ticket(fill, units, stage.fx), units);
    auto balance = stage.prefix.balance;
    const auto& unit = orders_->book_unit();
    for (const auto& lot : stage.survivors) balance.add(lot.qty, unit);
    if (stage.opening) balance.add(stage.opening, unit);
    stage.after_qty = balance.units(unit);
    stage.after_price = order_machine::booked_average(stage.prefix.prices, stage.after_qty,
        stage.survivors.size(), [&](std::size_t i) {
            const auto& lot = stage.survivors[i];
            return std::pair{lot.price, lot.qty};
        }, fill.price, stage.opening);
    stage.phase = NativeStrategyHost::NativeSettlementStage::Phase::Ready;
}

NativeExecutionConsumer::FillStage NativeExecutionConsumer::stage_fill(
        const NativeStrategyHost& host, const NativeOrderLink::Delivery& row,
        const native_order::ExecutionPlan& plan, const execution::Fill& fill, double fx) const {
    auto stage = stage_cuts(host, row, plan, fx);
    if (stage.status != execution::Status::Applied) return stage;
    mark_fill(stage, host, row, plan, fill);
    return stage;
}

NativeExecutionConsumer::ResolvedCandidate NativeExecutionConsumer::inspect_candidate(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        FillStage& stage, std::optional<NativeOrderLink::Delivery>& quote, double resolved, double fx,
        const native_order::ExecutionPlan* plan_override,
        const NativeOrderLink::Delivery* delivery) const {
    ResolvedCandidate candidate;
    candidate.target = read_target(engine, &live);
    if (const auto* opening = std::get_if<native_order::OpeningClose>(&live.authority)) {
        if (opening->opening.run != requests_.identity())
            throw std::logic_error("native opening scope identity mismatch");
        candidate.scope = execution::OpeningExposure{opening->opening.incarnation, opening->cycle};
    } else if (const auto* openings = std::get_if<native_order::OpeningsClose>(&live.authority)) {
        native_order::SelectedExposure scope;
        scope.cycle = openings->cycle;
        const auto count = native_order::opening_observation_count(candidate.target);
        for (std::uint64_t i = 0; i < count; ++i) {
            const auto row = target_row(candidate.target, i);
            if (row.queried_opening.run != requests_.identity())
                throw std::logic_error("native selected scope identity mismatch");
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        candidate.scope = std::move(scope);
    } else if (std::holds_alternative<native_order::CohortClose>(live.authority)) {
        const auto* position = std::get_if<native_order::PositionNonflat>(
            &candidate.target.current_position);
        if (!position) throw std::logic_error("native cohort selection is flat");
        native_order::SelectedExposure scope;
        scope.cycle = position->cycle;
        const auto count = native_order::opening_observation_count(candidate.target);
        for (std::uint64_t i = 0; i < count; ++i) {
            const auto row = target_row(candidate.target, i);
            if (row.queried_opening.run != requests_.identity()) {
                throw std::logic_error("native cohort scope identity mismatch");
            }
            if (row.has_live_matching_lot) scope.incarnations.push_back(row.queried_opening.incarnation);
        }
        if (scope.incarnations.empty()) throw std::logic_error("native cohort selection is empty");
        candidate.scope = requests_.cohort_fill_scope(std::move(scope));
    } else if (!std::holds_alternative<native_order::BookTransaction>(live.authority)
               && !std::holds_alternative<native_order::BookClose>(live.authority)
               && !std::holds_alternative<native_order::UnboundBookClose>(live.authority)) {
        throw std::logic_error("native unresolved execution authority");
    }
    if (plan_override) {
        candidate.physical = *plan_override;
    } else if (!std::holds_alternative<native_order::RemainingFlattenAll>(live.remaining)
        && !std::holds_alternative<native_order::Flatten>(live.request().intent)) {
        const auto* remaining = std::get_if<native_order::RemainingUnits>(&live.remaining);
        if (!remaining) throw std::logic_error("native unresolved execution quantity");
        const double qty = remaining->q;
        const auto* host = host_sized_intent(live);
        if (std::holds_alternative<native_order::Transact>(live.request().intent)
            || sized_intent(live) || (host && host->kind == native_order::HostSizedKind::Open)) {
            candidate.physical = order_action::Transact{request_is_buy(engine, live) ? qty : -qty};
        } else if (const auto* reverse = std::get_if<native_order::ReverseTo>(&live.request().intent))
            candidate.physical = execution::ReverseTo{reverse->signed_units};
        else
            candidate.physical = order_action::Reduce{qty};
    }
    // A resolved transaction always draws its slice from the working balance.
    if (auto* flow = std::get_if<native_order::Transact>(&candidate.physical)) {
        if (const auto* remaining = std::get_if<native_order::RemainingUnits>(&live.remaining))
            *flow = remaining->slice(std::abs(flow->signed_units), flow->signed_units > 0.0);
    }
    candidate.fill = execution::Fill{resolved, live.request().label, live.request().comment,
                                    live.handle().incarnation, std::nullopt,
                                    close_cause_for(*live.definition)};
    if (!delivery) {
        // Current executions and deferred turns have a plan but no cuts.
        // Keep the machine's answer through admission, never a rounded sum.
        // Sort only the private membership copy, never the reported scope.
        if (const auto* scope = std::get_if<native_order::SelectedExposure>(&candidate.scope)) {
            candidate.selected = scope->incarnations;
            std::sort(candidate.selected.begin(), candidate.selected.end());
        }
        const auto status = orders_->allocation(quote.emplace(), live, candidate.physical, candidate.selected,
            engine.pyramid_entries_, requests_.instance_->quantity_step, engine.native_quantity_tolerance_);
        if (status != execution::Status::Applied) {
            stage.fx = fx;
            stage.status = candidate.inspect.status = status;
            if (status == execution::Status::NoEffect) stage.phase = FillStage::Phase::NoEffect;
            return candidate;
        }
        stage = stage_cuts(engine, *quote, candidate.physical, fx);
        if (stage.status == execution::Status::Applied)
            engine.finish_native_settlement_stage(stage, candidate.fill);
        if (stage.status == execution::Status::Applied) {
            candidate.fill.commission_account = stage.ticket.amount;
            mark_fill(stage, engine, *quote, candidate.physical, candidate.fill);
        }
    } else {
        stage = stage_fill(engine, *delivery, candidate.physical, candidate.fill, fx);
        if (requests_.closes_by_lot(live)) {
            stage.ticket.amount = 0;
            for (const double quantity : stage.closing_quantities)
                stage.ticket.amount += engine.execution_ticket(candidate.fill, quantity, fx);
        }
    }
    candidate.inspect = stage.inspect(engine, candidate.fill);
    candidate.fill.commission_account = candidate.inspect.current_ticket;
    return candidate;
}

static std::optional<double> fraction_basis(const native_order::LiveRequest& live,
        const native_order::ScopeFraction& fraction, double exposure) {
    if (fraction.basis == native_order::ScopeBasis::AtAcceptance) return live.sizing_scope;
    return exposure;
}

std::optional<double> NativeExecutionConsumer::unclaimed_units(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        double exposure, double basis) const {
    // Size each plan on its own basis, then cap it in list order.
    // A repriced handle keeps its place here even when its price moves
    // to the back of the queue. Never retain references into the spill ring.
    const auto accepted = live.handle().incarnation;
    const native_order::Authority authority = live.authority;
    const auto position = read_position(engine);
    const auto& grid = spec_ptr()->quantity_grid;
    struct Claim {
        std::uint64_t place;
        double quantity;
        bool operator<(const Claim& other) const noexcept {
            return std::tie(place, quantity) < std::tie(other.place, other.quantity);
        }
        bool operator==(const Claim& other) const noexcept {
            return place == other.place && quantity == other.quantity;
        }
    };
    detail::NativeRows<Claim> plans(requests_.instance_->policy.match_cache_bytes,
        engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
        &requests_.instance_->peaks.claims);
    for (const auto& other : requests_.live()) {
        const auto place = other.handle().incarnation;
        if (place >= accepted) continue;
        if (!same_reduction_scope(authority, other.authority, position)) continue;
        if (const auto* units = std::get_if<native_order::RemainingUnits>(&other.remaining)) {
            plans.insert_sorted({place, units->q}, false);
        } else if (std::holds_alternative<native_order::RemainingFlattenAll>(other.remaining)) {
            plans.insert_sorted({place, exposure}, false);
        } else if (const auto* fraction = scope_fraction_intent(other)) {
            const auto scope = fraction_basis(other, *fraction, exposure);
            if (!scope) return std::nullopt;
            // Only a positive share reserves a step. A product rounded to
            // zero leaves the full balance available to later plans.
            const double share = *scope * fraction->fraction;
            if (share == 0.0) continue;
            const auto wish = fraction_units(share, exposure, grid);
            if (!wish) return std::nullopt;
            plans.insert_sorted({place, *wish}, false);
        }
    }
    for (std::size_t index = 0; index < plans.size(); ++index) {
        // Subtract the booked claim before sizing the next fraction. Only
        // the resulting order, not its basis, is cut to whole steps.
        // Count steps while both lie on the grid, so no step is lost to rounding.
        const auto balance = internal::balance_after(basis, plans[index].quantity, grid.value_or(0.0));
        if (!balance) return std::nullopt;
        basis = balance->left;
    }
    return basis;
}

// Follow the price straight to the order. A stop-limit arms first,
// then takes the better of the activation price and the working limit.
double NativeExecutionConsumer::sizing_point_price(
        const NativeRunSpec& spec, const native_order::Sized& sized,
        const native_order::Trigger& trigger, double decision_price) const noexcept {
    return opening_quote(requests_.instance_->prices, spec, sized.side == native_order::Side::Long,
                         trigger, decision_price);
}

static double opening_quote(const internal::PriceGrid& prices, const NativeRunSpec& spec,
                            bool buy, const native_order::Trigger& trigger, double decision_price) noexcept {
    const auto* stop = std::get_if<native_order::Stop>(&trigger);
    const auto* limit = std::get_if<native_order::Limit>(&trigger);
    const auto* pair = std::get_if<native_order::StopLimit>(&trigger);
    if (!stop && !limit && !pair)
        return market_price(decision_price, prices.tick, buy, spec.slippage_ticks);

    double mark = order_action::nearest_tick(decision_price, prices.tick, 0).mark;
    if (stop || pair) {
        const double level = prices.directional(stop ? stop->price : pair->stop, buy);
        mark = buy ? std::max(mark, level) : std::min(mark, level);
    }
    if (limit || pair) {
        const double level = prices.directional(limit ? limit->price : pair->limit, !buy);
        return buy ? std::min(mark, level) : std::max(mark, level);
    }
    return market_price(mark, prices.tick, buy, spec.slippage_ticks);
}

// A placement-time readback need not be sorted yet. The core checks the run,
// uniqueness and every member's liveness before it accepts this measurement.
// An unreadable member cannot establish a sizing or grid boundary.
static std::optional<bool> external_selects_lot(const native_order::OpeningReadback& openings,
                                                std::uint64_t incarnation) {
    const auto count = openings.count();
    for (std::uint64_t i = 0; i != count; ++i) {
        native_order::RequestHandle handle;
        if (openings.opening_at(i, handle) != detail::ScratchStatus::ok) return std::nullopt;
        if (handle.incarnation == incarnation) return true;
    }
    return false;
}

// The exposure a ScopeBasis::AtAcceptance fraction freezes. It mirrors the
// scope build_terms_facts measures at the candidate, derived from the owner
// the request declares because acceptance has not bound an authority yet.
std::optional<double> NativeExecutionConsumer::placement_scope_units(
        const NativeStrategyHost& engine, const native_order::Request& request) const {
    const auto& unit = orders_->book_unit();
    detail::LotTotals::Balance balance;
    if (const auto* bind = std::get_if<native_order::BindOpening>(&request.owner)) {
        for (const auto& lot : engine.pyramid_entries_) {
            if (lot.entry_incarnation == bind->opening.incarnation) balance.add(lot.qty, unit);
        }
    } else if (const auto* bind = std::get_if<native_order::BindOpenings>(&request.owner)) {
        if (bind->external_openings) {
            if (bind->cycle != engine.position_cycle_seq_) return 0.0;
            for (const auto& lot : engine.pyramid_entries_) {
                const auto selected = external_selects_lot(*bind->external_openings, lot.entry_incarnation);
                if (!selected) return std::nullopt;
                if (*selected) balance.add(lot.qty, unit);
            }
        } else if (bind->cycle == engine.position_cycle_seq_
                   && std::holds_alternative<native_order::PositionNonflat>(read_position(engine))) {
            for (const auto& lot : engine.pyramid_entries_) {
                const native_order::RequestHandle handle{requests_.identity(), lot.entry_incarnation};
                if (std::find(bind->openings.begin(), bind->openings.end(), handle)
                    != bind->openings.end()) balance.add(lot.qty, unit);
            }
        }
    } else if (const auto* bind = std::get_if<native_order::BindCohort>(&request.owner)) {
        const auto position = read_position(engine);
        const auto* nonflat = std::get_if<native_order::PositionNonflat>(&position);
        if (!nonflat) return 0.0;
        for (const auto& lot : engine.pyramid_entries_) {
            native_order::RequestHandle handle{requests_.identity(), lot.entry_incarnation};
            if (requests_.cohort_contains(bind->cohort, handle)) balance.add(lot.qty, unit);
        }
    } else {
        // Independent and WaitForApplied both bind the whole book.
        balance = lot_totals(engine).balance;
    }
    const double units = balance.units(unit);
    if (!std::isfinite(units)) return std::nullopt;
    return units;
}

bool NativeExecutionConsumer::grid_boundary_holds(const NativeStrategyHost& engine,
                                                  const native_order::LiveRequest& live,
                                                  const native_order::MatchCursor& cursor) const {
    const auto* spec = spec_ptr();
    if (!spec || !spec->quantity_grid) return true;
    const auto* reduce = std::get_if<native_order::Reduce>(&live.request().intent);
    const auto* units = reduce ? std::get_if<native_order::ExplicitUnits>(&reduce->size) : nullptr;
    if (!units || native_order::quantity_on_grid(units->units, *spec->quantity_grid)) return true;
    // Admitted only as a FIFO boundary of its scope. What this candidate
    // settles -- the remaining units, which an OCA-Reduce sibling's fill can
    // lower, capped as inspect_candidate caps them -- must still close whole
    // lots: be on the grid, a boundary of the scope as it stands, or at least
    // its whole held total.
    const auto* remaining = std::get_if<native_order::RemainingUnits>(&live.remaining);
    if (!remaining) return true;
    const double qty = remaining->q;
    if (native_order::quantity_on_grid(qty, *spec->quantity_grid)) return true;
    return scope_boundary_units(engine, live.request(), qty, /*or_whole_scope=*/true);
}

bool NativeExecutionConsumer::scope_boundary_units(const NativeStrategyHost& engine,
                                                   const native_order::Request& request,
                                                   double units, bool or_whole_scope) const {
    const auto* one = std::get_if<native_order::BindOpening>(&request.owner);
    const auto* many = std::get_if<native_order::BindOpenings>(&request.owner);
    if (!one && !many && !std::holds_alternative<native_order::Independent>(request.owner)) {
        return false;
    }
    if ((one && one->cycle != engine.position_cycle_seq_)
        || (many && many->cycle != engine.position_cycle_seq_)) {
        return false;
    }
    const auto& unit = orders_->book_unit();
    // A host may have added the lots' sizes itself. Count its sum as the
    // holding is counted, so the last bits of either sum decide nothing.
    const double counted = unit > 0 ? order_machine::whole_step_size(units, unit).units : units;
    detail::LotTotals::Balance balance;
    for (const auto& lot : engine.pyramid_entries_) {
        const std::uint64_t incarnation = lot.entry_incarnation;
        if (one && incarnation != one->opening.incarnation) continue;
        if (many && many->external_openings) {
            const auto selected = external_selects_lot(*many->external_openings, incarnation);
            if (!selected) {
                if (or_whole_scope) throw detail::ReportScratchIoError(EIO, "native opening readback");
                return false;
            }
            if (!*selected) continue;
        } else if (many && std::none_of(many->openings.begin(), many->openings.end(),
                                 [&](const native_order::RequestHandle& opening) {
                                     return opening.incarnation == incarnation;
                                 })) {
            continue;
        }
        balance.add(lot.qty, unit);
        const double held = balance.units(unit);
        if (held == units || held == counted) return true;
    }
    // At least the scope's whole held total closes every lot of it whole: the
    // walk takes each lot while the rest exceeds it, and a bound scope's close
    // is capped to what the scope holds.
    return or_whole_scope && units >= balance.units(unit);
}

std::optional<double> NativeExecutionConsumer::resolve_sized_units(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const NativeExecutionTermsFacts& facts) const {
    const auto* spec = spec_ptr();
    if (!spec) return std::nullopt;
    if (const auto* native_sized = sized_intent(live)) {
        if (native_sized->time != native_order::SizeTime::AtMatch) {
            return live.sizing_units;
        }
        double price = facts.default_resolved_price;
        if (native_sized->price != native_order::SizePrice::Resolved) {
            if (!live.sizing_price) return std::nullopt;
            price = *live.sizing_price;
        }
        const double cost = price * spec->point_value * facts.active_fx;
        orders_->rate(facts.active_fx);
        return NativeOrderLink::size(*native_sized, cost, orders_->equity(price), *spec);
    }
    const auto* fraction = scope_fraction_intent(live);
    if (!fraction) return std::nullopt;
    const double exposure = facts.scope_exposure_units;
    auto scope = fraction_basis(live, *fraction, exposure);
    if (!scope) return std::nullopt;
    if (fraction->claim == native_order::ScopeClaim::NetOfSiblings) {
        requests_.rethrow_book_read_failure();
        scope = unclaimed_units(engine, live, exposure, *scope);
    }
    if (!scope || !std::isfinite(*scope) || *scope <= 0.0) return std::nullopt;
    // A waiting group cut that takes units leaves less than everything.
    const bool whole = settles_held_balance(
        live, {facts.default_resolved_price, exposure, native_order::OpeningShape::Transact},
        facts, requests_.instance_->quantity_step);
    const auto wish = fraction_units(*scope * fraction->fraction, exposure, spec->quantity_grid, whole);
    // A share net of its siblings never takes what they claim, not even for
    // its first whole step.
    if (wish && fraction->claim == native_order::ScopeClaim::NetOfSiblings && *wish > *scope)
        return std::nullopt;
    return wish;
}

NativeCurrentPointView NativeExecutionConsumer::execution_anchor(
        const native_order::MatchCursor& cursor, double resolved, const NativeDecisionContext& clock) const {
    NativeCurrentPointView out;
    out.decision = clock;
    out.decision.coordinate = cursor.point;
    out.decision.decision_floor_ms = std::max(decision_floor(), cursor.point.effective_time_ms);
    out.decision.input_interval = input_interval_at(cursor.point.open_ms).value_or(native_calendar::NativeInterval{});
    out.decision.script_interval = script_interval_at(cursor.point.open_ms).value_or(native_calendar::NativeInterval{});
    out.price = resolved;
    out.quote_kind = NativeCurrentQuoteKind::ExecutionAnchor;
    return out;
}

std::optional<NativeCurrentExecutionResult> NativeExecutionConsumer::terminal_from_history(
        NativeStrategyHost& engine, const native_order::RequestHandle& cause_handle,
        NativeFailureOperation operation) {
    if (requests_.history().empty()) {
        throw std::logic_error("native terminal history is empty");
    }
    const auto event = requests_.history().back();
    NativeCurrentExecutionResult outcome;
    if (const auto* rejected = std::get_if<native_order::MatchRejectedEvent>(&event)) {
        outcome = *rejected;
    } else if (const auto* no_effect = std::get_if<native_order::NoEffectEvent>(&event)) {
        outcome = *no_effect;
    } else if (const auto* cancelled = std::get_if<native_order::CancelledEvent>(&event)) {
        outcome = *cancelled;
    } else {
        throw std::logic_error("native terminal outcome missing");
    }
    const native_order::EventId cause{cause_handle.run, command_ordinal(event)};
    drain_parent_terminal(engine, cause, cause_handle, operation);
    if (failed()) return std::nullopt;
    return outcome;
}

std::optional<NativeCurrentExecutionResult> NativeExecutionConsumer::finish_without_fill(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation,
        std::optional<native_order::MatchRejectReason> rejection,
        std::optional<native_order::ExecutionTerms> attempted) {
    CoreStep step;
    if (direct_mutation_) {
        step = rejection
            ? core_step(requests_.apply_match_rejected(handle, evaluation, *rejection,
                                                       std::move(attempted), next_timeline_ordinal_))
            : core_step(requests_.apply_no_effect(handle, evaluation, next_timeline_ordinal_));
    } else {
        step = rejection
            ? core_step(requests_.prepare_match_rejected(handle, evaluation, *rejection,
                                                         std::move(attempted), next_timeline_ordinal_))
            : core_step(requests_.prepare_no_effect(handle, evaluation, next_timeline_ordinal_));
    }
    if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
        fail_preparation(engine, *error, NativeFailureOperation::Settlement);
        return std::nullopt;
    }
    if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                     evaluation.cursor.point.ordinal))
        return std::nullopt;
    return terminal_from_history(engine, handle, NativeFailureOperation::Settlement);
}

std::optional<NativeCurrentExecutionResult> NativeExecutionConsumer::consume_matched_request(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation, double raw_price,
        double default_resolved_price, const NativeCurrentPointView& notification_point,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, bool shared_cursor_collision,
        const NativeOrderLink::Delivery* delivery, const NativeOrderLink::Take& take) {
    const auto P = evaluation.cursor.point.ordinal;
    const bool current = evaluation.driver_class == native_order::DriverEligibilityClass::CurrentExecution;
    try {
        // Held: a matched row may stand outside the heap (a bound close is
        // refreshed where it stands), and the reads below walk other rows --
        // a NetOfSiblings fraction's sibling claims read the whole book, a
        // cohort target reads its lots' rows -- through the small ring that
        // would let a bare copy go.
        auto held = requests_.hold_live(handle);
        const native_order::LiveRequest* live = held.get();
        if (!live) return std::nullopt;
        // A current execution leaves the presented clock at the host frame.
        if (!current) engine.current_bar_.timestamp = evaluation.cursor.point.effective_time_ms;
        const auto* offered = delivery;
        auto terminal = [&](std::optional<native_order::MatchRejectReason> rejection,
                            std::optional<native_order::ExecutionTerms> attempted = std::nullopt)
                -> std::optional<NativeCurrentExecutionResult> {
            // An offered transaction has already left the queue. Only a
            // synchronous order or a close can still have a place to remove.
            if (!take || !std::holds_alternative<native_order::BookTransaction>(live->authority))
                orders_->cancel(handle.incarnation);
            else if (rejection && offered && std::holds_alternative<native_order::Market>(live->request().trigger))
                orders_->refused_market(offered->fill);
            return finish_without_fill(engine, handle, evaluation, rejection, std::move(attempted));
        };

        const auto* host_sized = host_sized_intent(*live);
        const auto* native_sized = sized_intent(*live);
        const auto* scope_fraction = scope_fraction_intent(*live);
        const bool explicit_reversal = std::holds_alternative<native_order::ReverseTo>(
            live->request().intent);
        const bool unresolved = (host_sized || native_sized || scope_fraction)
            && (std::holds_alternative<native_order::RemainingDeferred>(live->remaining)
                || std::holds_alternative<native_order::NoTarget>(live->remaining));
        // Only an OPENING may name a nondefault physical shape; a host-sized
        // close and a scope fraction settle through the ordinary
        // Transact/Reduce plan. A kernel-sized opening serves the same
        // ReverseTo / CloseOpposite shapes a HostSized{Open} does: the units
        // are the sized opening on the declared side, and the reversal
        // transaction closes the opposite book and opens them.
        const bool opening_shapes = (host_sized
            && host_sized->kind == native_order::HostSizedKind::Open)
            || native_sized != nullptr;
        const bool closing_size = (host_sized
                && host_sized->kind == native_order::HostSizedKind::Close)
            || scope_fraction != nullptr;
        const native_order::HostSizedKind terms_kind = opening_shapes || native_sized
            ? native_order::HostSizedKind::Open : native_order::HostSizedKind::Close;
        const std::optional<native_order::Side> terms_side = host_sized
            ? host_sized->side
            : (native_sized ? std::optional<native_order::Side>{native_sized->side}
                            : std::nullopt);
        // A deferred close can size only against lots opposite its collected
        // side. An earlier turn may have spent the last of those lots.
        if (unresolved && closing_size
            && (engine.position_side_ == PositionSide::FLAT
                || (delivery && (delivery->fill.side == order_machine::Side::Buy)
                             != (engine.position_side_ == PositionSide::SHORT)))) {
            return terminal(std::nullopt);
        }
        ExecutionBooks books;
        auto terms_facts = build_terms_facts(engine, *live, evaluation, books, price_kind,
                                             price_rule, raw_price, default_resolved_price,
                                             shared_cursor_collision);
        const double execution_fx = terms_facts.active_fx;
        // Publish a deferred quantity before asking for the price and shape.
        std::optional<double> kernel_units;
        if (unresolved && (native_sized || scope_fraction)) {
            kernel_units = resolve_sized_units(engine, *live, terms_facts);
            if (kernel_units) {
                terms_facts.remaining = native_order::RemainingUnits{*kernel_units};
            }
        }
        native_order::ExecutionTerms terms;
        try {
            if (delivery && delivery->call) {
                terms.resolved_price = delivery->fill.price;
            } else {
                auto* host = native_host(engine);
                if (!host) throw std::logic_error("native terms require a native host");
                terms = host->resolve_execution_terms(terms_facts);
                // A collected price can outlive part of its lot. Size the
                // reduction against its live scope when its turn arrives.
                if (native_matching::closes_only(live->request().intent)
                    || NativeOrderLink::needs_terms(*live) || (delivery && !delivery->fill.steps)
                    || explicit_reversal || terms.shape != native_order::OpeningShape::Transact)
                    delivery = nullptr;
            }
        } catch (const std::exception& e) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement, P});
            render_exception(engine, e);
            return std::nullopt;
        } catch (...) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Settlement, P});
            render_unclassified(engine, "native terms callback exception");
            return std::nullopt;
        }
        // A virtual can invoke a guarded public entry point and latch the run,
        // request abort, or perturb projection state without throwing.
        if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) {
            return std::nullopt;
        }
        fill_terms(native_sized, terms, kernel_units);

        const bool identity = identity_terms(terms, default_resolved_price);
        const auto nonidentity_attempt = identity
            ? std::optional<native_order::ExecutionTerms>{}
            : std::optional<native_order::ExecutionTerms>{terms};
        if (!unresolved && terms.units) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        if (unresolved && !terms.units) {
            return terminal(native_order::MatchRejectReason::TermsUnresolved, terms);
        }
        if (!(native_sized || (unresolved && opening_shapes))
            && terms.shape != native_order::OpeningShape::Transact) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        if (terms.shape != native_order::OpeningShape::Transact
            && terms.shape != native_order::OpeningShape::ReverseTo
            && terms.shape != native_order::OpeningShape::CloseOpposite) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        if (terms.units && (!std::isfinite(*terms.units) || *terms.units < 0.0)) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }
        const bool own_quantity = settles_held_balance(
            *live, terms, terms_facts, requests_.instance_->quantity_step);
        if (const auto rejection = execution_terms_refusal(
                terms, host_sized, unresolved, terms_facts.scope_exposure_units,
                spec_ptr(), own_quantity, books.scope, orders_->book_unit())) {
            return terminal(*rejection, terms);
        }

        double after = 0.0;
        double deduction = 0.0;
        bool exhausted = false;
        if (unresolved) {
            if (!native_order::WorkingRequestCore::effective_host_units_at_step(
                    live->pending, *terms.units, &deduction, &after, &exhausted,
                    requests_.instance_->quantity_step)) {
                engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                     EngineValueReason::numeric_overflow);
                native_order::TermsResolvedInput probe;
                probe.price_kind = price_kind;
                probe.shared_cursor_collision = shared_cursor_collision;
                probe.raw_price = raw_price;
                probe.default_resolved_price = default_resolved_price;
                probe.terms = terms;
                auto prepared = requests_.prepare_terms(handle, evaluation, probe,
                                                        next_timeline_ordinal_);
                if (const auto* error = std::get_if<native_order::PreparationError>(&prepared)) {
                    fail_preparation(engine, *error, NativeFailureOperation::Settlement);
                } else {
                    fail(engine, NativeFailure{NativeFailureCode::Contract,
                                               NativeFailureOperation::Settlement, P});
                    render(engine, "native host-sized arithmetic probe did not fail");
                }
                return std::nullopt;
            }
        }

        const bool shape_requires_opposite = explicit_reversal || terms.shape != native_order::OpeningShape::Transact;
        if (shape_requires_opposite && terms_facts.opposite_book_units == 0.0) {
            return terminal(native_order::MatchRejectReason::NoOppositeExposure,
                            unresolved ? std::optional<native_order::ExecutionTerms>{terms}
                                       : nonidentity_attempt);
        }
        if (terms.shape == native_order::OpeningShape::CloseOpposite
            && (unresolved ? *terms.units : std::get<native_order::RemainingUnits>(live->remaining).q)
                > terms_facts.opposite_book_units) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }

        std::optional<native_order::ExecutionPlan> plan;
        if (host_sized || native_sized || scope_fraction) {
            if (unresolved) {
                if (after > 0.0) {
                    plan = plan_from_terms(terms_kind, terms_side, terms.shape,
                                           after, terms_facts.opposite_book_units);
                }
            } else if (const auto* remaining = std::get_if<native_order::RemainingUnits>(
                           &live->remaining)) {
                plan = plan_from_terms(terms_kind, terms_side,
                    terms.shape, remaining->q,
                    terms_facts.opposite_book_units);
            }
        }

        const double resolved_price = terms.resolved_price;
        // A zero or fully deducted quantity has no plan to inspect.
        const bool no_plan_terminal = unresolved
            && (*terms.units == 0.0 || (after == 0.0 && deduction > 0.0));
        if (invalid_price_override(resolved_price, default_resolved_price)) {
            if (current) {
                engine_command_value_invalid_or_count("slippage.fill_price", EngineValueStage::slippage,
                                                      EngineValueReason::nonfinite);
                throw std::overflow_error("native current price is not finite");
            }
            return terminal(native_order::MatchRejectReason::NonpositivePrice, nonidentity_attempt);
        }
        FillStage stage;
        std::optional<NativeOrderLink::Delivery> immediate;
        ResolvedCandidate candidate;
        // Spending only held units needs no sizing price. Keep the same split for admission.
        if (resolved_price <= 0.0 && !no_plan_terminal
            && !native_order::has_explicit_units(live->request().intent)) {
            candidate = inspect_candidate(engine, *live, stage, immediate, resolved_price,
                                          execution_fx, plan ? &*plan : nullptr, delivery);
            if (candidate.inspect.would_open)
                return terminal(native_order::MatchRejectReason::NonpositivePrice, nonidentity_attempt);
        }
        const auto cap = grid_limit_cap(*live, terms_facts.trigger_level);
        if (!no_plan_terminal && cap
            && native_matching::protect_limit(resolved_price, *cap, terms_facts.is_buy) != resolved_price) {
            return terminal(native_order::MatchRejectReason::InvalidTerms, terms);
        }

        native_order::TermsResolvedInput terms_input;
        terms_input.price_kind = price_kind;
        terms_input.shared_cursor_collision = shared_cursor_collision;
        terms_input.raw_price = raw_price;
        terms_input.default_resolved_price = default_resolved_price;
        terms_input.terms = terms;
        // A bound request records only the price here. The execution plan
        // carries its shape without a second quantity binding.
        terms_input.terms.shape = unresolved ? terms.shape : native_order::OpeningShape::Transact;
        if (unresolved || !identity) {
            CoreStep step = direct_mutation_
                ? core_step(requests_.apply_terms(handle, evaluation, terms_input,
                                                  next_timeline_ordinal_))
                : core_step(requests_.prepare_terms(handle, evaluation, terms_input,
                                                    next_timeline_ordinal_));
            if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
                fail_preparation(engine, *error, NativeFailureOperation::Settlement);
                return std::nullopt;
            }
            if (std::holds_alternative<native_order::NoChange>(step)) {
                fail(engine, NativeFailure{NativeFailureCode::Contract,
                                           NativeFailureOperation::Settlement, P});
                render(engine, "native terms preparation did not produce a mutation");
                return std::nullopt;
            }
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement, P)) {
                return std::nullopt;
            }
            held = requests_.hold_live(handle);
            live = held.get();
            if (!live) {
                return terminal_from_history(engine, handle, NativeFailureOperation::Settlement);
            }
        }

        // An off-grid Reduce the grid admitted at submit as a FIFO boundary of
        // its scope settles only what still closes whole lots: if its book or
        // remaining units changed so that closing them would split a lot off
        // the grid, it ends here with the same typed refusal (the representable-quantity refusal change).
        if ((!delivery && !orders_->bookable(*live))
            || !grid_boundary_holds(engine, *live, evaluation.cursor)) {
            return terminal(native_order::MatchRejectReason::UnrepresentableQuantity,
                            nonidentity_attempt);
        }
        // Keep the machine's allocation for a capped or group-reduced
        // order. A full transaction spends its literal remaining amount;
        // reconstructing it from the step count can lose its low bits.
        if (delivery) {
            const auto& fill = delivery->fill;
            double quantity = orders_->units(fill.steps);
            const auto* left = std::get_if<native_order::RemainingUnits>(&live->remaining);
            if (left && left->q != quantity
                && order_machine::whole_step_size(left->q, orders_->book_unit()).steps == fill.steps)
                quantity = left->q;
            plan = order_action::Transact{fill.side == order_machine::Side::Buy ? quantity : -quantity};
        }
        // A per-opening exit spends each lot's own grant, even when an
        // earlier price check inspected the position as a single balance.
        std::optional<NativeOrderLink::Delivery> cover;
        if (requests_.closes_by_lot(*live)) {
            cover = orders_->cover_allocation(*live);
            if (!cover->fill.steps) return terminal(std::nullopt);
            delivery = &*cover;
        }
        if (cover || !immediate)
            candidate = inspect_candidate(engine, *live, stage, immediate, resolved_price,
                                          execution_fx, plan ? &*plan : nullptr, delivery);
        stage.exit_id = candidate.fill.id;
        const auto& inspect = candidate.inspect;
        if (inspect.status == execution::Status::NoEffect) return terminal(std::nullopt);
        // A quantity the settlement cannot book exactly on this book is that
        // request's refusal, not the run's failure: the request ends with a
        // typed MatchRejected and nothing moves (the representable-quantity refusal change). Every other
        // non-Applied inspection is a broken book, price or accounting, and
        // still stops the run.
        if (inspect.status == execution::Status::UnrepresentableQuantity) {
            return terminal(native_order::MatchRejectReason::UnrepresentableQuantity,
                            nonidentity_attempt);
        }
        if (inspect.status != execution::Status::Applied) {
            fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                NativeFailureOperation::Settlement, P, static_cast<uint32_t>(inspect.status)});
            render(engine, "native settlement inspection failed");
            return std::nullopt;
        }
        // Read the grant while the request still owns its turn.
        const bool open_grant = open_activation_granted(handle, evaluation.cursor.point);

        native_order::ExecutionProposal proposal;
        proposal.cursor = evaluation.cursor;
        proposal.pre_open_birth_eligible = evaluation.pre_open_birth_eligible;
        // The handle's open activation grant at this cursor, read once: the
        // direct form's check and its apply, and the prepared form's prepare,
        // each make the birth test, and each is handed this same bool (the
        // token holds none: install_execution never reads the birth gate). A
        // current execution's cursor is a point of its own, so it reads false.
        proposal.raw_price = raw_price;
        proposal.resolved_price = resolved_price;
        proposal.physical_action = candidate.physical;
        proposal.scope = std::move(terms_facts.scope);
        proposal.pre_fill = read_position(engine);
        proposal.pre_target = candidate.target;
        proposal.inspected_closed_units = inspect.closed_units;
        proposal.inspected_opened_units = inspect.opened_units;
        proposal.inspected_current_ticket = *candidate.fill.commission_account;
        if (books.position.step() > 0.0) proposal.inspected_book_steps = books.position.count;
        if (take && orders_->exit_count() && native_matching::closes_only(live->request().intent))
            proposal.sleeping_openings = orders_->sleeping_openings(*live);
        const int64_t cycle_before = engine.position_cycle_seq_;
        const native_order::EventId applied_id{handle.run, next_timeline_ordinal_};
        // Keep the core's answer across settlement. A direct check admits
        // with monostate; a prepared execution admits with its own token.
        using ExecutionStep = std::variant<std::monostate, native_order::PreparedExecution,
                                           native_order::NoChange, native_order::PreparationError>;
        const auto execution_step = [](auto&& result) -> ExecutionStep {
            return std::move(result);
        };
        auto step = direct_mutation_
            ? std::visit(execution_step, requests_.check_execution(
                  handle, proposal, next_timeline_ordinal_, open_grant))
            : std::visit(execution_step, requests_.prepare_execution(
                  handle, proposal, next_timeline_ordinal_, open_grant));
        if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
            if (error->code == native_order::CoreFailure::NonrepresentableQuantity) {
                return terminal(native_order::MatchRejectReason::UnrepresentableQuantity,
                                nonidentity_attempt);
            }
            fail_preparation(engine, *error, NativeFailureOperation::Settlement);
            return std::nullopt;
        }
        // The matched turn has already evaluated its target and delivered
        // its activations. NoChange here cannot authorize a booking.
        if (std::holds_alternative<native_order::NoChange>(step)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract,
                                       NativeFailureOperation::Settlement, P});
            render(engine, "native execution install missing preparation");
            return std::nullopt;
        }
        execution::PhysicalExecutionContext ctx;
        // The cursor orders delivery. The event saved before the decision
        // floor advanced dates the trade.
        ctx.effective_time_ms = calculating_bar(engine).timestamp;
        ctx.interval_index = evaluation.cursor.point.interval_index;
        ctx.account_fx = execution_fx;
        // The consumer's view, reused fill after fill (capacity only): every
        // field is written here or by the preview below, as for a fresh one.
        NativePrecommitView& view = precommit_view_;
        view.account = execution::AccountEffectProjection{};
        view.closed_row_pnl.clear();
        view.settlement_readiness = execution::Status::Applied;
        view.target = handle;
        view.definition = live->definition;
        view.cursor = evaluation.cursor;
        view.plan = candidate.physical;
        view.scope = std::move(candidate.scope);
        view.raw_price = raw_price;
        view.resolved_price = resolved_price;
        view.inspected_closed_units = inspect.closed_units;
        view.inspected_opened_units = inspect.opened_units;
        view.inspected_current_ticket = proposal.inspected_current_ticket;
        view.current = current;
        // The run's own limits judge the whole opening before the hook and
        // the turn. A refusal spends neither the opposite lots nor any
        // member of the cancel group.
        const auto own_limit = [&]() -> std::optional<native_order::MatchRejectReason> {
            const auto* spec = spec_ptr();
            if (!inspect.would_open || !spec) return std::nullopt;
            if (!delivery || take) {
                native_order::MatchRejectReason reason{};
                if (!admit_opening_inspect(inspect, &reason)) return reason;
                if (spec->max_abs_units && order_action::compare_quantity(
                        inspect.resulting_abs_units, *spec->max_abs_units, requests_.instance_->quantity_step) > 0)
                    return native_order::MatchRejectReason::MaxAbsUnits;
            }
            if (spec->max_open_lots && inspect.resulting_lot_count > *spec->max_open_lots)
                return native_order::MatchRejectReason::MaxOpenLots;
            return std::nullopt;
        }();
        // A host that declared no precommit hook (declare_precommit_hook, R5
        // lane D2-A) is not consulted: its verdict is the default Admit. The
        // preview moves no state and is read by the hook alone, except that
        // building its closing rows consults a host that owns lot excursions,
        // so it is still built for such a host, which is asked exactly as
        // often as before.
        //
        // A fill that a limit or the machine would refuse cannot reach the
        // host's fill hook. Asking the machine changes nothing: it still takes
        // the turn and retires its group. A margin call has already traded.
        const bool consulted = precommit_hook_ && !own_limit && (delivery
            ? take && take.can_fill(delivery->fill.steps, resolved_price, {})
            : orders_->can_fill(take, *live, immediate->fill, resolved_price));
        const auto* span_host = consulted
            ? dynamic_cast<const NativePrecommitRows*>(native_host(engine)) : nullptr;
        detail::ScratchArray<double> profits;
        const auto profit_bytes = engine.cache_policy_for_run().output_cache_bytes;
        detail::PreviewProfits output(view.closed_row_pnl,
                                      !consulted || span_host ? &profits : nullptr, profit_bytes);
        struct ReleaseOversize {
            NativePrecommitView& view;
            std::size_t bytes;
            ~ReleaseOversize() {
                // The receipt owns its selection. The callback borrows it only for this fill.
                if (std::holds_alternative<native_order::SelectedExposure>(view.scope))
                    view.scope = execution::Book{};
                auto& rows = view.closed_row_pnl;
                if (rows.capacity() > bytes / sizeof(double)) std::vector<double>().swap(rows);
            }
        } release_oversize{view, profit_bytes};
        const auto preview_generation = settlement_generation_;
        std::optional<FillStage::OneLot> kept;
        if (consulted || engine.lot_excursion_hook_)
            view.settlement_readiness = stage.preview(engine, candidate.fill, ctx, view.account, output,
                                                      settlement_carry_ ? &kept : nullptr);
        NativePrecommitVerdict verdict = NativePrecommitVerdict::Admit;
        if (!consulted) {
            // The check that follows the hook stays, for every candidate: the
            // preview's readiness is unknown here, and that the hook's call
            // reached it only after an Applied preview shows only to a run
            // whose abort another thread requests at this very point.
            if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) {
                return std::nullopt;
            }
        } else if (view.settlement_readiness == execution::Status::Applied) {
            try {
                auto* host = native_host(engine);
                if (!host) throw std::logic_error("native precommit requires a native host");
                profits.discard_pages();
                verdict = span_host
                    ? span_host->validate_precommit_rows(view, profits.data(), profits.size())
                    : host->validate_execution_precommit(view);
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
            if (!check_abort_or_projection(engine, NativeFailureOperation::Settlement, P)) {
                return std::nullopt;
            }
            if (verdict == NativePrecommitVerdict::AdmitWithHostMargin) {
                const auto* admitted_spec = spec_ptr();
                if (admitted_spec
                    && (admitted_spec->initial_margin_fraction || admitted_spec->margin)) {
                    StateFold digest;
                    digest.run_base = requests_.identity().run_number;
                    digest.h = precommit_digest_.h;
                    digest.u(P);
                    digest.u(static_cast<std::uint64_t>(verdict));
                    hash_handle(digest, handle);
                    precommit_digest_.h = digest.h;
                    ++precommit_digest_.count;
                }
            }
            if (verdict == NativePrecommitVerdict::Refuse) {
                return terminal(native_order::MatchRejectReason::HostPrecommit,
                                nonidentity_attempt);
            }
        }
        if (own_limit) return terminal(*own_limit, nonidentity_attempt);
        // Check waiting distances before booking or publishing their opening.
        // Below half the last double spacing even the largest finite offset
        // rounds to a finite sum, so ordinary prices need no extra book walk.
        if (inspect.would_open && std::abs(resolved_price) >= 0x1p970) {
            for (const auto& child : requests_.live()) {
                const auto* wait = std::get_if<native_order::Wait>(&child.authority);
                if (!wait || wait->parent != handle) continue;
                const auto* anchor = std::get_if<native_order::FromOwnerFill>(&child.request().anchor);
                if (anchor && !std::isfinite(resolved_price + anchor->offset)) {
                    fail_preparation(engine, {native_order::CoreFailure::NonrepresentableQuantity,
                                              {handle.run, 0}, child.handle()},
                                     NativeFailureOperation::Settlement);
                    return std::nullopt;
                }
            }
        }
        if (!stage.closing_indices.empty()) finish_script_hash();
        if (delivery && take) {
            const auto& quote = delivery->fill;
            const auto exits = requests_.closes_by_lot(*live) ? quote.taken : NativeOrderLink::Cuts{};
            auto booked = orders_->delivery(take(quote.steps, resolved_price, {}, {}, exits), raw_price);
            if (booked.fill.refused) {
                const auto reason = admission(handle.incarnation, resolved_price,
                    quote.side == order_machine::Side::Sell, quote.opened > 0, !quote.taken.empty());
                return terminal(reason.value_or(native_order::MatchRejectReason::InitialMargin),
                                nonidentity_attempt);
            }
            immediate = std::move(booked);
            delivery = &*immediate;
        } else if (!delivery) {
            orders_->rate(execution_fx);
            immediate = take
                ? orders_->settle(take, *live, immediate->fill, resolved_price, candidate.selected)
                : orders_->execute(*live, immediate->fill, resolved_price, candidate.selected);
            delivery = &*immediate;
            if (delivery->fill.refused)
                return terminal(native_order::MatchRejectReason::InitialMargin, nonidentity_attempt);
            stage = stage_fill(engine, *delivery, candidate.physical, candidate.fill, execution_fx);
            stage.exit_id = candidate.fill.id;
        }
        // Allocate before financial effects, with geometric growth rather than
        // recopying the complete observation/notification prefix on each fill.
        auto& windows = *requests_.instance_->windows;
        if (retention() != NativeEventRetention::Window)
            windows.accounts.prepare(account_log_, requests_.instance_->policy.event_cache_bytes);
        windows.notifications.prepare(applied_notifications_, requests_.instance_->policy.event_cache_bytes, true);
        if (inspect.would_open) {
            auto* book = fee_book(host_state_);
            if (book && inspect.resulting_lot_count > book->lots.size())
                book->lots.prepare_append();
        }
        AppliedNotification notification;
        notification.history_index = requests_.history_end();
        notification.ordinal = applied_id.ordinal;
        notification.point = notification_point;
        if (!current) {
            notification.point.price = resolved_price;
            notification.point.quote_origin_ordinal = applied_id.ordinal;
        }
        const auto settled = [&] {
            const auto generation = settlement_generation_++;
            if (kept && generation == preview_generation) {
                if (auto result = kept->settle_kept(engine, candidate.fill, ctx, stage.exit_id)) {
                    ++carried_settlements_;
                    return *result;
                }
            }
            return engine.commit_native_settlement_stage(stage, candidate.fill, {}, ctx);
        }();
        if (settled.status != execution::Status::Applied) {
            fail(engine, NativeFailure{NativeFailureCode::SettlementFailure,
                NativeFailureOperation::Settlement, P, static_cast<uint32_t>(settled.status)});
            render(engine, "native settlement commit failed");
            return std::nullopt;
        }
        update_lot_totals(engine, stage.prefix);
        refresh_target_scalars(engine, candidate.target);
        native_order::CommittedExecutionFacts committed;
        committed.result = settled;
        committed.cycle_before = cycle_before;
        committed.cycle_after = engine.position_cycle_seq_;
        committed.post_target = std::move(candidate.target);
        committed.committed_action = candidate.physical;
        const bool installed = std::holds_alternative<std::monostate>(step)
            ? apply_execution(engine, handle, proposal, committed, P, open_grant)
            : install_execution(engine, std::get<native_order::PreparedExecution>(std::move(step)),
                                committed, P);
        if (!installed) return std::nullopt;
        const auto& applied = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(notification.history_index));
        if (applied.ordinal != applied_id.ordinal || (current && !applied.terminal))
            throw std::logic_error("native execution receipt mismatch");
        // A fixed balance can run out before every opening has had a turn.
        if (applied.terminal && !proposal.sleeping_openings.empty()) orders_->cancel(handle.incarnation);
        NativeCurrentExecutionResult outcome{applied};
        // The fill marks earlier lots. Settlement appends a new lot
        // last; its own price is only the starting comparison.
        apply_excursion(engine, resolved_price,
                        applied.opened_units != 0.0 ? Mark::OpeningFill : Mark::Fill);
        // The installed position includes every cut and the opening fee.
        // Mark it at the fill's rate, before the next account look.
        const auto& totals = windows.totals;
        const auto settled_position = position_from_totals(engine, totals.balance.units(orders_->book_unit()),
                                                           totals.prices);
        const double equity = engine.current_equity()
            + (engine.open_profit_at(applied.resolved_price, execution_fx) - totals.fees);
        record_execution_account(engine, applied, equity, settled_position.signed_units);
        engine.bar_index_ = ctx.interval_index;
        // L4: the margin receipt of a kernel-issued liquidation follows its
        // own fill directly, before any dependency mutation of that fill. The
        // owning event is read from the outcome copy because recording it
        // appends to the history the borrowed reference points into.
        const auto& booked = std::get<native_order::ExecutionAppliedEvent>(outcome);
        if (delivery && delivery->call) {
            notification.margin_call_index = record_margin_call(engine, booked, *delivery->call);
            if (failed()) return std::nullopt;
        }
        drain_after_applied(engine, applied_id, booked, *delivery, proposal.pre_fill, evaluation);
        if (!failed() && !requests_.cohorts().empty()
            && (booked.cycle_after != booked.cycle_before || booked.opened_units != 0.0)) {
            // At a cycle boundary the departing lots are the entire old book.
            // A roster that covered any of them ends here, even if it also
            // names the new opening. Only a waiting close can take its side.
            auto& closes = windows.starts;
            list_kind(requests_, detail::BookLinks::Kind::Roster, closes);
            for (std::size_t i = 0; i < closes.size() && !failed(); ++i) {
                const auto close = closes[i];
                const auto row = requests_.hold_live(close);
                if (!row) continue;
                const auto roster = std::get<native_order::CohortClose>(row->authority).cohort;
                // Within a position only a roster selecting the new opening
                // can have gained its first lot.
                if (booked.cycle_after == booked.cycle_before
                    && !requests_.cohort_contains(roster, booked.handle())) continue;
                const auto covered = [&](const auto& lot) {
                    return requests_.cohort_contains(roster, {close.run, lot.incarnation});
                };
                if (std::any_of(delivery->taken.begin(), delivery->taken.end(), covered)) {
                    orders_->cancel(close.incarnation);
                    finish_without_fill(engine, close, evaluation, std::nullopt);
                } else {
                    orders_->sync_cohort(*row, cohort_side(engine, *row));
                }
            }
        }
        if (failed()) return std::nullopt;
        enqueue_applied_notification(std::move(notification));
        return outcome;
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
    return std::nullopt;
}

bool NativeExecutionConsumer::quiet_piece(
        NativeStrategyHost& engine, const NativeDriverPoint& opening,
        const order_machine::Machine::Prints& prices, PieceValues& values) {
    if (!quiet_point_match_ || !orders_ || !spec_ptr() || notification_count()
        || (callback_context_.opens_session_day && callback_context_.sub_index == 0)
        || driver_mark_count_ < 2
        || risk_limits()
        || calculation_trigger() == NativeCalculationTrigger::EveryModeledPoint
        || next_timeline_ordinal_ != opening.coordinate.ordinal + 1
        || pre_open_birth_point_ordinal_ == opening.coordinate.ordinal
        || activation_birth_point_ordinal_ == opening.coordinate.ordinal) return false;

    // Do not read ahead through the journal's backing store. Its next
    // read, including a possible error, belongs to the ordinary visit.
    if (requests_.live().size() != requests_.live_.size()) return false;

    // All four coordinates carry the same chart opening time. A call at
    // the open might already have set the new rate on the account.
    const double fx = decision_rate(fx_time(opening.coordinate));
    if (!std::isfinite(fx) || fx != decision_rate(driver_marks_[0].fx_time_ms)
        || !orders_->quiet_values(prices, fx, values)) return false;

    // The journal can have work before a price is collected. Dormant
    // transactions have only an allowance to refresh at each ordinal.
    const auto resident = match_book_resident();
    if (!resident.active) return true;
    for (std::size_t i = 0; i < requests_.live_.size(); ++i) {
        if (resident.dormant(i)) continue;
        const auto& live = requests_.live_[i];
        if (std::holds_alternative<native_order::Wait>(live.authority)
            || std::holds_alternative<native_order::UnboundBookClose>(live.authority)
            || std::holds_alternative<native_order::CohortClose>(live.authority)
            || std::holds_alternative<native_order::MarketReady>(live.trigger_state))
            return false;
        if (std::holds_alternative<native_order::TrailWaitArm>(live.trigger_state)
            && !std::get<native_order::Trail>(live.request().trigger).arm_price) return false;
        if (const auto* track = std::get_if<native_order::TrailTrack>(&live.trigger_state)) {
            const bool buy = scratch_request_is_buy(engine, live);
            for (double price : prices)
                if (native_matching::trail_best_improves(track->best, price, buy)) return false;
        }
    }
    return true;
}

void NativeExecutionConsumer::keep_print(
        NativeStrategyHost& engine, const NativeDriverPoint& point, double from,
        std::optional<bool> print, const order_machine::Account::Value& value) {
    open_match_point_epoch();
    const double fx = decision_rate(fx_time(point.coordinate));
    orders_->rate(fx);
    if (!requests_.live().empty()) {
        match_orders(engine, point, print, from, {}, {});
        if (failed()) return;
    }
    ++quiet_points_;
    orders_->pass_print(point.raw_price);
    engine.observe_native_halt(point.raw_price, fx);
    apply_excursion(engine, point.raw_price);
    // The final smaller return can still be followed by a callback and
    // a separate chart print. Its look belongs to the chart arrival.
    if (print || !closing_stretch(callback_context_, point.coordinate))
        orders_->keep_look(value);
}

std::size_t NativeExecutionConsumer::match_path(
        NativeStrategyHost& engine, const NativeDriverPoint& point,
        std::optional<bool> print, double from_price, ReplyRange reply, FillReceipt* last) {
    if (failed()) return 0;
    // Each price opens a new budget, even when there is nothing to trade.
    open_match_point_epoch();
    if (point.coordinate.provenance == NativePriceProvenance::CurrentExecution) {
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Settlement,
                                   point.coordinate.ordinal});
        render(engine, "current execution points require a guarded target");
        return 0;
    }
    if (!spec_ptr() || !orders_) return 0;
    // A single visit on a walked path can still have an empty band.
    // It owes its ordinary account look, including on a rate change.
    const bool quiet = quiet_point_match_ && !has_reply(reply) && requests_.live().empty()
        && orders_->inside_band(point.raw_price);
    // The account and the halt use the same rate, including on an empty visit.
    const double fx = decision_rate(fx_time(point.coordinate));
    orders_->rate(fx);
    auto print_start = notification_count();
    const auto between = [&] {
        if (notification_count() > print_start) end_crossing(engine);
        print_start = notification_count();
        return !failed();
    };
    if (quiet) {
        ++quiet_points_;
        // A reply at the close shares the calculation's tick. Every other
        // empty visit reaches the print directly, without a crossing.
        if (point.coordinate.provenance != NativePriceProvenance::AfterCalculationClose)
            orders_->pass_print(point.raw_price);
    } else {
        match_orders(engine, point, print, from_price, reply, std::cref(between));
        if (failed()) return 0;
    }
    engine.observe_native_halt(point.raw_price, fx);
    apply_excursion(engine, point.raw_price);
    if (failed()) return 0;
    const bool continuous = !print;
    if (!requests_.live().empty() && (!continuous || !closing_stretch(callback_context_, point.coordinate)))
        observe_trails(engine, point, make_cursor(point, continuous ? 1.0 : 0.0),
                       continuous, point.raw_price);
    // If only crossings filled, keep the cause without ending their prints again.
    // A fill at the halt (including a reply) supersedes it in finish_leg.
    if (last && print_start == notification_count() && !applied_notifications_.empty()
        && recalculates_on_fills())
        *last = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(applied_notifications_.back().history_index));
    return print_start;
}

void NativeExecutionConsumer::match_orders(
        NativeStrategyHost& engine, const NativeDriverPoint& point, std::optional<bool> print,
        double from_price, ReplyRange reply, const std::function<bool()>& between) {
    const bool continuous = !print;
    const double to_price = point.raw_price;
    const auto* spec = spec_ptr();
    const auto driver_class = classify_driver(point, continuous);
    const uint64_t P = point.coordinate.ordinal;
    const bool exact_endpoint = continuous && point.matching && spec->exact_waypoint_execution;
    const auto matches_here = [&](const native_order::LiveRequest& live) {
        return point.matching
            || (continuous && live.birth().acceptance_ordinal >= reply.first
                && live.birth().acceptance_ordinal < reply.second);
    };
    // Read ticket ownership before collection removes the filled orders.
    // Market closes have a place even when their scope is empty before the round.
    auto& unplaced = requests_.instance_->windows->starts;
    unplaced.clear();
    std::optional<NativeOrderLink::MarketTickets> tickets;
    // Retained handles may have a priority different from their incarnation.
    auto& refresh = requests_.instance_->windows->skipped;
    refresh.clear();
    native_order::EvaluationContext sweep;
    sweep.cursor = make_cursor(point, 0.0);
    sweep.driver_class = driver_class;
    sweep.existing_matching_bit = point.matching;
    const DormantReach reach{from_price, to_price, spec->price_tick != requests_.instance_->prices.tick};
    const auto indexed = [&] {
        return match_dormant_ && reach.indexed() && match_book_fast_path_ok(sweep);
    };
    {
        // Bind resting closes to the first eligible book before a turn
        // can replace it with the opposite position. While flat the order
        // machine can still have a cover waiting for its opening.
        const auto& eval = sweep;
        if (indexed()) match_dormant_counts_.woken += match_book_wake_by_price(eval, reach);
        const auto visit = [&](const native_order::LiveRequest& live) {
            ++match_dormant_counts_.scanned;
            // A resting close belongs to the current book. A market
            // reversal can end that cover but cannot change its side.
            if (std::holds_alternative<native_order::BookTransaction>(live.authority))
                refresh.push_back({live.priority(), live.handle().incarnation});
            // Binding can expire the request and its children. Evaluate
            // after the walk, before collection.
            if (resting_close(live) && (engine.position_side_ != PositionSide::FLAT
                                        || !orders_->has_exit_target()))
                unplaced.push_back(live.handle());
            // A standing cover follows its lots, and a price queued without
            // a lot waits for its side. Only a stop-limit leaves the queue
            // meanwhile: its stop must not arm on a side it doesn't have.
            if (std::holds_alternative<native_order::CohortClose>(live.authority)
                || (resting_close(live) && (engine.position_side_ != PositionSide::FLAT
                    || std::holds_alternative<native_order::StopLimit>(live.request().trigger))))
                orders_->sync_cohort(live, scratch_cohort_side(engine, live));
            if (!matches_here(live) || !std::holds_alternative<native_order::Market>(live.request().trigger))
                return;
            if (!tickets) tickets = orders_->market_tickets();
            // An accepted child has a place before its parent trades,
            // even though it has no working price until it arms.
            if (std::holds_alternative<native_order::Wait>(live.authority))
                tickets->insert(live.handle().incarnation);
            const auto priority = live.request().fill_priority;
            const auto rank = point.coordinate.path_phase == NativePathPhase::Open
                ? priority.open : priority.path;
            if (tickets->count(live.handle().incarnation)) tickets->set(live.handle().incarnation, rank);
            else if (!NativeOrderLink::needs_terms(live)) unplaced.push_back(live.handle());
        };
        if (indexed()) {
            ++match_dormant_counts_.fast;
            match_dormant_was_fast_ = true;
            const auto resident = match_book_resident();
            // The awake rows in the file take their places among the others.
            MatchSpilledRow spilled;
            if (resident.spilled) match_book_next_spilled(spilled);
            const auto visit_spilled = [&](std::uint64_t until) {
                for (; spilled.priority < until; match_book_next_spilled(spilled)) {
                    if (spilled.market) {
                        visit(*requests_.hold_live({requests_.identity(), spilled.incarnation}));
                        continue;
                    }
                    ++match_dormant_counts_.scanned;
                    refresh.push_back({spilled.priority, spilled.incarnation});
                }
            };
            for (std::size_t i = 0; i < requests_.live_.size(); ++i) {
                if (resident.dormant(i)) continue;
                if (resident.spilled) visit_spilled(requests_.live_[i].priority());
                visit(requests_.live_[i]);
            }
            if (resident.spilled) visit_spilled(std::numeric_limits<std::uint64_t>::max());
        } else {
            ++match_dormant_counts_.eager;
            match_book_note_class_guard_failure(eval);
            if (match_dormant_was_fast_ && !match_dormant_counts_.exits) ++match_dormant_counts_.exits;
            for (const auto& live : requests_.live()) visit(live);
        }
        if (indexed()) match_book_begin(eval);
    }
    // Publish the same prefix on the eager and indexed paths, even when
    // several receipts were collected together.
    std::size_t next = 0;
    const auto advance = [&](std::optional<std::uint64_t> until) {
        while (next < refresh.size() && !failed()) {
            const auto [priority, incarnation] = refresh[next];
            if (until && priority >= *until) break;
            ++next;
            const native_order::RequestHandle handle{requests_.identity(), incarnation};
            if ((requests_.refresh_allowance(handle, sweep, {}) || evaluate_turn(engine, handle, sweep))
                && indexed()
                && match_book_join(handle, sweep, reach)) ++match_dormant_counts_.joined;
        }
        if (until) match_book_advance(*until);
        else match_book_complete(true);
    };
    const auto before = [&](const native_order::ExecutionAppliedEvent& applied) {
        if (applied.cursor.point.ordinal != P) return;
        if (applied.cursor.t == 0.0)
            advance(applied.definition->priority ? applied.definition->priority : applied.handle().incarnation);
        else advance(std::nullopt);
    };
    if (failed()) return;
    for (std::size_t i = 0; i < unplaced.size(); ++i) {
        const auto handle = unplaced[i];
        const auto live = requests_.hold_live(handle);
        if (!live) continue;
        native_order::EvaluationContext eval;
        eval.cursor = make_cursor(point, exact_endpoint ? 1.0 : 0.0);
        eval.driver_class = driver_class;
        eval.existing_matching_bit = true;
        eval.pre_open_birth_eligible = continuous ? live->birth().acceptance_ordinal > P
                                                 : pre_open_birth_eligible(handle, point);
        if (!std::holds_alternative<native_order::Market>(live->request().trigger)) {
            eval.existing_matching_bit = point.matching;
            if (evaluate_turn(engine, handle, eval)) continue;
            if (failed()) return;
            if (requests_.find_live(handle)) continue; // not eligible yet
            orders_->cancel(handle.incarnation);
            continue;
        }
        if (!requests_.eligibility_facts(*live, eval,
                open_activation_granted(handle, point.coordinate)).ready_to_match) continue;
        if (!finish_without_fill(engine, handle, eval, std::nullopt)) return;
    }
    if (!between) {
        // Inside the band no turn can interrupt the allowance sweep.
        advance(std::nullopt);
        refresh.clear();
        return;
    }
    // Both visits finish here. Borrow the closures so even a resting book
    // need not allocate an owning callback at every point.
    const auto receive = receive_turn(engine, point, from_price, continuous, std::cref(before));
    const auto recipient = [&](NativeOrderLink::Ticket source, NativeOrderLink::Ticket incarnation) {
        const auto origin = requests_.hold_live({requests_.identity(), source});
        const native_order::RequestHandle handle{requests_.identity(), incarnation};
        const auto live = requests_.hold_live(handle);
        if (!origin || !live) return false;
        const auto* member = origin->request().group_member();
        const auto* peer = live->request().group_member();
        if (!member || !peer || peer->cohort == member->cohort) return false;
        queue_group_member(incarnation);
        return true;
    };
    // The print hook can place an order during this crossing.
    auto round_start = requests_.history_end();
    const auto finish_crossing = [&] {
        if (applied_notifications_.empty()) return between();
        const auto first = round_start;
        const auto fill = applied_notifications_.back().history_index;
        if (!between()) return false;
        const auto end = requests_.history_end();
        round_start = end;
        if (fill < first || (first == fill && fill + 1 == end) || engine.position_side_ == PositionSide::FLAT)
            return true;
        // A price placed at a crossing covers the lots held there. Give its
        // order their side and bind it before walking on, without testing
        // the price already passed.
        native_order::EvaluationContext eval;
        eval.cursor = std::get<native_order::ExecutionAppliedEvent>(requests_.history_at(fill)).cursor;
        eval.driver_class = driver_class;
        eval.existing_matching_bit = point.matching;
        for (auto i = first; i < end && !failed(); ++i) {
            const auto& event = requests_.history_at(i);
            const auto* accepted = std::get_if<native_order::AcceptedEvent>(&event);
            const auto* replaced = std::get_if<native_order::ReplacedEvent>(&event);
            if (!accepted && !replaced) continue;
            const auto handle = accepted ? accepted->handle() : replaced->successor();
            const auto birth = command_ordinal(event);
            const auto* live = requests_.find_live(handle);
            if (!live || !resting_close(*live) || live->birth().acceptance_ordinal != birth) continue;
            eval.pre_open_birth_eligible = continuous && birth > P;
            const auto held = requests_.hold_live(handle);
            orders_->sync_cohort(*held, scratch_cohort_side(engine, *held));
            evaluate_turn(engine, handle, eval);
        }
        return !failed();
    };
    // Only the driver knows which requests its opening callback released.
    const auto granted = [&](NativeOrderLink::Ticket incarnation) {
        const native_order::RequestHandle handle{requests_.identity(), incarnation};
        return pre_open_birth_eligible(handle, point) || open_activation_granted(handle, point.coordinate);
    };
    // Start at the actual departure quote, even if the previous point was
    // quiet. On an exact leg only prices can trade here; markets wait for
    // the matching destination after all intervening crossings.
    if (has_reply(reply)) {
        auto departure = point;
        departure.raw_price = from_price;
        departure.coordinate.provenance = NativePriceProvenance::Calculation;
        departure.matching = !exact_endpoint;
        orders_->visit(departure, false, std::cref(receive), std::cref(recipient),
                       std::cref(finish_crossing), std::cref(granted), tickets);
        // This is the previous halt's second round, before the walk resumes.
        notify_applied(engine, notification_count());
        if (failed()) return;
    }
    orders_->visit(point, print.value_or(false), std::cref(receive), std::cref(recipient),
                   std::cref(finish_crossing), std::cref(granted), tickets);
    if (failed()) return;
    advance(std::nullopt);
    refresh.clear();
}

std::optional<NativeTrailState> NativeExecutionConsumer::trail_state(
        const NativeStrategyHost& engine, const native_order::RequestHandle& target) const {
    // Held: a cohort close's side (request_is_buy below) reads the rows of its
    // lots, which can let a bare copy of a spilled row go.
    const auto held = requests_.hold_live(target);
    const auto* live = held.get();
    if (!live || !std::holds_alternative<native_order::Trail>(live->request().trigger)) {
        return std::nullopt;
    }

    NativeTrailState state;
    if (std::holds_alternative<native_order::TrailWaitArm>(live->trigger_state)) {
        return state;
    }

    if (const auto* tracking = std::get_if<native_order::TrailTrack>(&live->trigger_state)) {
        state.best_price = tracking->best;
        state.activation_ordinal = tracking->activation_ordinal;
    } else if (const auto* active = std::get_if<native_order::TrailActive>(
                   &live->trigger_state)) {
        state.best_price = active->best_at_trigger;
        state.activation_ordinal = active->activation_ordinal;
    } else {
        return std::nullopt;
    }
    state.activated = true;

    const auto& trail = std::get<native_order::Trail>(live->request().trigger);
    if (!native_matching::checked_trail_stop(
            state.best_price, trail.offset, request_is_buy(engine, *live),
            &state.current_level, requests_.instance_->prices, &live->request().intent)) {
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
    if (!std::holds_alternative<native_order::Market>(request.trigger) || request.destination)
        return Refusal::UnsupportedRequest;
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
    // A BindCohort roster is read at the match, never fixed at the command:
    // the evaluation's current shape (native_order.cpp current_shape) admits
    // no such owner, so a cohort close is refused here, before its point is
    // taken, rather than left unevaluated there (the recalculation fill-order correction).
    if (!std::holds_alternative<native_order::Independent>(request.owner)
        && !std::holds_alternative<native_order::BindOpening>(request.owner)
        && !std::holds_alternative<native_order::BindOpenings>(request.owner))
        return Refusal::UnsupportedRequest;
    const auto target = read_target(engine, live);
    if (std::holds_alternative<native_order::OpeningClose>(live->authority)) {
        if (!target.opening || !target.opening->has_live_matching_lot) return Refusal::UnreadyOwner;
    } else if (std::holds_alternative<native_order::OpeningsClose>(live->authority)) {
        const auto count = native_order::opening_observation_count(target);
        if (!count) return Refusal::InvalidSelection;
        bool any_live = false;
        for (std::uint64_t i = 0; i < count; ++i)
            any_live |= target_row(target, i).has_live_matching_lot;
        if (!any_live) return Refusal::UnreadyOwner;
    }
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

double NativeExecutionConsumer::current_price(const NativeStrategyHost& engine,
        const native_order::LiveRequest& live) const {
    const bool buy = request_is_buy(engine, live);
    const auto* spec = spec_ptr();
    return market_price(current_frame_->point.price, requests_.instance_->prices.tick,
                        buy, spec->slippage_ticks);
}

NativeCurrentExecutionPreview NativeExecutionConsumer::inspect_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command,
        detail::ScratchArray<double>* profits) const {
    NativeCurrentExecutionPreview out;
    out.refusal = validate_current_execution(engine, command);
    if (out.refusal) return out;
    // Held: the cohort side read below may read other spilled rows.
    const auto held = requests_.hold_live(command.target);
    const auto* live = held.get();
    native_order::MatchCursor cursor;
    cursor.point = current_execution_coordinate(next_timeline_ordinal_);
    native_order::EvaluationContext evaluation;
    evaluation.cursor = cursor;
    evaluation.driver_class = native_order::DriverEligibilityClass::CurrentExecution;
    evaluation.existing_matching_bit = true;
    evaluation.cohort_side = cohort_side(engine, *live);
    const auto* host_sized = host_sized_intent(*live);
    const auto* native_sized = sized_intent(*live);
    const auto* scope_fraction = scope_fraction_intent(*live);
    const bool unresolved = (host_sized || native_sized || scope_fraction)
        && (std::holds_alternative<native_order::RemainingDeferred>(live->remaining)
            || std::holds_alternative<native_order::NoTarget>(live->remaining));
    const bool opening_shapes = (host_sized
        && host_sized->kind == native_order::HostSizedKind::Open)
        || native_sized != nullptr;
    const bool closing_size = (host_sized
            && host_sized->kind == native_order::HostSizedKind::Close)
        || scope_fraction != nullptr;
    const native_order::HostSizedKind terms_kind = opening_shapes || native_sized
        ? native_order::HostSizedKind::Open : native_order::HostSizedKind::Close;
    const std::optional<native_order::Side> terms_side = host_sized
        ? host_sized->side
        : (native_sized ? std::optional<native_order::Side>{native_sized->side}
                        : std::nullopt);
    if (unresolved && closing_size
        && std::holds_alternative<native_order::UnboundBookClose>(live->authority)
        && engine.position_side_ == PositionSide::FLAT) {
        out.settlement_readiness = execution::Status::NoEffect;
        return out;
    }
    const double raw_price = current_frame_->point.price;
    const double default_resolved = current_price(engine, *live);
    ExecutionBooks books;
    auto facts = build_terms_facts(engine, *live, evaluation, books,
        native_order::NativeCandidatePriceKind::CurrentQuote, command.price_rule,
        raw_price, default_resolved);
    // Preview has no installed evaluation. Project the grant the new point
    // will receive; actual executions always read the installed grant.
    facts.allowance = native_order::WorkingRequestCore::evaluated_allowance(
        *live, cursor.point.ordinal);
    std::optional<double> kernel_units;
    if (unresolved && (native_sized || scope_fraction)) {
        kernel_units = resolve_sized_units(engine, *live, facts);
        if (kernel_units) facts.remaining = native_order::RemainingUnits{*kernel_units};
    }
    native_order::ExecutionTerms terms;
    struct PreviewSeal {
        bool& value;
        explicit PreviewSeal(bool& v) : value(v) { value = true; }
        ~PreviewSeal() { value = false; }
    };
    {
        PreviewSeal seal(consuming_request_);
        const auto* host = native_host(engine);
        if (!host) throw std::logic_error("native terms require a native host");
        terms = host->resolve_execution_terms(facts);
    }
    // A hook-owned public call may latch or perturb configuration. Preview
    // reports the refusal without adding another mutation of its own.
    if (failed() || engine.abort_requested_.load(std::memory_order_relaxed)
        || !projection_ok(engine)) {
        out.refusal = NativeCurrentRefusal::ConfigurationMismatch;
        return out;
    }
    fill_terms(native_sized, terms, kernel_units);
    if (!unresolved && terms.units) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (unresolved && !terms.units) {
        out.terms_rejection = native_order::MatchRejectReason::TermsUnresolved;
        return out;
    }
    if (!(native_sized || (unresolved && opening_shapes))
        && terms.shape != native_order::OpeningShape::Transact) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (terms.shape != native_order::OpeningShape::Transact
        && terms.shape != native_order::OpeningShape::ReverseTo
        && terms.shape != native_order::OpeningShape::CloseOpposite) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (terms.units && (!std::isfinite(*terms.units) || *terms.units < 0.0)) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    const bool own_quantity = settles_held_balance(
        *live, terms, facts, requests_.instance_->quantity_step);
    out.terms_rejection = execution_terms_refusal(terms, host_sized, unresolved,
        facts.scope_exposure_units, spec_ptr(), own_quantity, books.scope, orders_->book_unit());
    if (out.terms_rejection) return out;
    double after = 0.0;
    double deduction = 0.0;
    bool exhausted = false;
    if (unresolved) {
        if (!native_order::WorkingRequestCore::effective_host_units_at_step(
                live->pending, *terms.units, &deduction, &after, &exhausted,
                requests_.instance_->quantity_step)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::numeric_overflow);
            throw std::overflow_error("native host-sized deduction is not representable");
        }
    }
    const bool explicit_reversal = std::holds_alternative<native_order::ReverseTo>(
        live->request().intent);
    const bool requires_opposite = explicit_reversal || terms.shape != native_order::OpeningShape::Transact;
    if (requires_opposite && facts.opposite_book_units == 0.0) {
        out.terms_rejection = native_order::MatchRejectReason::NoOppositeExposure;
        return out;
    }
    if (terms.shape == native_order::OpeningShape::CloseOpposite
        && (unresolved ? *terms.units : std::get<native_order::RemainingUnits>(live->remaining).q)
            > facts.opposite_book_units) {
        out.terms_rejection = native_order::MatchRejectReason::InvalidTerms;
        return out;
    }
    if (invalid_price_override(terms.resolved_price, default_resolved)) {
        out.settlement_readiness = execution::Status::InvalidPrice;
        out.account.status = execution::Status::InvalidPrice;
        return out;
    }
    if (unresolved && *terms.units == 0.0) {
        out.settlement_readiness = execution::Status::NoEffect;
        return out;
    }
    if (unresolved && after == 0.0 && deduction > 0.0) {
        out.terms_cancellation = native_order::CancelReason::Group;
        return out;
    }
    std::optional<native_order::ExecutionPlan> plan;
    if (host_sized || native_sized || scope_fraction) {
        if (unresolved) {
            plan = plan_from_terms(terms_kind, terms_side, terms.shape,
                                   after, facts.opposite_book_units);
        } else if (const auto* remaining = std::get_if<native_order::RemainingUnits>(
                       &live->remaining)) {
            plan = plan_from_terms(terms_kind, terms_side,
                terms.shape, remaining->q,
                facts.opposite_book_units);
        }
    }
    FillStage stage;
    std::optional<NativeOrderLink::Delivery> quote;
    const auto candidate = inspect_candidate(engine, *live, stage, quote, terms.resolved_price,
                                             facts.active_fx,
                                             plan ? &*plan : nullptr);
    stage.exit_id = candidate.fill.id;
    execution::PhysicalExecutionContext context;
    context.effective_time_ms = calculating_bar(engine).timestamp;
    context.interval_index = cursor.point.interval_index;
    context.account_fx = facts.active_fx;
    detail::PreviewProfits output(out.closed_row_pnl, profits, engine.cache_policy_for_run().output_cache_bytes);
    out.settlement_readiness = stage.preview(engine, candidate.fill, context, out.account, output);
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
    // The open activation scope (begin_open_activation) is a capture window, not
    // a point to execute at: a current execution inside it would take an ordinal
    // and settle against a book the window has not finished building. That is
    // the caller's sequencing violation, not a refusal it may ignore, so the run
    // fails and the call throws, before an ordinal is taken or the book is
    // touched. A cause the run already carries stays the first: it is not
    // rendered over, and it is the one the thrown error carries.
    if (open_activation_scope_) {
        const bool first_cause = !failed();
        fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
        if (first_cause) {
            render(engine,
                   "native current execution is refused while the open activation scope is open",
                   RunFailureCode::engine_invariant);
        }
        throw coded<std::runtime_error>(
            recorded_cause(engine), "native current execution inside the open activation scope");
    }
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
        evaluation.existing_matching_bit = true;
        // Held: the cohort side and target reads below may read other
        // spilled rows.
        auto held = requests_.hold_live(command.target);
        const auto* live = held.get();
        evaluation.cohort_side = live ? cohort_side(engine, *live) : std::nullopt;
        const auto history_before = requests_.history_end();
        const auto target = read_target(engine, live);
        CoreStep step = direct_mutation_
            ? core_step(requests_.apply_evaluation(command.target, evaluation, target,
                                                   next_timeline_ordinal_))
            : core_step(requests_.prepare_evaluation(command.target, evaluation, target,
                                                     next_timeline_ordinal_));
        if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *error, NativeFailureOperation::Settlement);
            throw coded<std::runtime_error>(recorded_cause(engine), "native current evaluation failed");
        }
        if (!std::holds_alternative<native_order::NoChange>(step)) {
            if (!settle_step(engine, std::move(step), NativeFailureOperation::Settlement,
                             point.coordinate.ordinal))
                throw coded<std::runtime_error>(recorded_cause(engine),
                                                "native current evaluation install failed");
        }
        held = requests_.hold_live(command.target);
        live = held.get();
        if (live && !same_allowance_bits(
                native_order::WorkingRequestCore::evaluated_allowance(
                    *live, point.coordinate.ordinal), live->allowance)) {
            throw std::logic_error("native current evaluated allowance mismatch");
        }
        if (!live) {
            // Flat Independent closes terminate during the existing evaluation.
            if (requests_.history_end() <= history_before)
                throw std::logic_error("native current evaluation lost target without outcome");
            const auto* no_effect = std::get_if<native_order::NoEffectEvent>(&requests_.history().back());
            if (!no_effect) throw std::logic_error("native current evaluation has no terminal outcome");
            NativeCurrentExecutionResult outcome{*no_effect};
            const native_order::EventId cause{command.target.run, no_effect->ordinal};
            drain_parent_terminal(engine, cause, command.target, NativeFailureOperation::Settlement);
            if (failed()) {
                throw coded<std::runtime_error>(recorded_cause(engine),
                                                "native current terminal drain failed");
            }
            consuming_request_ = false;
            return outcome;
        }
        const auto anchor = current_frame_->point;
        const double resolved = current_price(engine, *live);
        // The execution settles at its own cursor: consume_matched_request
        // threads that instant's rate to the terms, the inspection, the
        // admission and the settlement, and presents no clock. The clock the
        // calling frame presents is the host's, and a host command never
        // writes it (the host excursion and bracket-cause integration and the execution-rate and clock correction), as submit and replace do not.
        auto outcome = consume_matched_request(engine, command.target, evaluation,
            anchor.price, resolved, anchor,
            native_order::NativeCandidatePriceKind::CurrentQuote, command.price_rule);
        if (failed() || !outcome) {
            throw coded<std::runtime_error>(recorded_cause(engine), "native current execution failed");
        }
        consuming_request_ = false;
        return std::move(*outcome);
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
    if (consuming_request_ || open_activation_scope_) return Refusal::Reentrant;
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
        // Held while cohort-side observation may read other spilled requests.
        const auto held = requests_.hold_live(target);
        if (!held) return Refusal::NotWorking;
        const auto* stop_limit = std::get_if<native_order::StopLimit>(&held->request().trigger);
        if (!stop_limit) return Refusal::UnsupportedRequest;
        if (std::holds_alternative<native_order::StopLimitLive>(held->trigger_state))
            return std::nullopt;
        if (!std::holds_alternative<native_order::StopLimitPending>(held->trigger_state))
            return Refusal::UnsupportedRequest;
        if (std::holds_alternative<native_order::Wait>(held->authority)
            || std::holds_alternative<native_order::UnboundBookClose>(held->authority))
            return Refusal::UnreadyOwner;
        const auto* spec = spec_ptr();
        if (!spec) return Refusal::NoExecutionContext;
        const auto side = cohort_side(engine, *held);
        const bool buy = requests_.working_is_buy(*held, side);
        const double price = current_frame_->point.price;
        if (!orders_->activate(target.incarnation, price)) return Refusal::UnsupportedRequest;
        const auto& prices = requests_.instance_->prices;
        const double level = native_matching::order_level(prices, held->request(), stop_limit->stop, buy);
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
        const auto driver = native_order::DriverEligibilityClass::CurrentExecution;
        const native_order::EvaluationContext context{transition.cursor, driver, true, false, side};
        CoreStep step = trigger_step(target, transition, context, false, level);
        if (const auto* error = std::get_if<native_order::PreparationError>(&step)) {
            fail_preparation(engine, *error, NativeFailureOperation::Settlement);
            throw coded<std::runtime_error>(recorded_cause(), "native current activation failed");
        }
        // All ordinary refusals were checked before recording the point.
        // A missing transition here is an internal sequencing failure.
        if (std::holds_alternative<native_order::NoChange>(step)
            || !settle_step(engine, std::move(step), NativeFailureOperation::Settlement, ordinal))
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
// At the halt, offer the round's fills in order before calculating.
// ---------------------------------------------------------------------------

void NativeExecutionConsumer::open_point_epoch() noexcept { ++point_epoch_; }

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

void NativeExecutionConsumer::enter_point_frame(
        NativeStrategyHost& engine, const NativeCurrentPointView& point, CallbackPhase phase) {
    current_frame_ = CurrentExecutionFrame{point, next_timeline_ordinal_ - 1};
    callback_context_ = point.decision;
    callback_context_.decision_floor_ms = decision_floor();
    current_frame_->point.decision.decision_floor_ms = decision_floor();
    engine.current_bar_.timestamp = std::max(
        point.decision.coordinate.effective_time_ms, decision_floor());
    in_callback_ = true;
    callback_phase_ = phase;
}

void NativeExecutionConsumer::invoke_recalculation(
        NativeStrategyHost& engine, const Bar& bar, NativeCalculationReason reason,
        const native_order::ExecutionAppliedEvent* cause) {
    auto* host = native_host(engine);
    if (!host) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        return;
    }
    const uint64_t ordinal = callback_context_.coordinate.ordinal;
    // A feed can mark a price for matching without asking the script to run.
    if (reason != NativeCalculationReason::Tick || running_calculations_ != false
        || callback_context_.coordinate.provenance != NativePriceProvenance::Calculation)
        ++recalculations_;
    MatchBookSpillScope candidate_free(*this, true);
    try {
        const NativeDecisionContext presented = callback_context_;
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        last_place_before_calculation_ = requests_.last_incarnation();
        host->on_native_recalculate(bar, presented, reason, cause);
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
    if (calculation_trigger() != NativeCalculationTrigger::EveryModeledPoint) return;
    if (in_callback_ || consuming_request_ || draining_notifications_) return;
    enter_point_frame(engine, point_frame_view(point), CallbackPhase::Tick);
    invoke_recalculation(engine, bar, NativeCalculationReason::Tick, nullptr);
    if (!applied_notifications_.empty()) finish_fill_print(engine);
}

void NativeExecutionConsumer::invoke_sub_bar_callback(
        NativeStrategyHost& engine, const Bar& sub, const NativeDriverPoint& point) {
    if (failed()) return;
    if (in_callback_ || consuming_request_ || draining_notifications_) return;
    auto* host = native_host(engine);
    if (!host) return;
    const auto first = notification_count();
    enter_point_frame(engine, point_frame_view(point), CallbackPhase::Tick);
    const uint64_t ordinal = callback_context_.coordinate.ordinal;
    try {
        const NativeDecisionContext presented = callback_context_;
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_sub_bar(sub, presented);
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
    // On the last smaller return the chart arrival still owes the look.
    // Keep the earlier fills ahead of any current execution made here.
    if (notification_head_ < first) {
        draining_notifications_ = true;
        finish_callback(engine, ordinal);
        draining_notifications_ = false;
        finish_turn(engine, first, {});
    } else {
        finish_callback(engine, ordinal);
        if (!applied_notifications_.empty()) finish_fill_print(engine);
    }
}

NativeAccountObservation NativeExecutionConsumer::record_execution_account(
        const NativeStrategyHost& engine, const native_order::ExecutionAppliedEvent& event,
        double marked_equity, double signed_units) {
    if (orders_ && orders_->risk_) orders_->risk_->settled(event);
    NativeAccountObservation observation;
    observation.ordinal = event.ordinal;
    observation.effective_time_ms = event.effective_time_ms();
    observation.marked_equity = marked_equity;
    observation.realized_balance = engine.current_equity();
    observation.signed_units = signed_units;
    // The account row is kept under Full and Commands. Its ordinal is the
    // stream's high water even when the window drops the row.
    last_account_ordinal_ = observation.ordinal;
    if (retention() != NativeEventRetention::Window) {
        account_log_.push_back(observation);
        requests_.instance_->peaks.accounts.observe(account_log_.size(), sizeof(observation));
    }
    else ++dropped_accounts_;
    return observation;
}

void NativeExecutionConsumer::stage_order_acceptance(native_order::RequestDefinition definition,
                                                     OrderSource source) {
    const auto* point = current_point();
    if (!point) throw std::logic_error("order placement requires a current point");
    auto& reader = requests_.instance_->windows->order_reader;
    const auto ordinal = reader.next(next_timeline_ordinal_);
    const native_order::Birth call{ordinal, std::max(point->decision.coordinate.effective_time_ms,
                                                       point->decision.decision_floor_ms)};
    reader.pending.push_back({call, std::make_shared<native_order::RequestDefinition>(
        std::move(definition)), source});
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
}

void NativeExecutionConsumer::publish_settled_execution(
        NativeStrategyHost& engine, native_order::ExecutionAppliedEvent event, double execution_fx,
        std::size_t child_count,
        const ChildOrder& child_at, const std::optional<native_order::MarginCallEvent>& call,
        const SettlementWriter& write, const ChildBirth& birth_at) {
    if (!settlement_journal() || failed()
        || (running() && (!current_point() || (callback_phase_ != CallbackPhase::Bar
                                                && callback_phase_ != CallbackPhase::Tick)))
        || !event.definition || event.handle().run != requests_.identity() || event.handle().incarnation == 0)
        throw std::logic_error("settled execution requires a journal and a valid order");

    // The host already changed the physical book and owns the lifetime of
    // the order that filled. Publish its receipts before any callback.
    event.ordinal = requests_.usable_ordinal(next_timeline_ordinal_);
    AppliedNotification notification;
    notification.history_index = requests_.history_end();
    notification.ordinal = event.ordinal;
    if (current_frame_ && event.cursor.point.provenance == NativePriceProvenance::CurrentExecution) {
        notification.point = current_frame_->point;
    } else {
        NativeDecisionContext stamp{};
        stamp.script_bar_open_ms = event.interval_open_ms();
        stamp.sub_bar_open_ms = event.cursor.point.source_price_time_ms;
        notification.point = execution_anchor(event.cursor, event.resolved_price,
                                               current_frame_ ? current_frame_->point.decision : stamp);
        notification.point.quote_origin_ordinal = event.ordinal;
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
    const auto cursor = event.cursor;
    const auto cycle = event.cycle_after;
    const auto fill_time = event.effective_time_ms();
    const auto side = event.opened_units > 0 ? native_order::Side::Long : native_order::Side::Short;
    batch.push(std::move(event));
    // Publish the whole transition before notifying the host. A later
    // match at this same print can already have consumed a child.
    for (std::size_t i = 0; i < child_count; ++i) {
        auto child = child_at(i);
        // A leg first submitted on the opening print takes its birth
        // here. A waiting leg already has its acceptance and keeps it.
        if (!child->birth.acceptance_ordinal) {
            const auto ordinal = requests_.usable_ordinal(notification.ordinal + batch.size());
            child->birth = {ordinal, fill_time};
            batch.push(native_order::AcceptedEvent{ordinal, child});
        }
        const auto& owner = std::get<native_order::WaitForApplied>(child->request.owner);
        native_order::ArmedEvent arm;
        arm.ordinal = requests_.usable_ordinal(notification.ordinal + batch.size());
        arm.definition = std::move(child);
        arm.before = native_order::Wait{owner.parent};
        arm.enrollment = native_order::EnrollmentFromApplied{
            {requests_.identity(), notification.ordinal}, cursor};
        if (owner.scope == native_order::NativeArmScope::Book)
            arm.after = native_order::BookClose{cycle, side,
                                               {requests_.identity(), arm.ordinal}, cursor};
        else
            arm.after = native_order::OpeningClose{owner.parent, cycle, side, arm.enrollment};
        batch.push(std::move(arm));
    }
    note_install(batch.publish());

    const auto& applied = std::get<native_order::ExecutionAppliedEvent>(
        requests_.history_at(notification.history_index));
    // Both numbers go over every open lot, and only a kept row holds them.
    const bool kept = retention() != NativeEventRetention::Window;
    record_execution_account(engine, applied,
        kept ? engine.marked_equity_at(applied.resolved_price, execution_fx) : 0.0,
        kept ? position(engine).signed_units : 0.0);
    if (call) {
        notification.margin_call_index = record_margin_call(engine, applied, *call);
        if (failed() || !notification.margin_call_index)
            throw std::logic_error("could not record settled margin call");
    }
    enqueue_applied_notification(std::move(notification));

    // The host may settle another execution before it returns. Notify now
    // while the observer can still see this execution's rows and lots, then
    // resume the bar or tick with its original quote and clock.
    const auto frame = current_frame_;
    const auto context = callback_context_;
    const auto phase = callback_phase_;
    const auto time = engine.current_bar_.timestamp;
    const auto index = engine.bar_index_;
    // Appending a receipt can invalidate the borrowed fill.
    engine.bar_index_ = cursor.point.interval_index;
    in_callback_ = false;
    const auto first = notification_head_;
    notify_applied(engine, first, nullptr, write);
    drain_queued_notifications(engine, first);
    engine.bar_index_ = index;
    engine.current_bar_.timestamp = time;
    if (failed()) throw std::runtime_error("settled execution notification failed");
    current_frame_ = frame;
    callback_context_ = context;
    callback_phase_ = phase;
    in_callback_ = frame.has_value();
}

void NativeExecutionConsumer::publish_cancelled_order(
        NativeStrategyHost& engine, native_order::DefinitionRef definition,
        native_order::CancelReason reason) {
    if (!current_point() || !definition || definition->handle.run != requests_.identity()
        || !definition->handle.incarnation)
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
    const auto ordinal = event.ordinal;
    auto plan = requests_.begin_plan();
    plan.events.emplace_back(std::move(event));
    if (!install_mutation(engine, requests_.finish_mutation(std::move(plan)),
                          NativeFailureOperation::Command, ordinal))
        throw std::logic_error("could not record order cancellation");
}

void NativeExecutionConsumer::enqueue_applied_notification(AppliedNotification notification) {
    auto& windows = *requests_.instance_->windows;
    const auto limit = windows.notifications.granted<AppliedNotification>(
        requests_.instance_->policy.event_cache_bytes);
    if (applied_notifications_.size() == limit) {
        // The old tail was staged before settlement. Only now may it move.
        if (!windows.notifications.count)
            windows.first_notification = applied_notifications_.front().ordinal;
        windows.notifications.count += applied_notifications_.size();
        applied_notifications_.clear();
    }
    applied_notifications_.push_back(std::move(notification));
    requests_.instance_->peaks.notifications.observe(applied_notifications_.size(), sizeof(notification));
}

void NativeExecutionConsumer::finish_callback(NativeStrategyHost& engine, uint64_t ordinal) {
    in_callback_ = false;
    callback_phase_ = CallbackPhase::None;
    current_frame_.reset();
    if (check_abort_or_projection(engine, NativeFailureOperation::Callback, ordinal))
        drain_applied_notifications(engine);
}

void NativeExecutionConsumer::prepare_fill(
        const AppliedNotification& notification, const native_order::ExecutionAppliedEvent& applied,
        const BeforeApplied& before) {
    if (before) before(applied);
    if (failed()) return;
    // Place the arms in journal order while their owners are still current.
    if (applied.opened_units != 0.0 && !requests_.live().empty()) {
        for (auto i = notification.history_index + 1; i < requests_.history_end(); ++i) {
            const auto& event = requests_.history_at(i);
            if (std::holds_alternative<native_order::ExecutionAppliedEvent>(event)) break;
            const auto* arm = std::get_if<native_order::ArmedEvent>(&event);
            if (!arm || !NativeOrderLink::after_arm_print(arm->definition->request)) continue;
            const auto* from = std::get_if<native_order::EnrollmentFromApplied>(&arm->enrollment);
            if (!from || from->cause.ordinal != applied.ordinal) continue;
            // A replacement can keep the handle, but not the birth.
            const auto child = arm->definition;
            if (const auto live = requests_.hold_live(child->handle);
                    live && live->birth().acceptance_ordinal == child->birth.acceptance_ordinal)
                    orders_->place(*live);
        }
    }
    // A booking below the final mark means the host removed rows.
    if (applied.first_trade_index < closed_rows_final_) {
        closed_rows_final_ = applied.first_trade_index;
        rewind_closed_rows(applied.first_trade_index);
    }
}

void NativeExecutionConsumer::deliver_margin(
        NativeStrategyHost& engine, const AppliedNotification& notification) {
    if (!notification.margin_call_index || *notification.margin_call_index >= requests_.history_end()) return;
    const auto* margin_call = std::get_if<native_order::MarginCallReceipt>(
        &requests_.history_at(*notification.margin_call_index));
    if (!margin_call) return;
    const auto receipt = margin_call->call;
    if (engine.metrics_streaming_.fold)
        engine.metrics_streaming_.receipt.stop_boundary.kind = metrics::MetricsStopBoundaryKindV1::MarginCallback;
    engine.on_margin_call(receipt);
}

template<class Action>
void NativeExecutionConsumer::invoke_applied_callback(
        NativeStrategyHost& engine, const AppliedNotification& notification, const Action& action) {
    CohortLotsWrite lots_write(*this); try {
        enter_point_frame(engine, notification.point, CallbackPhase::Applied);
        const auto presented = callback_context_;
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        action(presented);
        finish_callback(engine, notification.ordinal);
    } catch (const std::bad_alloc& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Callback,
                                   notification.ordinal});
        render_exception(engine, e);
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, notification.ordinal});
        render_exception(engine, e);
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) fail(engine, NativeFailure{NativeFailureCode::CallbackException,
            NativeFailureOperation::Callback, notification.ordinal});
        if (!recoverable_abort() && failure_value_of(engine).code == RunFailureCode::none)
            render_unclassified(engine, "native applied callback exception");
    }
}

std::size_t NativeExecutionConsumer::notification_count() const noexcept {
    const auto* windows = requests_.instance_ ? requests_.instance_->windows.get() : nullptr;
    return applied_notifications_.size() + (windows ? windows->notifications.count : 0);
}

void NativeExecutionConsumer::finish_turn(
        NativeStrategyHost& engine, std::size_t first, const BeforeApplied& before) {
    if (failed() || first == notification_count()) return;
    const auto& prefix = requests_.instance_->windows->notifications;
    MatchBookSpillScope candidate_free(*this, true);
    draining_notifications_ = true;
    while (first < notification_count() && !failed()) {
        const auto notification = prefix.at(applied_notifications_, first++);
        raise_floor(notification.point.decision.coordinate.effective_time_ms);
        const auto applied = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(notification.history_index));
        prepare_fill(notification, applied, before);
        if (!failed() && notification.margin_call_index)
            invoke_applied_callback(engine, notification, [&](const NativeDecisionContext&) {
                deliver_margin(engine, notification);
            });
    }
    draining_notifications_ = false;
}

void NativeExecutionConsumer::finish_fill_batch(std::size_t first) {
    // A synchronous reply has no matching visit to finish its round.
    if (first < notification_count() && risk_limits() && !failed()) {
        const auto& point = applied_notifications_.back().point;
        orders_->look_at(point.price, point.decision.coordinate);
    }
}

void NativeExecutionConsumer::notify_applied(
        NativeStrategyHost& engine, std::size_t prepared, const NativeCurrentPointView* halt,
        const SettlementWriter& write) {
    if (in_callback_ || consuming_request_ || draining_notifications_ || failed()
        || notification_head_ == notification_count()) return;
    const auto& prefix = requests_.instance_->windows->notifications;
    MatchBookSpillScope candidate_free(*this, true);
    const auto published = notification_count() - 1;
    {
        const auto first = std::max(prepared, notification_head_);
        draining_notifications_ = true;
        while (notification_head_ < notification_count() && !failed()) {
            // Take both values by copy: a reply can grow or spill either journal.
            const auto i = notification_head_++;
            auto notification = prefix.at(applied_notifications_, i);
            if (halt && i < prepared) notification.point = *halt;
            raise_floor(notification.point.decision.coordinate.effective_time_ms);
            invoke_applied_callback(engine, notification, [&](const NativeDecisionContext& presented) {
                const auto applied = std::get<native_order::ExecutionAppliedEvent>(
                    requests_.history_at(notification.history_index));
                if (applied.ordinal != notification.ordinal)
                    throw std::logic_error("native notification identity mismatch");
                // Current executions and published settlements have no matcher turn.
                if (i >= prepared) {
                    prepare_fill(notification, applied);
                    if (failed()) return;
                    if (write && i == published) write(applied, presented);
                    deliver_margin(engine, notification);
                }
                engine.on_native_applied(applied, presented);
                // Later fills may already have booked rows. Only this fill's
                // own rows are final when its hook returns.
                closed_rows_final_ = std::max<std::size_t>(
                    closed_rows_final_, applied.first_trade_index + applied.closed_trade_count);
#ifndef NDEBUG
                advance_closed_rows_prefix(engine.trades_);
#endif
            });
        }
        draining_notifications_ = false;
        finish_fill_batch(first);
    }
}

void NativeExecutionConsumer::calculate_after_fill(
        NativeStrategyHost& engine, const NativeCurrentPointView& point,
        const native_order::ExecutionAppliedEvent& cause) {
    enter_point_frame(engine, point, CallbackPhase::Applied);
    draining_notifications_ = true;
    invoke_recalculation(engine, calculating_bar(engine), NativeCalculationReason::OrderFill, &cause);
    draining_notifications_ = false;
    notify_applied(engine);
}

void NativeExecutionConsumer::drain_queued_notifications(
        NativeStrategyHost& engine, std::size_t first) {
    if (in_callback_ || consuming_request_ || draining_notifications_ || failed()
        || first == notification_count()) return;
    auto& prefix = requests_.instance_->windows->notifications;
    MatchBookSpillScope candidate_free(*this, true);
    // The last fill represents the whole round in the calculation. A
    // synchronous execution can start another round at this print.
    notify_applied(engine);
    while (recalculates_on_fills() && first < notification_head_ && !failed()) {
        first = notification_head_;
        const auto notification = prefix.at(applied_notifications_, first - 1);
        // The fill is delivered even when its chart slot has already closed.
        if (notification.point.decision.coordinate.interval_index < next_script_index_) continue;
        // The event is delivered whatever the budget says; only the
        // recalculation it would drive is dropped once this point has spent
        // max_recalculations_per_point. Executions the callback drives
        // through execute_current land at the same cursor, so they spend the
        // same point's budget and the cascade is bounded.
        if (!claim_recalculation()) continue;
        const auto applied = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(notification.history_index));
        calculate_after_fill(engine, notification.point, applied);
    }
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

void NativeExecutionConsumer::finish_leg(NativeStrategyHost& engine, const NativeDriverPoint& dest,
                                          std::size_t print_start, FillReceipt* last) {
    if (failed() || applied_notifications_.empty()) return;
    const auto halt = point_frame_view(dest);
    notify_applied(engine, notification_count(), &halt);
    if (failed()) return;
    // Crossings already had their print end. Only new fills end this print.
    if (print_start < notification_count()) finish_fill_print(engine, last);
    else release_fill_print();
}

void NativeExecutionConsumer::end_crossing(NativeStrategyHost& engine) {
    if (failed()) return;
    // The print ends here. Its fills, including a synchronous reply to
    // the print hook, remain in order until the leg reaches its halt.
    const auto first = notification_count();
    invoke_print_end(engine);
    finish_turn(engine, first, {});
}

void NativeExecutionConsumer::finish_fill_print(NativeStrategyHost& engine, FillReceipt* last) {
    if (failed() || applied_notifications_.empty()) return;
    // A command from the print hook belongs to the same round. Report
    // it before releasing the journal, without calculating on the way.
    invoke_print_end(engine);
    notify_applied(engine);
    if (failed()) return;
    release_fill_print(last);
}

void NativeExecutionConsumer::release_fill_print(FillReceipt* last) {
    // Keep just the calculation's cause once every hook has returned.
    if (last && recalculates_on_fills())
        *last = std::get<native_order::ExecutionAppliedEvent>(
            requests_.history_at(applied_notifications_.back().history_index));
    requests_.instance_->windows->notifications.clear();
    applied_notifications_.clear();
    notification_head_ = 0;
}

void NativeExecutionConsumer::invoke_print_end(NativeStrategyHost& engine) {
    auto* host = native_host(engine);
    if (!host) return;
    MatchBookSpillScope candidate_free(*this, true);
    const auto point = applied_notifications_.back().point;
    draining_notifications_ = true;
    const auto ordinal = point.decision.coordinate.ordinal;
    enter_point_frame(engine, point, CallbackPhase::Applied);
    try {
        const auto presented = callback_context_;
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_print_end(presented);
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

void NativeExecutionConsumer::invoke_bar_open_callback(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point) {
    auto* host = native_host(engine);
    if (!host) return;
    callback_context_.coordinate = point.coordinate;
    callback_context_.decision_floor_ms = decision_floor();
    read_input_interval(point.coordinate.open_ms, callback_context_.input_interval);
    read_script_interval(point.coordinate.open_ms, callback_context_.script_interval);
    if (callback_context_.sub_count <= 0) callback_context_.sub_count = 1;
    if (callback_context_.sub_index < 0) callback_context_.sub_index = 0;
    // The driver supplies both opens. Either can be zero and differ from the point.
    // A host that declared no bar-open hook (declare_bar_open_hook, the
    // optional-hook and quiet-point changes) is not called. What the call leaves behind for the kernel is the
    // kernel's own and is made here as the call would make it: the context
    // above, the point's epoch, the complete bar at the point's instant (an
    // OpenOnly view is restored to it after the call), no frame, and the
    // boundary's abort check and drain -- exactly the state an empty hook
    // returns, so no later value can tell the two apart.
    if (!bar_open_hook_) {
        open_point_epoch();
        engine.current_bar_ = bar;
        engine.current_bar_.timestamp = point.coordinate.effective_time_ms;
        finish_callback(engine, point.coordinate.ordinal);
        return;
    }
    // The frame is constructed where it lives, from its parts: one copy of the
    // context rather than three (the reused per-pump storage), every field what the
    // aggregate it replaces held.
    current_frame_.emplace(callback_context_, point.raw_price,
                           NativeCurrentQuoteKind::MarketDecision, point.coordinate.ordinal,
                           next_timeline_ordinal_ - 1);
    open_point_epoch();
    // L5 open-bar view. OpenOnly masks this one callback's lookahead: the
    // host sees H = L = C = open and no volume, and so does current_bar_
    // while the callback runs. Nothing else moves — the complete bar is
    // restored before the open match, so matching, fills and every later
    // callback are exactly what Complete presents.
    const auto* view_spec = spec_ptr();
    const bool open_only = view_spec
        && view_spec->open_bar_view == NativeOpenBarView::OpenOnly;
    const Bar open_view = open_only
        ? Bar{bar.open, bar.open, bar.open, bar.open, 0.0, bar.timestamp} : bar;
    engine.current_bar_ = open_view;
    engine.current_bar_.timestamp = point.coordinate.effective_time_ms;
    in_callback_ = true;
    callback_phase_ = CallbackPhase::PreOpen;
    try {
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_bar_open(open_view, callback_context_);
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       point.coordinate.ordinal});
            render_exception(engine, e);
        }
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       point.coordinate.ordinal});
            render_unclassified(engine, "native bar-open callback exception");
        }
        return;
    }
    if (open_only) {
        const int64_t stamp = engine.current_bar_.timestamp;
        engine.current_bar_ = bar;
        engine.current_bar_.timestamp = stamp;
    }
    finish_callback(engine, point.coordinate.ordinal);
}

bool NativeExecutionConsumer::invoke_input_callback(
        NativeStrategyHost& engine, const Bar& bar, const NativeInputContext& context) {
    auto* host = native_host(engine);
    if (!host) return true;
    input_callback_context_ = context;
    input_callback_bar_ = bar;
    in_callback_ = true;
    try {
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_input(bar, context);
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
    auto* host = native_host(engine);
    if (!host) return true;
    NativeTickContext presented = context;
    presented.decision.decision_floor_ms = decision_floor();
    tick_callback_context_ = presented;
    tick_callback_bar_ = bar;
    callback_context_ = presented.decision;
    current_frame_.emplace(callback_context_, bar.close, NativeCurrentQuoteKind::MarketDecision,
                           callback_context_.coordinate.ordinal, next_timeline_ordinal_ - 1);
    in_callback_ = true;
    callback_phase_ = CallbackPhase::Tick;
    try {
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_tick(bar, presented);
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

void NativeExecutionConsumer::invoke_callback(NativeStrategyHost& engine, const Bar& bar,
                                              const NativeCoordinate& coordinate) {
    auto* host = native_host(engine);
    if (!host) return;
    callback_context_.coordinate = coordinate;
    callback_context_.decision_floor_ms = decision_floor_ms_;
    read_input_interval(bar.timestamp, callback_context_.input_interval);
    read_script_interval(bar.timestamp, callback_context_.script_interval);
    if (callback_context_.sub_count <= 0) callback_context_.sub_count = 1;
    if (callback_context_.sub_index < 0) callback_context_.sub_index = 0;
    // The label this script bar is published under, read before the host runs:
    // the selected window's script counts split on it.
    const std::int64_t published_label = callback_context_.script_bar_open_ms;
    // The quote kind and origin are the view's defaults, as they were.
    orders_->rate(decision_rate(fx_time(coordinate)));
    orders_->start(bar.close);
    current_frame_.emplace(callback_context_, bar.close, NativeCurrentQuoteKind::MarketDecision,
                           uint64_t{0}, next_timeline_ordinal_ - 1);
    in_callback_ = true;
    callback_phase_ = CallbackPhase::Bar;
    open_point_epoch();
    MatchBookSpillScope candidate_free(*this, true);
    // The notice of a fill settled inside this call has a context of its own
    // and takes callback_context_ for it. The host's own stays as it is.
    std::optional<NativeDecisionContext> kept;
    const NativeDecisionContext& presented =
        settles_itself() ? kept.emplace(callback_context_) : callback_context_;
    try {
        // Every calculation routes here; the default recalculation hook
        // forwards to on_native_bar for hosts using the ordinary cadence.
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        last_place_before_calculation_ = requests_.last_incarnation();
        host->on_native_recalculate(bar, presented, NativeCalculationReason::BarClose, nullptr);
    } catch (const std::exception& e) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       coordinate.ordinal});
            render_exception(engine, e);
        }
        return;
    } catch (...) {
        in_callback_ = false;
        callback_phase_ = CallbackPhase::None;
        current_frame_.reset();
        if (!failed()) {
            fail(engine, NativeFailure{NativeFailureCode::CallbackException,
                                       NativeFailureOperation::Callback,
                                       coordinate.ordinal});
            render_unclassified(engine, "native callback exception");
        }
        return;
    }
    ++engine.diag_script_bars_processed_;
    // The host leaves the bar that it calculated here.
    count_selected_script(engine.current_bar_, published_label);
    // The closing pass shares the calculation's print. Finish the
    // synchronous fills and the waiting call before taking the look.
    draining_notifications_ = true;
    finish_callback(engine, coordinate.ordinal);
    draining_notifications_ = false;
    finish_turn(engine, notification_head_, {});
    const auto close = margin_reply(coordinate, bar.close, NativePathPhase::Close);
    const auto first = notification_count();
    if (!failed() && orders_ && orders_->waiting()) collect_waiting_margin(engine, close);
    if (failed()) return;
    look_at_point(close);
    if (!failed()) observe_halt(engine, close);
    if (failed()) return;
    const auto end = notification_count();
    notify_applied(engine, end);
    if (!failed() && (end > first || spec_ptr()->close_execution != NativeCloseExecution::AfterCalculation))
        finish_fill_print(engine);
}

namespace {
int64_t session_observation(int64_t label,
                            const std::optional<native_calendar::NativeInterval>& slot) {
    return slot ? std::max(label, slot->eligible_open_ms) : label;
}
}  // namespace

// Session-day facts (the kernel session-day integration). A generic reading of the run's own
// calendar, with no platform rule in it: the in-session test and the session
// day are native_calendar's (in_session, session_day_ordinal), asked of the
// script bar's label and of its neighbours. A neighbour is the bar the run
// HOLDS on that side when it holds one -- the pumped batch input or stream
// warmup -- because the input, not the schedule, says where a trading day
// actually stopped (an early close the session string does not declare, a
// holiday). With nothing held, the neighbour is the calendar's previous or
// next eligible input slot, except at the run's own edges: its first bar opens
// its session day, and a batch's final bar closes it because batch input is
// complete. A stream reads on. Clipped chart cells can share a day edge.
void NativeExecutionConsumer::present_session_day(NativeDecisionContext& context,
                                                  int64_t label) const {
    // A calendar bar holds whole session days. Intraday bars need a
    // traded instant before they can have either edge.
    const bool whole_days = script_tf_.is_calendar();
    context.in_session = whole_days;
    context.opens_session_day = whole_days;
    context.closes_session_day = whole_days;
    context.closes_session_day_open_ended = whole_days;
    if (whole_days) return;
    // Between two held bars in the traded part the clock knows, a bar has only
    // its session. The bar behind it is known by its first input: labels rise
    // with the inputs, so its own lies between this one and that input.
    if (pump_bars_ != nullptr && script_.has_data && script_.key == label
        && script_.first_index > 0 && pumped_last_index_ == script_.first_index - 1
        && script_.last_index + 1 < pump_n_) {
        const int64_t next_input = pump_bars_[script_.last_index + 1].timestamp;
        if (clock_.traded_from_ms <= pumped_last_label_ && pumped_last_label_ <= label
            && label <= next_input && next_input < clock_.traded_until_ms) {
            context.in_session = true;
            pumped_last_index_ = script_.last_index;
            pumped_last_label_ = label;
            return;
        }
    }
    // A bar reads at its label, or at its interval's first eligible instant
    // when that is later (an hourly interval can reopen at 13:30 while its grid
    // label is 13:00); a FeedTolerant label past that instant is the bar's own
    // open, so the instants before it are not the bar's (lane K-SESSION F1).
    //
    // The UTC calendar fast path and the certified zoned-calendar lookup: on a certified cycle
    // (native_calendar::cycle_certificate) every lookup of every instant is
    // the cycle's own day, no other day holds any of them, and the
    // calendar's answers there do not depend on the order they are asked in.
    // An instant in one of the day's spans then reads in session on the
    // day's ordinal: its interval, when the calendar has one, is the day's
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
        const int64_t first = calendar_.has_grid_marks()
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
        return there.in_session && there.ordinal && here.ordinal
            && *there.ordinal == *here.ordinal;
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
        std::optional<native_calendar::NativeSessionDay> earlier;
        for (const auto* day = session_day_memo_ ? &*session_day_memo_ : nullptr; day;) {
            const auto span = std::find_if(day->spans.rbegin(), day->spans.rend(),
                [&](const auto& traded) { return traded.first < here_ms; });
            if (span != day->spans.rend()) {
                const auto previous = native_calendar::interval_containing(
                    calendar_, input_tf_, std::min(here_ms, span->second) - 1, calendar_memo_);
                if (previous && previous->eligible_open_ms < here_ms)
                    before = previous->eligible_open_ms;
                break;
            }
            // The night before a weekend is an earlier cycle of the same session
            // day. Hours that open on both evenings do not tell which one traded.
            if (!native_calendar::splits_overnight(calendar_)
                || native_calendar::opens_both_evenings(calendar_)) break;
            const auto origin = day->origin_ms;
            earlier = native_calendar::session_day_at(calendar_, origin - 1, calendar_memo_);
            day = earlier && earlier->origin_ms < origin
                && earlier->ordinal == session_day_memo_->ordinal ? &*earlier : nullptr;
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
            kept.ordinal = certificate->ordinal;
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

// (in session, session-day ordinal) of one instant, through the memo of the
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
                point = {day->in_session_at(ms), day->ordinal};
            } else {
                session_day_memo_ = std::move(day);
                point = {session_day_memo_->in_session_at(ms), session_day_memo_->ordinal};
            }
        } else {
            point = {session_day_memo_->in_session_at(ms), session_day_memo_->ordinal};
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

void NativeExecutionConsumer::deliver_bar_open_checks(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point) {
    if (const auto day = risk_day(point.coordinate.open_ms)) {
        orders_->start_day(*day, point.coordinate);
        if (failed()) return;
    }
    invoke_bar_open_callback(engine, bar, point);
}

NativeExecutionConsumer::ReplyRange NativeExecutionConsumer::reached_waypoint(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point,
        FillReceipt last) {
    raise_floor(point.coordinate.effective_time_ms);
    if (failed() || closing_calculation(callback_context_, point.coordinate)) return {};
    // A smaller close waits for the next opening. At the chart
    // close the calculation takes the waiting order before its own look.
    if (point.coordinate.path_phase != NativePathPhase::Close)
        trade_waiting_margin(engine, point, &last);
    return calculate_waypoint(engine, bar, point, last);
}

NativeExecutionConsumer::ReplyRange NativeExecutionConsumer::calculate_waypoint(
        NativeStrategyHost& engine, const Bar& bar, const NativeDriverPoint& point,
        const FillReceipt& last) {
    if (failed()) return {};
    // A fill notification can already have submitted a reply before the
    // calculation. Its first unconsumed cursor is on the outgoing leg.
    const auto first = point.coordinate.ordinal + 1;
    if (last && claim_recalculation()) {
        calculate_after_fill(engine, point_frame_view(point), *last);
        finish_fill_print(engine);
    }
    recalculate_at_point(engine, bar, point);
    return {first, next_timeline_ordinal_};
}

void NativeExecutionConsumer::deliver_confirmed_script(NativeStrategyHost& engine, const Bar& bar,
                                                       const NativeCoordinate& base) {
    const auto* spec = spec_ptr();
    calculating_bar_ = bar;
    calculating_bar_.timestamp = base.open_ms;
    calculating_bar_has_ = true;
    const bool high_first = path_uses_high_first(
        bar, spec ? spec->path_order : NativePathOrder::Auto);
    callback_context_ = NativeDecisionContext{};
    callback_context_.sub_index = 0;
    callback_context_.sub_count = 1;
    callback_context_.is_terminal_sub_bar = true;
    callback_context_.sub_bar_open_ms = base.open_ms;
    callback_context_.script_bar_open_ms = base.open_ms;
    driver_statistics_.sub_bars_per_script_bar = 1;
    driver_statistics_.samples_per_sub_bar = 0;
    callback_context_.driver_statistics = driver_statistics_;
    present_session_day(callback_context_, base.open_ms);
    ReplyRange reply{};
    PieceValues values;
    std::size_t next_value = 0;
    auto emit_discrete = [&](double price, int64_t time, NativePriceProvenance provenance,
                             NativePathPhase phase, bool matching) {
        NativeDriverPoint point;
        point.coordinate = base;
        point.coordinate.ordinal = take_ordinal(engine);
        point.coordinate.effective_time_ms = time;
        point.coordinate.source_price_time_ms = time;
        point.coordinate.provenance = provenance;
        point.coordinate.path_phase = phase;
        point.raw_price = price;
        point.matching = matching;
        record_driver(point);
        if (phase == NativePathPhase::Open) {
            // A discrete point IS its own cursor, so the bar so far is folded
            // before the callbacks that decide at it.
            note_partial_point(base.open_ms, price, 0.0);
            deliver_bar_open_checks(engine, bar, point);
            if (failed()) return;
            if (quiet_piece(engine, point, {bar.open, high_first ? bar.high : bar.low,
                                            high_first ? bar.low : bar.high, bar.close}, values)) {
                keep_print(engine, point, price, true, values[next_value++]);
                raise_floor(time);
                return;
            }
        }
        match_point(engine, point);
        if (provenance != NativePriceProvenance::AfterCalculationClose)
            reply = reached_waypoint(engine, bar, point);
        else raise_floor(time);
    };
    auto emit_segment = [&](double from, double to, int64_t time, NativePathPhase phase) {
        NativeDriverPoint point;
        point.coordinate = base;
        point.coordinate.ordinal = take_ordinal(engine);
        point.coordinate.effective_time_ms = time;
        point.coordinate.source_price_time_ms = time;
        point.coordinate.provenance = NativePriceProvenance::Confirmed;
        point.coordinate.path_phase = phase;
        point.raw_price = to;
        point.matching = spec && spec->exact_waypoint_execution;
        point.excursion = true;
        record_driver(point);
        if (next_value) {
            keep_print(engine, point, from, std::nullopt, values[next_value++]);
            note_partial_point(base.open_ms, to, 0.0);
            raise_floor(time);
            return;
        }
        auto last = match_segment(engine, point, from, reply);
        reply = reached_waypoint(engine, bar, point, std::move(last));
    };
    const int64_t open_time = script_.has_data ? script_.first_source_time_ms : bar.timestamp;
    const int64_t close_time = calculation_time(base);
    emit_discrete(bar.open, open_time, NativePriceProvenance::ModeledOHLCOpen,
                  NativePathPhase::Open, true);
    if (failed()) return;
    double prev = bar.open;
    if (high_first) {
        emit_segment(prev, bar.high, open_time, NativePathPhase::High);
        if (failed()) return;
        prev = bar.high;
        emit_segment(prev, bar.low, open_time, NativePathPhase::Low);
        prev = bar.low;
    } else {
        emit_segment(prev, bar.low, open_time, NativePathPhase::Low);
        if (failed()) return;
        prev = bar.low;
        emit_segment(prev, bar.high, open_time, NativePathPhase::High);
        prev = bar.high;
    }
    if (failed()) return;
    emit_segment(prev, bar.close, close_time, NativePathPhase::Close);
    if (failed()) return;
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
    invoke_callback(engine, bar, calc);
    if (failed()) return;
    if (spec && spec->close_execution == NativeCloseExecution::AfterCalculation) {
        emit_discrete(bar.close, close_time, NativePriceProvenance::AfterCalculationClose,
                      NativePathPhase::Close, true);
        if (failed()) return;
    }
    record_script_report_point(engine, base.open_ms);
    retire_journal();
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
        const int64_t end = cut(std::min(script_.interval.next_input_open_ms,
                                         script_.interval.next_period_open_ms));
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
    callback_context_ = NativeDecisionContext{};
    callback_context_.sub_count = static_cast<int>(sub_bars.size);
    callback_context_.script_bar_open_ms = base.open_ms;
    driver_statistics_.intrabar_path_enabled = true;
    driver_statistics_.sub_bars_per_script_bar = static_cast<int>(sub_bars.size);
    driver_statistics_.samples_per_sub_bar = 0;
    callback_context_.driver_statistics = driver_statistics_;
    present_session_day(callback_context_, base.open_ms);
    const bool distribution_samples = synthesized || lower->sample_eligibility
        == IntrabarPath::SampleEligibility::DistributionSamples;
    const bool exact_corners = spec->exact_waypoint_execution;
    double mean_volume = 0;
    if (distribution_samples && (lower ? lower->volume_weighted : synthesized->volume_weighted)) {
        for (std::size_t i = 0; i < sub_bars.size; ++i) mean_volume += sub_bars.data[i].volume;
        mean_volume /= static_cast<double>(sub_bars.size);
    }
    const auto sample = [&](const auto& path, const Bar& sub, bool high_first) {
        if (path.volume_weighted)
            internal::sample_price_path_volume_weighted_ordered(
                sub, high_first, path.samples, mean_volume, path.volume_weighted_min_samples,
                path.volume_weighted_max_samples, path.distribution, samples);
        else
            internal::sample_price_path_ordered(sub, high_first, path.samples, path.distribution, samples);
    };
    // A distinct chart opening precedes the first smaller
    // opening. It is a chart quote, not a row of the lower feed.
    if (script_bar.open != sub_bars.data[0].open) {
        NativeDriverPoint start;
        start.coordinate = base;
        start.coordinate.ordinal = take_ordinal(engine);
        start.coordinate.effective_time_ms = base.open_ms;
        start.coordinate.source_price_time_ms = base.open_ms;
        start.coordinate.provenance = NativePriceProvenance::ModeledOHLCOpen;
        start.coordinate.path_phase = NativePathPhase::Open;
        start.raw_price = script_bar.open;
        start.matching = true;
        callback_context_.sub_bar_open_ms = sub_bars.data[0].timestamp;
        record_driver(start);
        note_partial_point(base.open_ms, start.raw_price, 0.0);
        deliver_bar_open_checks(engine, script_bar, start);
        if (failed()) return;
        match_point(engine, start);
        if (failed()) return;
        raise_floor(start.coordinate.effective_time_ms);
        calculate_waypoint(engine, script_bar, start);
        if (failed()) return;
    }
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
    for (std::size_t sub_index = 0; sub_index < sub_bars.size; ++sub_index) {
        const Bar& sub = sub_bars.data[sub_index];
        callback_context_.sub_index = static_cast<int>(sub_index);
        callback_context_.is_terminal_sub_bar = sub_index + 1 == sub_bars.size;
        callback_context_.sub_bar_open_ms = sub.timestamp;
        // Sample in the declared leg order, or visit the four vertices
        // in that order when the host requested the complete path.
        const bool high_first = path_uses_high_first(sub, spec->path_order);
        if (synthesized) sample(*synthesized, sub, high_first);
        else if (distribution_samples) sample(*lower, sub, high_first);
        else {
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
        callback_context_.driver_statistics = driver_statistics_;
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
        double previous = samples.front();
        ReplyRange reply{};
        PieceValues values;
        bool quiet = false;
        for (std::size_t sample_index = 0; sample_index < samples.size(); ++sample_index) {
            const double price = samples[sample_index];
            ++driver_statistics_.sample_ticks_processed;
            ++engine.diag_magnifier_sample_ticks_processed_;
            callback_context_.driver_statistics = driver_statistics_;
            NativeDriverPoint point;
            point.coordinate = base;
            point.coordinate.ordinal = take_ordinal(engine);
            point.coordinate.effective_time_ms = sub.timestamp;
            point.coordinate.source_price_time_ms = sub.timestamp;
            const bool opening = sample_index == 0;
            const bool at_open = sub_index == 0 && opening && price == script_bar.open;
            point.coordinate.path_phase = distribution_samples ? NativePathPhase::Open : phases[sample_index];
            point.coordinate.provenance = distribution_samples || opening ? NativePriceProvenance::ModeledOHLCOpen
                : point.coordinate.path_phase == NativePathPhase::Close
                    ? NativePriceProvenance::ModeledOHLCClose : NativePriceProvenance::Confirmed;
            if (distribution_samples) {
                const bool at_close = callback_context_.is_terminal_sub_bar
                    && sample_index + 1 == samples.size() && price == script_bar.close;
                int slot = 5;
                if (at_open) slot = 1;
                else if (at_close) slot = 4;
                else if (turns_known)
                    slot = 1 + (sample_index >= turn_samples[0]) + (sample_index >= turn_samples[1]);
                point.coordinate.distribution_point = static_cast<std::int8_t>(opening ? -slot : slot);
            }
            point.raw_price = price;
            point.matching = distribution_samples || opening || exact_corners;
            point.excursion = !opening;
            record_driver(point);
            // Same rule as the confirmed path: a discrete sample is its own
            // cursor and folds before its callbacks, a segment folds after it
            // has been consumed.
            if (distribution_samples || opening) {
                note_partial_point(base.open_ms, price, 0.0);
            }
            if (at_open) {
                deliver_bar_open_checks(engine, script_bar, point);
                if (failed()) return;
            }
            // A distribution can have additional prints. Only replace a
            // complete four-print path, using its actual delivered prices.
            if (opening && samples.size() == values.size())
                quiet = quiet_piece(engine, point, {samples[0], samples[1], samples[2], samples[3]},
                                    values);
            FillReceipt last;
            if (quiet) {
                const bool discrete = distribution_samples || opening;
                keep_print(engine, point, discrete ? price : previous,
                           discrete ? std::optional<bool>{true} : std::nullopt, values[sample_index]);
                if (!discrete && !failed()) note_partial_point(base.open_ms, price, 0.0);
            } else if (distribution_samples || opening) {
                // Each distribution sample is its own print. There are no
                // tradable prices between it and the preceding sample.
                match_point(engine, point);
            } else {
                last = match_segment(engine, point, previous, reply);
            }
            if (failed()) return;
            // The chart close owns the last return, even across a jump.
            if (!closing_stretch(callback_context_, point.coordinate)) {
                if (quiet) raise_floor(point.coordinate.effective_time_ms);
                else reply = reached_waypoint(engine, script_bar, point, std::move(last));
            }
            if (failed()) return;
            sub_last_point = point;
            previous = price;
        }
        // CT8/HT3: one hook per completed lower-timeframe sub-bar, after its
        // whole path. A synthesized path has no lower bars of its own — its
        // single "sub-bar" IS the script bar — so it never fires here.
        if (lower) {
            note_partial_point(base.open_ms, previous, sub.volume);
            invoke_sub_bar_callback(engine, sub, sub_last_point);
            if (failed()) return;
        }
    }

    // The last smaller close ends the walk, not the bar. Jump
    // to the chart's own quote before the single closing calculation.
    NativeDriverPoint arrival = sub_last_point;
    if (script_bar.close != sub_last_point.raw_price) {
        arrival.coordinate = base;
        arrival.coordinate.ordinal = take_ordinal(engine);
        arrival.coordinate.effective_time_ms = calculation_time(base);
        arrival.coordinate.source_price_time_ms = arrival.coordinate.effective_time_ms;
        arrival.coordinate.provenance = NativePriceProvenance::ModeledOHLCClose;
        arrival.coordinate.path_phase = NativePathPhase::Close;
        arrival.raw_price = script_bar.close;
        arrival.matching = true;
        arrival.excursion = false;
        record_driver(arrival);
        note_partial_point(base.open_ms, arrival.raw_price, 0.0);
        match_point(engine, arrival);
    } else if (closing_stretch(callback_context_, arrival.coordinate)) {
        // The last leg already matched this quote. Only its look remains.
        observe_trails(engine, arrival, make_cursor(arrival, 1.0), true, arrival.raw_price);
        look_at_point(arrival);
        finish_leg(engine, arrival, notification_count());
    }
    if (failed()) return;

    NativeCoordinate calculation = base;
    calculation.ordinal = take_ordinal(engine);
    calculation.effective_time_ms = calculation_time(base);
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
    invoke_callback(engine, script_bar, calculation);
    if (failed()) return;
    if (spec->close_execution == NativeCloseExecution::AfterCalculation) {
        NativeDriverPoint point;
        point.coordinate = calculation;
        point.coordinate.ordinal = take_ordinal(engine);
        point.coordinate.provenance = NativePriceProvenance::AfterCalculationClose;
        point.coordinate.path_phase = NativePathPhase::Close;
        point.raw_price = script_bar.close;
        point.matching = true;
        record_driver(point);
        match_point(engine, point);
        if (failed()) return;
    }
    record_script_report_point(engine, base.open_ms);
    retire_journal();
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
// The path supplies both account extremes.
// Neither halt marks nor fills add points to the curve. A HostRecorded
// host still owns its series.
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
    // Mark the weighted position once. Use the
    // declared tick for this mark, independent of execution bands.
    if (spec->risk) {
        risk_.day_close_equity = engine.marked_equity_at(
            engine.current_bar_.close, engine.active_account_currency_fx());
    }
    // Under a policy whose host owns the report cadence nothing is folded
    // here, but a read of the book that failed inside a noexcept fold the host
    // asked for since (a hash it caught the throw of, its own continuation
    // capture) ends the run at this point, as it does under KernelRecorded,
    // rather than completing over it. (The early return keeps its one-line
    // spelling: scripts/check_broker_state_hash_coverage.py pins it.)
    if (spec->report_policy != NativeReportPolicy::KernelRecorded) {
        requests_.rethrow_book_read_failure();
        // A recording host can also append directly during its callback.
        // Keep its last point editable while sealing completed batches.
        if (spec->report_policy == NativeReportPolicy::HostRecorded) {
            auto& rows = row_stores();
            rows.equity.trim(engine.equity_curve_, rows.bytes, engine.report_scratch_directory(),
                             engine.scratch_io_policy_for_run());
        }
    }
    if (spec->report_policy != NativeReportPolicy::KernelRecorded) return;
    record_report_point(engine, script_open_ms);
    // Only opening words at the end of the fold can wait. Before a cut
    // changes a borrowed lot, finish the fold for the last stored bar.
    const auto suffix = !engine.broker_state_hash_recording_ && orders_ && !orders_->exit_count()
        && !orders_->waiting() && !risk_limits() && engine.price_tick_table().empty()
        && engine.security_eval_states_.empty() ? orders_->state().lots.size() : 0;
    const auto execution = continuation_prefix(suffix);
    // A read of the book that failed inside the noexcept fold is thrown here,
    // before the hash it cut short is latched: the latch keeps the last point
    // it held as valid, never the cut hash.
    requests_.rethrow_book_read_failure();
    auto& windows = *requests_.instance_->windows;
    windows.hash_prefix = execution;
    windows.hash_lots = suffix;
    engine.last_script_continuation_hash_ = execution;
    engine.last_script_continuation_valid_ = true;
    if (engine.broker_state_hash_recording_) {
        engine.prepare_recorded_hash();
        engine.broker_state_hashes_.push_back(engine.broker_state_hash());
    }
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
    record_report_point(engine, script_bar_ts);
    return true;
}

void NativeExecutionConsumer::record_report_point(
        NativeStrategyHost& engine, int64_t report_ts) const {
    engine.retire_report_sink_hashes();
    engine.record_equity_point(report_ts);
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
        int interval_index, double account_fx) const {
    const bool was_long = engine.position_side_ == PositionSide::LONG;
    // O1 R12: begin builds and validates each row in lot order, retaining any
    // host-owned excursion answer before publishing the terminal generation.
    // Report construction rebuilds from those facts without replaying a host
    // callback. The terminal generation keeps its own net of the two sums.
    // A second mark (without an intervening clear) replaces the generation,
    // exactly as clear+append did at both call sites.
    engine.range_end_trades_.begin(mark_price, mark_time_ms, interval_index,
                                   account_fx, was_long, engine.pyramid_entries_.size());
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
// uses the opening rate of the chart bar that supplied the price.
void NativeExecutionConsumer::record_open_position_report_rows(NativeStrategyHost& engine) const {
    const auto* spec = spec_ptr();
    if (!spec || spec->report_policy != NativeReportPolicy::KernelRecorded
        || !spec->report_open_position_at_end) return;
    engine.range_end_trades_.clear();
    if (engine.position_side_ == PositionSide::FLAT || engine.pyramid_entries_.empty()) return;
    if (!std::isfinite(engine.current_bar_.close)) return;
    const auto* last = engine.last_equity_point();
    (void)append_open_position_report_rows(
        engine, engine.chart_close_mark(),
        last ? last->time_ms : engine.current_bar_.timestamp,
        engine.bar_index_, engine.active_account_currency_fx());
}

void NativeExecutionConsumer::deliver_aggregate_calculation(
        NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& base) {
    calculating_bar_ = bar;
    calculating_bar_.timestamp = calculation_time(base);
    calculating_bar_has_ = true;
    callback_context_ = NativeDecisionContext{};
    callback_context_.sub_index = 0;
    callback_context_.sub_count = 1;
    callback_context_.is_terminal_sub_bar = true;
    callback_context_.sub_bar_open_ms = base.open_ms;
    callback_context_.script_bar_open_ms = base.open_ms;
    present_session_day(callback_context_, base.open_ms);
    const int64_t close_time = calculating_bar_.timestamp;
    const auto* spec = spec_ptr();
    raise_floor(close_time);
    engine.current_bar_ = bar;
    engine.bar_index_ = base.interval_index;
    engine.current_bar_.timestamp = close_time;
    clear_partial();
    // A live bar's closing message is the next print: the close's halt for
    // every order. Its fills and look come before the calculation; a call
    // still waiting after the calculation trades there, at the close (3a).
    if (spec && spec->close_execution == NativeCloseExecution::NextEligiblePoint) {
        NativeCoordinate at = base;
        at.effective_time_ms = std::max(close_time, decision_floor());
        at.source_price_time_ms = script_.latest_close_ms;
        at.path_phase = NativePathPhase::Close;
        match_point(engine, live_close_point(engine, at, NativePriceProvenance::ObservedPrint, bar.close));
        if (failed()) return;
    }
    NativeCoordinate calc = base;
    calc.ordinal = take_ordinal(engine);
    calc.effective_time_ms = close_time;
    calc.source_price_time_ms = script_.latest_close_ms;
    calc.provenance = NativePriceProvenance::Calculation;
    calc.path_phase = NativePathPhase::None;
    invoke_callback(engine, bar, calc);
    if (failed()) return;
    if (spec && spec->close_execution == NativeCloseExecution::AfterCalculation) {
        NativeCoordinate at = calc;
        // The last print supplies the price, but the slot may have closed
        // later. Match no earlier than the orders born in the calculation.
        at.effective_time_ms = std::max(close_time, decision_floor());
        at.path_phase = NativePathPhase::Close;
        match_point(engine, live_close_point(engine, at,
                                             NativePriceProvenance::AfterCalculationClose, bar.close));
        if (failed()) return;
    }
    record_script_report_point(engine, base.open_ms);
    retire_journal();
}

// The lazy seal. A script interval none of its own inputs sealed -- a session
// close clips it short of its nominal end (the last "60" of a 09:30-16:00
// session, every "D" over an intraday input), or the feed has a hole over its
// last slot -- is sealed by the first input of a LATER interval, as
// LazyComplete, before that input contributes anything: the calculation runs
// with the bucket exactly as its own contributing inputs left it. False only
// when that calculation failed.
bool NativeExecutionConsumer::seal_stale_script(NativeStrategyHost& engine,
                                                std::int64_t script_key) {
    if (!script_.has_data || script_.sealed || script_.key == script_key) return true;
    seal_script(engine, NativeCompletionKind::LazyComplete);
    if (failed()) return false;
    script_ = ScriptBucket{};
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
    script_.sealed = true;
    script_.has_data = false;
    ++next_script_index_;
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

bool NativeExecutionConsumer::final_script_session_closed(
        bool listed_days, std::optional<std::int64_t> stamp) const noexcept {
    if (!script_.has_data || script_.sealed || !last_accepted_input_) return false;
    std::optional<std::int64_t> print;
    if (script_.first_index == script_.last_index) print = script_.first_source_time_ms;
    try {
        // A nominally unfinished bucket can be complete at the calendar's
        // final traded input; a feed that merely stops mid-interval is not.
        const auto input = stamp ? ended_with_row(*last_accepted_input_, *stamp) : *last_accepted_input_;
        if (listed_days) return script_trading_ends(script_.interval, input, print);
        return native_calendar::trading_ends_with(calendar_, script_.interval, input,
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
        || script_trading_ends(script, ended_with_row(input, stamp), stamp);
}

std::optional<native_calendar::NativeInterval> NativeExecutionConsumer::cut_start_period() const {
    if (!selected_epoch_.admitted_selected || run_is_stream_) return std::nullopt;
    const auto start = selected_epoch_.admitted_window.start_ms;
    const auto period = script_period_.source ? script_interval_at(start)
        : native_calendar::interval_containing(calendar_, script_tf_, start, calendar_memo_);
    if (!period) return std::nullopt;
    return native_calendar::start_period_inputs(period, chart_label(day_labels_, period->open_ms),
        calendar_, script_tf_, input_tf_, uses_raw_label_partition(), start, calendar_memo_);
}

// Input counts advance after dispatch. Seed the balance before the first
// price in the window, including when that price comes from a live tick.
void NativeExecutionConsumer::select_equity_window(
        NativeStrategyHost& engine, std::int64_t label) const noexcept {
    if (!selected_epoch_.admitted_selected) return;
    const auto& window = selected_epoch_.admitted_window;
    if (selected_preroll(label) || label >= window.end_ms)
        engine.window_low_ = std::numeric_limits<double>::infinity();
    else if (!std::isfinite(engine.window_low_)) {
        engine.window_low_ = engine.window_peak_ = engine.closed_money(
            engine.current_equity(), engine.open_entry_fees(engine.pyramid_entries_));
    }
}

// The selected window's consumption counts (declared with the seal helpers).
// The flag load is all an OFF handle pays. The admission reset in
// admit_selected_generation zeroes the counts per generation and the counts
// getter alone attaches the three identities, so nothing here is copied from a
// planner's expectation: each increment is one primary input or script callback
// that actually completed. The window starts at T, the row or label at or after
// it is window, any before it pre-roll.
void NativeExecutionConsumer::count_selected_input(const Bar& bar) noexcept {
    if (!selected_epoch_.admitted_selected) return;
    pf_selected_window_counts_v1& counts = selected_epoch_.counts;
    ++counts.fed_input_bars;
    if (selected_preroll(bar.timestamp)) {
        ++counts.preroll_input_bars;
    } else {
        ++counts.window_input_bars;
        // With no fill, use the first window open, never a pre-roll price.
        if (!selected_has_window_input_) {
            selected_has_window_input_ = true;
            selected_first_open_ = bar.open;
        }
        selected_last_close_ = bar.close;
    }
}

void NativeExecutionConsumer::count_selected_script(const Bar& bar, std::int64_t label) noexcept {
    if (!selected_epoch_.admitted_selected) return;
    pf_selected_window_counts_v1& counts = selected_epoch_.counts;
    ++counts.fed_script_bars;
    if (selected_preroll(label)) {
        ++counts.preroll_script_bars;
    } else {
        // A chart bar can have other prices than its inputs, or no input at all.
        if (counts.window_script_bars++ == 0) selected_first_open_ = bar.open;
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

bool NativeExecutionConsumer::contribute_input(
        NativeStrategyHost& engine, const Bar& bar,
        const native_calendar::NativeInterval& interval,
        int index, InputContribution kind) {
    native_calendar::NativeInterval script_interval;
    if (!read_script_interval(interval.open_ms, script_interval)) {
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
    // Only a print can open an observed slot, so its last print time is always known.
    const int64_t source_close = (kind == InputContribution::ConfirmedBar)
        ? std::max(interval.last_traded_close_ms, interval.next_period_open_ms)
        : last_print_time_ms_;
    const int64_t source_open = (kind == InputContribution::ConfirmedBar)
        ? bar.timestamp : last_print_time_ms_;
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
    observed_input_cursor_ = interval.open_ms;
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
        : interval.next_period_open_ms >= script_.interval.next_period_open_ms;
    const int before = next_script_index_;
    if (exhausted) {
        seal_script(engine, NativeCompletionKind::Confirmed);
        if (failed()) return false;
        script_ = ScriptBucket{};
    }
    // A chart bar can close at another price than its last input. Once it is
    // calculated, its own close is the last one, and the report reads it here.
    const double close = next_script_index_ == before ? bar.close : engine.current_bar_.close;
    engine.current_bar_ = bar;
    engine.current_bar_.close = close;
    engine.bar_index_ = latest_script_index();
    next_interval_index_ = index + 1;
    if (!failed()) {
        ++engine.diag_input_bars_processed_;
        count_selected_input(engine.current_bar_);
    }
    return !failed();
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
    auto* host = native_host(engine);
    if (host == nullptr) {
        fail(engine, NativeFailure{NativeFailureCode::Contract,
                                   NativeFailureOperation::Begin});
        render(engine, "native timeframe subscriptions require a native strategy host");
        return false;
    }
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
            engine.security_eval_states_.back().aggregator.set_hours_end_bars(hours_end_series_bars_);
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

    const auto drain = [&](std::int64_t horizon, bool contributed = false,
                           std::int64_t input_ms = 0,
                           std::optional<std::int64_t> next_ms = std::nullopt) {
        while (true) {
            if (!check_fixed_subscription_input(engine, index)) return false;
            auto bucket = engine.next_native_fixed_security_bar(
                state, horizon, input_ms, next_ms);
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
            state.aggregator.observe_fixed(clock, observation);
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
            return drain(horizon_ms, contributed, observed_ms,
                         contributed ? next_feed_ms : std::nullopt) && !failed();
        }
    }
    return drain(horizon_ms) && !failed();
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
    const auto start = [&] {
        subscription.bucket_first_index = index;
        subscription.bucket_first_ms = input.timestamp;
    };
    // Most inputs only join the bucket. The last whole step said how far that goes.
    if (next && *next > input.timestamp && state.aggregator.merges(subscription.merges, *next)) {
        if (subscription.bucket_first_index < 0) start();
        ++state.feed_count;
        state.current_bar = state.aggregator.merge(input);
        state.current_sub_bar_count = state.aggregator.merged_bars();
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
    if (subscription.bucket_first_index < 0) start();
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
    if (!result.is_complete) return true;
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
    // How far the inputs of a series only join its bucket stands until the
    // calendar can answer otherwise.
    {
        auto& calendar = *live.series_calendar;
        const internal::TradingCalendarScope trading_days(
            nullptr, &engine.daily_stamp_calendar_, &engine.syminfo_, nullptr, &calendar.answers);
        const auto mark = internal::TradingCalendarScope::mark(engine.daily_stamp_calendar_);
        if (!mark.generation || !(mark == calendar.mark)) {
            for (auto& subscription : subscriptions_) subscription.merges = {};
            calendar.mark = mark;
        }
    }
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

// FP6: a declared curve supports confirmed-bar streams. Each chart
// bar uses its opening quote, just as it does in batch.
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
    // Publish before the expression runs so its argument and series read agree.
    auto& state = engine.security_eval_states_[static_cast<std::size_t>(subscription.sec_id)];
    const auto& bucket = completed.bar;
    subscription.latest = bucket;
    engine.evaluate_security_completion(state, bucket, completed.input_count, completed.ambient);
    if (!native_host(engine)) return true;
    NativeTimeframeBarContext context;
    context.subscription = subscription.index;
    const auto& built_from = subscription.auxiliary && auxiliary_tf_ ? *auxiliary_tf_ : input_tf_;
    const auto period = state.aggregator.late_open_period(first_contributing_ms, engine.daily_stamp_calendar_);
    const auto interval = period
        ? native_calendar::interval_containing(calendar_, subscription.tf, built_from,
            first_contributing_ms, native_calendar::PeriodBounds{period->open, period->close})
        : native_calendar::interval_containing(calendar_, subscription.tf, built_from,
            first_contributing_ms, calendar_memo_);
    if (interval) context.interval = *interval;
    context.completion = completion;
    context.delivered_at_ms = delivered_at_ms;
    return invoke_timeframe_callback(engine, bucket, context);
}

bool NativeExecutionConsumer::invoke_timeframe_callback(
        NativeStrategyHost& engine, const Bar& bucket, const NativeTimeframeBarContext& context) {
    auto* host = native_host(engine);
    if (host == nullptr) return true;
    in_callback_ = true;
    try {
        detail::ListLimitsScope list_policy(*list_limits_);
        detail::MapBarContextScope map_bar(&engine.bar_index_);
        host->on_native_timeframe_bar(bucket, context);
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
                calendar_, input_tf_, bar.timestamp, calendar_memo_)) {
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

bool NativeExecutionConsumer::consume_confirmed_input(NativeStrategyHost& engine, const Bar& bar,
                                                      int index, bool last) {
    (void)last;
    processing_input_ = true;
    const auto* running = std::get_if<NativeRunning>(&state_);
    const bool realtime_labels = running && running->phase == NativeRunPhase::Realtime;
    const bool tolerant_realtime = legacy_tolerant_slot_labels() && realtime_labels;
    // Both looks for a missing bar begin here.
    const auto quiet = quiet_until();
    std::optional<std::int64_t> calendar_successor;
    // The calendar says where the next bar opens, for every period and count.
    // A raw partition does not retain it, so ask from the accepted label.
    if (realtime_labels && last_accepted_input_ && native_calendar::follows_without_gap(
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
    // This input's own copy: no callback can edit it, and the clock moves on.
    native_calendar::NativeInterval input_slot;
    const auto* interval = read_input_interval(bar.timestamp, input_slot) ? &input_slot : nullptr;
    if (!interval) {
        processing_input_ = false;
        present_refusal(engine, "native input is not aligned",
                        RunFailureCode::stream_input_rejected);
        return false;
    }
    const bool canonical_labels = !legacy_tolerant_slot_labels() || realtime_labels;
    // A period can begin with days without trading. A feed's bar then has the
    // opening of a later day.
    if (canonical_labels && !(tolerant_realtime && calendar_successor)
        && !native_confirmed_bar_label_admitted(*interval, bar.timestamp)) {
        processing_input_ = false;
        present_refusal(engine, "native confirmed bar timestamp is not a canonical slot label",
                        RunFailureCode::chart_bars_rejected,
                        {{"field", "timestamp"}, {"reason", "not_canonical_slot"}});
        return false;
    }
    if (last_accepted_input_) {
        if (canonical_labels
            && interval->open_ms <= last_accepted_input_->open_ms) {
            processing_input_ = false;
            present_refusal(engine, "native duplicate overlapping input slot",
                            RunFailureCode::stream_input_rejected);
            return false;
        }
        if (canonical_labels && realtime_labels) {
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
                processing_input_ = false;
                const auto missing = native_calendar::missing_bar(calendar_, engine.syminfo_, input_tf_,
                    last_accepted_input_->open_ms, bar.timestamp, calendar_memo_, quiet);
                present_refusal(engine, native_calendar::gap_text("native stream has an in-session gap", calendar_,
                    input_tf_, missing, calendar_memo_).c_str(), RunFailureCode::stream_input_rejected);
                return false;
            }
        }
    }
    label_live_bar(bar.timestamp);
    NativeInputContext input_context;
    if (!read_script_interval(interval->open_ms, input_context.script_interval)) {
        processing_input_ = false;
        present_refusal(engine, "native script interval lookup failed");
        return false;
    }
    const int64_t script_open = input_context.script_interval.open_ms;
    input_context.input_interval = *interval;
    input_context.input_index = index;
    input_context.completes_script_interval =
        interval->next_period_open_ms >= input_context.script_interval.next_period_open_ms;
    // A window can end inside a chart slot. Keep its trading end, but
    // finish only after the last input with this chart open.
    if (script_tf_.is_fixed() && aggregates_input() && calendar_.has_grid_marks()) {
        if (script_.has_data && script_.key == script_open)
            input_context.script_interval = script_.interval;
        const auto& slot = input_context.script_interval;
        input_context.completes_script_interval = interval->next_period_open_ms >= slot.next_period_open_ms;
        if (input_context.completes_script_interval && slot.next_input_open_ms > slot.next_period_open_ms) {
            const auto next = subscription_next_input_ms(index);
            if (next && *next < slot.next_input_open_ms) {
                const auto owner = script_interval_at(*next);
                if (owner && owner->open_ms == slot.open_ms)
                    input_context.completes_script_interval = false;
            }
        }
    }
    const AcceptedInput accepted{input_context, bar, bar.timestamp, *interval};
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
    select_equity_window(engine, script_open);
    if (engine.runtime_contexts().history_enabled()) {
        if (run_is_stream_)
            engine.runtime_contexts().append_live(bar);
        else
            engine.runtime_contexts().accept_batch(static_cast<std::uint64_t>(index) + 1);
    }
    const bool native_fixed = std::any_of(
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
    if (!subscriptions_.empty()) {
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
        if (!pump_timeframe_subscriptions(engine, bar, index, *interval)) {
            processing_input_ = false;
            return false;
        }
    }
    last_accepted_input_ = *interval;
    last_price_ = bar.close;
    has_last_price_ = true;
    if (!contribute_input(engine, bar, *interval, index, InputContribution::ConfirmedBar)) {
        processing_input_ = false;
        return false;
    }
    processing_input_ = false;
    return !failed();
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
        ~PumpView() {
            consumer.pump_bars_ = nullptr;
            consumer.pump_n_ = 0;
            consumer.pumped_last_index_ = -1;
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
    // Resolve the cut period once.
    const auto start = selected_epoch_.admitted_window.start_ms;
    const auto start_period = cut_start_period();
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
        for (int i = 0; i < n || next_chart != chart_only.end();) {
            // Between inputs, even a pending aggregate is at a stable boundary:
            // its previous input has finished and no callback is in flight.
            if (!check_sigterm_abort(engine, true)) return;
            if (i != 0 && !check_abort(engine, NativeFailureOperation::Input)) return;
            if (next_chart != chart_only.end() && (i == n || next_chart->timestamp < bars[i].timestamp)) {
                const Bar& bar = *next_chart++;
                if (native_calendar::in_partial_start_period(start_period, start, bar.timestamp)) continue;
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
            if (native_calendar::in_partial_start_period(start_period, start, bars[i].timestamp)) {
                ++i;
                continue;
            }
            if (engine.metrics_streaming_.fold) {
                auto& boundary = engine.metrics_streaming_.receipt.stop_boundary;
                boundary.completed_marks = engine.metrics_streaming_.points;
                boundary.input_index = i;
                boundary.kind = metrics::MetricsStopBoundaryKindV1::IntraBar;
            }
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
            ++i;
            presize_logs(static_cast<std::size_t>(i));
        }
        // stream_begin uses this pump for Warmup too. Its pending bucket must
        // carry into Realtime; only a complete batch ends its input here.
        const auto* running = std::get_if<NativeRunning>(&state_);
        const bool session_closed = n > 0 && final_script_session_closed(true, bars[n - 1].timestamp);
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
    (void)check_abort_or_projection(engine, NativeFailureOperation::Input);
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
        if (!preflight_bars(engine, input_bars, n_input, false) || !preflight_intrabar_path(engine)) return;
        engine.syminfo_.tick_table = syminfo.tick_table;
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
        if (auto* schedule = dynamic_cast<StreamCalculationSchedule*>(&engine))
            running_calculations_ = schedule->accepts_running_calculation();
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
        }
        select_input_mode(InputMode::ConfirmedBars);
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
        if (has_floor_ && tick.timestamp < decision_floor_ms_) {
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
        const bool in_forming = has_forming_ && forming_.timestamp == interval->open_ms;
        if (last_accepted_input_ && interval->open_ms <= last_accepted_input_->open_ms
            && !in_forming) {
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
            const auto* spec = spec_ptr();
            // The early close is a live close too: the same halt as above.
            if (spec && spec->close_execution == NativeCloseExecution::NextEligiblePoint) {
                NativeCoordinate at = calc;
                at.path_phase = NativePathPhase::Close;
                match_point(engine, live_close_point(engine, at, NativePriceProvenance::ObservedPrint,
                                                     forming_.close));
                if (failed()) return false;
            }
            calc.ordinal = take_ordinal(engine);
            invoke_callback(engine, forming_, calc);
            if (failed()) return false;
            if (spec && spec->close_execution == NativeCloseExecution::AfterCalculation) {
                match_point(engine, live_close_point(engine, calc,
                                                     NativePriceProvenance::AfterCalculationClose,
                                                     forming_.close));
            }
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

bool NativeExecutionConsumer::finalize_elapsed_input(NativeStrategyHost& engine,
                                                     int64_t through_ms) {
    // Only a print opens an input. Close that one before the next delivery,
    // however many empty intervals lie between them.
    if (!has_forming_ || forming_.timestamp >= through_ms) return true;
    const auto interval = input_interval_resolved(last_print_time_ms_);
    if (!interval || interval->next_period_open_ms > through_ms) return true;
    return finalize_observed_tick_slot(engine, *interval, NativeCompletionKind::Confirmed);
}

// A run on trades ends. Quiet time makes no bar, so the last input can lie long
// before the time last said. A script bar that had trading by then and has none
// left, by the hours and the dates that the run lists, is over.
bool NativeExecutionConsumer::finalize_last_bar(NativeStrategyHost& engine) {
    const auto slot = has_forming_ ? input_interval_resolved(last_print_time_ms_) : std::nullopt;
    const auto bar = script_.has_data ? std::optional(script_.interval)
        : slot ? script_calendar_interval(slot->open_ms) : std::nullopt;
    if (!bar) return true;
    const auto minute = native_calendar::parse_timeframe("1");
    const auto next_trading = [&](int64_t ms) {
        // An evening beside a day off can still trade. Up to `never` it is due.
        constexpr int64_t never = std::numeric_limits<int64_t>::max();
        return native_calendar::next_open_with_bars(calendar_, engine.syminfo_, *minute, ms, never, never,
                                                    calendar_memo_);
    };
    const int64_t said = decision_floor_ms_;
    if (next_trading(bar->open_ms) >= said || next_trading(said) < bar->next_period_open_ms) return true;
    PumpScope pump(*this);
    processing_input_ = true;
    bool ok = true;
    // A print at the very close belongs to the bar. One in closed hours doesn't.
    if (slot && next_trading(last_print_time_ms_ == slot->open_ms ? slot->open_ms - 1 : slot->open_ms) < said)
        ok = finalize_observed_tick_slot(engine, *slot, NativeCompletionKind::Confirmed);
    if (ok && script_.has_data) {
        seal_script(engine, NativeCompletionKind::Confirmed);
        script_ = ScriptBucket{};
    }
    processing_input_ = false;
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
    if (!running_calculations()) engine.current_bar_.timestamp = saved_time;
    else trade_waiting_margin(engine, margin_reply(calc, quote.price, NativePathPhase::None));
    processing_input_ = false;
    return !failed();
}

bool NativeExecutionConsumer::deliver_tick(NativeStrategyHost& engine, const TradeTick& tick) {
    processing_input_ = true;
    select_input_mode(InputMode::ObservedTicks);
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
    if (opens_script_bar) {
        callback_context_ = tick_context.decision;
        callback_context_.sub_bar_open_ms = script_open_ms;
        const Bar open_bar{tick.price, tick.price, tick.price, tick.price, 0.0, script_open_ms};
        deliver_bar_open_checks(engine, open_bar, point);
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
    const auto before = recalculations_;
    if (!match_discrete(engine, point, opens_script_bar)) {
        processing_input_ = false;
        return false;
    }
    raise_floor(tick.timestamp);
    if (!closed) recalculate_at_point(engine, tick_bar, point);
    if (recalculations_ != before) trade_waiting_margin(engine, point);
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
            if (!running_calculations_.has_value()) return true;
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
        if (has_floor_ && timestamp_ms < decision_floor_ms_) {
            present_refusal(engine, "native time advance regresses the decision floor");
            return false;
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
        // Behind a pushed bar the time only says that nothing traded up to it: a bar is
        // complete when the next one comes.
        if (input_mode_ != InputMode::ConfirmedBars) {
            PumpScope pump(*this);
            if (has_forming_) {
                processing_input_ = true;
                const bool ok = finalize_elapsed_input(engine, timestamp_ms);
                processing_input_ = false;
                if (!ok) return false;
            }
            if (script_.has_data && !script_.sealed
                && timestamp_ms >= script_.interval.next_period_open_ms) {
                processing_input_ = true;
                seal_script(engine, NativeCompletionKind::Confirmed);
                script_ = ScriptBucket{};
                processing_input_ = false;
                if (failed()) return false;
            }
        }
        if (!check_abort_or_projection(engine, NativeFailureOperation::Stream)) return false;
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
        // Without finished bars the time last said ends the bar on a listed day too.
        const bool timed = heard && input_mode_ != InputMode::ConfirmedBars;
        if (timed && !finalize_last_bar(engine)) return false;
        const bool seal_session_tail = finalize_partial_input_bar || heard;
        if ((finalize_partial_input_bar && has_forming_)
            || (seal_session_tail && final_script_session_closed(!timed))) {
            PumpScope pump(*this);
            if (finalize_partial_input_bar && has_forming_) {
                auto forming_interval = native_calendar::interval_containing(
                    calendar_, input_tf_, forming_.timestamp, calendar_memo_);
                if (forming_interval) {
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
        if (auto* schedule = dynamic_cast<StreamCalculationSchedule*>(&engine);
            partial_has_ && schedule) {
            // Settle the running bar without requesting a script read.
            PumpScope pump(*this);
            const auto saved_time = engine.current_bar_.timestamp;
            const auto ordinal = callback_context_.coordinate.ordinal;
            enter_point_frame(engine, {callback_context_, partial_.close,
                              NativeCurrentQuoteKind::MarketDecision, last_driver_ordinal_},
                              CallbackPhase::Tick);
            schedule->finish_stream_prices(partial_);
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

template<class Issue>
void NativeExecutionConsumer::issue_at_call(
        NativeStrategyHost& engine, std::uint64_t previous, const Issue& issue) {
    const auto* view = current_point();
    auto at = current_frame_ ? current_frame_->point.decision.coordinate : callback_context_.coordinate;
    if (at.provenance != NativePriceProvenance::ObservedPrint) return issue();
    const double price = view ? view->price : calculating_bar_.close;
    const auto notify = [&](NativeOrderLink::Activations& due, std::size_t first) {
        // An arm follows acceptance on the same print. It does not give
        // working orders another turn or change the print's source time.
        at.ordinal = take_ordinal(engine);
        at.effective_time_ms = std::max(at.effective_time_ms, decision_floor());
        const double tick = due[first].at;
        deliver_turn(engine, {at, tick, {}}, tick, false, due, nullptr, {}, first);
    };
    orders_->at_print(price, previous, std::cref(issue), std::cref(notify));
}

void NativeExecutionConsumer::place_installed(
        NativeStrategyHost& engine, const native_order::Request& request,
        const native_order::RequestHandle& handle, std::uint64_t previous,
        std::optional<NativeOrderLink::Quote>&& quoted) {
    try {
        issue_at_call(engine, previous, [&] {
            if (auto live = requests_.hold_live(handle))
                orders_->place(*live, previous, std::move(quoted),
                               [this](auto peer) { queue_group_member(peer); });
        });
        record_pre_open_birth(request, handle);
        record_activation_birth(engine, handle);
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

native_order::SubmitResult NativeExecutionConsumer::submit_with_surface(
        NativeStrategyHost& engine, const native_order::Request& request,
        native_order::CommandSurface surface) {
    if (!commands_allowed()) {
        throw std::runtime_error("native submit refused outside allowed phase");
    }
    native_order::PreparedSubmit prepared;
    native_order::CommandInstalled<native_order::SubmitResult> ok;
    std::optional<NativeOrderLink::Quote> quoted;
    try {
        CommandOpeningObservations external(*this, engine, request);
        const auto ctx = make_command_context(engine, request, surface, external, quoted);
        if (direct_mutation_) {
            ok = requests_.apply_submit_at(
                request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_,
                engine.native_quantity_tolerance_, native_order::RequestOrigin::Host);
        } else {
            prepared = requests_.prepare_submit_at(
                request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_,
                engine.native_quantity_tolerance_, native_order::RequestOrigin::Host);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    if (!direct_mutation_) {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
            render(engine, "native submit produced no preparation");
            throw std::runtime_error("native submit produced no preparation");
        }
        auto installed = requests_.install_submit(std::move(prepared));
        if (const auto* err = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command,
                                       0, static_cast<uint32_t>(*err)});
            render(engine, "native submit install failed");
            throw std::runtime_error("native submit install failed");
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::SubmitResult>>(
                installed));
    }
    note_install(ok.events);
    if (ok.result.status == native_order::SubmitStatus::Accepted) {
        ++engine.next_order_incarnation_;
        if (ok.result.handle)
            place_installed(engine, request, *ok.result.handle, 0, std::move(quoted));
    }
    return std::move(ok.result);
}

native_order::ReplaceResult NativeExecutionConsumer::replace_with_surface(
        NativeStrategyHost& engine, const native_order::RequestHandle& target,
        const native_order::Request& request, native_order::CommandSurface surface,
        native_order::ReplaceOptions options) {
    if (!commands_allowed()) {
        throw std::runtime_error("native replace refused outside allowed phase");
    }
    native_order::PreparedReplace prepared;
    native_order::CommandInstalled<native_order::ReplaceResult> ok;
    std::optional<NativeOrderLink::Quote> quoted;
    try {
        CommandOpeningObservations external(*this, engine, request);
        const auto ctx = make_command_context(engine, request, surface, external, quoted,
                                              target.incarnation);
        if (direct_mutation_) {
            ok = requests_.apply_replace_at(
                target, request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_,
                engine.native_quantity_tolerance_, options);
        } else {
            prepared = requests_.prepare_replace_at(
                target, request, ctx, engine.next_order_incarnation_, next_timeline_ordinal_,
                engine.native_quantity_tolerance_, options);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    native_order::EventId predicted;
    if (direct_mutation_) {
        predicted = native_order::EventId{requests_.identity(), ok.result.event_ordinal};
    } else {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
            render(engine, "native replace produced no preparation");
            throw std::runtime_error("native replace produced no preparation");
        }
        predicted = prepared.predicted_event_id();
        auto installed = requests_.install_replace(std::move(prepared));
        if (const auto* err = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command,
                                       predicted.ordinal, static_cast<uint32_t>(*err)});
            render(engine, "native replace install failed");
            throw std::runtime_error("native replace install failed");
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::ReplaceResult>>(
                installed));
    }
    const auto predicted_status = ok.result.status;
    note_committed_events(ok.events);
    // A pre-open birth belongs to the replaced definition, even when the
    // successor keeps its handle.
    const bool kept_handle = predicted_status == native_order::ReplaceStatus::Replaced
        && options.keep_handle;
    if (kept_handle) {
        detail::NativeHandles births(requests_.instance_->policy.order_cache_bytes,
            requests_.instance_->windows->pre_open, pre_open_births_);
        births.erase_if([&](const auto& row) { return row == target; });
    }
    // A replacement ends the old definition. Only the successor below
    // can receive a grant, even when both definitions use the same handle.
    if (predicted_status == native_order::ReplaceStatus::Replaced) revoke_activation_birth(target);
    if (predicted_status == native_order::ReplaceStatus::Replaced && ok.result.successor) {
        const auto* successor = requests_.find_live(*ok.result.successor);
        if (successor && std::holds_alternative<native_order::CohortClose>(successor->authority)) {
            // A resting cohort replacement changes trigger/definition facts,
            // not the physical opening roster captured by this derived view.
            // Preserve it across ordinary source bracket reissues; dependency
            // mutations below still clear it through install_mutation().
            retarget_cohort_target_cache(target, *ok.result.successor);
        } else {
            clear_cohort_target_cache();
        }
    } else if (predicted_status != native_order::ReplaceStatus::NotWorking) {
        clear_cohort_target_cache();
    }
    catch_up_timeline();
    if (predicted_status == native_order::ReplaceStatus::Replaced) {
        // A re-price takes the number a successor would have been issued, so
        // the counter moves either way.
        ++engine.next_order_incarnation_;
        if (ok.result.successor) {
            place_installed(engine, request, *ok.result.successor, target.incarnation, std::move(quoted));
        }
        // The request a re-price kept is still the parent its waiting
        // children wait on.
        if (!kept_handle || !requests_.instance_->windows->due.empty()) {
            try {
                drain_parent_terminal(engine, predicted, target, NativeFailureOperation::Command);
            } catch (const std::exception& e) {
                fail(engine, NativeFailure{NativeFailureCode::Allocation,
                                           NativeFailureOperation::Command, predicted.ordinal});
                render_exception(engine, e);
                throw;
            }
            if (failed()) {
                throw std::runtime_error("native replace dependency cleanup failed");
            }
        }
    }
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

native_order::CancelResult NativeExecutionConsumer::cancel(
        NativeStrategyHost& engine, const native_order::RequestHandle& target) {
    auto result = cancel_request(engine, target);
    if (orders_ && result.status == native_order::CancelStatus::NotWorking)
        orders_->cancel_requests(1, [&](std::size_t) { return target.incarnation; });
    return result;
}

native_order::CancelResult NativeExecutionConsumer::cancel_request(
        NativeStrategyHost& engine, const native_order::RequestHandle& target) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cancel refused outside allowed phase");
    }
    native_order::PreparedCancel prepared;
    native_order::CommandInstalled<native_order::CancelResult> ok;
    try {
        const auto [decision_time, decision_bar] = current_decision();
        if (direct_mutation_) {
            ok = requests_.apply_cancel(target, next_timeline_ordinal_,
                                        native_order::CancelReason::User,
                                        decision_time, decision_bar);
        } else {
            prepared = requests_.prepare_cancel(target, next_timeline_ordinal_,
                                                native_order::CancelReason::User,
                                                decision_time, decision_bar);
        }
    } catch (const std::exception& e) {
        fail(engine, NativeFailure{NativeFailureCode::Allocation, NativeFailureOperation::Command});
        render_exception(engine, e);
        throw;
    }
    native_order::EventId predicted;
    if (direct_mutation_) {
        predicted = native_order::EventId{requests_.identity(), ok.result.event_ordinal};
    } else {
        if (!prepared) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command});
            render(engine, "native cancel produced no preparation");
            throw std::runtime_error("native cancel produced no preparation");
        }
        predicted = prepared.predicted_event_id();
        auto installed = requests_.install_cancel(std::move(prepared));
        if (const auto* err = std::get_if<native_order::InstallError>(&installed)) {
            fail(engine, NativeFailure{NativeFailureCode::Contract, NativeFailureOperation::Command,
                                       predicted.ordinal, static_cast<uint32_t>(*err)});
            render(engine, "native cancel install failed");
            throw std::runtime_error("native cancel install failed");
        }
        ok = std::move(std::get<native_order::CommandInstalled<native_order::CancelResult>>(
                installed));
    }
    const auto predicted_status = ok.result.status;
    note_install(ok.events);
    if (predicted_status == native_order::CancelStatus::Cancelled) {
        // A cancelled request is a dead handle: its open activation grant, if
        // it held one, goes with it.
        revoke_activation_birth(target);
        try {
            issue_at_call(engine, target.incarnation, [&] {
                orders_->cancel(target.incarnation, {}, [this](auto peer) { queue_group_member(peer); });
            });
            drain_parent_terminal(engine, predicted, target, NativeFailureOperation::Command);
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
    for (const auto& live : requests_.live()) {
        if (hidden_until_armed(live)) continue;
        NativeWorkingRequest row;
        row.definition = live.definition;
        row.remaining = project_live_remaining(live.remaining);
        row.trigger_state = live.trigger_state;
        out.push_back(std::move(row));
    }
    return out;
}

std::size_t NativeExecutionConsumer::cancel_all(NativeStrategyHost& engine) {
    // Cancelling an owner ends its waiting children in the same command, so
    // the answer is how many requests left the working book: exactly one
    // CancelledEvent each.
    const std::size_t before = requests_.live().size();
    if (commands_allowed() && orders_) orders_->withdraw();
    if (before == 0) return 0;
    detail::NativeHandles handles(requests_.instance_->policy.match_cache_bytes,
        engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
        &requests_.instance_->peaks.all);
    for (const auto& live : requests_.live()) handles.push_back(live.handle());
    // Bulk cancellation takes the live book, including peers awaiting
    // their turn. Release them before the per-handle working check.
    requests_.instance_->windows->due.clear();
    for (std::size_t i = 0; i < handles.size(); ++i) {
        const auto handle = handles[i];
        const auto* live = requests_.find_live(handle);
        if (!live) continue;
        // A repriced owner can follow its child. Give the owner the first
        // turn so its child ends with OwnerGone. Defer each handle only once.
        if (i < before && std::holds_alternative<native_order::Wait>(live->authority)) {
            handles.push_back(handle);
            continue;
        }
        cancel_request(engine, handle);
    }
    const std::size_t after = requests_.live().size();
    return before > after ? before - after : 0;
}

std::size_t NativeExecutionConsumer::cancel_where(NativeStrategyHost& engine,
                                                  std::string_view text,
                                                  NativeRequestField field) {
    // Only explicit targets count. Keep each target's peer list in the
    // same bounded store, after the targets in live book order.
    struct Row {
        native_order::RequestHandle handle;
        std::size_t next = std::string::npos;
    };
    detail::NativeRows<Row> handles(requests_.instance_->policy.match_cache_bytes,
        engine.report_sink_state_.scratch_dir, scratch_io_policy_run_,
        requests_.instance_ ? &requests_.instance_->peaks.named : nullptr);
    for (const auto& live : requests_.live()) {
        const auto& request = live.request();
        const std::string& value =
            field == NativeRequestField::Label ? request.label : request.comment;
        if (std::string_view(value) == text) handles.push_back({live.handle()});
    }
    const auto selected = handles.size();
    if (commands_allowed() && orders_) {
        orders_->cancel_requests(selected, [&](std::size_t i) { return handles[i].handle.incarnation; },
            [&](std::size_t i, auto peer) {
                auto target = handles[i];
                const auto next = target.next;
                target.next = handles.size();
                handles.push_back({{target.handle.run, peer}, next});
                handles.set(i, target);
            });
    }
    std::size_t cancelled = 0;
    for (std::size_t i = 0; i < selected; ++i) {
        const auto target = handles[i];
        const auto handle = target.handle;
        if (!requests_.find_live(handle)) continue;
        // Unmatched peers keep their place in the fill batch.
        requests_.instance_->windows->due.erase_if([&](const auto& row) { return row == handle; });
        // The usual single cancel drains these in priority order under its User event.
        for (auto j = target.next; j != std::string::npos; ) {
            const auto peer = handles[j];
            queue_group_member(peer.handle.incarnation);
            j = peer.next;
        }
        if (cancel_request(engine, handle).status == native_order::CancelStatus::Cancelled) ++cancelled;
    }
    return cancelled;
}

native_order::CohortHandle NativeExecutionConsumer::cohort_open(NativeStrategyHost& engine) {
    if (!commands_allowed()) {
        throw std::runtime_error("native cohort_open refused outside allowed phase");
    }
    try {
        const auto cohort = requests_.cohort_open();
        clear_cohort_target_cache();
        return cohort;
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
        requests_.cohort_add(cohort, std::move(origin));
        note_cohort_receipts();
        clear_cohort_target_cache();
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
        requests_.cohort_remove(cohort, std::move(origin));
        note_cohort_receipts();
        clear_cohort_target_cache();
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

// At every install, fold the terminal watermark, compact event records and new
// group receipts once, before retirement. Event and receipt indices are absolute.
void NativeExecutionConsumer::note_committed_events(
        const native_order::EventRange& events) noexcept {
    const std::size_t end = std::min(requests_.history_end(), events.first_index + events.count);
    for (std::size_t index = std::max(events.first_index, requests_.history_base());
         index < end; ++index) {
        const auto& event = requests_.history()[index - requests_.history_base()];
        const bool terminal = std::visit([](const auto& payload) {
            using Event = std::decay_t<decltype(payload)>;
            if constexpr (std::is_same_v<Event, native_order::CancelledEvent>
                          || std::is_same_v<Event, native_order::MatchRejectedEvent>) {
                return true;
            } else if constexpr (std::is_same_v<Event, native_order::ExecutionAppliedEvent>) {
                return payload.terminal;
            }
            return false;
        }, event);
        if (terminal) {
            terminal_receipt_high_water_ = std::max(
                terminal_receipt_high_water_, command_ordinal(event));
        }
    }
    StateFold records;
    records.run_base = requests_.identity().run_number;
    records.h = event_records_.h;
    StateFold roots;
    roots.run_base = records.run_base;
    roots.h = chain_roots_.h;
    std::uint64_t root_count = chain_roots_.count;
    const std::size_t base = requests_.history_base();
    for (std::size_t index = std::max<std::size_t>(event_records_.count, base);
         index < requests_.history_end(); ++index) {
        const auto& event = requests_.history()[index - base];
        hash_event_record(records, event);
        if (std::holds_alternative<native_order::ExecutionAppliedEvent>(event)) ++applied_events_;
        // v19-B: the chain index is durable cohort state, folded once per
        // replace successor, at the replace that names its root. A re-price
        // that kept its handle (the handle-preserving reissue change) adds no successor to the index
        // and folds nothing: the pair it would name was folded when the
        // handle was issued, and the index holds it once.
        if (const auto* replaced = std::get_if<native_order::ReplacedEvent>(&event)) {
            const auto& successor = replaced->successor_definition;
            if (successor && successor->root && !replaced->kept_handle()) {
                roots.u(successor->handle.incarnation);
                roots.u(successor->root->incarnation);
                ++root_count;
            }
        }
    }
    event_records_.h = records.h;
    event_records_.count = requests_.history_end();
    chain_roots_.h = roots.h;
    chain_roots_.count = root_count;
    // One install can finish at most one range. Fold it while it is still
    // resident so even the first continuation read needs no scratch reads.
    const auto issued = requests_.issued_incarnations();
    if (issued.size() > issued_ranges_.count + 1) {
        assert(issued.size() == issued_ranges_.count + 2);
        const auto range = issued[issued_ranges_.count];
        StateFold ranges;
        ranges.h = issued_ranges_.h;
        ranges.u(range.first);
        ranges.u(range.second);
        issued_ranges_.h = ranges.h;
        ++issued_ranges_.count;
    }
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

// The broker-state hash's closed rows (pineforge-broker-state/v21): each
// row's (entry_time, exit_time, entry_price, exit_price, qty, pnl), in the
// canonical bytes of BrokerStateHashSink, chained over the rows in order.
// A row is final once the applied notification of the execution that booked
// it has returned (closed_rows_final_): its host may still amend it while that
// callback runs -- the source host dates an aggregated chart's exit at the
// chart bar there -- and afterwards only by naming the first row it changed
// (closed_rows_amended; the source host's same-bar exit order does). Rows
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
    const bool sampled_up = !std::isnan(row.sampled_max_runup) && row.sampled_max_runup != row.max_runup;
    const bool sampled_down = !std::isnan(row.sampled_max_drawdown)
                           && row.sampled_max_drawdown != row.max_drawdown;
    if (sampled_up || sampled_down) {
        f.d(sampled_up ? row.sampled_max_runup : row.max_runup);
        f.d(sampled_down ? row.sampled_max_drawdown : row.max_drawdown);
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

NativeSetupResult NativeStrategyHost::configure_native(const NativeRunSpec& spec) {
    return NativeExecutionConsumer::bound(*this).configure(*this, spec);
}

NativeSetupResult NativeStrategyHost::configure_native_shared(std::shared_ptr<NativeRunSpec> spec) {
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
    return NativeExecutionConsumer::bound(*this)
        .series_bar(subscription);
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
    return NativeExecutionConsumer::bound(*this).submit(*this, request);
}

native_order::ReplaceResult NativeStrategyHost::replace(
        const native_order::RequestHandle& target, const native_order::Request& request) {
    return NativeExecutionConsumer::bound(*this).replace(*this, target, request);
}

native_order::SubmitResult NativeStrategyHost::submit_market(const native_order::Request& request) {
    return NativeExecutionConsumer::bound(*this).submit_market(*this, request);
}

native_order::ReplaceResult NativeStrategyHost::replace_market(
        const native_order::RequestHandle& target, const native_order::Request& request) {
    return NativeExecutionConsumer::bound(*this).replace_market(*this, target, request);
}

native_order::ReplaceResult NativeStrategyHost::replace(
        const native_order::RequestHandle& target, const native_order::Request& request,
        native_order::ReplaceOptions options) {
    return NativeExecutionConsumer::bound(*this).replace(*this, target, request, options);
}

native_order::CancelResult NativeStrategyHost::cancel(const native_order::RequestHandle& target) {
    return NativeExecutionConsumer::bound(*this).cancel(*this, target);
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
        .trail_state(*this, target);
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
    if (!NativeExecutionConsumer::bound(*this).mark_script_report_point(*this, report_ts))
        return false;
    // No fill counts for the largest position in such a run: its marks do.
    update_equity_extremes();
    return true;
}

NativePhysicalPosition NativeStrategyHost::physical_position() const {
    return NativeExecutionConsumer::bound(*this).position(*this);
}

// R5 gap lane N18: the book lot by lot. A read of what the engine already
// holds — the pyramid entries, their unconsumed entry fee and the excursion
// apply_excursion has sampled — marked at the caller's price with exactly the
// arithmetic marked_equity() and build_close_trade_with_costs() use, so a row
// reconciles bit-for-bit with the marked equity now and with the closed row
// later. Nothing is cached and nothing is written: this cannot move a hash.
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
    if (risk_limits() == nullptr) return state;
    state.blocked = risk_blocked();
    state.reason = risk_.run_block ? risk_.run_block
        : (state.blocked ? risk_.day_block : std::optional<native_order::RiskLimitKind>{});
    state.has_day = risk_.has_day;
    state.day_ordinal = risk_.day_ordinal;
    state.fills_today = risk_.fills_today;
    state.consecutive_loss_days = static_cast<std::uint32_t>(risk_.streak.count());
    state.peak_equity = risk_.peak_equity;
    if (risk_.day_open_equity) state.day_open_equity = *risk_.day_open_equity;
    return state;
}

std::optional<double> NativeExecutionConsumer::host_liquidation_price(
        const NativeStrategyHost& engine) const {
    // A host query uses the active chart bar's opening rate.
    if (!orders_) return std::nullopt;
    orders_->rate(engine.active_account_currency_fx());
    return orders_->liquidation_price();
}

std::optional<double> NativeExecutionConsumer::sized_units_preview(
        const native_order::Sized& sized, double price, double equity, double fx) const {
    const auto* spec = spec_ptr();
    if (!spec) return std::nullopt;
    const double cost = order_action::sizing_unit_value(price, spec->point_value, fx);
    return NativeOrderLink::size(sized, cost, equity, *spec);
}

double NativeStrategyHost::native_marked_equity(double mark) const {
    return NativeExecutionConsumer::bound(*this).marked(*this, mark);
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
    try {
        for (const auto& live : requests_.live()) {
            hash_definition(f, live.definition);
            if (f.read_failure) break;
            hash_remaining(f, live.remaining);
            hash_authority(f, live.authority);
            if (f.read_failure) break;
            hash_trigger_state(f, live.trigger_state);
            hash_allowance(f, live.allowance);
            hash_pending(f, live.pending);
            f.b(live.sizing_units.has_value());
            if (live.sizing_units) f.d(*live.sizing_units);
            f.b(live.sizing_scope.has_value());
            if (live.sizing_scope) f.d(*live.sizing_scope);
            f.b(live.sizing_price.has_value());
            if (live.sizing_price) f.d(*live.sizing_price);
            if (live.opening_fx) {
                f.u(native_order::LiveRequest::format_version);
                f.d(*live.opening_fx);
            }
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
    f.u(event_records_.count);
    f.u(event_records_.h);
    f.u(applied_events_);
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
        f.d(lot.entry_commission_account);
        f.d(lot.entry_commission_count);
        f.d(lot.max_runup);
        f.d(lot.max_drawdown);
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
    trades_.rebuild_close_totals(first_row);
    // The ledger has the sums of the rows as they stand now. It adds each trade
    // as it closes. After a changed profit it has gone back to its sum before
    // that row and added the later rows again, because subtracting the old
    // profit would not undo the rounding.
    const auto sums = report_closed_profit_sums();
    set_closed_profit_sums(sums);
}

// The host excursion and bracket-cause integration: the latch record_script_report_point takes at every
// kernel-recorded report point. Batch teardown moves the consumer into
// Completed after the last point, which would otherwise make the final scalar
// a different fold than the last recorded row.
std::uint64_t NativeStrategyHost::broker_state_hash_projection() const {
    const NativeExecutionConsumer& consumer = NativeExecutionConsumer::bound(*this);
    if (last_script_continuation_valid_) {
        return broker_state_hash_from_execution_hash(consumer.script_hash(last_script_continuation_hash_));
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

void NativeExecutionConsumer::retain_command_scratch_owner(
        CommandScratchBinding binding, std::shared_ptr<void> owner) noexcept {
    command_scratch_owners_[static_cast<std::size_t>(binding)] = std::move(owner);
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
    presentation_equity_tail_ = {};
    presentation_metric_equity_len_ = 0;
    presentation_metric_observations_ = 0;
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
    pf_equity_point_t ordinary_tail{};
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
                    engine.bars_in_market_, metric_observations, &engine.report_sink_state_.equity_prefix,
                    internal::ReportTradeRows::window(local.trades), engine.closing_equity(), engine.first_fill());
                engine.observe_metrics_curve_v1(curve, metric_equity_len, &local.metrics.equity);
            } else {
                internal::compute_report_metrics(
                    local.metrics, local.trades, local.trades_len,
                    local.equity_curve, metric_equity_len, local.net_profit,
                    engine.initial_capital_, engine.chart_timezone_,
                    selected_first_open_, selected_last_close_,
                    engine.bars_in_market_, metric_observations, &engine.report_sink_state_.equity_prefix,
                    internal::ReportTradeRows::window(local.trades), engine.closing_equity(), engine.first_fill());
                internal::visit_report_curve(local.equity_curve, metric_equity_len,
                    [&](const auto& curve) {
                        engine.observe_metrics_curve_v1(curve, metric_equity_len, &local.metrics.equity);
                    });
            }
        } else if (engine.report_sink_state_.equity_scratch) {
            engine.compute_report_sink_metrics(&local, metric_equity_len,
                engine.cache_policy_for_run().equity_curve_pages);
        } else {
            const auto extremes = engine.equity_extremes();
            internal::compute_report_metrics(
                local.metrics, local.trades, local.trades_len,
                local.equity_curve, metric_equity_len, local.net_profit,
                engine.initial_capital_, engine.chart_timezone_,
                engine.first_bar_open_, engine.current_bar_.close, engine.bars_in_market_,
                metric_equity_len, &extremes, internal::ReportTradeRows::window(local.trades),
                engine.closing_equity(), engine.first_fill());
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
        engine.account_unmarked_entries(local.metrics);
        // Omitted rows must never publish empty trade metrics. Judge after
        // the sink fold, which supplies trade metrics without resident rows.
        if (engine.report_mode_ != ReportMode::FULL
            && local.metrics.all.num_trades != local.total_trades
                - static_cast<int>(engine.range_end_trades_.size()))
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "summary trade metrics differ from the logical trade count");
        if (sink_trades) {
            // The sink view is borrowed for in-place range-end edits only.
            // Its count is bounded by the open lots; no history may be exposed.
            if (!sink_window && engine.report_sink_state_.equity_scratch) {
                if (local.equity_curve_len > 0) ordinary_tail = local.equity_curve[0];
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
        presentation_equity_tail_ = ordinary_tail;
        local.trades = nullptr;
        local.trades_len = 0;
    }
    presentation_ = local;
    presentation_metric_equity_len_ = metric_equity_len;
    presentation_metric_observations_ = metric_observations;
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

// The source adapter's reads (declared with the accessors above). The slot is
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

bool NativeExecutionConsumer::selected_window_admitted(
    const BacktestEngine& engine, pf_selected_window_config_v1* out) noexcept {
    const auto* consumer =
        static_cast<const NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
    if (out == nullptr || consumer == nullptr || !consumer->selected_epoch_.admitted_selected)
        return false;
    *out = consumer->selected_epoch_.admitted_window;
    return true;
}

void NativeExecutionConsumer::restore_report_sink_equity_curve(BacktestEngine& engine) {
    if (!engine.report_sink_state_.equity_scratch) return;
    // A selected generation owns only its window in scratch, never the full
    // execution history. Its completed capture owns the metric snapshot.
    if (engine.report_sink_state_.selected_equity_stream) return;
    const auto prefix = engine.report_sink_equity_scratch_region();
    const auto* held = engine.last_equity_point();
    const std::int64_t count = prefix.point_count + (held ? 1 : 0);
    auto* consumer = &bound(engine);
    auto& stores = consumer->row_stores();
    const bool captured = consumer->presentation_ready_
        && !consumer->selected_epoch_.admitted_selected;
    if (captured && consumer->presentation_metric_equity_len_ != count)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
            "ordinary sink capture differs from its restored equity curve");
    internal::ReportArray<pf_equity_point_t> copy(captured ? count : 0, stores.bytes,
        engine.report_scratch_directory(), engine.scratch_io_policy_for_run());
    internal::RowPrefix<pf_equity_point_t> cold;
    auto restored = cold.restore(count, stores.bytes, engine.report_scratch_directory(),
        engine.scratch_io_policy_for_run(),
        [&](std::size_t first, pf_equity_point_t* dst, std::size_t n) {
            const auto m = std::min(n, static_cast<std::size_t>(prefix.point_count) - first);
            if (m) report_sink::read_scratch_points(prefix, first, dst, m);
            if (m < n) dst[m] = *held;
            if (captured) {
                for (std::size_t i = 0; i < n; ++i)
                    copy.append(first + i + 1 == static_cast<std::size_t>(count)
                        ? consumer->presentation_equity_tail_ : dst[i]);
            }
        });
    auto* captured_curve = copy.finish();
    // All allocations and reads succeeded. Publish both arrays atomically
    // with respect to exceptions. Sink removal does not invoke this bridge.
    engine.equity_curve_.swap(restored);
    stores.equity = std::move(cold);
    if (captured) {
        internal::ReportArray<pf_equity_point_t>::release(consumer->presentation_.equity_curve);
        consumer->presentation_.equity_curve = captured_curve;
        consumer->presentation_.equity_curve_len = count;
    }
}

// Walk the FINAL recorded values through the selected latches.
// Presentation edits only the capture's bounded independent tail; the full
// metric curve is already in private scratch. E emission reads it in bounded
// chunks; the engine's held point is never edited by presentation.

bool NativeExecutionConsumer::selected_sink_equity_written(
        const NativeStrategyHost& engine) const noexcept {
    return presentation_sink_equity_written_ && engine.report_sink_state_.enabled
        && engine.report_sink_state_.writer != nullptr;
}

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
        const TradeLedger& rows, std::size_t phase_final, std::uint64_t money_folded,
        std::int64_t script_bar_open, std::optional<std::uint64_t> mutable_entry) const {
    const std::size_t base = rows.base();
    if (closed_rows_final_ < base || phase_final < base || money_folded < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "trade seal fold mark precedes the resident base");
    std::size_t tail = rows.size();
    if (tail - base > 1) {
        --tail;
        const auto last_exit = rows.seal_fields(tail).exit_time;
        while (tail > base && rows.seal_fields(tail - 1).exit_time == last_exit) --tail;
    }
    const std::size_t keep_from = tail > base ? tail - 1 : base;
    const auto limit = std::min<std::uint64_t>(
        std::min({keep_from, closed_rows_final_, phase_final}), money_folded);
    std::size_t next = base;
    for (; next < limit; ++next) {
        const auto row = rows.seal_fields(next);
        if (row.exit_time >= script_bar_open
            || (mutable_entry && row.entry_incarnation == *mutable_entry)) break;
    }
    // Only the last block and the row before it are left. They stay until another trade closes.
    if (next == keep_from) closed_rows_searched_ = rows.size();
    return next;
}

void NativeExecutionConsumer::fold_sealed_exit_phase(std::uint8_t phase) {
    if (phase > static_cast<std::uint8_t>(NativePathPhase::Close))
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "sealed exit phase is outside NativePathPhase");
    for (auto& seed : sealed_exit_phase_basis_) {
        BrokerStateHashSink f;
        f.h = seed;
        f.u(phase);
        seed = f.h;
    }
}

std::uint64_t NativeExecutionConsumer::replay_sealed_exit_phases(
        std::uint64_t seed) const noexcept {
    const auto residue = static_cast<std::size_t>(seed % 8);
    // For F = the prefix's exact byte fold, F(r + 8*q) = F(r) +
    // q*(F(8)-F(0)) modulo 2^64. Every XOR operand is <8; multiplying
    // and XORing therefore preserve this relation, on either byte order.
    return sealed_exit_phase_basis_[residue]
        + (seed / 8) * (sealed_exit_phase_basis_[8] - sealed_exit_phase_basis_[0]);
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

void NativeExecutionConsumer::seal_closed_rows(
        BacktestEngine& engine, std::size_t global_end, std::uint64_t exit_phase_digest) {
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
    internal::ProfitSums sums{closed_trade_prefix_.source_gains, closed_trade_prefix_.source_losses};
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
        engine.fold_trade_percent_prefix(row);
    }
    engine.trades_.seal(global_end);
    if (engine.report_replay_state()) engine.retire_report_replay_trades(global_end);
    const std::size_t checkpoint_base = closed_rows_digested_ - closed_row_prefix_.size();
    if (global_end > checkpoint_base) {
        const auto retired = std::min(global_end - checkpoint_base, closed_row_prefix_.size());
        closed_row_prefix_.erase(closed_row_prefix_.begin(),
                                  closed_row_prefix_.begin() + retired);
    }
    closed_trade_prefix_.base = global_end;
    closed_trade_prefix_.rows_digest = rows_digest;
    closed_trade_prefix_.exit_phase_digest = exit_phase_digest;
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

void NativeExecutionConsumer::ReportTradeSummary::fold(const TradeC& row) noexcept {
    // An extreme over a missing value, or over a sum too large for a double, is missing.
    const auto extreme = [](double a, double b, double chosen) {
        return std::isfinite(a) && std::isfinite(b) ? chosen : std::numeric_limits<double>::quiet_NaN();
    };
    ++value.count_t;
    if (row.open_at_end) {
        ++value.open_count;
    } else {
        // Keep the first closed P&L on ties, including either zero sign.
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
        [&](const TradeC& row) { summary.fold(row); });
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
        engine.account_unmarked_entries(local.metrics);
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

std::size_t NativeExecutionConsumer::chart_only_bars() const {
    const auto start = selected_epoch_.admitted_window.start_ms;
    const auto start_period = cut_start_period();
    const auto& chart_only = active_bar_views_.chart_only;
    return static_cast<std::size_t>(std::count_if(chart_only.begin(), chart_only.end(), [&](const Bar& bar) {
        return !native_calendar::in_partial_start_period(start_period, start, bar.timestamp);
    }));
}

std::optional<std::int64_t> NativeExecutionConsumer::last_script_open(
        const Bar* bars, std::size_t n) const {
    const auto start = selected_epoch_.admitted_window.start_ms;
    const auto start_period = cut_start_period();
    const auto left_out = [&](const Bar& bar) {
        return native_calendar::in_partial_start_period(start_period, start, bar.timestamp);
    };
    // The order of the pump: a chart bar without input comes before every later input.
    const auto& chart_only = active_bar_views_.chart_only;
    const auto own = std::find_if_not(chart_only.rbegin(), chart_only.rend(), left_out);
    std::optional<std::int64_t> unfinished;
    while (n != 0 && (own == chart_only.rend() || own->timestamp < bars[n - 1].timestamp)) {
        const Bar& bar = bars[--n];
        if (left_out(bar)) continue;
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
      session_(spec.session), aggregator_(script_tf_, input_tf_, timezone_, session_),
      source_(std::move(source)), first_ms_(first_ms), last_ms_(last_ms), after_(after),
      several_(calendar_period_for(script_tf_) >= CalendarPeriod::WEEK && tf_multiplier(script_tf_) > 1) {
    if (spec.restart_periods_each_year) aggregator_.set_week_count(internal::WeekCount::each_year);
    if (source_) aggregator_.set_native_period_source(source_);
}

ScriptBucketCursor::Flags ScriptBucketCursor::next(const Bar& bar) {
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
    // Only with the texts does the aggregator count several months. A bar of
    // several weeks or months that this input has ended is still the current one.
    const AggregatedBar aggregate = several_
        ? aggregator_.feed(bar, next_ms, std::nullopt, input_tf_, script_tf_)
        : aggregator_.feed(bar, next_ms);
    merges_ = source_ || several_ ? MergeRange{} : aggregate.merges;
    mark_ = mark;
    const bool complete = aggregate.is_complete
        && includes_open(source_, first_ms_, aggregate.bar.timestamp);
    last_.complete = complete ? 1U : 0U;
    const native_calendar::CalendarUse use(calendar_, session_, timezone_);
    last_.boundary = complete
        && (several_ ? aggregate.bar.timestamp != aggregator_.current().timestamp
            : source_ ? aggregator_.period_changes(aggregate.bar.timestamp, bar.timestamp)
                      : tf_change(aggregate.bar.timestamp, bar.timestamp,
                                  script_tf_, timezone_, session_))
            ? 1U : 0U;
    ++position_;
    return last_;
}

void ScriptBucketCursor::reset() {
    const auto weeks = aggregator_.week_count();
    aggregator_ = TimeframeAggregator(script_tf_, input_tf_, timezone_, session_);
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

// Dormant matcher helpers preserve eager behavior through a derived price index.
namespace pineforge::engine_script_run_v23 {

bool NativeExecutionConsumer::dormant_segment_finite(double from, double to) noexcept {
    return std::isfinite(from) && std::isfinite(to);
}

bool NativeExecutionConsumer::DormantReach::indexed() const noexcept {
    return !grid && dormant_segment_finite(from, to);
}

bool NativeExecutionConsumer::DormantReach::operator()(bool ge, double level) const noexcept {
    if (!indexed() || !std::isfinite(level)) return true;
    // A rescan can start at the destination itself.
    // Keep the eager crossing calculation too: its fraction can round to
    // one even when the level lies beyond the last print.
    return native_matching::in_region(to, level, ge)
        || native_matching::first_region_entry(from, to, {0.0, from}, level, ge, true).has_value();
}

void NativeExecutionConsumer::reset_match_counters() noexcept {
    quiet_points_ = 0;
    match_dormant_counts_ = MatchDormantCounts{};
    match_dormant_was_fast_ = false;
    match_book_setup_failed_ = false;
    match_book_middle_spill_ = false;
}

void NativeExecutionConsumer::open_match_point_epoch() {
    open_point_epoch();
    const auto* spec = spec_ptr();
    if (spec && spec->price_tick != requests_.instance_->prices.tick) ++match_dormant_counts_.grid;
}

bool NativeExecutionConsumer::collect_match_trails(
        const NativeDriverPoint& point, const native_order::MatchCursor& cursor,
        bool continuous) {
    native_order::EvaluationContext evaluation;
    evaluation.cursor = cursor;
    evaluation.driver_class = classify_driver(point, continuous);
    evaluation.existing_matching_bit = point.matching;
    auto& handles = requests_.instance_->windows->trails;
    const auto* spec = spec_ptr();
    const bool resident_only = match_dormant_ && spec
        && spec->price_tick == requests_.instance_->prices.tick
        && match_book_fast_path_ok(evaluation);
    if (resident_only) {
        const auto resident = match_book_resident();
        bool tracking = false;
        for (std::size_t i = 0; i != requests_.live_.size(); ++i) {
            if (!resident.dormant(i)
                && std::holds_alternative<native_order::TrailTrack>(
                       requests_.live_[i].trigger_state)) {
                tracking = true;
                break;
            }
        }
        if (!tracking) return false;
        handles.clear();
        for (std::size_t i = 0; i != requests_.live_.size(); ++i) {
            if (!resident.dormant(i)) handles.push_back(requests_.live_[i].handle());
        }
    } else {
        const auto live = requests_.live();
        if (std::none_of(live.begin(), live.end(), [](const auto& row) {
                return std::holds_alternative<native_order::TrailTrack>(row.trigger_state);
            })) return false;
        handles.clear();
        for (const auto& row : live) handles.push_back(row.handle());
    }
    return true;
}

void NativeExecutionConsumer::provision_run_command_scratch_for_run() {
    try {
        provision_run_command_scratch(CommandScratchBinding::Book,
                                      match_book_scratch_order(), match_book_scratch_);
    } catch (...) {
        // Book is derived acceleration; setup cannot add a run refusal.
        match_book_allocation_failure();
    }
    match_book_rebind_scratch();
    provision_run_command_scratch(CommandScratchBinding::Dependency,
                                  dependency_scratch_order(), dependency_scratch_);
}

// The empty CommandScratchStore can answer lower_bound/state_digest
// without touching backing pages. Keep that store and its release snapshot,
// but open the production backing/cache only when a dormant row will use it.
// All subsequent page traffic goes to the same production implementation.
DormantBookScratchBacking::DormantBookScratchBacking(std::size_t page_size) noexcept
    : DormantBookScratchBacking(page_size,
        CacheDefaults::lines(page_size, page_size == 0 ? 0 : 64 * 1024 / page_size)) {}

DormantBookScratchBacking::DormantBookScratchBacking(
        std::size_t page_size, CacheCapacity capacity) noexcept
    : ScratchBacking(detail::ScratchBackingKind::disk, page_size),
      cache_capacity_(capacity) {}

void DormantBookScratchBacking::prepare(detail::StoreLease* lease) {
    if (!inner_) inner_ = detail::make_command_scratch_backing(page_size(), lease
        ? cache_capacity_.reserve_lines(*lease, detail::Store::book, page_size()) : cache_capacity_);
}

std::uint64_t DormantBookScratchBacking::page_count() const noexcept {
    return inner_ ? inner_->page_count() : 0;
}

std::optional<std::uint64_t> DormantBookScratchBacking::arena_capacity_bytes() const noexcept {
    return inner_ ? inner_->arena_capacity_bytes() : std::nullopt;
}

const detail::ReportScratchIoError* DormantBookScratchBacking::carried_failure() const noexcept {
    return inner_ ? inner_->carried_failure() : nullptr;
}

detail::ScratchStatus DormantBookScratchBacking::do_read_page(
        detail::ScratchPageId id, detail::ScratchBuffer destination) const noexcept {
    return inner_ ? inner_->read_page(id, destination) : detail::ScratchStatus::not_found;
}

detail::ScratchStatus DormantBookScratchBacking::do_write_page(
        detail::ScratchPageId id, detail::ScratchBytes source) noexcept {
    // Admission prepares before index_put. Reject an unprepared writer
    // as a programming error without publishing any index entry.
    return inner_ ? inner_->write_page(id, source) : detail::ScratchStatus::programming_error;
}

detail::ScratchStatus DormantBookScratchBacking::do_sync(
        detail::ScratchDurability durability) noexcept {
    if (inner_) return inner_->sync(durability);
    return durability == detail::ScratchDurability::buffered
        ? detail::ScratchStatus::ok : detail::ScratchStatus::programming_error;
}

namespace {

std::unique_ptr<detail::ScratchBacking> make_book_scratch_backing(
        std::size_t page_size, CacheCapacity capacity) {
    return std::make_unique<DormantBookScratchBacking>(page_size, capacity);
}

} // namespace

void NativeExecutionConsumer::prepare_match_book_scratch() {
    const auto& run = run_command_scratch_[static_cast<std::size_t>(CommandScratchBinding::Book)];
    if (!run || !run->store || run->store.get() != match_book_scratch_)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "native dormant scratch binding is not live");
    static_cast<DormantBookScratchBacking&>(*run->backing).prepare(&run->lease);
}

}  // namespace pineforge::engine_script_run_v23

namespace pineforge::engine_script_run_v23 {

bool NativeExecutionConsumer::cohort_opening_index_current() const noexcept {
    // settlement_generation_ advances before EVERY settlement attempt,
    // including a carried stage, before its status check and either install.
    // Throws and failed settlements/installs cannot reuse the previous view.
    return cohort_opening_index_valid_
        && cohort_opening_index_settlement_ == settlement_generation_
        && cohort_opening_index_lots_ == cohort_lots_generation_;
}

bool NativeExecutionConsumer::read_indexed_cohort_target(
        const NativeStrategyHost& engine, native_order::CohortHandle cohort,
        const native_order::PositionNonflat& position, std::size_t limit,
        std::vector<native_order::OpeningObservation>& out) const {
    const auto* spec = spec_ptr();
    if (!spec || !spec->intrabar.is_none() || input_mode_ == InputMode::ObservedTicks
        || callback_phase_ == CallbackPhase::Tick || callback_phase_ == CallbackPhase::Applied
        || !std::holds_alternative<NativeRunning>(state_)) return false;
    auto max_rows = kCohortOpeningIndexBytes / sizeof(CohortOpeningIndexRow);
    if (const auto& memory = detail::StoreMemory::current())
        max_rows = memory->hold(detail::Store::order, kCohortOpeningIndexBytes)
            / sizeof(CohortOpeningIndexRow);
    const auto row_budget = std::min(cohort_opening_index_bytes_ / sizeof(CohortOpeningIndexRow),
                                     max_rows);
    if (position.cycle <= 0 || engine.pyramid_entries_.size() > row_budget
        || !requests_.cohort_exists(cohort)) return false;

    if (!cohort_opening_index_current()) {
        if (cohort_opening_index_settlement_ != settlement_generation_
            || cohort_opening_index_lots_ != cohort_lots_generation_)
            cohort_opening_index_attempted_ = false;
        cohort_opening_index_valid_ = false;
        cohort_opening_index_.clear();
        if (cohort_opening_index_attempted_) return false;
        cohort_opening_index_attempted_ = true;
        cohort_opening_index_settlement_ = settlement_generation_;
        cohort_opening_index_lots_ = cohort_lots_generation_;
        // Reserve one fixed payload, once. Only this optional allocation may
        // fall back on bad_alloc; root/backing errors remain authoritative.
        try {
            cohort_opening_index_.reserve(max_rows);
        } catch (const std::bad_alloc&) {
            return false;
        }
        cohort_opening_index_.clear();
        native_order::RequestHandle opening{requests_.identity(), 0};
        std::uint64_t next_row = 0;
        for (const auto& lot : engine.pyramid_entries_) {
            opening.incarnation = lot.entry_incarnation;
            const auto root = requests_.canonical_cohort_origin(opening, &next_row);
            if (!root) return false; // Unknown physical origin: complete reader.
            cohort_opening_index_.emplace_back(root->incarnation, opening.incarnation);
        }
        std::sort(cohort_opening_index_.begin(), cohort_opening_index_.end());
        cohort_opening_index_.erase(
            std::unique(cohort_opening_index_.begin(), cohort_opening_index_.end()),
            cohort_opening_index_.end());
        cohort_opening_index_valid_ = true; // Publish only a complete generation.
    }

    // Roster membership is read anew for this cohort, never cached by request.
    // The by-value cohort argument survives any spilled-row backing reads above.
    for (const auto& origin : requests_.cohort_origins(cohort)) {
        auto it = std::lower_bound(cohort_opening_index_.begin(), cohort_opening_index_.end(),
            origin.incarnation, [](const CohortOpeningIndexRow& row, std::uint64_t root) {
                return row.first < root;
            });
        for (; it != cohort_opening_index_.end() && it->first == origin.incarnation; ++it) {
            if (out.size() == limit) {
                std::vector<native_order::OpeningObservation>{}.swap(out);
                return false; // Let the complete reader stage the whole target.
            }
            // Cap the last geometric growth at the observation window.
            if (out.size() == out.capacity() && out.size() > limit / 2)
                out.reserve(limit);
            native_order::OpeningObservation observation;
            observation.queried_opening = {requests_.identity(), it->second};
            observation.queried_cycle = position.cycle;
            observation.current_position = position;
            observation.has_live_matching_lot = true;
            out.push_back(std::move(observation));
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.queried_opening.incarnation < b.queried_opening.incarnation;
    });
    out.erase(std::unique(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.queried_opening == b.queried_opening;
    }), out.end());
    return true;
}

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
        if (!engine.hours_end_requests() || !engine.daily_stamp_calendar_.empty()) return;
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

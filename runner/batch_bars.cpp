// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include "bar_csv.hpp"
#include "open_quote.hpp"
#include "row_cells.hpp"
#include "stamp_units.hpp"
#include "twin_columns.hpp"
#include "usual_rows.hpp"
#include <pineforge/detail/heap_files.hpp>
#include <cerrno>
#include <climits>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pineforge::batch {
namespace {
static_assert(sizeof(pf_bar_t) == 48 && offsetof(pf_bar_t, timestamp) == 40);
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
constexpr char chart_prefix[] = "pineforge:ohlcv:barc-le:v1";
constexpr char aux_prefix[] = "pineforge:symbol-feed:barc-close-le:v1";
constexpr int64_t stamp_max = 9007199254740991LL;
string_view bytes(const void* data, std::size_t n) {
    return {static_cast<const char*>(data), n};
}
Sha256 identity(bool auxiliary) {
    Sha256 h;
    h.update(auxiliary ? bytes(aux_prefix, sizeof aux_prefix) : bytes(chart_prefix, sizeof chart_prefix));
    return h;
}
void hash_rows(Sha256& hash, const pf_bar_t* bars, const int64_t* ends, std::size_t size) {
    if (!size) return;
    if (!ends) return hash.update(bytes(bars, size * sizeof(*bars)));
    // Each bar with its close time behind it, 64 at a time.
    constexpr std::size_t row = sizeof(*bars) + sizeof(*ends);
    std::array<char, 64 * row> rows;
    for (std::size_t i = 0; i < size;) {
        auto* to = rows.data();
        for (; to != rows.data() + rows.size() && i < size; ++i, to += row) {
            std::memcpy(to, bars + i, sizeof(*bars));
            std::memcpy(to + sizeof(*bars), ends + i, sizeof(*ends));
        }
        hash.update({rows.data(), static_cast<std::size_t>(to - rows.data())});
    }
}
bool within(int64_t stamp) { return stamp >= -stamp_max && stamp <= stamp_max; }
bool valid(const pf_bar_t& row) {
    return std::isfinite(row.open) && std::isfinite(row.high) && std::isfinite(row.low)
        && std::isfinite(row.close) && !std::isinf(row.volume) && !(row.volume < 0);
}
int64_t end_time(int64_t stamp, const string& tf) {
    int64_t n = std::stoll(tf);
    if (tf.back() != 'M') {
        int64_t step = tf.back() == 'S' ? 1000 : tf.back() == 'D' ? 86400000 :
                       tf.back() == 'W' ? 604800000 : 60000;
        return stamp + step * n;
    }
    const auto ms = (stamp % 1000 + 1000) % 1000;
    std::time_t time = (stamp - ms) / 1000;
    std::tm t{};
    if (!::gmtime_r(&time, &t) || t.tm_year < -1899 || t.tm_year > 8099)
        throw FeedInputError("invalid month", "feed_time_out_of_range");
    const auto m = t.tm_mon + n;
    t.tm_year += static_cast<int>(m / 12);
    t.tm_mon = static_cast<int>(m % 12);
    if (t.tm_year > 8099) throw FeedInputError("invalid month", "feed_time_out_of_range");
    auto last = t;
    ++last.tm_mon;
    last.tm_mday = 0;
    ::timegm(&last);
    t.tm_mday = std::min(t.tm_mday, last.tm_mday);
    return ::timegm(&t) * 1000 + ms;
}
// How long a bar of this timeframe is, in seconds: 0 where none is told. What is wrong with a text is said elsewhere.
int64_t width_of(const string& tf) {
    try {
        return tf.empty() ? 0 : end_time(0, timeframe(tf)) / 1000;
    } catch (const FeedInputError&) {
        return 0;
    }
}
// Refuses a file for a time in another unit than milliseconds, with the place of its row.
[[noreturn]] void refuse_unit(const string& file, const char* row, int64_t number, int64_t stamp, bool aux) {
    throw Failure(file + ' ' + row + ' ' + std::to_string(number) + StampUnits::text(stamp),
                  aux ? "symbol_feeds_refused" : "chart_bars_unreadable",
                  object({{"reason", aux ? "feed_time_out_of_range" : "value"}}));
}
bool in_seconds(const pf_bar_t* bars, std::size_t size, int64_t width) {
    if (!size || !StampUnits::beside_1970(bars[0].timestamp) || !StampUnits::beside_1970(bars[size - 1].timestamp))
        return false;
    StampUnits units(width);
    for (std::size_t i = 0; i < size; ++i) units.add(bars[i].timestamp);
    return units.seconds();
}

// The one array that stays. realloc moves a large block by its pages, so even
// a growing array never holds the rows twice.
template<class T>
class Array {
    T* items_ = nullptr;
    std::size_t room_ = 0;
    bool in_file_ = false; // perhaps, and then realloc must not stretch it
    void resize(std::size_t room) {
        const auto bytes = room * sizeof(T);
        void* moved = in_file_ ? nullptr : std::realloc(static_cast<void*>(items_), bytes);
        if (!moved) {
            // A memory limit has no room for it. One array can be larger than all that a limit leaves, and then
            // its pages come from a file at once. Rows are counted before they are read wherever a limit is
            // small, so only an array of a file that can't be counted grows here again.
            moved = pineforge::detail::HeapFiles::allocate(bytes);
            in_file_ = true;
            if (size) std::memcpy(moved, items_, size * sizeof(T));
            std::free(items_);
        }
        items_ = static_cast<T*>(moved);
        room_ = room;
    }
public:
    std::size_t size = 0;
    explicit Array(std::size_t room) { if (room) resize(room); }
    Array(const Array&) = delete;
    ~Array() { std::free(items_); }
    const T* data() const { return items_; }
    // Where the next item goes, and how many more fit.
    T* end() { return items_ + size; }
    std::size_t room() const { return room_ - size; }
    void grow() { resize(room_ + room_ / 2 + 4096); }
    void push(const T& item) {
        if (!room()) grow();
        items_[size++] = item;
    }
    std::shared_ptr<void> keep() {
        if (size && size != room_ && !in_file_) resize(size);
        // C code behind the bars asks malloc by itself, for the stream of the next file or for the variables that a
        // library has for each thread. A refusal there would end the run, so the bars leave it room.
        pineforge::detail::HeapFiles::prepare(1024 * 1024);
        return {std::exchange(items_, nullptr), [](void* items) { std::free(items); }};
    }
};

// Whether each of these rows, which the library has read up to the cell number `read`, has a cell for every name of the
// header and none that the header doesn't have.
bool whole_rows(string_view text, uint64_t rows, std::size_t read, const RowCells& header) {
    // None has fewer cells than were read. So if that is the whole header, all commas together tell.
    if (read == header.cells() && commas(text) == rows * (read - 1)) return true;
    // Hardly any file has one of these two, so not every row is asked for them.
    const bool marks = text.find('"') != text.npos, returns = text.find('\r') != text.npos;
    while (!text.empty()) {
        const auto end = std::min(text.find('\n'), text.size());
        auto line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        if (returns) {
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.find('\r') != line.npos) return false;  // rows with other line ends go one by one
        }
        if (line.empty()) continue;
        uint64_t cells = 1;
        if (!marks || line.find('"') == line.npos) {
            cells += commas(line);
        } else {
            bool quoted = false;
            for (const char c : line) {
                if (c == '"') quoted = !quoted;
                cells += c == ',' && !quoted;
            }
        }
        if (cells < header.names() || cells > header.cells()) return false;
    }
    return true;
}

// The rows of one CSV file, read in pieces of 64 KiB. Of the text only the part
// not yet used is kept. Field views point at it except when quotes must be
// unescaped. `refuse` gets the words for a file in which a quotation mark hides
// rows, to stand behind its name.
class Csv {
    const string& path_;
    std::function<void(const string&)> refuse_;
    std::size_t names_ = 0; // the cells of the first row
    std::ifstream in_;
    bool pipe_ = false;
    Sha256* raw_ = nullptr;
    vector<char> text_;
    string_view input_;
    bool end_ = false;
    vector<string_view> row_;
    vector<std::unique_ptr<string>> escaped_;

    [[noreturn]] void unreadable() const {
        const auto number = errno;
        throw FeedInputError(path_ + ": " + std::strerror(number), "feed_unreadable");
    }
    // Reads on. The new text goes into the digest of the file, and with it `rows` into another one.
    void fill(Sha256* hash = nullptr, string_view rows = {}) {
        const auto kept = input_.size();
        if (kept) std::memmove(text_.data(), input_.data(), kept);
        // Doubling keeps the work for a very long row in proportion to its length.
        if (kept > text_.size() / 2) text_.resize(2 * text_.size());
        in_.read(text_.data() + kept, static_cast<std::streamsize>(text_.size() - kept));
        if (in_.bad()) unreadable();
        end_ = in_.eof();
        const auto got = static_cast<std::size_t>(in_.gcount());
        const string_view fresh(text_.data() + kept, got);
        if (raw_ && hash) Sha256::update_both(*raw_, fresh, *hash, rows);
        else if (raw_) raw_->update(fresh);
        else if (hash) hash->update(rows);
        input_ = {text_.data(), kept + got};
    }
    // A row in which a quotation mark can hide others: one with a line end in a cell, and the last one of the file,
    // which can leave a mark open. Then a cell holds all that stood behind the mark. If that is a further row or a
    // cell that has a name, it would be lost without a word.
    void check_marks(string_view text, int64_t before) const {
        const auto mark = open_quote(text);
        if (mark.at == text.npos) return;
        const auto ahead = text.substr(0, mark.at), behind = text.substr(mark.at + 1);
        const bool closed = mark.end != text.npos;
        if (!closed && !holds_rows(behind) && (row_.size() >= names_ || behind.find(',') == behind.npos)) return;
        const auto line_of = [&](std::size_t place) {
            auto at = before + 1;
            for (std::size_t i = 0; i < place; ++i) at += text[i] == '\n' || (text[i] == '\r' && text[i + 1] != '\n');
            return static_cast<std::uint64_t>(at);
        };
        refuse_(open_quote_text(line_of(mark.at), column_behind(ahead.substr(ahead.find_last_of("\r\n") + 1)),
                                closed ? line_of(mark.end) : 0));
    }
public:
    Csv(const string& path, std::function<void(const string&)> refuse)
        : path_(path), refuse_(std::move(refuse)), text_(65536) {
        const auto source = bars_at(path);
        in_.open(source, std::ios::binary);
        if (!in_.good()) unreadable();
        std::error_code none;
        pipe_ = !std::filesystem::is_regular_file(source, none);
        row_.reserve(8);
    }
    Csv(const Csv&) = delete;
    ~Csv() {
        // A refusal still takes the rest of a pipe, so its writer can finish.
        if (pipe_ && !end_) in_.ignore(std::numeric_limits<std::streamsize>::max());
    }
    int64_t line = 0;
    void begin(Sha256* raw) {
        raw_ = raw;
        fill();
        // The byte order mark that some programs write in front of the names.
        if (input_.substr(0, 3) == "\xef\xbb\xbf") input_.remove_prefix(3);
    }
    const vector<string_view>& next() {
        for (;;) {
            const auto from = input_;
            const auto before = line;
            take();
            if (!input_.empty() || end_) {
                if (input_.empty() || line > before + 1)
                    check_marks(from.substr(0, from.size() - input_.size()), before);
                if (!names_) names_ = row_.size();
                return row_;
            }
            // The text ended inside this row or right behind it. Take it again with more.
            input_ = from;
            line = before;
            fill();
        }
    }
    // Every row of the text at hand, up to one that is left to next(). A row of another length than the header leaves
    // all rows from here on to next(): the library doesn't look at what stands behind the cells that it reads. Where
    // the times are `seconds`, so does one outside of March 1973 to the year 5138. It can be a day, as 20251201 is, or
    // milliseconds. That shows in the text of the cell, and the library only gives the number.
    int bars(pf_bar_csv_v1& piece, const RowCells& header, bool seconds) {
        piece.text = input_.data();
        piece.text_size = input_.size();
        piece.text_ends = end_;
        const int result = read_bar_csv(piece);
        const auto read = 1 + *std::max_element(std::begin(piece.column), std::end(piece.column));
        const bool plain = !seconds || (piece.first_time >= 100'000'000 && piece.last_time < 100'000'000'000);
        if (piece.rows && !(plain && whole_rows({piece.text, piece.text_used}, piece.rows, read, header))) {
            piece.rows = 0;
            piece.column[0] = -1;
            return PF_BAR_CSV_UNKNOWN_ROW;
        }
        input_.remove_prefix(piece.text_used);
        line += static_cast<int64_t>(piece.lines);
        return result;
    }
    // The line of one of the rows that bars() has just read.
    int64_t line_of(const pf_bar_csv_v1& piece, std::size_t row) const {
        string_view text(piece.text, piece.text_used);
        for (auto at = line - static_cast<int64_t>(piece.lines) + 1;; ++at) {
            const auto end = text.find_first_of("\r\n");
            if (end && !row--) return at;  // not a blank one
            text.remove_prefix(end + (text.substr(end, 2) == "\r\n" ? 2 : 1));
        }
    }
    // Whether more than line ends follows. The row at hand is gone then.
    bool goes_on() {
        while (input_.find_first_not_of("\r\n") == input_.npos) {
            if (end_) return false;
            input_ = {};
            fill();
        }
        return true;
    }
    bool has_row() const { return !input_.empty() || !end_; }
    // Reads on if the file does. `rows`, the last ones that were read, go into their digest in either case.
    bool more(Sha256& hash, string_view rows) {
        if (end_) {
            hash.update(rows);
            return false;
        }
        fill(&hash, rows);
        return true;
    }
private:
    void take() {
        row_.clear();
        escaped_.clear();
        if (input_.empty()) return;
        ++line;
        for (;;) {
            if (!input_.empty() && input_[0] == '"') {
                input_.remove_prefix(1);
                auto start = input_.data();
                std::size_t i = 0;
                std::unique_ptr<string> copy;
                while (i < input_.size()) {
                    char c = input_[i++];
                    if (c == '\n' || (c == '\r' && (i == input_.size() || input_[i] != '\n'))) ++line;
                    if (c != '"') continue;
                    if (i == input_.size() || input_[i] != '"') break;
                    if (!copy) copy = std::make_unique<string>();
                    copy->append(start, input_.data() + i);
                    start = input_.data() + ++i;
                }
                auto end = input_.data() + i;
                if (end > start && end[-1] == '"') --end;
                input_.remove_prefix(i);
                auto tail = input_.substr(0, input_.find_first_of(",\r\n"));
                input_.remove_prefix(tail.size());
                if (!copy && tail.empty()) row_.emplace_back(start, end - start);
                else {
                    if (!copy) copy = std::make_unique<string>();
                    copy->append(start, end);
                    copy->append(tail);
                    row_.emplace_back(*copy);
                    escaped_.push_back(std::move(copy));
                }
            } else {
                auto cell = input_.substr(0, input_.find_first_of(",\r\n"));
                input_.remove_prefix(cell.size());
                if (!row_.empty() || !cell.empty() || (!input_.empty() && input_[0] == ','))
                    row_.push_back(cell);
            }
            if (input_.empty()) break;
            char c = input_[0];
            input_.remove_prefix(1);
            if (c == ',') continue;
            if (c == '\r' && !input_.empty() && input_[0] == '\n') input_.remove_prefix(1);
            break;
        }
    }
};

template<class T>
T number(string_view token) {
    const auto first = token.find_first_not_of(" \t\r\n\v\f");
    if (first == token.npos) throw std::invalid_argument("empty number");
    token = token.substr(first, token.find_last_not_of(" \t\r\n\v\f") + 1 - first);
    string compact;
    if (token.find('_') != token.npos) {
        auto digit = [](char c) { return c >= '0' && c <= '9'; };
        for (std::size_t i = 0; i < token.size(); ++i) {
            if (token[i] != '_') compact += token[i];
            else if (!i || i + 1 == token.size() || !digit(token[i-1]) || !digit(token[i+1]))
                throw std::invalid_argument("invalid digit separator");
        }
        token = compact;
    }
    if (token.front() == '+') {
        token.remove_prefix(1);
        if (token.empty() || token.front() == '-') throw std::invalid_argument("invalid sign");
    }
    T value{};
    auto end = token.data() + token.size();
    auto result = std::from_chars(token.data(), end, value);
    if (result.ptr == end) {
        if (result.ec == std::errc{}) {
            if constexpr (std::is_floating_point_v<T>) {
                if (std::isnan(value)) {
                    if (token.size() != 3 + std::size_t(token.front() == '-'))
                        throw std::invalid_argument("invalid NaN");
                    return std::copysign(std::numeric_limits<double>::quiet_NaN(),
                                         token.front() == '-' ? -1.0 : 1.0);
                }
            }
            return value;
        }
        if constexpr (std::is_floating_point_v<T>) {
            if (result.ec == std::errc::result_out_of_range)
                return std::strtod(string(token).c_str(), nullptr);
        }
    }
    throw std::invalid_argument("invalid number");
}

// A length of time in its largest whole unit, such as "7 days" or "90 minutes".
string length_text(int64_t ms) {
    constexpr std::pair<int64_t, const char*> units[] = {
        {86'400'000, " day"}, {3'600'000, " hour"}, {60'000, " minute"}, {1'000, " second"}, {1, " millisecond"}};
    const auto* unit = units;
    while (ms % unit->first) ++unit;
    return std::to_string(ms / unit->first) + unit->second + (ms == unit->first ? "" : "s");
}

// Refuses the exchange's own bars of a chart if they are of another timeframe, such as hours handed in as days. Those
// open at most half of the timeframe apart. Bars of the right one mostly open one timeframe apart, and a good deal
// less where a break at noon cuts them. So the border lies at two thirds, and the middle one of all distances counts:
// a day off changes few of them. other_timeframe in docker/pf_bars.py has the same rule and words for run_json.py.
void refuse_other_timeframe(const Bars& bars, const string& path, const string& frame) {
    vector<int64_t> apart;  // from one opening to the next; the first ten thousand tell enough
    for (int i = 1; i < std::min(bars.count, 10'001); ++i)
        apart.push_back(bars.data()[i].timestamp - bars.data()[i - 1].timestamp);
    if (apart.size() < 3) return;  // two have no middle one
    const auto middle = apart.begin() + static_cast<std::ptrdiff_t>(apart.size() / 2);
    std::nth_element(apart.begin(), middle, apart.end());
    if (3 * *middle >= 2'000 * width_of(frame)) return;
    throw Failure((bars.binary ? "binary bars: " : "--symbol-feeds: ") + path + ": its bars open "
                      + length_text(*middle) + " apart, so they are not bars of " + frame
                      + ". Give it the name of its own timeframe",
                  "symbol_feeds_refused", object({{"reason","feed_close_time_invalid"}}));
}

// The times of a feed. A request on another symbol goes by the closes of its bars, so these have to fit. For the
// exchange's own bars of the chart (`own`) a run gets none. Where their file gives none either, a bar counts as long
// as its timeframe (end_time). That is too long for a week behind a day off, for a month that begins on its first
// trading day, and for a day that opens in the morning behind one that opened in the evening. So there a close that
// doesn't fit only brings the question whether the file holds bars of another timeframe. If it doesn't, the answer is
// the number of the first such bar, from 1 on, for the warning of tell_refused_before. Without one it is 0.
int validate_feed(const Bars& bars, const string& path, const string& frame, bool own) {
    int misfit = 0;
    for (int i = 0; i < bars.count; ++i) {
        const auto start = bars.data()[i].timestamp, end = bars.ends()[i];
        const bool more = i + 1 < bars.count;
        if (more && bars.data()[i+1].timestamp <= start)
            throw Failure("timestamps must increase", "symbol_feeds_refused", object({{"reason","feed_not_increasing"}}));
        if (own) {
            if (!misfit && (end <= start || (more && end > bars.data()[i+1].timestamp))) misfit = i + 1;
            continue;
        }
        if (end <= start)
            throw Failure("invalid close time", "symbol_feeds_refused", object({{"reason","feed_close_time_invalid"}}));
        // So it is with the weeks and months of a market with days off, if their file gives no closes (end_time).
        if (more && end > bars.data()[i+1].timestamp)
            throw Failure(path + ": bar " + std::to_string(i + 1) + " closes behind the opening of the next one. If the "
                          "timeframe is right, put the time at which each bar closes into a column time_close, in "
                          "Unix milliseconds", "symbol_feeds_refused", object({{"reason","feed_close_time_invalid"}}));
    }
    if (misfit) refuse_other_timeframe(bars, path, frame);
    return misfit;
}

// The columns of a price file that has `time` and no `timestamp`, as TradingView writes it:
// `time` is the open time of each bar. The other names count in any capitals; the name as
// written here goes before other spellings, and of equals the last counts. False, with
// `places` as it was, for a file without `time`.
bool time_columns(const vector<string_view>& header, const char* const (&names)[7],
                  std::array<vector<std::size_t>, 7>& places) {
    std::array<vector<std::size_t>, 7> found;
    for (std::size_t k = 0; k < found.size(); ++k) {
        const string_view name = k == 5 ? "time" : names[k];
        vector<std::size_t> other;
        for (std::size_t i = 0; i < header.size(); ++i) {
            if (header[i] == name) found[k].push_back(i);
            else if (k != 5 && lowercase(string(header[i])) == name) other.push_back(i);
        }
        if (found[k].empty()) found[k] = std::move(other);
    }
    if (found[5].empty()) return false;
    places = std::move(found);
    return true;
}

// Whether two cells say the same: one text, or one number. An empty volume is no number.
bool same_cells(string one, string two) {
    for (auto* cell : {&one, &two}) if (cell->empty()) *cell = "nan";
    if (one == two) return true;
    try {
        const auto a = number<double>(one), b = number<double>(two);
        return a == b || (std::isnan(a) && std::isnan(b));
    } catch (const std::invalid_argument&) {
        return false;
    }
}

// Whether `text` begins as `shape` does: a `d` there stands for a digit, a `T` for itself or a
// blank, any other character for itself.
bool shaped(string_view text, string_view shape) {
    if (text.size() < shape.size()) return false;
    for (std::size_t i = 0; i < shape.size(); ++i)
        if (shape[i] == 'd' ? text[i] < '0' || text[i] > '9'
                            : text[i] != shape[i] && (shape[i] != 'T' || text[i] != ' ')) return false;
    return true;
}

// A cell of a `time` column that gives no open time, with the words for it.
struct BadTime { const char* why; };

// One cell of a `time` column in milliseconds: whole seconds, or a date with a time and an
// offset such as 2024-01-02T09:30:00-05:00. A blank can stand in place of the T, as pandas
// writes it. The first row says which of the two the column holds; `dated` keeps that.
int64_t time_cell(string_view cell, std::optional<bool>& dated) {
    constexpr auto space = " \t\r\n\v\f";
    const auto first = cell.find_first_not_of(space);
    const auto text = first == cell.npos
        ? string_view{} : cell.substr(first, cell.find_last_not_of(space) + 1 - first);
    const bool date = shaped(text, "dddd-dd-dd");
    const auto eight = text.size() == 8 && shaped(text, "dddddddd")
        ? eight_digits(number<int64_t>(text)) : EightDigits::Time;
    if ((date && text.size() == 10) || eight == EightDigits::Date)
        throw BadTime{"time is a date without a time, which does not say when the bar opened; "
                      "export the file with UNIX timestamp"};
    if (eight == EightDigits::NoDate)
        throw BadTime{"time is no date, and no whole minute either; export the file with UNIX timestamp"};
    if (dated && *dated != date)
        throw BadTime{*dated ? "time is not a date with a time and an offset, as in the first row"
                             : "time is not whole seconds, as in the first row"};
    dated = date;
    if (!date) {
        const auto seconds = number<int64_t>(text);
        // Twelve digits or more are no seconds.
        if (seconds >= 100000000000 || seconds <= -100000000000)
            throw BadTime{"a column named time holds seconds; "
                          "milliseconds belong in a column named timestamp"};
        return seconds * 1000;
    }
    const BadTime bad{"time is not a date with a time and an offset, "
                      "such as 2024-01-02T09:30:00-05:00"};
    const bool utc = text.size() == 20 && shaped(text, "dddd-dd-ddTdd:dd:ddZ");
    const bool offset = text.size() == 25 && (text[19] == '+' || text[19] == '-')
        && shaped(text, "dddd-dd-ddTdd:dd:dd") && shaped(text.substr(20), "dd:dd");
    if (!utc && !offset) throw bad;
    const auto two = [&](std::size_t i) { return (text[i] - '0') * 10 + (text[i + 1] - '0'); };
    const int year = two(0) * 100 + two(2), month = two(5), day = two(8);
    const int hour = two(11), minute = two(14), second = two(17);
    const int ahead_hours = utc ? 0 : two(20), ahead_minutes = utc ? 0 : two(23);
    std::tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_sec = second;
    const std::time_t local = ::timegm(&t);
    // timegm carries a field that is too large into the next one.
    if (year < 1 || t.tm_mon != month - 1 || t.tm_mday != day || hour > 23 || minute > 59
        || second > 59 || ahead_hours > 23 || ahead_minutes > 59) throw bad;
    const int64_t ahead = (ahead_hours * 60 + ahead_minutes) * 60;
    return (static_cast<int64_t>(local) - (offset && text[19] == '-' ? -ahead : ahead)) * 1000;
}

enum class CsvMode { Values, Snapshot, AuxSecurity, AuxSecurityFiner, MagnifierChart };

// frame: the timeframe of a feed that has close times. told: that of any other file, if the run knows it.
Bars csv_bars(const string& path, std::size_t expected, const string& frame, CsvMode mode, const string& told,
              Columns* extras = nullptr, bool own = false) {
    const bool aux = !frame.empty();
    const bool finer = mode == CsvMode::AuxSecurityFiner;
    const bool daily = mode == CsvMode::MagnifierChart;
    const bool security = finer || daily || mode == CsvMode::AuxSecurity;
    const string label = finer ? "--aux-security-finer-feed: " : daily ? "--magnifier-chart: "
                       : security ? "--aux-security-feed: " : aux ? "--symbol-feeds: " : "--ohlcv: ";
    const bool whole = mode != CsvMode::Values || extras; // also the digest of the file itself
    Sha256 raw;
    const auto refuse = [&](const string& why) {
        throw Failure(label + path + why, aux ? "symbol_feeds_refused" : "chart_bars_unreadable",
                      object({{"reason", aux ? "feed_not_utf8_csv" : "value"}}));
    };
    Csv csv(path, refuse);
    csv.begin(whole ? &raw : nullptr);
    const auto& header = csv.next();
    const char* names[] = {"open","high","low","close","volume","timestamp","time_close"};
    std::array<vector<std::size_t>, 7> places;
    for (std::size_t k = 0; k < places.size(); ++k)
        for (std::size_t i = 0; i < header.size(); ++i) if (header[i] == names[k]) places[k].push_back(i);
    // Without `timestamp`, a column `time` gives the open times.
    const bool by_time = places[5].empty() && time_columns(header, names, places);
    std::array<std::size_t, 7> index{};
    Twins twins;
    for (std::size_t k = 0; k < index.size(); ++k) {
        index[k] = places[k].empty() ? string::npos : places[k].back();
        twins.add(by_time && k == 5 ? "time" : names[k], std::move(places[k]));
    }
    RowCells cells;
    for (std::size_t k = 0; k < index.size(); ++k)
        if (aux && k != 4 && k != 6 && index[k] == string::npos)
            throw Failure(string("no column ") + names[k], "symbol_feeds_refused",
                          object({{"reason","feed_columns_missing"}}));
    // Without one of the columns that it needs, a file has nothing to count.
    if (std::max({index[0], index[1], index[2], index[3], index[5]}) != string::npos) {
        auto named = header.size();
        while (trim(header[named - 1]).empty()) --named;
        cells = RowCells(header.size(), named, index[4] == named - 1);
    }
    if (extras) extras->find(header, expected);
    Array<pf_bar_t> rows(expected);
    Array<int64_t> closes(aux ? expected : 0);
    auto hash = identity(aux);
    std::size_t hashed = 0;
    auto flush = [&] {
        if (hashed == rows.size) return;
        hash_rows(hash, rows.data() + hashed, aux ? closes.data() + hashed : nullptr, rows.size - hashed);
        hashed = rows.size;
    };
    const auto close_of = [&](const pf_bar_t& b, auto close_time) {
        if (!valid(b)) throw FeedInputError("invalid auxiliary row", "feed_value_invalid");
        if (!within(b.timestamp)) throw FeedInputError("invalid auxiliary row", "feed_time_out_of_range");
        const int64_t close = close_time();
        if (!within(close)) throw FeedInputError("invalid close", "feed_time_out_of_range");
        return close;
    };
    pf_bar_csv_v1 piece{};
    piece.struct_size = sizeof piece;
    piece.version = 1;
    for (std::size_t k = 0; k < index.size(); ++k)
        piece.column[k] = index[k] > INT_MAX || (k == 6 && !aux) ? -1 : static_cast<int32_t>(index[k]);
    // Without a first column no row is read here, each goes the way below. Columns with one name are
    // compared there, and extra cells are read together with their bar.
    if (extras || !twins.empty()) piece.column[0] = -1;
    const int64_t lasts = aux && frame.back() != 'M' ? end_time(0, frame) : 0;  // each bar, only months differ
    std::optional<bool> dated;  // whether a `time` column holds dates
    int64_t first_line = 0;     // that of the first row
    Bars bars;
    for (;;) {
        piece.bars = rows.end();
        piece.time_close = piece.column[6] < 0 ? nullptr : closes.end();
        piece.room = rows.room();
        const int result = csv.bars(piece, cells, by_time);
        if (piece.rows) {
            if (const auto row = cells.wrong_behind_whole()) refuse(cells.text(*row, false));
            if (!first_line) first_line = csv.line_of(piece, 0);
            if (by_time) dated = false;
        }
        // Nearly every piece has nothing that stands out, and then no row is looked at by itself for it. The library
        // gives the smallest and the largest time, and no number of more than eight digits is taken for a day.
        const bool usual = (by_time || (piece.first_time > 99'999'999 && !StampUnits::no_time(piece.last_time)))
            && usual_prices(piece.bars, piece.rows);
        for (std::size_t i = 0; i < piece.rows && (!usual || by_time || aux); ++i) {
            auto& stamp = piece.bars[i].timestamp;
            if (by_time) stamp *= 1000;
            else if (!usual && StampUnits::no_time(stamp))
                refuse_unit(label + path, "line", csv.line_of(piece, i), stamp, aux);
            if (!usual) bars.odd.look(piece.bars[i], [&] { return csv.line_of(piece, i); });
            if (!aux) continue;
            *closes.end() = close_of(piece.bars[i], [&] {
                return piece.time_close ? piece.time_close[i] : lasts ? stamp + lasts : end_time(stamp, frame);
            });
            ++closes.size;
        }
#ifdef PINEFORGE_TEST_PROGRAM
        if (!usual) bars.looked += piece.rows;
#endif
        rows.size += piece.rows;
        if (result == PF_BAR_CSV_NO_ROOM) {
            rows.grow();
            if (aux) closes.grow();
            continue;
        }
        if (result == PF_BAR_CSV_READ) {
            // The digest of bars without closes takes them as they are, together with the next text (hash_rows).
            if (aux) flush();
            const auto last = bytes(rows.data() + hashed, (rows.size - hashed) * sizeof(pf_bar_t));
            hashed = rows.size;
            if (csv.more(hash, last)) continue;
            break;
        }
        const auto& row = csv.next();
        if (row.empty()) continue;
        const RowCells::Row at{static_cast<uint64_t>(csv.line), row.size()};
        const bool beyond = std::any_of(row.begin() + std::min(row.size(), cells.cells()), row.end(),
                                        [](string_view cell) { return !trim(cell).empty(); });
        if (const auto wrong = cells.wrong(at, beyond))
            refuse(cells.text(*wrong, wrong->line == at.line && !csv.goes_on()));
        if (const auto why = twins.part(row, csv.line); !why.empty()) refuse(why);
        if (!first_line) first_line = csv.line;
        // The programs in Python ask this ahead of the prices, too.
        if (!by_time && index[5] < row.size()) try {
            const auto stamp = number<int64_t>(row[index[5]]);
            if (StampUnits::no_time(stamp)) refuse_unit(label + path, "line", csv.line, stamp, aux);
        } catch (const std::invalid_argument&) {
            // It is told with the other cells.
        }
        auto cell = [&](std::size_t k) -> string_view {
            if (!aux && k != 4 && index[k] == string::npos)
                throw Failure(label + path + ": no column " + names[k], "chart_bars_unreadable",
                              object({{"reason","columns"}}));
            return index[k] < row.size() ? row[index[k]] : string_view{};
        };
        auto open_time = [&] {
            return by_time ? time_cell(cell(5), dated) : number<int64_t>(cell(5));
        };
        auto bad_row = [&](const char* why) {
            throw Failure(label + path + " line " + std::to_string(csv.line) + ": " + why,
                          aux ? "symbol_feeds_refused" : "chart_bars_unreadable",
                          object({{"reason", aux ? "feed_value_not_number" : "value"}}));
        };
        pf_bar_t b{};
        try {
            if (aux) b.timestamp = open_time();
            b.open = number<double>(cell(0));
            b.high = number<double>(cell(1));
            b.low = number<double>(cell(2));
            b.close = number<double>(cell(3));
            b.volume = trim(cell(4)).empty() ? std::numeric_limits<double>::quiet_NaN()
                                             : number<double>(cell(4));
            if (security && cell(5).find('_') != string_view::npos)
                throw std::invalid_argument("expected a decimal timestamp");
            if (!aux) b.timestamp = open_time();
            else closes.push(close_of(b, [&] {
                return trim(cell(6)).empty() ? end_time(b.timestamp, frame) : number<int64_t>(cell(6));
            }));
        } catch (const std::invalid_argument&) {
            bad_row("not a number");
        } catch (const BadTime& bad) {
            bad_row(bad.why);
        }
        if (dated.value_or(false)) piece.column[0] = -1;  // the library reads no dates
        rows.push(b);
        bars.odd.look(b, [&] { return csv.line; });
        if (extras) extras->add(row, csv.line);
        if (rows.size - hashed >= 4096) flush();
    }
    if (rows.size > INT_MAX) throw FeedInputError("too many bars", "count");
    if (!by_time && in_seconds(rows.data(), rows.size, width_of(aux ? frame : told)))
        refuse_unit(label + path, "line", first_line, rows.data()->timestamp, aux);
    bars.count = static_cast<int>(rows.size);
    bars.rows = rows.keep();
    if (aux) {
        bars.closes = closes.keep();
        bars.misfit = validate_feed(bars, path, frame, own);
    }
    if (whole) bars.raw_digest = raw.hex_digest();
    bars.digest = hash.hex_digest();
    return bars;
}

std::shared_ptr<void> map_file(const string& path, int& count, bool close_file) {
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st{};
    const char* reason = nullptr;
    if (fd < 0 || ::fstat(fd, &st) || !S_ISREG(st.st_mode)) reason = "feed_unreadable";
    else if (close_file) {
        if (st.st_size != int64_t(count) * 8) reason = "close_file";
    } else if (st.st_size <= 0) reason = "empty";
    else if (st.st_size % 48) reason = "size";
    else if (st.st_size / 48 > INT_MAX) reason = "count";
    if (reason) {
        if (fd >= 0) ::close(fd);
        throw FeedInputError("invalid binary bar file: " + path, close_file ? "close_file" : reason);
    }
    if (!close_file) count = static_cast<int>(st.st_size / 48);
    auto size = static_cast<std::size_t>(st.st_size);
    void* p;
    // A limit for the program's own memory counts this too, so the heap makes room for it where it can.
    do p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    while (p == MAP_FAILED && errno == ENOMEM && pineforge::detail::HeapFiles::make_room());
    ::close(fd);
    if (p == MAP_FAILED)
        throw FeedInputError("cannot map " + path, close_file ? "close_file" : "feed_unreadable");
#ifdef MADV_SEQUENTIAL
    ::madvise(p, size, MADV_SEQUENTIAL);
#endif
    return {p, [size](void* data) { ::munmap(data, size); }};
}

Bars binary_bars(const string& path, bool verify, const string& frame, bool own) {
    const bool aux = !frame.empty();
    Bars b;
    b.binary = true;
    b.rows = map_file(path, b.count, false);
    Value meta;
    const auto* p = b.data();
    auto digest = [&](const string& field) {
        const auto& d = meta.get(field);
        return d.kind == Value::Kind::String && d.value.size() == 64 &&
            d.value.find_first_not_of("0123456789abcdef") == string::npos;
    };
    auto bad_metadata = [&] {
        throw Failure("sidecar does not match the bar/close files",
                      aux ? "symbol_feeds_refused" : "chart_bars_unreadable",
                      object({{"reason","sidecar"}}));
    };
    try {
        meta = parse(read_file(path + ".json"));
        const auto& tf = meta.get("tf");
        if (meta.get("format").value != "pf_bar_t/v1" || meta.at("record_size").integer() != 48 ||
            meta.at("count").integer() != b.count || meta.at("first_ts").integer() != p[0].timestamp ||
            meta.at("last_ts").integer() != p[b.count-1].timestamp ||
            meta.get("symbol").kind != Value::Kind::String || tf.kind != Value::Kind::String ||
            tf.value.empty() || tf.value != timeframe(tf.value) || !digest("sha256") ||
            (aux && !digest("close_sha256"))) bad_metadata();
    } catch (const Failure&) { throw; }
    catch (const std::runtime_error& e) { throw FeedInputError(e.what(), "sidecar"); }
    if (aux) b.closes = map_file(std::filesystem::path(path).replace_extension(".close.bin").string(),
                                 b.count, true);
    auto hash = identity(aux);
    Sha256 raw, closes;
    for (std::size_t i = 0; i < static_cast<std::size_t>(b.count);) {
        auto n = std::min<std::size_t>((1024*1024)/48, b.count - i);
        hash_rows(hash, p+i, aux ? b.ends()+i : nullptr, n);
        if (verify) {
            raw.update(bytes(p+i, n*48));
            if (aux) closes.update(bytes(b.ends()+i, n*8));
        }
        for (auto end = i+n; i < end; ++i) {
            if (!valid(p[i]))
                throw Failure("binary bars: prices must be finite and volume nonnegative or NaN",
                              aux ? "symbol_feeds_refused" : "chart_bars_unreadable",
                              object({{"reason",aux ? "feed_value_invalid" : "value"}}));
            b.odd.look(p[i], [&] { return static_cast<int64_t>(i) + 1; });
            if (aux) {
                if (!within(p[i].timestamp) || !within(b.ends()[i]))
                    throw Failure("binary bars: time outside the safe integer range",
                                  "symbol_feeds_refused", object({{"reason","feed_time_out_of_range"}}));
            } else if (i && p[i].timestamp <= p[i-1].timestamp)
                throw Failure("timestamps must increase", "chart_bars_unreadable", object({{"reason","order"}}));
        }
    }
    if (aux) b.misfit = validate_feed(b, path, frame, own);
    if (verify && (meta.at("sha256").value != raw.hex_digest() ||
        (aux && meta.at("close_sha256").value != closes.hex_digest()))) bad_metadata();
    // Its rows are in order, so the last one tells of all.
    const auto size = static_cast<std::size_t>(b.count);
    const bool none = StampUnits::no_time(p[size - 1].timestamp);
    if (none || in_seconds(p, size, width_of(meta.get("tf").value))) {
        std::size_t i = 0;
        while (none && !StampUnits::no_time(p[i].timestamp)) ++i;
        refuse_unit("binary bars: " + path, "bar", static_cast<int64_t>(i) + 1, p[i].timestamp, aux);
    }
    b.digest = hash.hex_digest();
    return b;
}
} // namespace

Bars load_bars(const string& path, bool binary, bool verify, std::size_t expected,
               const string& frame, bool raw_hash, Columns* extras, const string& told, bool own) {
    const unsigned one = 1;
    if (*reinterpret_cast<const unsigned char*>(&one) != 1) throw Unsupported("big-endian bar layout");
    return binary ? binary_bars(path, verify, frame, own)
                  : csv_bars(path, expected, frame, raw_hash ? CsvMode::Snapshot : CsvMode::Values, told, extras, own);
}

vector<string> judge_rows(const Bars& bars, Whose whose, const string& path, const string& name, bool at_zero) {
    const auto& odd = bars.odd;
    const bool chart = whose == Whose::Chart, another = whose == Whose::Another;
    const auto place = [&](const OddRows::Kind& kind) {
        return (bars.binary ? "bar " : "line ") + std::to_string(kind.place) + odd_row_time(kind.first.timestamp);
    };
    const auto refuse = [&](const OddRows::Kind& kind, const string& why) {
        throw Failure((bars.binary ? "binary bars: " : chart ? "--ohlcv: " : "--symbol-feeds: ") + path + ' '
                          + place(kind) + why,
                      chart ? "chart_bars_unreadable" : "symbol_feeds_refused",
                      object({{"reason", chart ? "value" : "feed_value_invalid"}}));
    };
    const auto rows = [](const OddRows::Kind& kind) {
        return std::to_string(kind.count) + (kind.count == 1 ? " row" : " rows") + " of its file";
    };
    vector<string> words;
    if (odd.zero.count && !at_zero && !odd.below_zero) {
        if (!another) refuse(odd.zero, string(" has a price of 0. ") + kLeaveZeroOut);
        words.push_back(name + ": " + rows(odd.zero) + (odd.zero.count == 1 ? " has" : " have")
                        + " a price of 0, the first on " + place(odd.zero) + ", and the run takes it for a price. "
                        + kLeaveZeroOut + '.');
    }
    if (odd.crossed.count) refuse(odd.crossed, ": " + odd_price_text(odd.crossed.first));
    if (odd.outside.count) {
        const auto which = ": " + odd_price_text(odd.outside.first);
        if (chart) refuse(odd.outside, which + kWidenRow);
        words.push_back(name + ": in " + rows(odd.outside) + " the open or the close lies outside of the high and the "
                        "low, first on " + place(odd.outside) + which + ". The run takes these prices as they are.");
    }
    return words;
}

bool lasts_as_its_frame(const Bars& bars, const string& frame) {
    for (int i = 0; i < bars.count; ++i)
        if (bars.ends()[i] != end_time(bars.data()[i].timestamp, frame)) return false;
    return true;
}

Bars load_aux_security_bars(const string& path, std::size_t expected, const string& told, bool finer) {
    // Same-symbol requests take chart-shaped rows, without a close-time column.
    const string option = finer ? "--aux-security-finer-feed: " : "--aux-security-feed: ";
    Bars bars;
    try {
        bars = csv_bars(path, expected, {}, finer ? CsvMode::AuxSecurityFiner : CsvMode::AuxSecurity, told);
    } catch (const std::runtime_error& error) {
        // The words for a file that cannot be read name only the file.
        const bool unnamed = finer && dynamic_cast<const FeedInputError*>(&error);
        throw Failure((unnamed ? option : "") + error.what(), "security_feed_refused",
                      object({{"reason","aux_feed_shape"}}));
    }
    if (!bars.count)
        throw Failure(option + path + ": no bars", "security_feed_refused",
                      object({{"reason","aux_feed_shape"}}));
    return bars;
}

Bars load_magnifier_chart(const string& path, std::size_t expected) {
    const string option = "--magnifier-chart: ";
    Bars bars;
    try {
        bars = csv_bars(path, expected, {}, CsvMode::MagnifierChart, {});
    } catch (const FeedInputError& error) {
        const string reason = error.reason;
        throw Failure(option + error.what(), "chart_bars_unreadable",
                      object({{"reason", reason == "feed_unreadable" ? string("io") : reason}}));
    }
    if (!bars.count)
        throw Failure(option + path + ": no bars", "chart_bars_unreadable", object({{"reason","empty"}}));
    return bars;
}

void Twins::add(string name, vector<std::size_t> places) {
    if (places.size() > 1) names_.push_back({std::move(name), std::move(places)});
}
string Twins::part(const vector<string_view>& row, int64_t line) const {
    const auto cell = [&](std::size_t at) { return at < row.size() ? trim(row[at]) : string{}; };
    for (const auto& [name, places] : names_)
        for (const auto other : places)
            if (other != places[0] && !same_cells(cell(places[0]), cell(other)))
                return twin_columns_text(static_cast<std::uint64_t>(line), places[0] + 1, other + 1, name);
    return {};
}

void Columns::find(const vector<string_view>& header, std::size_t rows) {
    auto wanted = names;
    if (!time.empty()) wanted.insert(wanted.begin(), time);
    string missing;
    for (const auto& name : wanted) {
        // Of columns with one name the last is read, as for the bars.
        vector<std::size_t> found;
        for (std::size_t i = 0; i < header.size(); ++i) if (header[i] == name) found.push_back(i);
        if (found.empty()) missing += (missing.empty() ? "" : ", ") + name;
        else places.push_back(found.back());
        twins.add(name, std::move(found));
    }
    if (!missing.empty())
        throw Failure(where + ": no column " + missing, "symbol_feeds_refused",
                      object({{"reason","feed_columns_missing"}}));
    if (!time.empty()) times.reserve(rows);
    values.resize(names.size());
    for (auto& column : values) column.reserve(rows);
}
void Columns::add(const vector<string_view>& row, int64_t line) {
    if (const auto why = twins.part(row, line); !why.empty())
        throw Failure(where + why, "symbol_feeds_refused", object({{"reason","feed_not_utf8_csv"}}));
    auto place = places.begin();
    const auto cell = [&] {
        if (*place >= row.size()) throw std::invalid_argument("the row ends before this column");
        return row[*place++];
    };
    try {
        if (!time.empty()) {
            const auto stamp = cell();
            if (stamp.find('_') != stamp.npos) throw std::invalid_argument("expected a decimal timestamp");
            times.push_back(number<int64_t>(stamp));
        }
        for (auto& column : values) {
            const auto text = trim(cell());
            column.push_back(text.empty() ? std::numeric_limits<double>::quiet_NaN() : number<double>(text));
        }
    } catch (const std::invalid_argument&) {
        throw Failure(where + " line " + std::to_string(line) + ": not a number", "symbol_feeds_refused",
                      object({{"reason","feed_value_not_number"}}));
    }
}

Recorded load_recorded(const string& key, const string& path, std::size_t expected) {
    Recorded series{key, {}, {}};
    auto& rows = series.rows;
    rows.where = "--symbol-feeds: recorded " + key + " (" + path + ")";
    rows.time = "chart_open_ms";
    rows.names = {"value"};
    try {
        Sha256 raw;
        Csv csv(path, [&](const string& why) { throw FeedInputError(path + why, "feed_not_utf8_csv"); });
        csv.begin(&raw);
        rows.find(csv.next(), expected);
        while (csv.has_row()) {
            const auto& row = csv.next();
            if (!row.empty()) rows.add(row, csv.line);
        }
        if (rows.times.size() > INT_MAX) throw FeedInputError("too many rows", "count");
        series.raw_digest = raw.hex_digest();
    } catch (const FeedInputError& error) {
        // Its words begin with the path.
        throw Failure(rows.where + string(error.what()).substr(path.size()), "symbol_feeds_refused",
                      object({{"reason",error.reason}}));
    }
    return series;
}

string bar_digest(const Bars& bars, bool auxiliary) {
    auto hash = identity(auxiliary);
    hash_rows(hash, bars.data(), auxiliary ? bars.ends() : nullptr, bars.count);
    return hash.hex_digest();
}
#ifdef PINEFORGE_TEST_PROGRAM
void handoff(const Bars& bars, bool auxiliary) {
    if (!std::getenv("PF_BATCH_DIAGNOSTIC_FD")) return;
    // The proof covers the actual ABI span. The domain-prefixed provenance
    // hash also contains closes for auxiliary feeds; the raw total does not.
    const string kind = auxiliary ? "feed" : "chart";
    if (env("PF_BATCH_TEST_LOAD") == "looks") return diagnostic(kind + " looks " + std::to_string(bars.looked));
    constexpr char hex[] = "0123456789abcdef";
    Sha256 raw;
    string lines;
    lines.reserve(65536);
    for (int i = 0; i < bars.count; ++i) {
        const auto row = bytes(bars.data() + i, sizeof(pf_bar_t));
        raw.update(row);
        lines += kind + " bar " + std::to_string(i) + " " + sha(row) + " ";
        for (unsigned char byte : row) {
            lines += hex[byte >> 4];
            lines += hex[byte & 15];
        }
        if (auxiliary) lines += " " + std::to_string(bars.ends()[i]);
        if (lines.size() >= 64000) {
            diagnostic(lines);
            lines.clear();
        } else lines += '\n';
    }
    diagnostic(lines + kind + " total " + std::to_string(bars.count) + " " + raw.hex_digest());
}
#endif

namespace {
struct Descriptor {
    int fd;
    Descriptor(const string& path, int flags) : fd(::open(path.c_str(),flags | O_CLOEXEC,0666)) {
        check(fd >= 0,"cannot open " + path);
    }
    ~Descriptor() { if (fd >= 0) ::close(fd); }
    void sync() { check(!::fsync(fd),"cannot sync converted bars"); }
};
void publish_file(Descriptor& dir, const string& path, string_view data) {
    const auto part = path + ".tmp";
    {
        Descriptor output(part,O_CREAT | O_TRUNC | O_WRONLY);
        write_all(output.fd,data);
        output.sync();
    }
    check(!::rename(part.c_str(),path.c_str()),"cannot publish " + path);
    dir.sync();
}
} // namespace

int convert(int argc, char** argv) {
    bool aux = false;
    int modes = 0;
    std::optional<string> symbol;
    string tf;
    vector<string> paths;
    for (int i = 2; i < argc; ++i) {
        string key = argv[i];
        if (key == "--chart" || key == "--feed") {
            ++modes;
            aux = key == "--feed";
        } else if (key == "--symbol" && i+1 < argc) symbol = argv[++i];
        else if (key == "--tf" && i+1 < argc) tf = timeframe(argv[++i]);
        else if (key.compare(0,2,"--") == 0) throw Unsupported("csv2bin " + key);
        else paths.push_back(key);
    }
    if (modes != 1 || !symbol || tf.empty() || paths.size() != 2)
        throw Unsupported("csv2bin arguments");
    const auto bars = load_bars(paths[0],false,true,0,aux ? tf : "",false,nullptr,tf);
    check(bars.count > 0,"csv2bin: no bars");
    for (int i = 0; i < bars.count; ++i) {
        const auto& row = bars.data()[i];
        if (!valid(row)) throw std::runtime_error("csv2bin: invalid bar");
        if (i && row.timestamp <= bars.data()[i-1].timestamp)
            throw std::runtime_error("csv2bin: timestamps must increase");
    }
    namespace fs = std::filesystem;
    const auto& path = paths[1];
    const auto sidecar = path + ".json";
    const auto closing = fs::path(path).replace_extension(".close.bin").string();
    for (const auto& target : {path,sidecar,closing}) {
        auto st = fs::symlink_status(target);
        check(!fs::exists(st) || fs::is_regular_file(st),"invalid converter output: " + target);
    }
    auto parent = fs::path(path).parent_path();
    Descriptor directory(parent.empty() ? "." : parent.string(),O_RDONLY | O_DIRECTORY);
    if (!::unlink(sidecar.c_str())) directory.sync();
    else check(errno == ENOENT,"cannot invalidate old sidecar");
    const auto raw = bytes(bars.data(),sizeof(pf_bar_t)*bars.count);
    publish_file(directory,path,raw);
    auto meta = object();
    if (aux) {
        const auto ends = bytes(bars.ends(),sizeof(int64_t)*bars.count);
        publish_file(directory,closing,ends);
        meta["close_sha256"] = sha(ends);
    }
    meta["count"] = bars.count;
    meta["first_ts"] = bars.data()[0].timestamp;
    meta["format"] = "pf_bar_t/v1";
    meta["last_ts"] = bars.data()[bars.count-1].timestamp;
    meta["record_size"] = 48;
    meta["sha256"] = sha(raw);
    meta["symbol"] = *symbol;
    meta["tf"] = tf;
    publish_file(directory,sidecar,meta.dump() + "\n");
    return 0;
}
} // namespace pineforge::batch

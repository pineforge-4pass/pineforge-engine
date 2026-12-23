#pragma once
#include <pineforge/detail/matrix_buffer.hpp>
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/script_string.hpp>
#include <vector>
#include <string>
#include <type_traits>
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <utility>

namespace pineforge {

namespace detail {

// A matrix call the script got wrong: the exception type and English it always
// had, coded pine_matrix_error with the Pine function and the reason. Out of
// line and cold, so the accessors that check stay as small as they were.
template <class Base>
[[noreturn, gnu::noinline, gnu::cold]] void matrix_call_error(const char* function,
                                                              const char* reason,
                                                              const char* what) {
    throw coded<Base>(RunFailureCode::pine_matrix_error,
                      {{"function", function}, {"reason", reason}}, what);
}

// The matrix element cap: pine_runtime_limit.
template <class Base>
[[noreturn, gnu::noinline, gnu::cold]] void matrix_limit_error(const char* what) {
    throw coded<Base>(RunFailureCode::pine_runtime_limit,
                      {{"limit", "matrix_elements"},
                       {"max", matrix_end()}}, what);
}

// A method called on an na matrix ID: pine_na_reference.
[[noreturn, gnu::noinline, gnu::cold]] inline void matrix_na_error(const char* what) {
    throw coded<std::runtime_error>(RunFailureCode::pine_na_reference,
                                    {{"object", "matrix"}}, what);
}

// Restoring a checkpoint the generated code never took: an engine invariant.
[[noreturn, gnu::noinline, gnu::cold]] inline void matrix_snapshot_error(const char* what) {
    throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {}, what);
}

// String cells store offsets into an append-only text file. A slice,
// checkpoint or column edit can share its source's immutable byte ranges.
struct MatrixText {
    struct Span {
        std::uint64_t offset = 0, length = 0;
        char bytes[24]{};
        static constexpr auto local = std::numeric_limits<std::uint64_t>::max();
    };
    ScratchFile file;
    std::uint64_t end = 0;
    std::size_t inline_limit;
    explicit MatrixText(std::size_t limit) : inline_limit(limit) { file.bound_cache(); }

    void write(std::string_view value) {
        if (!value.empty()) {
            file.open("pineforge-matrix-text");
            file.write(end, value.data(), value.size());
            end += value.size();
        }
    }
    Span append(std::string_view value) {
        Span span;
        span.length = value.size();
        if (value.size() <= std::min(inline_limit, sizeof span.bytes)) {
            span.offset = Span::local;
            if (!value.empty()) std::memcpy(span.bytes, value.data(), value.size());
        } else {
            span.offset = end;
            write(value);
        }
        return span;
    }
    void read(const Span& span, std::uint64_t off, char* dst, std::size_t n) const {
        if (span.offset == Span::local) std::memcpy(dst, span.bytes + off, n);
        else file.read(span.offset + off, dst, n);
    }
    template<class Emit>
    void visit(const Span& span, Emit&& emit) const {
        visit_script_bytes(span.length, [&](std::uint64_t offset, char* out, std::size_t n) {
            read(span, offset, out, n);
        }, emit);
    }
    bool less(const Span& a, const Span& b) const {
        if (a.offset == b.offset && a.offset != Span::local) return a.length < b.length;
        for (std::uint64_t i = 0; i < std::min(a.length, b.length); ++i) {
            char x, y;
            read(a, i, &x, 1);
            read(b, i, &y, 1);
            if (x != y) return std::char_traits<char>::lt(x, y);
        }
        return a.length < b.length;
    }
};

template<class T>
struct MatrixRows {
    static constexpr bool text = std::is_same_v<T, std::string>;
    using Rep = std::conditional_t<text, MatrixText::Span,
                std::conditional_t<std::is_same_v<T, bool>, char, T>>;
    static constexpr bool slotted = MatrixBuffer<Rep>::slotted;
    using Row = std::vector<T>;
    std::shared_ptr<ScriptCacheBudget> budget;
    std::size_t height, width;
    MatrixBuffer<Rep> cells;
    std::shared_ptr<MatrixText> strings;
    struct PinnedRow {
        std::conditional_t<slotted, ElementPin, ScriptCacheCharge> charge;
        Row values;

        void account(const std::shared_ptr<ScriptCacheBudget>& owner) noexcept {
            if constexpr (slotted) {
                charge.account(values, sizeof(Row));
            } else {
                auto bytes = sizeof(Row) + values.capacity() * sizeof(T);
                if constexpr (text)
                    for (const auto& field : values) bytes += field.capacity();
                charge.pin(owner, bytes);
            }
        }
    };
    // The API lends const row vectors, not the outer matrix. Other rows
    // stay paged, even when there are many zero-width rows.
    std::map<std::size_t, PinnedRow> borrowed;

    MatrixRows(std::size_t rows, std::size_t cols,
               std::shared_ptr<ScriptCacheBudget> owner = script_cache_slot(),
               std::shared_ptr<MatrixText> pool = {}, const MatrixBuffer<Rep>* source = nullptr)
        : budget(std::move(owner)), height(rows), width(cols),
          cells(matrix_extent(rows, cols), budget->policy.matrix_cells, budget, source),
          strings(std::move(pool)) {
        if constexpr (text) {
            if (!strings) strings = std::make_shared<MatrixText>(budget->policy.string_chars);
        }
    }

    MatrixRows(const MatrixRows& source)
        : budget(source.budget), height(source.height), width(source.width),
          cells([&] {
              if constexpr (slotted) return MatrixBuffer<Rep>(source.cells);
              else return MatrixBuffer<Rep>(matrix_extent(height, width),
                                            budget->policy.matrix_cells, budget);
          }()), strings(source.strings) {
        if constexpr (!slotted)
            for (std::size_t i = 0; i < height * width; ++i) append_from(source, i);
    }
    MatrixRows(MatrixRows&&) noexcept = default;
    MatrixRows& operator=(MatrixRows&&) noexcept = default;
    MatrixRows& operator=(const MatrixRows& source) {
        if (&source != this) *this = MatrixRows(source);
        return *this;
    }

    void append(const T& value) {
        if constexpr (text) cells.append(strings->append(value));
        else cells.append(value);
    }
    void append_from(const MatrixRows& source, std::size_t index) {
        if constexpr (slotted) {
            cells.slots.append_from(source.cells.slots, index);
        } else source.cells.visit(index, [&](const Rep& rep) {
            if constexpr (text) {
                if (strings != source.strings) {
                    const auto offset = strings->end;
                    if (rep.offset == MatrixText::Span::local) {
                        cells.append(strings->append({rep.bytes, static_cast<size_t>(rep.length)}));
                        return;
                    }
                    source.strings->visit(rep, [&](std::string_view part) { strings->write(part); });
                    cells.append({offset, rep.length});
                    return;
                }
            }
            cells.append(rep);
        });
    }
    void append_range(const MatrixRows& source, std::size_t first, std::size_t count) {
        if constexpr (slotted) {
            cells.slots.append_range(source.cells.slots, first, count);
        } else {
            for (std::size_t i = 0; i < count; ++i) append_from(source, first + i);
        }
    }
    template<class Emit>
    void visit(std::size_t index, Emit&& emit) const {
        cells.visit(index, [&](const Rep& value) {
            if constexpr (text) strings->visit(value, emit);
            else if constexpr (std::is_same_v<T, bool>) emit(value != 0);
            else emit(value);
        });
    }
    T get(std::size_t index) const {
        if constexpr (text) {
            std::string value;
            const auto span = cells.get(index);
            value.resize(span.length);
            if (span.length) strings->read(span, 0, value.data(), value.size());
            return value;
        } else return cells.get(index);
    }
    void set(std::size_t index, const T& value) {
        if constexpr (text) cells.set(index, strings->append(value));
        else cells.set(index, value);
        if (!borrowed.empty()) {
            const auto it = borrowed.find(index / width);
            if (it != borrowed.end()) {
                auto& pin = it->second;
                try {
                    if constexpr (slotted) pin.values[index % width] = cells.get(index);
                    else pin.values[index % width] = value;
                } catch (...) { pin.account(budget); throw; }
                pin.account(budget);
            }
        }
    }
    void fill(const T& value) {
        if constexpr (text) {
            if (height && width) {
                const auto rep = strings->append(value);
                for (std::size_t i = 0; i < height * width; ++i) {
                    if (cells.size() == i) cells.append(rep);
                    else cells.set(i, rep);
                }
            }
        } else if constexpr (slotted) {
            if constexpr (std::is_default_constructible_v<T>) {
                if (!cells.size()) cells.slots.resize(height * width);
                cells.slots.fill(value);
            } else if (!cells.size()) {
                for (std::size_t i = 0; i < height * width; ++i) cells.append(value);
            } else {
                cells.slots.fill(value);
            }
        } else {
            for (std::size_t i = 0; i < height * width; ++i) {
                if (cells.size() == i) cells.append(value);
                else cells.set(i, value);
            }
        }
        for (auto& [index, pin] : borrowed) {
            try {
                if constexpr (slotted) {
                    auto at = pin.values.begin();
                    cells.slots.visit_range(index * width, width, [&](const T& v) { *at++ = v; });
                } else {
                    std::fill(pin.values.begin(), pin.values.end(), value);
                }
            } catch (...) { pin.account(budget); throw; }
            pin.account(budget);
        }
    }
    Row row(std::size_t r, ElementPin* retained = nullptr) const {
        Row result;
        result.reserve(width);
        if constexpr (slotted) {
            auto transient = retained ? ElementPin{} : cells.pin();
            cells.slots.visit_range(r * width, width, [&](const T& cell) { result.push_back(cell); });
            (retained ? *retained : transient).account(result, sizeof(Row));
        } else {
            for (std::size_t c = 0; c < width; ++c) result.push_back(get(r * width + c));
        }
        return result;
    }
    const Row& row_ref(std::size_t r) {
        const auto found = borrowed.find(r);
        if (found != borrowed.end()) return found->second.values;
        PinnedRow pin;
        if constexpr (slotted) {
            pin.charge = cells.pin();
            pin.values = row(r, &pin.charge);
        } else {
            auto bytes = sizeof(Row) + width * sizeof(T);
            if constexpr (text)
                for (std::size_t c = 0; c < width; ++c) bytes += cells.get(r * width + c).length;
            pin.charge.pin(budget, bytes);
            pin.values = row(r);
            pin.account(budget);
        }
        return borrowed.emplace(r, std::move(pin)).first->second.values;
    }
    void reorder(MatrixRows next) {
        // A row permutation changes values but not the vector objects a
        // host already holds. Prepare all copies before changing any pin.
        for (const auto& entry : borrowed) next.row_ref(entry.first);
        for (auto& [index, pin] : borrowed)
            std::swap(pin, next.borrowed.at(index));
        borrowed.swap(next.borrowed);
        *this = std::move(next);
    }

    // Build a complete replacement while the source remains valid, including
    // when an input row is borrowed from the same matrix.
    template<class Write>
    MatrixRows generate(std::size_t rows, std::size_t cols, Write write) const {
        MatrixRows out(rows, cols, budget, strings, &cells);
        if (cols) {
            for (std::size_t r = 0; r < rows; ++r)
                for (std::size_t c = 0; c < cols; ++c) write(out, r, c);
        }
        return out;
    }
    template<class Index>
    MatrixRows remap(std::size_t rows, std::size_t cols, Index index) const {
        if constexpr (slotted) {
            MatrixRows out(rows, cols, budget, strings, &cells);
            if (cols) for (std::size_t r = 0; r < rows; ++r) {
                for (std::size_t c = 0; c < cols;) {
                    const auto first = index(r, c);
                    std::size_t n = 1;
                    while (c + n < cols && index(r, c + n) == first + n) ++n;
                    if (n == 1) out.append_from(*this, first);
                    else out.append_range(*this, first, n);
                    c += n;
                }
            }
            return out;
        }
        return generate(rows, cols, [&](MatrixRows& out, std::size_t r, std::size_t c) {
            out.append_from(*this, index(r, c));
        });
    }
};
} // namespace detail

template <typename T>
class GenericMatrix {
    using Storage = detail::MatrixRows<T>;

    static constexpr const char* kNaIdError =
        "matrix operation on na ID";
    static constexpr const char* kInvalidSnapshotError =
        "matrix restore from invalid snapshot";

    std::shared_ptr<Storage> storage_;

    explicit GenericMatrix(Storage data)
        : storage_(std::make_shared<Storage>(std::move(data))) {}

    Storage& require_storage() {
        if (!storage_) detail::matrix_na_error(kNaIdError);
        return *storage_;
    }

    const Storage& require_storage() const {
        if (!storage_) detail::matrix_na_error(kNaIdError);
        return *storage_;
    }

public:
    // A GenericMatrix is a reference handle (a source language's matrix ID).
    // Copies and assignments alias their backing store; copy() is the
    // explicit operation that creates an independent handle.
    GenericMatrix() noexcept = default;
    GenericMatrix(const GenericMatrix&) noexcept = default;
    GenericMatrix& operator=(const GenericMatrix&) noexcept = default;

    // Preserve the source handle across C++ moves, matching handle assignment.
    GenericMatrix(GenericMatrix&& other) noexcept
        : storage_(other.storage_) {}
    GenericMatrix& operator=(GenericMatrix&& other) noexcept {
        if (this != &other) storage_ = other.storage_;
        return *this;
    }

    // Snapshot copies the outer matrix state with ordinary T copy semantics.
    // Primitive elements are detached values; UDT/collection handles remain
    // shallow aliases so generated checkpoints can recurse through them.
    class Snapshot {
        std::shared_ptr<Storage> identity_;
        Storage state_;

        Snapshot(std::shared_ptr<Storage> identity, const Storage& state)
            : identity_(std::move(identity)), state_(state) {}

        friend class GenericMatrix;

    public:
        Snapshot(const Snapshot&) = default;
        Snapshot& operator=(const Snapshot&) = default;
        Snapshot(Snapshot&&) = default;
        Snapshot& operator=(Snapshot&&) = default;
    };

    ~GenericMatrix() = default;

    [[nodiscard]] static GenericMatrix new_(int rows, int cols, T init) {
        if (rows < 0 || cols < 0)
            detail::matrix_call_error<std::invalid_argument>(
                "matrix.new", "negative_dimensions",
                "matrix.new: negative dimensions");
        Storage data(rows, cols);
        data.fill(init);
        return GenericMatrix(std::move(data));
    }

    [[nodiscard]] static GenericMatrix new_(int rows, int cols) {
        static_assert(std::is_default_constructible_v<T>,
                      "matrix.new: no-init overload requires default-constructible T");
        // Without an initializer, fill every cell with na<T>().
        return new_(rows, cols, na<T>());
    }

    T get(int row, int col) const {
        const auto& storage = require_storage();
        if (row < 0 || row >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.get", "row_index_out_of_range",
                "matrix.get: row index out of range");
        if (col < 0 || col >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.get", "column_index_out_of_range",
                "matrix.get: column index out of range");
        return storage.get(row * storage.width + col);
    }

    void set(int row, int col, T val) {
        auto& storage = require_storage();
        if (row < 0 || row >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.set", "row_index_out_of_range",
                "matrix.set: row index out of range");
        if (col < 0 || col >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.set", "column_index_out_of_range",
                "matrix.set: column index out of range");
        storage.set(row * storage.width + col, val);
    }

    void fill(T val) {
        require_storage().fill(val);
    }

    int rows() const {
        return static_cast<int>(require_storage().height);
    }
    int columns() const {
        return static_cast<int>(require_storage().width);
    }

    std::size_t resident_cells() const {
        const auto& s = require_storage();
        return s.cells.resident() + s.borrowed.size() * s.width;
    }
    std::size_t resident_rows() const { return require_storage().borrowed.size(); }

private:
    const Storage& checked_row(int idx) const {
        const auto& storage = require_storage();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.row", "row_index_out_of_range",
                "matrix.row: row index out of range");
        return storage;
    }

    const Storage& checked_col(int idx) const {
        const auto& storage = require_storage();
        if (idx < 0 || idx >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.col", "column_index_out_of_range",
                "matrix.col: column index out of range");
        return storage;
    }

public:
    std::vector<T> row(int idx) const { return checked_row(idx).row(idx); }
    std::vector<T> col(int idx) const {
        const auto& s = checked_col(idx);
        std::vector<T> out;
        out.reserve(s.height);
        if constexpr (Storage::slotted) {
            auto pin = s.cells.pin();
            for (std::size_t r = 0; r < s.height; ++r)
                s.visit(r * s.width + idx, [&](const T& value) { out.push_back(value); });
            pin.account(out);
        } else {
            for (std::size_t r = 0; r < s.height; ++r) out.push_back(s.get(r * s.width + idx));
        }
        return out;
    }

    template<class Emit>
    void visit_row(int idx, Emit&& emit) const {
        const auto& s = checked_row(idx);
        if constexpr (Storage::slotted) {
            std::size_t c = 0;
            s.cells.slots.visit_range(idx * s.width, s.width, [&](const T& cell) { emit(c++, cell); });
        } else {
            for (std::size_t c = 0; c < s.width; ++c)
                s.visit(idx * s.width + c, [&](const auto& cell) { emit(c, cell); });
        }
    }
    template<class Emit>
    void visit_col(int idx, Emit&& emit) const {
        const auto& s = checked_col(idx);
        for (std::size_t r = 0; r < s.height; ++r)
            s.visit(r * s.width + idx, [&](const auto& cell) { emit(r, cell); });
    }

    // A row reference has no release call. It belongs to this matrix until
    // a structural change replaces the rows, a restore, or final destruction.
    template <typename U = T,
              typename = std::enable_if_t<std::is_same_v<U, T> && !std::is_same_v<T, bool>>>
    const std::vector<T>& row_ref(int idx) const {
        (void)require_storage();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.row", "row_index_out_of_range",
                "matrix.row_ref: row index out of range");
        return storage_->row_ref(idx);
    }

    void add_row(int idx, const std::vector<T>& values) {
        auto& s = require_storage();
        if (idx < 0 || idx > rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.add_row", "row_index_out_of_range",
                "matrix.add_row: row index out of range");
        if ((s.height || s.width) && values.size() != s.width)
            detail::matrix_call_error<std::runtime_error>(
                "matrix.add_row", "values_size_mismatch",
                "matrix.add_row: values size must equal columns()");
        const auto pos = static_cast<std::size_t>(idx);
        Storage out(s.height + 1, values.size(), s.budget, s.strings, &s.cells);
        out.append_range(s, 0, pos * s.width);
        for (const auto& value : values) out.append(value);
        out.append_range(s, pos * s.width, (s.height - pos) * s.width);
        s = std::move(out);
    }

    void add_col(int idx, const std::vector<T>& values) {
        auto& s = require_storage();
        if (idx < 0 || idx > columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.add_col", "column_index_out_of_range",
                "matrix.add_col: column index out of range");
        if ((s.height || s.width) && values.size() != s.height)
            detail::matrix_call_error<std::runtime_error>(
                "matrix.add_col", "values_size_mismatch",
                "matrix.add_col: values size must equal rows()");
        const auto pos = static_cast<std::size_t>(idx);
        s = s.generate(values.size(), s.width + 1, [&](Storage& out, size_t r, size_t c) {
            if (c == pos) out.append(values[r]);
            else out.append_from(s, r * s.width + c - (c > pos));
        });
    }

    void remove_row(int idx) {
        auto& s = require_storage();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.remove_row", "row_index_out_of_range",
                "matrix.remove_row: row index out of range");
        s = s.remap(s.height - 1, s.width, [&](size_t r, size_t c) {
            return (r + (r >= static_cast<size_t>(idx))) * s.width + c;
        });
    }

    void remove_col(int idx) {
        auto& s = require_storage();
        if (idx < 0 || idx >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.remove_col", "column_index_out_of_range",
                "matrix.remove_col: column index out of range");
        s = s.remap(s.height, s.width - 1, [&](size_t r, size_t c) {
            return r * s.width + c + (c >= static_cast<size_t>(idx));
        });
    }

    void swap_rows(int i, int j) {
        auto& s = require_storage();
        if (i < 0 || i >= rows() || j < 0 || j >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.swap_rows", "row_index_out_of_range",
                "matrix.swap_rows: row index out of range");
        s.reorder(s.remap(s.height, s.width, [&](int r, size_t c) {
            return (r == i ? j : r == j ? i : r) * s.width + c;
        }));
    }

    void swap_columns(int i, int j) {
        auto& s = require_storage();
        if (i < 0 || i >= columns() || j < 0 || j >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.swap_columns", "column_index_out_of_range",
                "matrix.swap_columns: column index out of range");
        s = s.remap(s.height, s.width, [&](size_t r, int c) {
            return r * s.width + (c == i ? j : c == j ? i : c);
        });
    }

    [[nodiscard]] GenericMatrix copy() const {
        return GenericMatrix(require_storage());
    }

    [[nodiscard]] GenericMatrix submatrix(int from_row, int to_row,
                                              int from_col, int to_col) const {
        const auto& s = require_storage();
        if (from_row < 0 || to_row > rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.submatrix", "row_index_out_of_range",
                "matrix.submatrix: row index out of range");
        if (from_col < 0 || to_col > columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.submatrix", "column_index_out_of_range",
                "matrix.submatrix: column index out of range");
        if (from_row > to_row)
            detail::matrix_call_error<std::invalid_argument>(
                "matrix.submatrix", "from_row_after_to_row",
                "matrix.submatrix: from_row must be <= to_row");
        if (from_col > to_col)
            detail::matrix_call_error<std::invalid_argument>(
                "matrix.submatrix", "from_col_after_to_col",
                "matrix.submatrix: from_col must be <= to_col");
        return GenericMatrix(s.remap(to_row - from_row, to_col - from_col,
            [&](size_t r, size_t c) { return (r + from_row) * s.width + c + from_col; }));
    }

    [[nodiscard]] GenericMatrix transpose() const {
        static_assert(std::is_default_constructible_v<T>,
                      "matrix.transpose: requires default-constructible element type");
        const auto& s = require_storage();
        return GenericMatrix(s.remap(s.width, s.height,
            [&](size_t r, size_t c) { return c * s.width + r; }));
    }

    [[nodiscard]] GenericMatrix concat(const GenericMatrix& other, bool horizontal) const {
        const auto& s = require_storage();
        const auto& b = other.require_storage();
        if (horizontal) {
            if (rows() != other.rows())
                detail::matrix_call_error<std::invalid_argument>(
                    "matrix.concat", "row_count_mismatch",
                    "matrix.concat: row count mismatch");
        } else {
            if (columns() != other.columns())
                detail::matrix_call_error<std::invalid_argument>(
                    "matrix.concat", "column_count_mismatch",
                    "matrix.concat: column count mismatch");
        }
        Storage out(horizontal ? s.height : s.height + b.height,
                    horizontal ? s.width + b.width : s.width, s.budget, s.strings, &s.cells);
        if (horizontal && out.width) {
            for (std::size_t r = 0; r < s.height; ++r) {
                out.append_range(s, r * s.width, s.width);
                out.append_range(b, r * b.width, b.width);
            }
        } else {
            out.append_range(s, 0, s.height * s.width);
            out.append_range(b, 0, b.height * b.width);
        }
        return GenericMatrix(std::move(out));
    }

    void reshape(int new_rows, int new_cols) {
        static_assert(std::is_default_constructible_v<T>,
                      "matrix.reshape: requires default-constructible element type");
        auto& s = require_storage();
        if (new_rows < 0 || new_cols < 0)
            detail::matrix_call_error<std::runtime_error>(
                "matrix.reshape", "negative_dimensions",
                "GenericMatrix::reshape: negative dimension");
        const auto total = static_cast<std::int64_t>(new_rows) * new_cols;
        if (total > std::numeric_limits<int>::max())
            detail::matrix_limit_error<std::runtime_error>("matrix.reshape: dimension overflow");
        if (static_cast<size_t>(total) != s.height * s.width)
            detail::matrix_call_error<std::runtime_error>(
                "matrix.reshape", "element_count_mismatch",
                "reshape: total element count must match");
        // Retire each row pin; the slot plane is already in flattened order.
        s.borrowed.clear();
        s.height = new_rows;
        s.width = new_cols;
    }

    void reverse() {
        auto& s = require_storage();
        s.reorder(s.remap(s.height, s.width, [&](size_t r, size_t c) {
            return (s.height - 1 - r) * s.width + c;
        }));
    }

    void sort(int column, bool ascending = true) {
        static_assert(!std::is_same_v<T, bool>, "matrix.sort: not supported on bool element type");
        static_assert(std::is_same_v<T, int> || std::is_same_v<T, std::int64_t> ||
                      std::is_same_v<T, bool> || std::is_same_v<T, std::string>,
                      "matrix.sort: requires int, int64_t, bool, or std::string element type");
        auto& s = require_storage();
        detail::MatrixBuffer<size_t> indices(s.height, s.budget->policy.matrix_rows, s.budget);
        for (size_t i = 0; i < s.height; ++i) indices.append(i);
        detail::matrix_sort(indices, [&](size_t a, size_t b) {
            // Descending order is the whole ascending order read backwards.
            if (!ascending) std::swap(a, b);
            const auto lhs = s.cells.get(a * s.width + column);
            const auto rhs = s.cells.get(b * s.width + column);
            if constexpr (Storage::text) {
                if (s.strings->less(lhs, rhs)) return true;
                if (s.strings->less(rhs, lhs)) return false;
            } else if (lhs != rhs) {
                if (pineforge::is_na(lhs)) return false;
                if (pineforge::is_na(rhs)) return true;
                return lhs < rhs;
            }
            return a < b;
        });
        s.reorder(s.remap(s.height, s.width, [&](size_t r, size_t c) {
            return indices.get(r) * s.width + c;
        }));
    }

    int elements_count() const {
        const auto& s = require_storage();
        if (s.height * s.width > static_cast<size_t>(std::numeric_limits<int>::max()))
            detail::matrix_limit_error<std::overflow_error>(
                "matrix.elements_count: total exceeds int range");
        return static_cast<int>(s.height * s.width);
    }

    [[nodiscard]] bool is_na() const noexcept { return !storage_; }

    [[nodiscard]] Snapshot snapshot() const {
        return Snapshot(storage_, require_storage());
    }

    void restore(const Snapshot& snapshot) {
        if (!snapshot.identity_) {
            detail::matrix_snapshot_error(kInvalidSnapshotError);
        }
        if constexpr (Storage::slotted) {
            auto& identity = *snapshot.identity_;
            identity.cells.slots.restore(snapshot.state_.cells.slots);
            identity.borrowed.clear();
            identity.height = snapshot.state_.height;
            identity.width = snapshot.state_.width;
        } else {
            Storage replacement(snapshot.state_);
            *snapshot.identity_ = std::move(replacement);
        }
        storage_ = snapshot.identity_;
    }
};

template <typename T>
inline bool is_na(const GenericMatrix<T>& matrix) noexcept {
    return matrix.is_na();
}

// Deprecated spelling, kept as an exact alias template so generated code and
// the source adapter compile unchanged (the source-runtime extraction, the same treatment
// session_time.hpp / str_utils.hpp received in lane L11). New code names
// GenericMatrix<T>.
template <typename T>
using PineGenericMatrix = GenericMatrix<T>;

} // namespace pineforge

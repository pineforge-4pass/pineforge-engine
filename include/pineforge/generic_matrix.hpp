#pragma once
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <vector>
#include <string>
#include <type_traits>
#include <algorithm>
#include <stdexcept>
#include <cstdint>
#include <limits>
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

// The matrix element cap (the int range): pine_runtime_limit.
template <class Base>
[[noreturn, gnu::noinline, gnu::cold]] void matrix_limit_error(const char* what) {
    throw coded<Base>(RunFailureCode::pine_runtime_limit,
                      {{"limit", "matrix_elements"},
                       {"max", std::numeric_limits<int>::max()}}, what);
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

// Storage-agnostic structural helpers parameterized on the underlying
// row container type. Used by both GenericMatrix<T> (T != bool;
// row = std::vector<T>) and GenericMatrix<bool> (row =
// std::vector<char>) so both share a single implementation for every
// method that doesn't care about the element type at the boundary.

// A rectangular matrix has two dimensions even when it has no elements.
// Keep both in the shared value copied by snapshots and by copy().
// Store the width separately so it survives even when there are no rows.
template <typename Row>
struct MatrixRows {
    std::vector<Row> data;
    size_t width;

    MatrixRows(std::vector<Row> rows, size_t cols)
        : data(std::move(rows)), width(cols) {}

    // Only a matrix with neither rows nor columns takes its shape from insertion.
    bool has_shape() const noexcept { return !data.empty() || width != 0; }

    template <typename T>
    void add_row(int idx, const std::vector<T>& values) {
        if (idx < 0 || static_cast<size_t>(idx) > data.size())
            matrix_call_error<std::out_of_range>(
                "matrix.add_row", "row_index_out_of_range",
                "matrix.add_row: row index out of range");
        // Once the matrix has a shape, each new row must match its width.
        if (has_shape() && values.size() != width)
            matrix_call_error<std::runtime_error>(
                "matrix.add_row", "values_size_mismatch",
                "matrix.add_row: values size must equal columns()");
        Row row(values.begin(), values.end());
        data.insert(data.begin() + idx, std::move(row));
        width = data.front().size();
    }

    template <typename T>
    void add_col(int idx, const std::vector<T>& values) {
        if (idx < 0 || static_cast<size_t>(idx) > width)
            matrix_call_error<std::out_of_range>(
                "matrix.add_col", "column_index_out_of_range",
                "matrix.add_col: column index out of range");
        if (has_shape() && values.size() != data.size())
            matrix_call_error<std::runtime_error>(
                "matrix.add_col", "values_size_mismatch",
                "matrix.add_col: values size must equal rows()");
        // The first column supplies the height. Commit only after every
        // insertion succeeds, including conversions into byte-backed rows.
        // Even a column with no rows increases the width by one.
        auto next = data;
        next.resize(values.size());
        for (size_t r = 0; r < next.size(); ++r)
            next[r].insert(next[r].begin() + idx, values[r]);
        data.swap(next);
        ++width;
    }
};

template <typename Row>
inline void erase_row(std::vector<Row>& data, int idx) {
    data.erase(data.begin() + idx);
}

template <typename Row>
inline void erase_col(MatrixRows<Row>& matrix, int idx) {
    // Strong guarantee: build a new buffer, swap on success.
    auto& data = matrix.data;
    std::vector<Row> next;
    next.reserve(data.size());
    for (const auto& r : data) {
        Row row = r;
        row.erase(row.begin() + idx);
        next.push_back(std::move(row));
    }
    data.swap(next);
    --matrix.width;
}

template <typename Row>
inline void swap_rows_impl(std::vector<Row>& data, int i, int j) {
    std::swap(data[i], data[j]);
}

template <typename Row>
inline void swap_cols_impl(std::vector<Row>& data, int i, int j) {
    // Strong guarantee: build a new buffer, swap on success.
    std::vector<Row> next = data;
    for (auto& r : next) std::swap(r[i], r[j]);
    data.swap(next);
}

template <typename Row>
inline std::vector<Row> copy_submatrix(const std::vector<Row>& data,
                                       int from_row, int to_row,
                                       int from_col, int to_col) {
    std::vector<Row> out;
    out.reserve(static_cast<size_t>(to_row - from_row));
    for (int r = from_row; r < to_row; ++r) {
        Row row(data[r].begin() + from_col, data[r].begin() + to_col);
        out.push_back(std::move(row));
    }
    return out;
}

template <typename Row>
inline std::vector<Row> transpose_impl(const std::vector<Row>& data,
                                       int r, int c,
                                       const typename Row::value_type& zero) {
    std::vector<Row> out(static_cast<size_t>(c),
                         Row(static_cast<size_t>(r), zero));
    for (int i = 0; i < r; ++i)
        for (int j = 0; j < c; ++j)
            out[j][i] = data[i][j];
    return out;
}

template <typename Row>
inline void concat_impl(MatrixRows<Row>& m, const MatrixRows<Row>& other,
                        bool horizontal) {
    if (horizontal) {
        for (size_t r = 0; r < m.data.size(); ++r)
            m.data[r].insert(m.data[r].end(), other.data[r].begin(), other.data[r].end());
        m.width += other.width;
    } else {
        for (const auto& row : other.data) m.data.push_back(row);
    }
}

template <typename Row>
inline void reshape_impl(MatrixRows<Row>& matrix, int new_rows, int new_cols,
                         const typename Row::value_type& zero) {
    auto& data = matrix.data;
    if (new_rows < 0 || new_cols < 0)
        matrix_call_error<std::runtime_error>(
            "matrix.reshape", "negative_dimensions",
            "GenericMatrix::reshape: negative dimension");
    const int64_t total = static_cast<int64_t>(new_rows) * static_cast<int64_t>(new_cols);
    if (total > static_cast<int64_t>(std::numeric_limits<int>::max()))
        matrix_limit_error<std::runtime_error>("matrix.reshape: dimension overflow");
    // Reshaping must preserve the total number of elements.
    if (static_cast<size_t>(total) != data.size() * matrix.width)
        matrix_call_error<std::runtime_error>(
            "matrix.reshape", "element_count_mismatch",
            "reshape: total element count must match");
    std::vector<typename Row::value_type> flat;
    flat.reserve(static_cast<size_t>(total));
    for (const auto& r : data) for (const auto& v : r) flat.push_back(v);
    std::vector<Row> next(static_cast<size_t>(new_rows),
                          Row(static_cast<size_t>(new_cols), zero));
    size_t k = 0;
    for (int r = 0; r < new_rows; ++r)
        for (int c = 0; c < new_cols; ++c)
            next[r][c] = flat[k++];
    data.swap(next);
    matrix.width = static_cast<size_t>(new_cols);
}

template <typename Row>
inline int elements_count_impl(const std::vector<Row>& data) {
    int64_t total = 0;
    for (const auto& r : data) total += static_cast<int64_t>(r.size());
    if (total > static_cast<int64_t>(std::numeric_limits<int>::max()))
        matrix_limit_error<std::overflow_error>(
            "matrix.elements_count: total exceeds int range");
    return static_cast<int>(total);
}

template <typename Row>
inline void sort_impl(std::vector<Row>& data, int column, bool ascending) {
    std::sort(data.begin(), data.end(),
        [column, ascending](const Row& a, const Row& b) {
            return ascending ? (a[column] < b[column]) : (b[column] < a[column]);
        });
}

} // namespace detail

template <typename T>
class GenericMatrix {
    using Data = std::vector<std::vector<T>>;
    using Storage = detail::MatrixRows<std::vector<T>>;

    static constexpr const char* kNaIdError =
        "matrix operation on na ID";
    static constexpr const char* kInvalidSnapshotError =
        "matrix restore from invalid snapshot";

    std::shared_ptr<Storage> storage_;

    GenericMatrix(Data data, size_t width)
        : storage_(std::make_shared<Storage>(std::move(data), width)) {}

    Storage& require_storage() {
        if (!storage_) detail::matrix_na_error(kNaIdError);
        return *storage_;
    }

    const Storage& require_storage() const {
        if (!storage_) detail::matrix_na_error(kNaIdError);
        return *storage_;
    }

    Data& data() { return require_storage().data; }
    const Data& data() const { return require_storage().data; }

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
        Data data(static_cast<size_t>(rows),
                  std::vector<T>(static_cast<size_t>(cols), init));
        return GenericMatrix(std::move(data), static_cast<size_t>(cols));
    }

    [[nodiscard]] static GenericMatrix new_(int rows, int cols) {
        static_assert(std::is_default_constructible_v<T>,
                      "matrix.new: no-init overload requires default-constructible T");
        // Without an initializer, fill every cell with na<T>().
        return new_(rows, cols, na<T>());
    }

    T get(int row, int col) const {
        const Data& values = data();
        if (row < 0 || row >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.get", "row_index_out_of_range",
                "matrix.get: row index out of range");
        if (col < 0 || col >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.get", "column_index_out_of_range",
                "matrix.get: column index out of range");
        return values[static_cast<size_t>(row)][static_cast<size_t>(col)];
    }

    void set(int row, int col, T val) {
        Data& values = data();
        if (row < 0 || row >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.set", "row_index_out_of_range",
                "matrix.set: row index out of range");
        if (col < 0 || col >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.set", "column_index_out_of_range",
                "matrix.set: column index out of range");
        values[static_cast<size_t>(row)][static_cast<size_t>(col)] = val;
    }

    void fill(T val) {
        for (auto& r : data()) std::fill(r.begin(), r.end(), val);
    }

    int rows() const {
        return static_cast<int>(data().size());
    }
    int columns() const {
        return static_cast<int>(require_storage().width);
    }

    std::vector<T> row(int idx) const {
        const Data& values = data();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.row", "row_index_out_of_range",
                "matrix.row: row index out of range");
        return values[static_cast<size_t>(idx)];
    }

    std::vector<T> col(int idx) const {
        const Data& values = data();
        if (idx < 0 || idx >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.col", "column_index_out_of_range",
                "matrix.col: column index out of range");
        std::vector<T> out;
        out.reserve(values.size());
        for (const auto& r : values) out.push_back(r[static_cast<size_t>(idx)]);
        return out;
    }

    template <typename U = T,
              typename = std::enable_if_t<!std::is_same_v<U, bool>>>
    const std::vector<T>& row_ref(int idx) const {
        const Data& values = data();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.row", "row_index_out_of_range",
                "matrix.row_ref: row index out of range");
        return values[static_cast<size_t>(idx)];
    }

    void add_row(int idx, const std::vector<T>& values) {
        require_storage().add_row(idx, values);
    }

    void add_col(int idx, const std::vector<T>& values) {
        require_storage().add_col(idx, values);
    }

    void remove_row(int idx) {
        (void)data();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.remove_row", "row_index_out_of_range",
                "matrix.remove_row: row index out of range");
        detail::erase_row(data(), idx);
    }

    void remove_col(int idx) {
        (void)data();
        if (idx < 0 || idx >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.remove_col", "column_index_out_of_range",
                "matrix.remove_col: column index out of range");
        detail::erase_col(require_storage(), idx);
    }

    void swap_rows(int i, int j) {
        (void)data();
        if (i < 0 || i >= rows() || j < 0 || j >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.swap_rows", "row_index_out_of_range",
                "matrix.swap_rows: row index out of range");
        detail::swap_rows_impl(data(), i, j);
    }

    void swap_columns(int i, int j) {
        (void)data();
        if (i < 0 || i >= columns() || j < 0 || j >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.swap_columns", "column_index_out_of_range",
                "matrix.swap_columns: column index out of range");
        detail::swap_cols_impl(data(), i, j);
    }

    [[nodiscard]] GenericMatrix copy() const {
        return GenericMatrix(data(), require_storage().width);
    }

    [[nodiscard]] GenericMatrix submatrix(int from_row, int to_row,
                                              int from_col, int to_col) const {
        (void)data();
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
        return GenericMatrix(
            detail::copy_submatrix(data(), from_row, to_row,
                                   from_col, to_col), static_cast<size_t>(to_col - from_col));
    }

    [[nodiscard]] GenericMatrix transpose() const {
        static_assert(std::is_default_constructible_v<T>,
                      "matrix.transpose: requires default-constructible element type");
        return GenericMatrix(
            detail::transpose_impl(data(), rows(), columns(), T{}), data().size());
    }

    [[nodiscard]] GenericMatrix concat(const GenericMatrix& other, bool horizontal) const {
        (void)data();
        (void)other.data();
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
        GenericMatrix m = copy();
        detail::concat_impl(m.require_storage(), other.require_storage(), horizontal);
        return m;
    }

    void reshape(int new_rows, int new_cols) {
        static_assert(std::is_default_constructible_v<T>,
                      "matrix.reshape: requires default-constructible element type");
        detail::reshape_impl(require_storage(), new_rows, new_cols, T{});
    }

    void reverse() {
        Data& values = data();
        std::reverse(values.begin(), values.end());
    }

    void sort(int column, bool ascending = true) {
        static_assert(std::is_same_v<T, int> ||
                      std::is_same_v<T, bool> ||
                      std::is_same_v<T, std::string>,
                      "matrix.sort: requires int, bool, or std::string element type");
        detail::sort_impl(data(), column, ascending);
    }

    int elements_count() const {
        return detail::elements_count_impl(data());
    }

    [[nodiscard]] bool is_na() const noexcept { return !storage_; }

    [[nodiscard]] Snapshot snapshot() const {
        return Snapshot(storage_, require_storage());
    }

    void restore(const Snapshot& snapshot) {
        if (!snapshot.identity_) {
            detail::matrix_snapshot_error(kInvalidSnapshotError);
        }
        Storage replacement(snapshot.state_);
        *snapshot.identity_ = std::move(replacement);
        storage_ = snapshot.identity_;
    }
};

// GenericMatrix<bool> uses std::vector<char> as the row container because
// std::vector<bool>'s proxy storage doesn't expose a stable element reference.
// Only the boundary methods (get/set/fill/row/col/add_row/add_col) need
// char<->bool conversion; every storage-agnostic structural method delegates
// to the same detail:: helpers used by the primary template.
template <>
class GenericMatrix<bool> {
    using Data = std::vector<std::vector<char>>;
    using Storage = detail::MatrixRows<std::vector<char>>;

    static constexpr const char* kNaIdError =
        "matrix operation on na ID";
    static constexpr const char* kInvalidSnapshotError =
        "matrix restore from invalid snapshot";

    std::shared_ptr<Storage> storage_;

    GenericMatrix(Data data, size_t width)
        : storage_(std::make_shared<Storage>(std::move(data), width)) {}

    Storage& require_storage() {
        if (!storage_) detail::matrix_na_error(kNaIdError);
        return *storage_;
    }

    const Storage& require_storage() const {
        if (!storage_) detail::matrix_na_error(kNaIdError);
        return *storage_;
    }

    Data& data() { return require_storage().data; }
    const Data& data() const { return require_storage().data; }

public:
    GenericMatrix() noexcept = default;
    GenericMatrix(const GenericMatrix&) noexcept = default;
    GenericMatrix& operator=(const GenericMatrix&) noexcept = default;

    GenericMatrix(GenericMatrix&& other) noexcept
        : storage_(other.storage_) {}
    GenericMatrix& operator=(GenericMatrix&& other) noexcept {
        if (this != &other) storage_ = other.storage_;
        return *this;
    }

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

    [[nodiscard]] static GenericMatrix new_(int rows, int cols, bool init) {
        if (rows < 0 || cols < 0)
            detail::matrix_call_error<std::invalid_argument>(
                "matrix.new", "negative_dimensions",
                "matrix.new: negative dimensions");
        Data data(static_cast<size_t>(rows),
                  std::vector<char>(static_cast<size_t>(cols), init ? 1 : 0));
        return GenericMatrix(std::move(data), static_cast<size_t>(cols));
    }

    [[nodiscard]] static GenericMatrix new_(int rows, int cols) {
        // Boolean cells default to false.
        return new_(rows, cols, false);
    }

    bool get(int row, int col) const {
        const Data& values = data();
        if (row < 0 || row >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.get", "row_index_out_of_range",
                "matrix.get: row index out of range");
        if (col < 0 || col >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.get", "column_index_out_of_range",
                "matrix.get: column index out of range");
        return values[static_cast<size_t>(row)][static_cast<size_t>(col)] != 0;
    }

    void set(int row, int col, bool val) {
        Data& values = data();
        if (row < 0 || row >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.set", "row_index_out_of_range",
                "matrix.set: row index out of range");
        if (col < 0 || col >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.set", "column_index_out_of_range",
                "matrix.set: column index out of range");
        values[static_cast<size_t>(row)][static_cast<size_t>(col)] = val ? 1 : 0;
    }

    void fill(bool val) {
        char c = val ? 1 : 0;
        for (auto& r : data()) std::fill(r.begin(), r.end(), c);
    }

    int rows() const {
        return static_cast<int>(data().size());
    }
    int columns() const {
        return static_cast<int>(require_storage().width);
    }

    std::vector<bool> row(int idx) const {
        const Data& values = data();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.row", "row_index_out_of_range",
                "matrix.row: row index out of range");
        std::vector<bool> out;
        const auto& src = values[static_cast<size_t>(idx)];
        out.reserve(src.size());
        for (char c : src) out.push_back(c != 0);
        return out;
    }

    std::vector<bool> col(int idx) const {
        const Data& values = data();
        if (idx < 0 || idx >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.col", "column_index_out_of_range",
                "matrix.col: column index out of range");
        std::vector<bool> out;
        out.reserve(values.size());
        for (const auto& r : values) out.push_back(r[static_cast<size_t>(idx)] != 0);
        return out;
    }

    // row_ref intentionally NOT exposed for T=bool — proxy storage prevents
    // returning const std::vector<bool>&.

    void add_row(int idx, const std::vector<bool>& values) {
        require_storage().add_row(idx, values);
    }

    void add_col(int idx, const std::vector<bool>& values) {
        require_storage().add_col(idx, values);
    }

    void remove_row(int idx) {
        (void)data();
        if (idx < 0 || idx >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.remove_row", "row_index_out_of_range",
                "matrix.remove_row: row index out of range");
        detail::erase_row(data(), idx);
    }

    void remove_col(int idx) {
        (void)data();
        if (idx < 0 || idx >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.remove_col", "column_index_out_of_range",
                "matrix.remove_col: column index out of range");
        detail::erase_col(require_storage(), idx);
    }

    void swap_rows(int i, int j) {
        (void)data();
        if (i < 0 || i >= rows() || j < 0 || j >= rows())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.swap_rows", "row_index_out_of_range",
                "matrix.swap_rows: row index out of range");
        detail::swap_rows_impl(data(), i, j);
    }

    void swap_columns(int i, int j) {
        (void)data();
        if (i < 0 || i >= columns() || j < 0 || j >= columns())
            detail::matrix_call_error<std::out_of_range>(
                "matrix.swap_columns", "column_index_out_of_range",
                "matrix.swap_columns: column index out of range");
        detail::swap_cols_impl(data(), i, j);
    }

    [[nodiscard]] GenericMatrix copy() const {
        return GenericMatrix(data(), require_storage().width);
    }

    [[nodiscard]] GenericMatrix submatrix(int from_row, int to_row,
                                              int from_col, int to_col) const {
        (void)data();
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
        return GenericMatrix(
            detail::copy_submatrix(data(), from_row, to_row,
                                   from_col, to_col), static_cast<size_t>(to_col - from_col));
    }

    void reshape(int new_rows, int new_cols) {
        detail::reshape_impl(require_storage(), new_rows, new_cols, static_cast<char>(0));
    }

    void reverse() {
        Data& values = data();
        std::reverse(values.begin(), values.end());
    }

    [[nodiscard]] GenericMatrix transpose() const {
        return GenericMatrix(
            detail::transpose_impl(data(), rows(), columns(),
                                   static_cast<char>(0)), data().size());
    }

    [[nodiscard]] GenericMatrix concat(const GenericMatrix& other, bool horizontal) const {
        (void)data();
        (void)other.data();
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
        GenericMatrix m = copy();
        detail::concat_impl(m.require_storage(), other.require_storage(), horizontal);
        return m;
    }

    template <typename Dummy = void>
    void sort(int /*column*/, bool /*ascending*/ = true) {
        (void)data();
        static_assert(!std::is_same_v<Dummy, void> && std::is_same_v<Dummy, void>,
                      "matrix.sort: not supported on bool element type");
    }

    int elements_count() const {
        return detail::elements_count_impl(data());
    }

    [[nodiscard]] bool is_na() const noexcept { return !storage_; }

    [[nodiscard]] Snapshot snapshot() const {
        return Snapshot(storage_, require_storage());
    }

    void restore(const Snapshot& snapshot) {
        if (!snapshot.identity_) {
            detail::matrix_snapshot_error(kInvalidSnapshotError);
        }
        Storage replacement(snapshot.state_);
        *snapshot.identity_ = std::move(replacement);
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

#include <pineforge/matrix.hpp>
#include <pineforge/detail/heap_files.hpp>
#include <pineforge/detail/matrix_buffer.hpp>
#include <pineforge/run_failure.hpp>
#include <algorithm>
#include <limits>
#include <cmath>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace pineforge {

static constexpr double EPS = 1e-10;
static constexpr double MISSING = std::numeric_limits<double>::quiet_NaN();

namespace {

// Two compared values must be finite and differ by at most 1e-10,
// regardless of their size or the other entries in the matrix.
bool matrix_equal(double a, double b) {
    return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= EPS;
}

// A method called on an na matrix ID: pine_na_reference, raised as before.
// Out of line and cold, so require_storage stays as small as it was.
[[noreturn, gnu::noinline, gnu::cold]] void na_matrix_error(const char* what) {
    throw coded<std::runtime_error>(RunFailureCode::pine_na_reference,
                                    {{"object", "matrix"}}, what);
}

// A row or column outside the matrix: the exception type, the code and the
// words that a matrix of another type gives. Out of line and cold as well.
template <class Base>
[[noreturn, gnu::noinline, gnu::cold]] void matrix_call_error(const char* function,
                                                              const char* reason,
                                                              const char* words) {
    throw coded<Base>(RunFailureCode::pine_matrix_error,
                      {{"function", function}, {"reason", reason}},
                      std::string(function) + ": " + words);
}

int dimension(std::int64_t n) {
    constexpr int widest = std::numeric_limits<int>::max();
    if (n >= 0 && n <= widest) return static_cast<int>(n);
    if (const int most = detail::matrix_end(); n > widest && most < widest) detail::matrix_too_large(most);
    throw coded<std::overflow_error>(RunFailureCode::pine_runtime_limit,
        {{"limit", "matrix_elements"}, {"max", detail::matrix_end()}}, "matrix dimension overflow");
}

struct DenseInput {
    detail::ScriptCacheCharge charge;
    Eigen::MatrixXd image;
};

}  // namespace

struct NumericMatrix::Storage {
    std::shared_ptr<detail::ScriptCacheBudget> budget;
    detail::ScriptCacheCharge charge;
    Eigen::MatrixXd dense;
    std::unique_ptr<detail::ScratchFile> file;
    int height, width;
    bool borrowed = false;

    Storage(int r, int c, std::shared_ptr<detail::ScriptCacheBudget> owner,
            Eigen::MatrixXd* result = nullptr)
        : budget(std::move(owner)), height(dimension(r)), width(dimension(c)) {
        const auto count = detail::matrix_extent(height, width);
        const auto bytes = detail::matrix_bytes(count, sizeof(double));
        if (!count || (count <= budget->policy.matrix_cells && charge.acquire(budget, bytes))) {
            if (result) dense.swap(*result);
            else {
                detail::HeapFiles::prepare(bytes); // Eigen asks malloc
                dense.resize(r, c);
            }
        } else {
            detail::ScratchFile::check_extent(bytes, 0);
            file = std::make_unique<detail::ScratchFile>();
            file->bound_cache();
            file->open("pineforge-numeric-matrix");
            if (result) file->write(0, result->data(), bytes);
        }
    }

    int rows() const { return file ? height : static_cast<int>(dense.rows()); }
    int cols() const { return file ? width : static_cast<int>(dense.cols()); }
    // One comparison each: as an unsigned number, an index below zero lies past
    // every end too.
    void require_row(const char* function, int index) const {
        if (static_cast<unsigned>(index) >= static_cast<unsigned>(rows()))
            matrix_call_error<std::out_of_range>(function, "row_index_out_of_range",
                                                 "row index out of range");
    }
    void require_column(const char* function, int index) const {
        if (static_cast<unsigned>(index) >= static_cast<unsigned>(cols()))
            matrix_call_error<std::out_of_range>(function, "column_index_out_of_range",
                                                 "column index out of range");
    }
    std::uint64_t offset(int r, int c) const {
        return (static_cast<std::uint64_t>(c) * height + r) * sizeof(double);
    }
    double get(int r, int c) const {
        if (!file) return dense(r, c);
        double value;
        file->read(offset(r, c), &value, sizeof value);
        return value;
    }
    // Read consecutive cells in column order, borrowing resident data directly.
    const double* span(int r, int c, int count, double* buffer) const {
        if (!file) return dense.data() + dense.rows() * c + r;
        file->read(offset(r, c), buffer, count * sizeof(double));
        return buffer;
    }
    template<class Check>
    bool all_cells(Check check) const {
        const int nr = rows();
        auto remaining = detail::matrix_extent(nr, cols());
        int r = 0, c = 0;
        constexpr int chunk = 1024;
        double buffer[chunk];
        while (remaining) {
            const int count = static_cast<int>(std::min<std::size_t>(remaining, chunk));
            const auto* values = span(r, c, count, buffer);
            for (int i = 0; i < count; ++i) {
                if (!check(r, c, values[i])) return false;
                if (++r == nr) {
                    r = 0;
                    ++c;
                }
            }
            remaining -= count;
        }
        return true;
    }
    struct Summary {
        std::size_t count = 0;
        double total = 0, least = MISSING, most = MISSING;
    };
    // The finite cells, read row by row. A matrix without one has no summary,
    // unless the same infinity fills all of it.
    Summary summary() const {
        Summary found;
        const int nr = rows(), nc = cols();
        for (int r = 0; r < nr; ++r) {
            for (int c = 0; c < nc; ++c) {
                const double value = get(r, c);
                if (!std::isfinite(value)) continue;
                if (!found.count++) found.least = found.most = value;
                found.least = std::min(found.least, value);
                found.most = std::max(found.most, value);
                found.total += value;
            }
        }
        if (!found.count && nr && nc) {
            const double first = get(0, 0);
            if (all_cells([&](int, int, double value) { return value == first; }))
                found = {1, first, first, first};
        }
        return found;
    }
    bool mirrored(double sign) const {
        const int n = rows();
        if (n != cols()) return false;
        // Pair blocks across the diagonal so both halves read contiguous
        // column runs. A block on the diagonal is its own partner.
        constexpr int side = 64;
        double block[side][side], partner[side];
        const double* columns[side];
        for (int c = 0; c < n;) {
            const int w = std::min(side, n - c);
            for (int r = c; r < n;) {
                const int h = std::min(side, n - r);
                if (r != c) {
                    for (int j = 0; j < w; ++j)
                        columns[j] = span(r, c + j, h, block[j]);
                }
                for (int i = 0; i < h; ++i) {
                    if (r == c) columns[i] = span(r, c + i, h, block[i]);
                    const auto* other = r == c ? columns[i] : span(c, r + i, w, partner);
                    const int end = r == c ? i : w;
                    for (int j = 0; j < end; ++j)
                        if (!matrix_equal(columns[j][i], sign * other[j])) return false;
                }
                r += h;
            }
            c += w;
        }
        return true;
    }
    void set(int r, int c, double value) {
        if (file) file->write(offset(r, c), &value, sizeof value);
        else dense(r, c) = value;
    }
    void fill(double value) {
        if (!file) dense.setConstant(value);
        else for (int c = 0; c < width; ++c)
            for (int r = 0; r < height; ++r) set(r, c, value);
    }

    template<class Read>
    std::shared_ptr<Storage> generate(int nr, int nc, Read read) const {
        auto out = std::make_shared<Storage>(nr, nc, budget);
        if (nr) {
            for (int c = 0; c < nc; ++c)
                for (int r = 0; r < nr; ++r) out->set(r, c, read(r, c));
        }
        return out;
    }
    std::shared_ptr<Storage> clone() const {
        return generate(rows(), cols(), [&](int r, int c) { return get(r, c); });
    }
    // Eigen's dense-only operations borrow a resident image, or use a
    // temporary for this operation. They must not pin the script's matrix.
    // Workspace estimates are in double-sized units. Use a wider arithmetic
    // domain so even an unrepresentable estimate cannot reject a valid call.
    long double cells() const noexcept { return static_cast<long double>(rows()) * cols(); }
    detail::ScriptCacheCharge workspace(long double units) const noexcept {
        const auto bytes = units * sizeof(double);
        constexpr auto maximum = std::numeric_limits<std::size_t>::max();
        detail::ScriptCacheCharge result;
        result.pin(budget, bytes >= maximum ? maximum : static_cast<std::size_t>(bytes));
        if (bytes < maximum) detail::HeapFiles::prepare(static_cast<std::size_t>(bytes));
        return result;
    }
    const Eigen::MatrixXd& read_dense(DenseInput& input) const {
        if (!file) return dense;
        input.charge = workspace(cells());
        auto& image = input.image;
        image.resize(height, width);
        file->read(0, image.data(), static_cast<std::size_t>(image.size()) * sizeof(double));
        return image;
    }
    Eigen::MatrixXd& borrow() {
        if (file) {
            DenseInput input;
            read_dense(input);
            dense.swap(input.image);
            charge = std::move(input.charge);
            file.reset();
        }
        borrowed = true;
        account_borrow();
        return dense;
    }
    void account_borrow() {
        // The mutable reference can be resized by the host. Reconcile the
        // current shape on entry to the matrix API, without moving the data.
        if (borrowed) {
            const auto bytes = static_cast<std::size_t>(dense.size()) * sizeof(double);
            if (charge.bytes() != bytes) charge.pin(budget, bytes);
        }
    }
    void replace(std::shared_ptr<Storage> next) {
        // A previously returned MatrixXd& refers to this member, even after
        // an alias changes the shape or rolls the matrix back.
        if (borrowed) next->borrow();
        *this = std::move(*next);
    }
};

NumericMatrix::NumericMatrix(Eigen::MatrixXd data, const Storage& source)
    : storage_(std::make_shared<Storage>(dimension(data.rows()), dimension(data.cols()),
                                         source.budget, &data)) {}

// ── Construction ────────────────────────────────────────────────────────────

NumericMatrix NumericMatrix::new_(int rows, int cols, double init_val) {
    auto storage = std::make_shared<Storage>(rows, cols, detail::script_cache_slot());
    storage->fill(init_val);
    return NumericMatrix(std::move(storage));
}

NumericMatrix::Storage& NumericMatrix::require_storage() {
    if (!storage_) na_matrix_error(kNaIdError);
    storage_->account_borrow();
    return *storage_;
}

const NumericMatrix::Storage& NumericMatrix::require_storage() const {
    if (!storage_) na_matrix_error(kNaIdError);
    storage_->account_borrow();
    return *storage_;
}

NumericMatrix::Snapshot NumericMatrix::snapshot() const {
    return Snapshot(storage_, require_storage().clone());
}

std::size_t NumericMatrix::Snapshot::resident_cells() const noexcept {
    return state_ ? static_cast<std::size_t>(state_->dense.size()) : 0;
}

std::size_t NumericMatrix::resident_cells() const {
    return static_cast<std::size_t>(require_storage().dense.size());
}

void NumericMatrix::restore(const Snapshot& snapshot) {
    if (!snapshot.identity_) {
        throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {},
                                        kInvalidSnapshotError);
    }
    snapshot.identity_->replace(snapshot.state_->clone());
    storage_ = snapshot.identity_;
}

// ── Access ──────────────────────────────────────────────────────────────────

const Eigen::MatrixXd& NumericMatrix::data() const {
    (void)require_storage();
    return storage_->borrow();
}
Eigen::MatrixXd& NumericMatrix::data() { return require_storage().borrow(); }

double NumericMatrix::get(int row, int col) const {
    const auto& s = require_storage();
    s.require_row("matrix.get", row);
    s.require_column("matrix.get", col);
    return s.get(row, col);
}

void NumericMatrix::set(int row, int col, double val) {
    auto& s = require_storage();
    s.require_row("matrix.set", row);
    s.require_column("matrix.set", col);
    s.set(row, col, val);
}

void NumericMatrix::fill(double val) {
    require_storage().fill(val);
}

std::vector<double> NumericMatrix::row(int idx) const {
    require_storage().require_row("matrix.row", idx);
    std::vector<double> out;
    out.reserve(columns());
    visit_row(idx, [&](int, double value) { out.push_back(value); });
    return out;
}

std::vector<double> NumericMatrix::col(int idx) const {
    require_storage().require_column("matrix.col", idx);
    std::vector<double> out;
    out.reserve(rows());
    visit_col(idx, [&](int, double value) { out.push_back(value); });
    return out;
}

// ── Row/Col ops ─────────────────────────────────────────────────────────────

int NumericMatrix::rows() const {
    return require_storage().rows();
}

int NumericMatrix::columns() const {
    return require_storage().cols();
}

void NumericMatrix::add_row(int idx, const std::vector<double>& values) {
    int r = rows(), c = columns();
    if (idx != r) require_storage().require_row("matrix.add_row", idx);
    // The first row of an empty matrix sets the number of its columns.
    if ((r || c) && static_cast<int>(values.size()) != c)
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_matrix_error,
            {{"function", "matrix.add_row"}, {"reason", "values_size_mismatch"}},
            "add_row: values size mismatch");
    auto& s = require_storage();
    const int nc = dimension(values.size());
    s.replace(s.generate(dimension(std::int64_t{r} + 1), nc, [&](int i, int j) {
        return i == idx ? values[j] : s.get(i - (i > idx), j);
    }));
}

void NumericMatrix::add_col(int idx, const std::vector<double>& values) {
    int r = rows(), c = columns();
    if (idx != c) require_storage().require_column("matrix.add_col", idx);
    // The first column of an empty matrix sets the number of its rows.
    if ((r || c) && static_cast<int>(values.size()) != r)
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_matrix_error,
            {{"function", "matrix.add_col"}, {"reason", "values_size_mismatch"}},
            "add_col: values size mismatch");
    auto& s = require_storage();
    const int nr = dimension(values.size());
    s.replace(s.generate(nr, dimension(std::int64_t{c} + 1), [&](int i, int j) {
        return j == idx ? values[i] : s.get(i, j - (j > idx));
    }));
}

void NumericMatrix::remove_row(int idx) {
    int r = rows(), c = columns();
    auto& s = require_storage();
    s.require_row("matrix.remove_row", idx);
    s.replace(s.generate(r - 1, c, [&](int i, int j) { return s.get(i + (i >= idx), j); }));
}

void NumericMatrix::remove_col(int idx) {
    int r = rows(), c = columns();
    auto& s = require_storage();
    s.require_column("matrix.remove_col", idx);
    s.replace(s.generate(r, c - 1, [&](int i, int j) { return s.get(i, j + (j >= idx)); }));
}

// ── Swap ────────────────────────────────────────────────────────────────────

void NumericMatrix::swap_rows(int i, int j) {
    auto& s = require_storage();
    s.require_row("matrix.swap_rows", i);
    s.require_row("matrix.swap_rows", j);
    for (int c = 0; c < s.cols(); ++c) {
        const auto saved = s.get(i, c);
        s.set(i, c, s.get(j, c));
        s.set(j, c, saved);
    }
}

void NumericMatrix::swap_columns(int i, int j) {
    auto& s = require_storage();
    s.require_column("matrix.swap_columns", i);
    s.require_column("matrix.swap_columns", j);
    for (int r = 0; r < s.rows(); ++r) {
        const auto saved = s.get(r, i);
        s.set(r, i, s.get(r, j));
        s.set(r, j, saved);
    }
}

// ── Transform ───────────────────────────────────────────────────────────────

NumericMatrix NumericMatrix::copy() const {
    return NumericMatrix(require_storage().clone());
}

NumericMatrix NumericMatrix::submatrix(int from_row, int to_row, int from_col, int to_col) const {
    const auto& s = require_storage();
    if (from_row < 0 || to_row > s.rows())
        matrix_call_error<std::out_of_range>("matrix.submatrix", "row_index_out_of_range",
                                             "row index out of range");
    if (from_col < 0 || to_col > s.cols())
        matrix_call_error<std::out_of_range>("matrix.submatrix", "column_index_out_of_range",
                                             "column index out of range");
    if (from_row > to_row)
        matrix_call_error<std::invalid_argument>("matrix.submatrix", "from_row_after_to_row",
                                                 "from_row must be <= to_row");
    if (from_col > to_col)
        matrix_call_error<std::invalid_argument>("matrix.submatrix", "from_col_after_to_col",
                                                 "from_col must be <= to_col");
    return NumericMatrix(s.generate(dimension(std::int64_t{to_row} - from_row),
                                    dimension(std::int64_t{to_col} - from_col),
        [&](int r, int c) { return s.get(from_row + r, from_col + c); }));
}

void NumericMatrix::reshape(int r, int c) {
    if (std::int64_t{r} * c != std::int64_t{rows()} * columns())
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_matrix_error,
            {{"function", "matrix.reshape"}, {"reason", "element_count_mismatch"}},
            "reshape: total element count must match");
    auto& s = require_storage();
    const auto old_width = s.cols();
    s.replace(s.generate(r, c, [&](int i, int j) {
        const std::int64_t k = std::int64_t{i} * c + j;
        return s.get(static_cast<int>(k / old_width), static_cast<int>(k % old_width));
    }));
}

void NumericMatrix::reverse() {
    auto& s = require_storage();
    if (!s.file) {
        // Reversing the linear order reverses both axes, including on a
        // contiguous matrix already borrowed by its host.
        if (s.dense.size()) std::reverse(s.dense.data(), s.dense.data() + s.dense.size());
        return;
    }
    s.replace(s.generate(s.rows(), s.cols(), [&](int r, int c) {
        return s.get(s.rows() - 1 - r, s.cols() - 1 - c);
    }));
}

NumericMatrix NumericMatrix::transpose() const {
    const auto& s = require_storage();
    return NumericMatrix(s.generate(s.cols(), s.rows(), [&](int r, int c) { return s.get(c, r); }));
}

void NumericMatrix::sort(int column, bool ascending) {
    auto& s = require_storage();
    s.require_column("matrix.sort", column);
    detail::MatrixBuffer<int> indices(s.rows(), s.budget->policy.matrix_rows, s.budget);
    for (int i = 0; i < s.rows(); ++i) indices.append(i);
    detail::matrix_sort(indices, [&](int a, int b) {
        // Descending order is the whole ascending order read backwards.
        if (!ascending) std::swap(a, b);
        const double lhs = s.get(a, column), rhs = s.get(b, column);
        const bool left_missing = std::isnan(lhs), right_missing = std::isnan(rhs);
        if (left_missing != right_missing) return right_missing;
        if (left_missing || lhs == rhs) return a < b;
        return lhs < rhs;
    });
    if (!s.file) {
        // Destination -> source is a permutation. Move the first row along
        // each cycle, marking finished destinations in the permutation itself.
        for (int first = 0; first < s.rows(); ++first) {
            int dst = first;
            for (;;) {
                const int src = indices.get(dst);
                indices.set(dst, dst);
                if (src == first) break;
                s.dense.row(dst).swap(s.dense.row(src));
                dst = src;
            }
        }
        return;
    }
    s.replace(s.generate(s.rows(), s.cols(), [&](int i, int j) {
        return s.get(indices.get(i), j);
    }));
}

NumericMatrix NumericMatrix::concat(const NumericMatrix& other, bool horizontal) const {
    const auto& a = require_storage();
    const auto& b = other.require_storage();
    const int nr = horizontal ? a.rows() : dimension(std::int64_t{a.rows()} + b.rows());
    const int nc = horizontal ? dimension(std::int64_t{a.cols()} + b.cols()) : a.cols();
    return NumericMatrix(a.generate(nr, nc, [&](int i, int j) {
        if (horizontal) return j < a.cols() ? a.get(i, j) : b.get(i, j - a.cols());
        return i < a.rows() ? a.get(i, j) : b.get(i - a.rows(), j);
    }));
}

// ── Aggregation ─────────────────────────────────────────────────────────────

double NumericMatrix::avg() const {
    const auto found = require_storage().summary();
    return found.count ? found.total / static_cast<double>(found.count) : MISSING;
}
double NumericMatrix::min() const {
    return require_storage().summary().least;
}
double NumericMatrix::max() const {
    return require_storage().summary().most;
}
double NumericMatrix::sum() const {
    DenseInput input;
    return require_storage().read_dense(input).sum();
}

double NumericMatrix::mode() const {
    const auto& s = require_storage();
    const auto count = detail::matrix_extent(s.rows(), s.cols());
    if (!count) return MISSING;
    // Retain the first representation of equivalent keys (including +/-0).
    struct Entry { double key; std::size_t ordinal; };
    detail::MatrixBuffer<Entry> entries(count, s.budget->policy.matrix_cells, s.budget);
    for (int i = 0; i < s.rows(); ++i) {
        for (int j = 0; j < s.cols(); ++j) {
            const double key = s.get(i, j);
            // An infinite cell counts like any other. A missing one does not.
            if (!std::isnan(key)) entries.append({key, entries.size()});
        }
    }
    detail::matrix_sort(entries, [](Entry a, Entry b) {
        return a.key == b.key ? a.ordinal < b.ordinal : a.key < b.key;
    });
    std::size_t best = 0, run = 0;
    double result = MISSING, previous = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto key = entries.get(i).key;
        if (!i || key != previous) {
            run = 0;
            previous = key;
        }
        if (++run > best) { best = run; result = previous; }
    }
    return result;
}

namespace {

bool all_coeffs_finite(const Eigen::MatrixXd& m) {
    for (Eigen::Index i = 0; i < m.rows(); ++i)
        for (Eigen::Index j = 0; j < m.cols(); ++j)
            if (!std::isfinite(m(i, j))) return false;
    return true;
}

// matrix.sum and matrix.diff pair the cells of two matrices.
void require_same_size(const NumericMatrix& a, const NumericMatrix& b, const char* function) {
    const bool rows_fit = a.rows() == b.rows();
    if (rows_fit && a.columns() == b.columns()) return;
    matrix_call_error<std::invalid_argument>(
        function, rows_fit ? "column_count_mismatch" : "row_count_mismatch",
        "Matrices 'id1' and 'id2' must have an equal number of rows and columns to be added.");
}

}  // namespace

// ── Arithmetic ──────────────────────────────────────────────────────────────

NumericMatrix NumericMatrix::sum(const NumericMatrix& other) const {
    const auto& a = require_storage();
    const auto& b = other.require_storage();
    require_same_size(*this, other, "matrix.sum");
    return NumericMatrix(a.generate(a.rows(), a.cols(), [&](int r, int c) {
        return a.get(r, c) + b.get(r, c);
    }));
}

NumericMatrix NumericMatrix::diff(const NumericMatrix& other) const {
    const auto& a = require_storage();
    const auto& b = other.require_storage();
    require_same_size(*this, other, "matrix.diff");
    return NumericMatrix(a.generate(a.rows(), a.cols(), [&](int r, int c) {
        return a.get(r, c) - b.get(r, c);
    }));
}

namespace {

// Each cell adds its products one after the other, starting at zero. The library's
// own product adds some cells in two halves, and on some processors it adds a
// product before rounding it.
void multiply(const Eigen::MatrixXd& a, const Eigen::MatrixXd& b, Eigen::MatrixXd& out) {
    out.setZero(a.rows(), b.cols());
    for (Eigen::Index j = 0; j < b.cols(); ++j) {
        for (Eigen::Index k = 0; k < a.cols(); ++k) {
            const double factor = b(k, j);
            for (Eigen::Index i = 0; i < a.rows(); ++i) out(i, j) += a(i, k) * factor;
        }
    }
}

}  // namespace

NumericMatrix NumericMatrix::mult(const NumericMatrix& other) const {
    const auto& a = require_storage();
    const auto& b = other.require_storage();
    // Each cell is a row of the first matrix times a column of the second one.
    if (a.cols() != b.rows())
        matrix_call_error<std::invalid_argument>("matrix.mult", "columns_rows_mismatch",
            "The number of columns in the matrix 'id1' must be equal to the number of rows "
            "in the matrix (or the number of elements in the array) 'id2'.");
    DenseInput left, right;
    // Result, checked before it is worked out, plus both operands.
    const auto work = a.workspace(detail::matrix_extent(a.rows(), b.cols())
                                  + a.cells() + b.cells());
    Eigen::MatrixXd result;
    multiply(a.read_dense(left), b.read_dense(right), result);
    return NumericMatrix(std::move(result), a);
}

NumericMatrix NumericMatrix::pow(int n) const {
    if (!is_square())
        return NumericMatrix::new_(0, 0, 0.0);
    if (n <= 0) {
        const auto& s = require_storage();
        const auto work = s.workspace(s.cells());
        return NumericMatrix(Eigen::MatrixXd::Identity(s.rows(), s.cols()), s);
    }
    if (n == 1) return copy();
    // Square first, then multiply on the right from the highest bit to the lowest.
    // The order affects rounding and which cells overflow. Start with the input:
    // multiplying by the identity would spread missing cells. A square is a matrix
    // like any other and can wait on disk, so the work space is that of one product.
    std::vector<NumericMatrix> squares{*this};
    for (int rest = n - 1; rest > 1; rest /= 2)
        squares.push_back(squares.back().mult(squares.back()));
    NumericMatrix result = *this;
    for (std::size_t bit = squares.size(); bit-- > 0;)
        if (((n - 1) >> bit) & 1) result = result.mult(squares[bit]);
    return result;
}

namespace {

// Eigenvalues and eigenvectors follow EigenDecomposition, TriDiagonalTransformer,
// HessenbergTransformer and SchurTransformer in org.apache.commons.math3.linear
// of Apache Commons Math 3.6.1. Copyright 2001-2016 The Apache Software Foundation.
// Apache License 2.0. See NOTICE.
// Modified: C++ with only the steps this engine needs. Use the input copy for
// scratch, a padded second diagonal and the output for Q. Skip unrequested
// vectors, isolate the pair test, handle empty input and omit the zero-norm
// rejection. Return convergence status instead of a path name or exception.
// The order of the sums matters: the last digits and the signs depend on it.
constexpr double EIGEN_EPS = 0x1p-53;
// Each mirrored pair may differ by this times n * n * EIGEN_EPS of its size.
constexpr double SYMMETRY_FACTOR = 10.0;
// Absolute limit, whatever the size of the entries: above it, an entry below
// the diagonal of the Schur form makes a pair. With large entries the rounding
// error can exceed it, and two real eigenvalues then come out as a pair.
constexpr double PAIR = 1e-12;

bool symmetric_for_eigen(const Eigen::MatrixXd& a) {
    const int n = static_cast<int>(a.rows());
    const double rel = SYMMETRY_FACTOR * n * n * EIGEN_EPS;
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            const double scale = std::max(std::abs(a(i, j)), std::abs(a(j, i)));
            if (std::abs(a(i, j) - a(j, i)) > scale * rel) return false;
        }
    }
    return true;
}

void tridiagonal(Eigen::MatrixXd& h, Eigen::VectorXd& main, Eigen::VectorXd& second,
                 Eigen::MatrixXd* q) {
    const int m = static_cast<int>(h.rows());
    // Only the upper triangle is read. z uses rows k+1 onward below the diagonal.
    auto z = h.col(0);
    for (int k = 0; k < m - 1; ++k) {
        auto hk = h.row(k);
        main[k] = hk[k];
        double norm = 0.0;
        for (int j = k + 1; j < m; ++j) norm += hk[j] * hk[j];
        const double w = hk[k + 1] > 0.0 ? -std::sqrt(norm) : std::sqrt(norm);
        second[k] = w;
        if (w == 0.0) continue;
        hk[k + 1] -= w;
        const double beta = -1.0 / (w * hk[k + 1]);
        for (int i = k + 1; i < m; ++i) z[i] = 0.0;
        for (int i = k + 1; i < m; ++i) {
            const auto hi = h.row(i);
            double zi = hi[i] * hk[i];
            for (int j = i + 1; j < m; ++j) {
                zi += hi[j] * hk[j];
                z[j] += hi[j] * hk[i];
            }
            z[i] = beta * (z[i] + zi);
        }
        double gamma = 0.0;
        for (int i = k + 1; i < m; ++i) gamma += z[i] * hk[i];
        gamma *= beta / 2.0;
        for (int i = k + 1; i < m; ++i) z[i] -= gamma * hk[i];
        for (int i = k + 1; i < m; ++i)
            for (int j = i; j < m; ++j)
                h(i, j) -= hk[i] * z[j] + z[i] * hk[j];
    }
    main[m - 1] = h(m - 1, m - 1);
    second[m - 1] = 0.0;
    if (!q) return;

    // Writing through the transpose view builds Q directly in the result.
    auto qt = q->transpose();
    qt.setZero();
    for (int k = m - 1; k > 0; --k) {
        const auto hk = h.row(k - 1);
        qt(k, k) = 1.0;
        if (hk[k] == 0.0) continue;
        const double inv = 1.0 / (second[k - 1] * hk[k]);
        double beta = 1.0 / second[k - 1];
        qt(k, k) = 1.0 + beta * hk[k];
        for (int i = k + 1; i < m; ++i) qt(k, i) = beta * hk[i];
        for (int j = k + 1; j < m; ++j) {
            beta = 0.0;
            for (int i = k + 1; i < m; ++i) beta += qt(j, i) * hk[i];
            beta *= inv;
            qt(j, k) = beta * hk[k];
            for (int i = k + 1; i < m; ++i) qt(j, i) += beta * hk[i];
        }
    }
    qt(0, 0) = 1.0;
}

bool symmetric(Eigen::MatrixXd& a, Eigen::VectorXd& d, Eigen::MatrixXd* z) {
    const int n = static_cast<int>(a.rows());
    Eigen::VectorXd e(n);
    tridiagonal(a, d, e, z);
    double top = 0.0;
    for (int i = 0; i < n; ++i) top = std::max(top, std::abs(d[i]));
    for (int i = 0; i < n; ++i) top = std::max(top, std::abs(e[i]));
    if (top != 0.0) {
        for (int i = 0; i < n; ++i) {
            if (std::abs(d[i]) <= EIGEN_EPS * top) d[i] = 0.0;
            if (std::abs(e[i]) <= EIGEN_EPS * top) e[i] = 0.0;
        }
    }

    // Implicit QL: an off-diagonal that rounds away splits the block.
    for (int j = 0; j < n; ++j) {
        int rounds = 0;
        for (;;) {
            int m = j;
            while (m < n - 1) {
                const double delta = std::abs(d[m]) + std::abs(d[m + 1]);
                if (std::abs(e[m]) + delta == delta) break;
                ++m;
            }
            if (m == j) break;
            if (rounds == 30) return false;
            ++rounds;
            double q = (d[j + 1] - d[j]) / (2.0 * e[j]);
            double t = std::sqrt(1.0 + q * q);
            q = d[m] - d[j] + e[j] / (q < 0.0 ? q - t : q + t);
            double u = 0.0, s = 1.0, c = 1.0;
            int i = m - 1;
            for (; i >= j; --i) {
                double p = s * e[i];
                const double h = c * e[i];
                if (std::abs(p) >= std::abs(q)) {
                    c = q / p;
                    t = std::sqrt(c * c + 1.0);
                    e[i + 1] = p * t;
                    s = 1.0 / t;
                    c *= s;
                } else {
                    s = p / q;
                    t = std::sqrt(s * s + 1.0);
                    e[i + 1] = q * t;
                    c = 1.0 / t;
                    s *= c;
                }
                if (e[i + 1] == 0.0) {
                    d[i + 1] -= u;
                    e[m] = 0.0;
                    break;
                }
                q = d[i + 1] - u;
                t = (d[i] - q) * s + 2.0 * c * h;
                u = s * t;
                d[i + 1] = q + u;
                q = c * t - h;
                if (z) {
                    for (int r = 0; r < n; ++r) {
                        p = (*z)(r, i + 1);
                        (*z)(r, i + 1) = s * (*z)(r, i) + c * p;
                        (*z)(r, i) = c * (*z)(r, i) - s * p;
                    }
                }
            }
            if (t == 0.0 && i >= j) continue;
            d[j] -= u;
            e[j] = q;
            e[m] = 0.0;
        }
    }

    // Take the first maximum on ties and move its column with it.
    for (int i = 0; i < n; ++i) {
        int k = i;
        for (int j = i + 1; j < n; ++j)
            if (d[j] > d[k]) k = j;
        if (k == i) continue;
        std::swap(d[k], d[i]);
        if (z) z->col(i).swap(z->col(k));
    }
    top = 0.0;
    for (int i = 0; i < n; ++i) top = std::max(top, std::abs(d[i]));
    for (int i = 0; i < n; ++i)
        if (std::abs(d[i]) < EIGEN_EPS * top) d[i] = 0.0;
    return true;
}

void hessenberg(Eigen::MatrixXd& h, Eigen::MatrixXd* v) {
    const int n = static_cast<int>(h.rows());
    Eigen::VectorXd ort = Eigen::VectorXd::Zero(n);
    for (int m = 1; m < n - 1; ++m) {
        double scale = 0.0;
        for (int i = m; i < n; ++i) scale += std::abs(h(i, m - 1));
        if (scale == 0.0) continue;
        double s = 0.0;
        for (int i = n - 1; i >= m; --i) {
            ort[i] = h(i, m - 1) / scale;
            s += ort[i] * ort[i];
        }
        const double g = ort[m] > 0.0 ? -std::sqrt(s) : std::sqrt(s);
        s -= ort[m] * g;
        ort[m] -= g;
        for (int j = m; j < n; ++j) {
            double f = 0.0;
            for (int i = n - 1; i >= m; --i) f += ort[i] * h(i, j);
            f /= s;
            for (int i = m; i < n; ++i) h(i, j) -= f * ort[i];
        }
        for (int i = 0; i < n; ++i) {
            double f = 0.0;
            for (int j = n - 1; j >= m; --j) f += ort[j] * h(i, j);
            f /= s;
            for (int j = m; j < n; ++j) h(i, j) -= f * ort[j];
        }
        if (v) ort[m] = scale * ort[m];
        h(m, m - 1) = scale * g;
    }
    if (v) {
        v->setIdentity();
        for (int m = n - 2; m > 0; --m) {
            if (h(m, m - 1) == 0.0) continue;
            for (int i = m + 1; i < n; ++i) ort[i] = h(i, m - 1);
            for (int j = m; j < n; ++j) {
                double g = 0.0;
                for (int i = m; i < n; ++i) g += ort[i] * (*v)(i, j);
                g = (g / ort[m]) / h(m, m - 1);
                for (int i = m; i < n; ++i) (*v)(i, j) += g * ort[i];
            }
        }
    }
    // The entries below the first subdiagonal held the reflectors.
    for (int i = 2; i < n; ++i)
        for (int j = 0; j < i - 1; ++j) h(i, j) = 0.0;
}

void turn(Eigen::MatrixXd& m, int rows, int left, int right, double c, double s) {
    for (int i = 0; i < rows; ++i) {
        const double z = m(i, left);
        m(i, left) = c * z + s * m(i, right);
        m(i, right) = c * m(i, right) - s * z;
    }
}

bool schur(Eigen::MatrixXd& t, Eigen::MatrixXd* v) {
    const int n = static_cast<int>(t.rows());
    hessenberg(t, v);
    double norm = 0.0;
    for (int i = 0; i < n; ++i)
        for (int j = std::max(i - 1, 0); j < n; ++j) norm += std::abs(t(i, j));

    int iu = n - 1, rounds = 0;
    double shift = 0.0;
    while (iu >= 0) {
        int il = iu;
        while (il > 0) {
            double s = std::abs(t(il - 1, il - 1)) + std::abs(t(il, il));
            if (s == 0.0) s = norm;
            if (std::abs(t(il, il - 1)) < EIGEN_EPS * s) break;
            --il;
        }
        if (il == iu) {
            t(iu, iu) += shift;
            --iu;
            rounds = 0;
            continue;
        }
        if (il == iu - 1) {
            double p = (t(iu - 1, iu - 1) - t(iu, iu)) / 2.0;
            double q = p * p + t(iu, iu - 1) * t(iu - 1, iu);
            t(iu, iu) += shift;
            t(iu - 1, iu - 1) += shift;
            if (q >= 0.0) {
                double z = std::sqrt(std::abs(q));
                z = p >= 0.0 ? p + z : p - z;
                const double x = t(iu, iu - 1);
                const double s = std::abs(x) + std::abs(z);
                p = x / s;
                q = z / s;
                const double r = std::sqrt(p * p + q * q);
                p /= r;
                q /= r;
                for (int j = iu - 1; j < n; ++j) {
                    z = t(iu - 1, j);
                    t(iu - 1, j) = q * z + p * t(iu, j);
                    t(iu, j) = q * t(iu, j) - p * z;
                }
                turn(t, iu + 1, iu - 1, iu, q, p);
                if (v) turn(*v, n, iu - 1, iu, q, p);
            }
            iu -= 2;
            rounds = 0;
            continue;
        }

        // Exceptional shifts break a stall in the double-shift QR iteration.
        double x = t(iu, iu), y = t(iu - 1, iu - 1);
        double w = t(iu, iu - 1) * t(iu - 1, iu);
        if (rounds == 10) {
            shift += x;
            for (int i = 0; i <= iu; ++i) t(i, i) -= x;
            const double s = std::abs(t(iu, iu - 1)) + std::abs(t(iu - 1, iu - 2));
            x = y = 0.75 * s;
            w = -0.4375 * s * s;
        }
        if (rounds == 30) {
            double s = (y - x) / 2.0;
            s = s * s + w;
            if (s > 0.0) {
                s = y < x ? -std::sqrt(s) : std::sqrt(s);
                s = x - w / ((y - x) / 2.0 + s);
                for (int i = 0; i <= iu; ++i) t(i, i) -= s;
                shift += s;
                x = y = w = 0.964;
            }
        }
        if (++rounds > 100) return false;

        int im = iu - 2;
        double p, q, r;
        for (;;) {
            const double z = t(im, im);
            r = x - z;
            const double s = y - z;
            p = (r * s - w) / t(im + 1, im) + t(im, im + 1);
            q = t(im + 1, im + 1) - z - r - s;
            r = t(im + 2, im + 1);
            if (im == il) break;
            const double small = std::abs(t(im, im - 1)) * (std::abs(q) + std::abs(r));
            const double large = std::abs(p) * (std::abs(t(im - 1, im - 1)) + std::abs(z)
                                                + std::abs(t(im + 1, im + 1)));
            if (small < EIGEN_EPS * large) break;
            --im;
        }
        for (int k = im; k < iu; ++k) {
            const bool three = k != iu - 1;
            if (k != im) {
                p = t(k, k - 1);
                q = t(k + 1, k - 1);
                r = three ? t(k + 2, k - 1) : 0.0;
                x = std::abs(p) + std::abs(q) + std::abs(r);
                if (x <= EIGEN_EPS) continue;
                p /= x;
                q /= x;
                r /= x;
            }
            double s = std::sqrt(p * p + q * q + r * r);
            if (p < 0.0) s = -s;
            if (s == 0.0) continue;
            if (k != im) t(k, k - 1) = -s * x;
            else if (il != im) t(k, k - 1) = -t(k, k - 1);
            p += s;
            x = p / s;
            y = q / s;
            const double z = r / s;
            q /= p;
            r /= p;
            for (int j = k; j < n; ++j) {
                p = t(k, j) + q * t(k + 1, j);
                if (three) {
                    p += r * t(k + 2, j);
                    t(k + 2, j) -= p * z;
                }
                t(k, j) -= p * x;
                t(k + 1, j) -= p * y;
            }
            for (auto* target : {&t, v}) {
                if (!target) continue;
                auto& m = *target;
                const int count = target == &t ? std::min(iu, k + 3) + 1 : n;
                for (int i = 0; i < count; ++i) {
                    p = x * m(i, k) + y * m(i, k + 1);
                    if (three) {
                        p += z * m(i, k + 2);
                        m(i, k + 2) -= p * r;
                    }
                    m(i, k) -= p;
                    m(i, k + 1) -= p * q;
                }
            }
        }
        for (int i = im + 2; i <= iu; ++i) {
            t(i, i - 2) = 0.0;
            if (i > im + 2) t(i, i - 3) = 0.0;
        }
    }
    return true;
}

std::pair<double, double> cdiv(double a, double b, double c, double d) {
    if (c == 0.0 && d == 0.0) {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        return {nan, nan};
    }
    if (std::abs(c) < std::abs(d)) {
        const double q = c / d;
        const double low = c * q + d;
        return {(a * q + b) / low, (b * q - a) / low};
    }
    const double q = d / c;
    const double low = d * q + c;
    return {(b * q + a) / low, (b - a * q) / low};
}

bool is_complex_pair(const Eigen::MatrixXd& t, int i) {
    return i + 1 < t.rows() && std::abs(t(i + 1, i)) > PAIR;
}

bool general(Eigen::MatrixXd& t, Eigen::VectorXd& d, Eigen::MatrixXd* v) {
    const int n = static_cast<int>(t.rows());
    if (!schur(t, v)) return false;
    Eigen::VectorXd e;
    if (v) e.setZero(n);
    for (int i = 0; i < n; ++i) {
        if (!is_complex_pair(t, i)) {
            d[i] = t(i, i);
            continue;
        }
        const double x = t(i + 1, i + 1);
        const double p = 0.5 * (t(i, i) - x);
        if (v) {
            const double z = std::sqrt(std::abs(p * p + t(i + 1, i) * t(i, i + 1)));
            e[i] = z;
            e[i + 1] = -z;
        }
        d[i] = d[i + 1] = x + p;
        ++i;
    }
    if (!v) return true;

    double norm = 0.0;
    for (int i = 0; i < n; ++i)
        for (int j = std::max(i - 1, 0); j < n; ++j) norm += std::abs(t(i, j));

    // Back substitution overwrites the Schur form, starting at the last column.
    double r = 0.0, s = 0.0, z = 0.0;
    for (int k = n - 1; k >= 0; --k) {
        const double p = d[k], q = e[k];
        if (q == 0.0) {
            int m = k;
            t(k, k) = 1.0;
            for (int i = k - 1; i >= 0; --i) {
                const double w = t(i, i) - p;
                r = 0.0;
                for (int j = m; j <= k; ++j) r += t(i, j) * t(j, k);
                if (e[i] < -PAIR) {
                    z = w;
                    s = r;
                    continue;
                }
                m = i;
                if (e[i] == 0.0) {
                    t(i, k) = w != 0.0 ? -r / w : -r / (EIGEN_EPS * norm);
                } else {
                    const double x = t(i, i + 1), y = t(i + 1, i);
                    const double den = (d[i] - p) * (d[i] - p) + e[i] * e[i];
                    const double u = (x * s - z * r) / den;
                    t(i, k) = u;
                    t(i + 1, k) = std::abs(x) > std::abs(z) ? (-r - w * u) / x
                                                             : (-s - y * u) / z;
                }
                const double u = std::abs(t(i, k));
                if ((EIGEN_EPS * u) * u > 1.0)
                    for (int j = i; j <= k; ++j) t(j, k) /= u;
            }
        } else if (q < 0.0) {
            // Solve both columns together: real in k-1, imaginary in k.
            int m = k - 1;
            if (std::abs(t(k, k - 1)) > std::abs(t(k - 1, k))) {
                t(k - 1, k - 1) = q / t(k, k - 1);
                t(k - 1, k) = -(t(k, k) - p) / t(k, k - 1);
            } else {
                std::tie(t(k - 1, k - 1), t(k - 1, k)) =
                    cdiv(0.0, -t(k - 1, k), t(k - 1, k - 1) - p, q);
            }
            t(k, k - 1) = 0.0;
            t(k, k) = 1.0;
            for (int i = k - 2; i >= 0; --i) {
                double ra = 0.0, sa = 0.0;
                for (int j = m; j <= k; ++j) {
                    ra += t(i, j) * t(j, k - 1);
                    sa += t(i, j) * t(j, k);
                }
                const double w = t(i, i) - p;
                if (e[i] < -PAIR) {
                    z = w;
                    r = ra;
                    s = sa;
                    continue;
                }
                m = i;
                if (e[i] == 0.0) {
                    std::tie(t(i, k - 1), t(i, k)) = cdiv(-ra, -sa, w, q);
                } else {
                    const double x = t(i, i + 1), y = t(i + 1, i);
                    double vr = (d[i] - p) * (d[i] - p) + e[i] * e[i] - q * q;
                    const double vi = (d[i] - p) * 2.0 * q;
                    if (vr == 0.0 && vi == 0.0) {
                        vr = EIGEN_EPS * norm * (std::abs(w) + std::abs(q) + std::abs(x)
                                                 + std::abs(y) + std::abs(z));
                    }
                    std::tie(t(i, k - 1), t(i, k)) =
                        cdiv(x * r - z * ra + q * sa, x * s - z * sa - q * ra, vr, vi);
                    if (std::abs(x) > std::abs(z) + std::abs(q)) {
                        t(i + 1, k - 1) = (-ra - w * t(i, k - 1) + q * t(i, k)) / x;
                        t(i + 1, k) = (-sa - w * t(i, k) - q * t(i, k - 1)) / x;
                    } else {
                        std::tie(t(i + 1, k - 1), t(i + 1, k)) =
                            cdiv(-r - y * t(i, k - 1), -s - y * t(i, k), z, q);
                    }
                }
                const double u = std::max(std::abs(t(i, k - 1)), std::abs(t(i, k)));
                if ((EIGEN_EPS * u) * u > 1.0) {
                    for (int j = i; j <= k; ++j) {
                        t(j, k - 1) /= u;
                        t(j, k) /= u;
                    }
                }
            }
        }
    }
    // Transform back in reverse order so the earlier columns remain available.
    for (int j = n - 1; j >= 0; --j) {
        for (int i = 0; i < n; ++i) {
            z = 0.0;
            for (int k = 0; k <= j; ++k) z += (*v)(i, k) * t(k, j);
            (*v)(i, j) = z;
        }
    }
    return true;
}

bool eigen(const Eigen::MatrixXd& a, Eigen::VectorXd& d, Eigen::MatrixXd* v) {
    if (a.rows() == 0) return true;
    Eigen::MatrixXd work = a;
    if (symmetric_for_eigen(a)) return symmetric(work, d, v);
    return general(work, d, v);
}

}  // namespace

// ── Linear algebra ──────────────────────────────────────────────────────────

namespace {

// A pivot below this counts as zero, and the matrix as singular.
constexpr double MIN_PIVOT = 1e-11;

// Store the factors below the diagonal. Return the sign of the swaps, or zero
// for a singular matrix. One higher than wide is read as far as its columns go.
double eliminate(Eigen::MatrixXd& m, std::vector<Eigen::Index>& order) {
    const auto n = m.rows();
    for (Eigen::Index i = 0; i < n; ++i) order[i] = i;
    double sign = 1.0;
    for (Eigen::Index k = 0; k < m.cols(); ++k) {
        // Keep the first maximum, or the diagonal if every candidate is NaN.
        Eigen::Index top = k;
        double best = -std::numeric_limits<double>::infinity();
        for (Eigen::Index i = k; i < n; ++i) {
            const double magnitude = std::abs(m(i, k));
            if (magnitude > best) {
                top = i;
                best = magnitude;
            }
        }
        if (std::abs(m(top, k)) < MIN_PIVOT) return 0.0;
        if (top != k) {
            m.row(top).swap(m.row(k));
            std::swap(order[top], order[k]);
            sign = -sign;
        }
        for (Eigen::Index i = k + 1; i < n; ++i) m(i, k) /= m(k, k);
        for (Eigen::Index j = k + 1; j < m.cols(); ++j) {
            const double factor = m(k, j);
            for (Eigen::Index i = k + 1; i < n; ++i) m(i, j) -= m(i, k) * factor;
        }
    }
    return sign;
}

// Factor a copy so a singular input is still available for the pseudoinverse.
bool try_inverse(Eigen::MatrixXd m, Eigen::MatrixXd& result) {
    const auto n = m.rows();
    std::vector<Eigen::Index> order(n);
    if (eliminate(m, order) == 0.0) return false;

    result.resize(n, n);
    for (Eigen::Index c = 0; c < n; ++c) {
        auto y = result.col(c);
        for (Eigen::Index i = 0; i < n; ++i) y[i] = order[i] == c ? 1.0 : 0.0;
        for (Eigen::Index k = 0; k < n; ++k)
            for (Eigen::Index i = k + 1; i < n; ++i) y[i] -= y[k] * m(i, k);
        for (Eigen::Index k = n - 1; k >= 0; --k) {
            y[k] /= m(k, k);
            for (Eigen::Index i = 0; i < k; ++i) y[i] -= y[k] * m(i, k);
        }
    }
    return true;
}

// Whether m times its transpose shows in its first columns that it has no inverse.
// With more rows than columns it has none, but with large cells rounding can hide that.
bool dependent_rows(const Eigen::MatrixXd& m) {
    const auto some = m.cols() + 1;
    if (m.rows() <= some) return false;
    Eigen::MatrixXd columns;
    multiply(m, m.topRows(some).transpose(), columns);
    std::vector<Eigen::Index> order(m.rows());
    return eliminate(columns, order) == 0.0;
}

// A matrix without an inverse has a pseudoinverse by its singular values. The
// steps follow SingularValueDecomposition of the library that the eigenvalues
// name above (see NOTICE). Modified: C++, the mirrors stay in the copy of the
// input, and the product comes at once. Here, too, the last digits depend on the
// order of the sums.
//
// The scale keeps the squares in range. An infinite side counts before a missing one.
double length(double x, double y) {
    x = std::abs(x);
    y = std::abs(y);
    if (std::isinf(x) || std::isinf(y)) return std::numeric_limits<double>::infinity();
    if (!(x + y > 0.0)) return x + y;
    const int scale = std::ilogb(std::max(x, y));
    x = std::scalbn(x, -scale);
    y = std::scalbn(y, -scale);
    return std::scalbn(std::sqrt(x * x + y * y), scale);
}

// Column k holds a mirror from row `top` on. Reflect column j in it.
void reflect(Eigen::MatrixXd& m, int top, int k, int j) {
    const int rows = static_cast<int>(m.rows());
    double t = 0.0;
    for (int i = top; i < rows; ++i) t += m(i, k) * m(i, j);
    t = -t / m(top, k);
    for (int i = top; i < rows; ++i) m(i, j) += t * m(i, k);
}

// Rotate columns a and b by the angle with this cosine and sine.
void rotate(Eigen::MatrixXd& m, int a, int b, double cosine, double sine) {
    for (int i = 0; i < m.rows(); ++i) {
        const double x = m(i, a), y = m(i, b);
        m(i, a) = cosine * x + sine * y;
        m(i, b) = -sine * x + cosine * y;
    }
}

// `u` begins as the matrix, at least as high as wide. The singular values come
// in falling order, and their vectors in the columns of `u` and `v`.
void singular_values(Eigen::MatrixXd& u, Eigen::VectorXd& s, Eigen::MatrixXd& v) {
    constexpr double ROUNDING = 0x1p-52, TINY = 0x1p-966;
    const int m = static_cast<int>(u.rows()), n = static_cast<int>(u.cols());
    const int mirrors = std::min(m - 1, n);
    Eigen::VectorXd e = Eigen::VectorXd::Zero(n), sums(m);
    s.setZero(n);
    v.setZero(n, n);

    // Mirror columns and rows in turn until only the diagonal `s` and the one
    // above it, `e`, are left.
    for (int k = 0; k < mirrors; ++k) {
        for (int i = k; i < m; ++i) s[k] = length(s[k], u(i, k));
        if (s[k] != 0.0) {
            if (u(k, k) < 0.0) s[k] = -s[k];
            for (int i = k; i < m; ++i) u(i, k) /= s[k];
            u(k, k) += 1.0;
        }
        s[k] = -s[k];
        for (int j = k + 1; j < n; ++j) {
            if (s[k] != 0.0) reflect(u, k, k, j);
            e[j] = u(k, j);
        }
        if (k >= n - 2) continue;
        e[k] = 0.0;
        for (int i = k + 1; i < n; ++i) e[k] = length(e[k], e[i]);
        if (e[k] != 0.0) {
            if (e[k + 1] < 0.0) e[k] = -e[k];
            for (int i = k + 1; i < n; ++i) e[i] /= e[k];
            e[k + 1] += 1.0;
            for (int i = k + 1; i < m; ++i) {
                sums[i] = 0.0;
                for (int j = k + 1; j < n; ++j) sums[i] += e[j] * u(i, j);
            }
            for (int j = k + 1; j < n; ++j) {
                const double t = -e[j] / e[k + 1];
                for (int i = k + 1; i < m; ++i) u(i, j) += t * sums[i];
            }
        }
        e[k] = -e[k];
        for (int i = k + 1; i < n; ++i) v(i, k) = e[i];
    }
    if (mirrors < n) s[mirrors] = u(mirrors, mirrors);
    if (n > 1) e[n - 2] = u(n - 2, n - 1);
    e[n - 1] = 0.0;

    // Turn the mirrors into the vectors, from the last one to the first.
    u.triangularView<Eigen::StrictlyUpper>().setZero();
    if (mirrors < n) u.col(mirrors) = Eigen::VectorXd::Unit(m, mirrors);
    for (int k = mirrors - 1; k >= 0; --k) {
        if (s[k] == 0.0) {
            u.col(k) = Eigen::VectorXd::Unit(m, k);
            continue;
        }
        for (int j = k + 1; j < n; ++j) reflect(u, k, k, j);
        for (int i = k; i < m; ++i) u(i, k) = -u(i, k);
        u(k, k) += 1.0;
    }
    for (int k = n - 1; k >= 0; --k) {
        if (k < n - 2 && e[k] != 0.0)
            for (int j = k + 1; j < n; ++j) reflect(v, k + 1, k, j);
        v.col(k) = Eigen::VectorXd::Unit(n, k);
    }

    // Rotate `e` away. The values are done from the last to the first.
    for (int p = n; p > 0;) {
        int k = p - 2;
        while (k >= 0 && std::abs(e[k]) > TINY + ROUNDING * (std::abs(s[k]) + std::abs(s[k + 1])))
            --k;
        if (k >= 0) e[k] = 0.0;
        const int first = k + 1;
        if (first == p - 1) {
            // Done: make it positive and put it in its place.
            k = first;
            if (s[k] <= 0.0) {
                s[k] = s[k] < 0.0 ? -s[k] : 0.0;
                v.col(k) = -v.col(k);
            }
            for (; k < n - 1 && !(s[k] >= s[k + 1]); ++k) {
                std::swap(s[k], s[k + 1]);
                v.col(k).swap(v.col(k + 1));
                u.col(k).swap(u.col(k + 1));
            }
            --p;
            continue;
        }
        int zero = p - 1;
        for (; zero > k; --zero) {
            const double beside = std::abs(e[zero]) + (zero != first ? std::abs(e[zero - 1]) : 0.0);
            if (std::abs(s[zero]) <= TINY + ROUNDING * beside) break;
        }
        if (zero > k) s[zero] = 0.0;
        if (zero == p - 1) {
            // The last value is zero: rotate the end of `e` upward out of the way.
            double f = e[p - 2];
            e[p - 2] = 0.0;
            for (int j = p - 2; j >= first; --j) {
                const double t = length(s[j], f), cosine = s[j] / t, sine = f / t;
                s[j] = t;
                if (j != first) {
                    f = -sine * e[j - 1];
                    e[j - 1] *= cosine;
                }
                rotate(v, j, p - 1, cosine, sine);
            }
            continue;
        }
        if (zero > k) {
            // Another value is zero: rotate its element of `e` out downward.
            double f = e[zero];
            e[zero] = 0.0;
            for (int j = zero + 1; j < p; ++j) {
                const double t = length(s[j], f), cosine = s[j] / t, sine = f / t;
                s[j] = t;
                f = -sine * e[j];
                e[j] *= cosine;
                rotate(u, j, zero, cosine, sine);
            }
            continue;
        }
        // The largest of them, or missing when one is.
        double scale = 0.0;
        for (const double x : {s[p - 1], s[p - 2], e[p - 2], s[first], e[first]})
            if (std::isnan(x) || std::abs(x) > scale) scale = std::abs(x);
        const double sp = s[p - 1] / scale, spm1 = s[p - 2] / scale, epm1 = e[p - 2] / scale;
        const double sk = s[first] / scale, ek = e[first] / scale;
        const double b = ((spm1 + sp) * (spm1 - sp) + epm1 * epm1) / 2.0;
        const double c = (sp * epm1) * (sp * epm1);
        double shift = 0.0;
        if (b != 0.0 || c != 0.0) {
            shift = std::sqrt(b * b + c);
            if (b < 0.0) shift = -shift;
            shift = c / (b + shift);
        }
        double f = (sk + sp) * (sk - sp) + shift, g = sk * ek;
        for (int j = first; j < p - 1; ++j) {
            double t = length(f, g), cosine = f / t, sine = g / t;
            if (j != first) e[j - 1] = t;
            f = cosine * s[j] + sine * e[j];
            e[j] = cosine * e[j] - sine * s[j];
            g = sine * s[j + 1];
            s[j + 1] *= cosine;
            rotate(v, j, j + 1, cosine, sine);
            t = length(f, g);
            cosine = f / t;
            sine = g / t;
            s[j] = t;
            f = cosine * e[j] + sine * s[j + 1];
            s[j + 1] = -sine * e[j] + cosine * s[j + 1];
            g = sine * e[j + 1];
            e[j + 1] *= cosine;
            rotate(u, j, j + 1, cosine, sine);
        }
        e[p - 2] = f;
    }
}

Eigen::MatrixXd pseudo_inverse(const Eigen::MatrixXd& matrix) {
    Eigen::MatrixXd result = Eigen::MatrixXd::Zero(matrix.cols(), matrix.rows());
    if (matrix.size() == 0) return result;
    const bool wide = matrix.rows() < matrix.cols();
    Eigen::MatrixXd u = wide ? Eigen::MatrixXd(matrix.transpose()) : matrix;
    Eigen::MatrixXd v;
    Eigen::VectorXd s;
    singular_values(u, s, v);
    // Beside the largest value, one this small is only rounding.
    const double least = std::max(u.rows() * s[0] * 0x1p-52, 0x1p-511);
    const auto& left = wide ? u : v;
    auto& right = wide ? v : u;
    for (Eigen::Index k = 0; k < s.size(); ++k) {
        right.col(k) *= s[k] > least ? 1.0 / s[k] : 0.0;
        for (Eigen::Index j = 0; j < result.cols(); ++j)
            for (Eigen::Index i = 0; i < result.rows(); ++i)
                result(i, j) += left(i, k) * right(j, k);
    }
    return result;
}

}  // namespace

double NumericMatrix::det() const {
    if (!is_square())
        return std::numeric_limits<double>::quiet_NaN();
    const auto& s = require_storage();
    // One mutable matrix and one row index per row.
    const auto work = s.workspace(s.cells() + s.rows());
    DenseInput input;
    Eigen::MatrixXd m = s.read_dense(input);
    std::vector<Eigen::Index> order(s.rows());
    double value = eliminate(m, order);
    if (value == 0.0) return 0.0;
    for (Eigen::Index k = 0; k < m.rows(); ++k) value *= m(k, k);
    return value;
}

NumericMatrix NumericMatrix::inv() const {
    if (!is_square())
        return NumericMatrix::new_(0, 0, 0.0);
    const auto& s = require_storage();
    // Mutable matrix, result and row order. Solve in each result column.
    const auto work = s.workspace(2 * s.cells() + s.rows());
    DenseInput input;
    Eigen::MatrixXd result;
    if (!try_inverse(s.read_dense(input), result))
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_matrix_error,
            {{"function", "matrix.inv"}, {"reason", "singular_matrix"}},
            "inv: matrix is singular");
    return NumericMatrix(std::move(result), s);
}

NumericMatrix NumericMatrix::pinv() const {
    const auto& s = require_storage();
    // Unless it is square, the matrix is multiplied by its transpose first. That product has as
    // many rows and columns as the matrix has rows, and it has to fit even where it is spared.
    if (s.rows() != s.cols()) (void)detail::matrix_extent(s.rows(), s.rows());
    DenseInput input;
    const auto& matrix = s.read_dense(input);
    if (matrix.rows() == matrix.cols()) {
        const auto work = s.workspace(2 * s.cells() + s.rows());
        Eigen::MatrixXd result;
        if (try_inverse(matrix, result)) return NumericMatrix(std::move(result), s);
    }
    const long double r = s.rows(), c = s.cols(), least = std::min(r, c);
    const auto work = s.workspace(3 * s.cells() + least * least + 3 * (r + c));
    if (matrix.rows() != matrix.cols() && !dependent_rows(matrix)) {
        // The transpose times the inverse of m times that transpose.
        const auto more = s.workspace(2 * r * r);
        const Eigen::MatrixXd turned = matrix.transpose();
        Eigen::MatrixXd square, inverse, result;
        multiply(matrix, turned, square);
        if (try_inverse(std::move(square), inverse)) {
            multiply(turned, inverse, result);
            return NumericMatrix(std::move(result), s);
        }
    }
    return NumericMatrix(pseudo_inverse(matrix), s);
}

int NumericMatrix::rank() const {
    const auto& s = require_storage();
    // The count starts with the rows: a taller matrix asks for a column that isn't there.
    if (s.rows() > s.cols())
        throw coded<std::out_of_range>(
            RunFailureCode::pine_matrix_error,
            {{"function", "matrix.rank"}, {"reason", "column_index_out_of_range"}},
            "matrix.rank: column index out of range");
    const auto work = s.workspace(s.cells());
    DenseInput input;
    Eigen::MatrixXd m = s.read_dense(input);
    // Divide by the first cell that isn't exactly zero, not by the largest. A
    // missing cell isn't zero. A column without such a cell gives its place to
    // the last counted one. Rows and columns past the count are never read.
    Eigen::Index count = m.rows();
    for (Eigen::Index k = 0; k < count;) {
        Eigen::Index top = k;
        while (top < count && m(top, k) == 0) ++top;
        if (top == count) {
            --count;
            m.col(k) = m.col(count);
            continue;
        }
        if (top != k) m.row(top).swap(m.row(k));
        for (Eigen::Index r = k + 1; r < count; ++r) m(r, k) /= m(k, k);
        for (Eigen::Index c = k + 1; c < count; ++c)
            for (Eigen::Index r = k + 1; r < count; ++r) m(r, c) -= m(r, k) * m(k, c);
        ++k;
    }
    return static_cast<int>(count);
}

double NumericMatrix::trace() const {
    DenseInput input;
    return require_storage().read_dense(input).trace();
}

std::vector<double> NumericMatrix::eigenvalues() const {
    std::vector<double> result;
    visit_eigenvalues([&](double value) {
        if (result.empty()) result.reserve(rows());
        result.push_back(value);
    });
    return result;
}

void NumericMatrix::visit_eigenvalues(const std::function<void(double)>& emit) const {
    if (!is_square()) return;
    const auto& s = require_storage();
    detail::MatrixBuffer<double> values(s.rows(), s.budget->policy.array_elements, s.budget);
    {
        DenseInput input;
        const auto& matrix = s.read_dense(input);
        if (!all_coeffs_finite(matrix))
            throw coded<std::invalid_argument>(
                RunFailureCode::pine_matrix_error,
                {{"function", "matrix.eigenvalues"}, {"reason", "missing_element"}},
                "eigenvalues: matrix has a missing element");
        // One mutable matrix, real values and a second diagonal or reflector.
        // read_dense and the output buffer account for their own storage.
        const auto work = s.workspace(s.cells() + 2.L * s.rows());
        Eigen::VectorXd d(s.rows());
        if (!eigen(matrix, d, nullptr)) return;
        for (Eigen::Index i = 0; i < d.size(); ++i) values.append(d[i]);
    }
    for (std::size_t i = 0; i < values.size(); ++i) emit(values.get(i));
}

NumericMatrix NumericMatrix::eigenvectors() const {
    if (!is_square())
        return NumericMatrix::new_(0, 0, 0.0);
    const auto& s = require_storage();
    DenseInput input;
    const auto& matrix = s.read_dense(input);
    if (!all_coeffs_finite(matrix))
        throw coded<std::invalid_argument>(
            RunFailureCode::pine_matrix_error,
            {{"function", "matrix.eigenvectors"}, {"reason", "missing_element"}},
            "eigenvectors: matrix has a missing element");
    // Mutable matrix, output columns, real values and one more row:
    // second diagonal, or reflector followed by imaginary parts.
    const auto work = s.workspace(2 * s.cells() + 2.L * s.rows());
    Eigen::VectorXd d(s.rows());
    Eigen::MatrixXd result(s.rows(), s.rows());
    if (!eigen(matrix, d, &result))
        return NumericMatrix::new_(0, 0, 0.0);
    return NumericMatrix(std::move(result), s);
}

// ── Kronecker ───────────────────────────────────────────────────────────────

NumericMatrix NumericMatrix::kron(const NumericMatrix& other) const {
    const auto& a = require_storage();
    const auto& b = other.require_storage();
    const int br = b.rows(), bc = b.cols();
    const int nr = dimension(std::int64_t{a.rows()} * br);
    const int nc = dimension(std::int64_t{a.cols()} * bc);
    return NumericMatrix(a.generate(nr, nc, [&](int r, int c) {
        return a.get(r / br, c / bc) * b.get(r % br, c % bc);
    }));
}

// ── Count ───────────────────────────────────────────────────────────────────

int NumericMatrix::elements_count() const {
    const auto count = std::int64_t{rows()} * columns();
    if (count > std::numeric_limits<int>::max())
        throw coded<std::overflow_error>(RunFailureCode::pine_runtime_limit,
            {{"limit", "matrix_elements"}, {"max", detail::matrix_end()}},
            "matrix.elements_count: total exceeds int range");
    return static_cast<int>(count);
}

// ── Properties ──────────────────────────────────────────────────────────────

bool NumericMatrix::is_square() const { return rows() == columns(); }

bool NumericMatrix::is_identity() const {
    if (!is_square()) return false;
    return require_storage().all_cells([](int r, int c, double value) {
        return matrix_equal(value, r == c ? 1.0 : 0.0);
    });
}

bool NumericMatrix::is_diagonal() const {
    return require_storage().all_cells([](int r, int c, double value) {
        return r == c || matrix_equal(value, 0.0);
    });
}

bool NumericMatrix::is_antidiagonal() const {
    if (!is_square()) return false;
    return require_storage().all_cells([last = rows() - 1](int r, int c, double value) {
        return r == last - c || matrix_equal(value, 0.0);
    });
}

bool NumericMatrix::is_symmetric() const {
    return require_storage().mirrored(1.0);
}

bool NumericMatrix::is_antisymmetric() const {
    return require_storage().mirrored(-1.0);
}

bool NumericMatrix::is_triangular() const {
    bool upper = true, lower = true;
    return require_storage().all_cells([&](int r, int c, double value) {
        if (r > c && upper) upper = matrix_equal(value, 0.0);
        if (r < c && lower) lower = matrix_equal(value, 0.0);
        return upper || lower;
    });
}

bool NumericMatrix::is_stochastic() const {
    const auto& s = require_storage();
    const int last = s.cols() - 1;
    if (last < 0) return s.rows() == 0;
    // Only the row sum is compared, so an entry may be negative. A missing
    // or infinite entry adds nothing. A running sum within 1e-10 of zero is zero.
    // Keep one partial sum per row as the columns arrive.
    detail::MatrixBuffer<double> sums(last ? s.rows() : 0, s.budget->policy.matrix_rows, s.budget);
    return s.all_cells([&](int r, int c, double value) {
        const double part = std::isfinite(value) ? value : 0.0;
        double sum = (c ? sums.get(r) : 0.0) + part;
        if (matrix_equal(sum, 0.0)) sum = 0.0;
        if (c == last) return std::abs(sum - 1.0) <= EPS;
        if (c == 0) sums.append(sum);
        else sums.set(r, sum);
        return true;
    });
}

bool NumericMatrix::is_binary() const {
    return require_storage().all_cells([](int, int, double value) {
        return matrix_equal(value, 0.0) || matrix_equal(value, 1.0);
    });
}

bool NumericMatrix::is_zero() const {
    return require_storage().all_cells([](int, int, double value) {
        return matrix_equal(value, 0.0);
    });
}

} // namespace pineforge

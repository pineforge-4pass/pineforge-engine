#include <pineforge/cache_policy.hpp>
#include <pineforge/generic_matrix.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/run_failure.hpp>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <vector>

// Verification is via assert(). The CLAUDE.md-prescribed gate builds Release
// (-DNDEBUG), which would no-op assert() and make every check vacuous. Re-enable
// assert() unconditionally for this TU, after all other includes.
#undef NDEBUG
#include <cassert>

using namespace pineforge;

static constexpr double TOL = 1e-9;

static void assert_near(double a, double b, const char* msg) {
    if (std::abs(a - b) > TOL) {
        std::fprintf(stderr, "FAIL: %s  (%.12f != %.12f)\n", msg, a, b);
        std::abort();
    }
}

// ── add_row / add_col size-mismatch → std::invalid_argument (lines 52, 64) ────

static void test_add_row_size_mismatch_throws() {
    // 2x3 matrix; a new row must have exactly 3 values.
    auto m = PineMatrix::new_(2, 3, 0.0);

    bool threw = false;
    try {
        m.add_row(1, {1, 2});  // too few — 2 != 3 columns
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    assert(threw && "add_row with too few values must throw invalid_argument");

    // Too many values also mismatches.
    threw = false;
    try {
        m.add_row(0, {1, 2, 3, 4});  // 4 != 3 columns
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    assert(threw && "add_row with too many values must throw invalid_argument");

    // Failed inserts must not have mutated dimensions.
    assert(m.rows() == 2 && "add_row failure left row count unchanged");
    assert(m.columns() == 3 && "add_row failure left column count unchanged");
    std::printf("  PASS test_add_row_size_mismatch_throws\n");
}

static void test_add_col_size_mismatch_throws() {
    // 2x3 matrix; a new column must have exactly 2 values (one per row).
    auto m = PineMatrix::new_(2, 3, 0.0);

    bool threw = false;
    try {
        m.add_col(1, {1});  // 1 != 2 rows
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    assert(threw && "add_col with too few values must throw invalid_argument");

    threw = false;
    try {
        m.add_col(0, {1, 2, 3});  // 3 != 2 rows
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    assert(threw && "add_col with too many values must throw invalid_argument");

    assert(m.rows() == 2 && "add_col failure left row count unchanged");
    assert(m.columns() == 3 && "add_col failure left column count unchanged");

    // A correctly-sized add_col still works after the failures (no corruption).
    m.add_col(1, {9, 9});
    assert(m.columns() == 4 && "valid add_col after failed attempts");
    assert_near(m.get(0, 1), 9.0, "valid add_col value [0,1]");
    assert_near(m.get(1, 1), 9.0, "valid add_col value [1,1]");
    std::printf("  PASS test_add_col_size_mismatch_throws\n");
}

// ── reshape total-count mismatch → std::invalid_argument (line 112) ───────────

static void test_reshape_count_mismatch_throws() {
    auto m = PineMatrix::new_(2, 3, 0.0);  // 6 elements
    bool threw = false;
    try {
        m.reshape(2, 2);  // 4 != 6
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    assert(threw && "reshape to incompatible element count must throw");

    // Dimensions unchanged after the failed reshape.
    assert(m.rows() == 2 && m.columns() == 3 && "reshape failure preserved shape");

    // A count-preserving reshape (6 -> 6) succeeds.
    m.reshape(6, 1);
    assert(m.rows() == 6 && m.columns() == 1 && "valid reshape applied");
    std::printf("  PASS test_reshape_count_mismatch_throws\n");
}

static void test_sort_missing_and_ties() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    // Use the same order as for whole numbers, with infinities at the numeric ends.
    constexpr double keys[] = {3, -inf, 5, inf, na};
    constexpr int order[] = {1, 0, 2, 3, 4};
    for (bool ascending : {true, false}) {
        auto m = PineMatrix::new_(5, 2);
        for (int i = 0; i < 5; ++i) {
            m.set(i, 0, keys[i]);
            m.set(i, 1, i);
        }
        m.sort(0, ascending);
        for (int i = 0; i < 5; ++i) {
            const int source = order[ascending ? i : 4 - i];
            const double key = m.get(i, 0);
            assert(std::isnan(keys[source]) ? std::isnan(key) : key == keys[source]);
            assert(m.get(i, 1) == source);
        }

        // Recorded on TradingView: 0, 1, 2 and a missing cell in turn. Rows with equal
        // cells keep their order, and descending order is that list read backwards.
        auto tied = PineMatrix::new_(40, 2);
        for (int i = 0; i < 40; ++i) {
            tied.set(i, 0, i % 4 == 3 ? na : i % 4);
            tied.set(i, 1, i);
        }
        tied.sort(0, ascending);
        for (int i = 0; i < 40; ++i) {
            const int place = ascending ? i : 39 - i;
            assert(tied.get(i, 1) == place / 10 + place % 10 * 4);
        }
    }

    auto leading = PineMatrix::new_(3, 1);
    leading.set(0, 0, na);
    leading.set(1, 0, 3);
    leading.set(2, 0, 5);
    leading.sort(0);
    assert(leading.get(0, 0) == 3 && leading.get(1, 0) == 5 && std::isnan(leading.get(2, 0)));
}

// ── Determinants, inverses and powers ────────────────────────────────────────

static void test_det_non_square_is_nan() {
    auto rect = PineMatrix::new_(2, 3, 1.0);
    double d = rect.det();
    assert(std::isnan(d) && "det of non-square matrix must be NaN");
    std::printf("  PASS test_det_non_square_is_nan\n");
}

static void test_det_missing_cell_is_nan() {
    auto m = PineMatrix::new_(2, 2, 1.0);
    m.set(0, 1, std::numeric_limits<double>::quiet_NaN());
    double d = m.det();
    assert(std::isnan(d) && "the missing upper entry reaches the last pivot");
    std::printf("  PASS test_det_missing_cell_is_nan\n");
}

static void test_inv_non_square_empty() {
    auto rect = PineMatrix::new_(2, 3, 1.0);
    auto r = rect.inv();
    // Default-constructed PineMatrix has an empty (0x0) Eigen matrix.
    assert(r.rows() == 0 && r.columns() == 0 &&
           "inv of non-square matrix returns empty matrix");
    std::printf("  PASS test_inv_non_square_empty\n");
}

static PineMatrix square_matrix(int n, const double* cells) {
    auto m = PineMatrix::new_(n, n, 0.0);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) m.set(i, j, cells[i * n + j]);
    return m;
}

static int matrix_differences(const char* name, const PineMatrix& result, int n,
                              const double* expected) {
    if (result.rows() != n || result.columns() != n) {
        std::fprintf(stderr, "NOT COMPARED: %s shape: got %dx%d, want %dx%d\n",
                     name, result.rows(), result.columns(), n, n);
        return 1;
    }
    int differences = 0;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            const double got = result.get(i, j);
            const double want = expected[i * n + j];
            // A NaN in the table stands for any non-finite result. Finite cells
            // agree within 1e-10 (ruling mtx6).
            if (std::isnan(want) ? !std::isfinite(got) : std::abs(got - want) <= 1e-10)
                continue;
            std::fprintf(stderr, "FAIL: %s[%d,%d]: got %.17g, want %.17g\n",
                         name, i, j, got, want);
            ++differences;
        }
    }
    return differences;
}

static void finish_matrix_table(const char* name, int differences) {
    if (differences != 0) {
        std::fprintf(stderr, "FAIL: %s: %d differences\n", name, differences);
        std::abort();
    }
    std::printf("  PASS %s\n", name);
}

static void test_inv_with_missing_element() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double expected[] = {na, na, na, na};
    auto m = PineMatrix::new_(2, 2, 1.0);
    m.set(0, 0, na);
    finish_matrix_table(__func__, matrix_differences("2x2 NaN=(0,0) inv", m.inv(), 2, expected));
}

static void test_inv_with_infinite_element() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double two[] = {4, 1, 2, 3};
    constexpr double three[] = {4, 1, 0, 2, 3, 1, 0, 1, 2};
    struct Case {
        int n, row, col;
        double inverse[9];
    };
    constexpr Case table[] = {
        {2, 0, 0, {0, 0, 0, 0.3333333333}},
        {2, 0, 1, {na, na, 0, 0}},
        {2, 1, 0, {0, 0, 1, 0}},
        {2, 1, 1, {0.25, 0, 0, 0}},
        {3, 0, 0, {0, 0, 0, 0, 0.4, -0.2, 0, -0.2, 0.6}},
        {3, 0, 1, {na, na, na, na, na, na, na, na, na}},
        {3, 0, 2, {na, na, na, na, na, na, na, na, na}},
        {3, 1, 0, {0, 0, 0, 1, 0, 0, -0.5, 0, 0.5}},
        {3, 1, 1, {0.25, 0, 0, 0, 0, 0, 0, 0, 0.5}},
        {3, 1, 2, {na, na, na, na, na, na, 0, 0, 0}},
        {3, 2, 0, {0, 0, 0, 1, 0, 0, -3, 1, 0}},
        {3, 2, 1, {0.25, 0, 0, 0, 0, 0, -0.5, 1, 0}},
        {3, 2, 2, {0.3, -0.1, 0, -0.2, 0.4, 0, 0, 0, 0}},
    };
    static_assert(std::size(table) == 13);
    int differences = 0;
    for (const auto& row : table) {
        const int n = row.n;
        auto m = square_matrix(n, n == 2 ? two : three);
        m.set(row.row, row.col, std::numeric_limits<double>::infinity());
        char name[80];
        std::snprintf(name, sizeof name, "%dx%d inf=(%d,%d) inv", n, n, row.row, row.col);
        differences += matrix_differences(name, m.inv(), n, row.inverse);
        const double det = m.det();
        if (std::isfinite(det)) {
            std::fprintf(stderr, "FAIL: %dx%d inf=(%d,%d) det: got %.17g, want non-finite\n",
                         n, n, row.row, row.col, det);
            ++differences;
        }
    }
    finish_matrix_table(__func__, differences);
}

// Expectation corrected: NaN -> an infinity of either sign, because TradingView
// calculates with an infinite cell. Both rows are recorded there.
static void test_det_with_infinite_element() {
    constexpr double inf = std::numeric_limits<double>::infinity();
    constexpr double right[] = {1, inf, 3, 4}, corner[] = {inf, 2, 3, 4};
    assert(square_matrix(2, right).det() == -inf);
    assert(square_matrix(2, corner).det() == inf);
    std::printf("  PASS test_det_with_infinite_element\n");
}

static void test_det_non_finite_pivots() {
    // TradingView can find a zero pivot even when the column contains a missing cell.
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    struct Case {
        int n;
        double cells[9];
        double determinant;
    };
    constexpr Case table[] = {
        {2, {na, 0, 0, 1}, 0},
        {2, {1, 0, 0, na}, na},
        {1, {na}, na},
        {3, {1, 2, 3, 0, 1, inf, 0, 0, 1}, na},
        {2, {inf, 0, 0, 1}, inf},
        {2, {0, inf, inf, 0}, -inf},
        {2, {1, 0, inf, 1}, 0},
        {2, {1, inf, 0, 1}, na},
    };
    for (const auto& row : table) {
        const double got = square_matrix(row.n, row.cells).det();
        assert(std::isnan(row.determinant) ? std::isnan(got) : got == row.determinant);
    }
}

static void test_pow_with_missing_element() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    constexpr double non_finite[4][4] = {
        {1, 0, 0, 1}, {1, na, 2, 3}, {na, na, 8, na}, {na, na, na, na}
    };
    constexpr double finite[4][4] = {
        {1, 0, 0, 1}, {1, 2, 3, 4}, {7, 10, 15, 22}, {37, 54, 81, 118}
    };
    struct Case {
        const char* name;
        double cells[4];
        const double (&powers)[4][4];
    };
    const Case table[] = {
        {"missing", {1, na, 2, 3}, non_finite},
        {"infinite", {1, inf, 2, 3}, non_finite},
        {"finite", {1, 2, 3, 4}, finite},
    };
    int differences = 0;
    for (const auto& row : table) {
        const auto m = square_matrix(2, row.cells);
        for (int power = 0; power <= 3; ++power) {
            char name[64];
            std::snprintf(name, sizeof name, "%s pow(%d)", row.name, power);
            differences += matrix_differences(name, m.pow(power), 2, row.powers[power]);
        }
    }
    finish_matrix_table(__func__, differences);
}

static void test_pow_product_order() {
    // Exact matches on TradingView, powers 2 to 7: multiply on the left,
    // multiply on the right, or use the products listed below.
    constexpr int expected[][3] = {
        {580, 580, 580}, {580, 272, 272}, {214, 286, 205},
        {248, 170, 201}, {167, 211, 184}, {178, 151, 164}
    };
    int matches[6][3]{};
    int cells = 0;
    for (int q = 1; q <= 60; ++q) {
        const int n = q % 3 + 2;
        auto m = PineMatrix::new_(n, n);
        for (int r = 0; r < n; ++r)
            for (int k = 0; k < n; ++k)
                m.set(r, k, ((q * 37 + r * 101 + k * 59 + r * k * 23) % 211 - 105) / 70.0);
        cells += n * n;
        const auto m2 = m.mult(m);
        const auto m4 = m2.mult(m2);
        const auto m6 = m4.mult(m2);
        const PineMatrix products[] = {m2, m2.mult(m), m4, m4.mult(m), m6, m6.mult(m)};
        auto a = m, b = m;
        for (int p = 2; p <= 7; ++p) {
            a = m.mult(a);
            b = b.mult(m);
            const auto result = m.pow(p);
            const PineMatrix chains[] = {a, b, products[p - 2]};
            for (int i = 0; i < 3; ++i) {
                if (result.rows() != n || result.columns() != n ||
                    chains[i].rows() != n || chains[i].columns() != n) {
                    std::fprintf(stderr, "NOT COMPARED: pow(%d) q=%d: %dx%d vs %dx%d, want %dx%d\n",
                                 p, q, result.rows(), result.columns(),
                                 chains[i].rows(), chains[i].columns(), n, n);
                    std::abort();
                }
                for (int r = 0; r < n; ++r) {
                    for (int k = 0; k < n; ++k) {
                        const double x = result.get(r, k), y = chains[i].get(r, k);
                        matches[p - 2][i] += std::memcmp(&x, &y, sizeof x) == 0;
                    }
                }
            }
        }
    }
    if (cells != 580) {
        std::fprintf(stderr, "NOT COMPARED: pow: got %d cells per power, want 580\n", cells);
        std::abort();
    }
    int differences = 0;
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 3; ++j) {
            if (matches[i][j] == expected[i][j]) continue;
            std::fprintf(stderr, "FAIL: pow(%d) chain %c: got %d matches, want %d\n",
                         i + 2, "abs"[j], matches[i][j], expected[i][j]);
            ++differences;
        }
    }
    finish_matrix_table(__func__, differences);
}

static void test_pow_overflow() {
    // TradingView multiplies the input by its square, so 0 times infinity
    // makes the lower left cell missing.
    constexpr double diagonal[] = {1e200, 0, 0, 1};
    const auto cube = square_matrix(2, diagonal).pow(3);
    assert(cube.get(0, 0) == std::numeric_limits<double>::infinity());
    assert(cube.get(0, 1) == 0 && std::isnan(cube.get(1, 0)) && cube.get(1, 1) == 1);
}

static bool singular_matrix_error(const PineMatrix& m) {
    try {
        (void)m.inv();
    } catch (const std::invalid_argument& error) {
        const auto failure = classify_run_failure(error);
        return failure.code == RunFailureCode::pine_matrix_error && failure.args
            && *failure.args == R"({"function":"matrix.inv","reason":"singular_matrix"})";
    }
    return false;
}

template <class Call>
static bool matrix_stop(Call call, const char* args, const char* words = nullptr) {
    try {
        call();
    } catch (const std::exception& error) {
        const auto failure = classify_run_failure(error);
        return failure.code == RunFailureCode::pine_matrix_error && failure.args
            && *failure.args == args && (!words || std::strcmp(error.what(), words) == 0);
    }
    return false;
}

static void test_mult_needs_fitting_sizes() {
    // Recorded on TradingView: sizes that do not fit stop the run, with these
    // words. A second matrix of 1, 2 or 4 rows does not fit three columns.
    const auto wide = PineMatrix::new_(2, 3, 2.0);
    for (const int rows : {1, 2, 4}) {
        const auto other = PineMatrix::new_(rows, 1, 5.0);
        assert(matrix_stop([&] { (void)wide.mult(other); },
                           R"({"function":"matrix.mult","reason":"columns_rows_mismatch"})",
                           "matrix.mult: The number of columns in the matrix 'id1' must be equal "
                           "to the number of rows in the matrix (or the number of elements in "
                           "the array) 'id2'."));
    }
    // Three rows fit: each cell is 2 * 5 + 2 * 5 + 2 * 5.
    const auto product = wide.mult(PineMatrix::new_(3, 1, 5.0));
    assert(product.rows() == 2 && product.columns() == 1);
    assert(product.get(0, 0) == 30.0 && product.get(1, 0) == 30.0);
    std::printf("  PASS test_mult_needs_fitting_sizes\n");
}

// Recorded on TradingView: two matrices of different sizes stop the run, with
// these words, whether the rows or the columns differ.
template <class Call>
static void needs_one_size(const std::string& name, Call call) {
    const auto words = name + ": Matrices 'id1' and 'id2' must have an equal number of rows and "
                              "columns to be added.";
    struct { int rows, columns; const char* reason; } others[] = {
        {2, 2, "column_count_mismatch"}, {3, 3, "row_count_mismatch"}, {3, 2, "row_count_mismatch"},
    };
    for (const auto& size : others) {
        const auto args = "{\"function\":\"" + name + "\",\"reason\":\"" + size.reason + "\"}";
        assert(matrix_stop([&] { (void)call(PineMatrix::new_(size.rows, size.columns, 1.0)); },
                           args.c_str(), words.c_str()));
    }
}

static void test_diff_needs_one_size() {
    const auto wide = PineMatrix::new_(2, 3, 5.0);
    needs_one_size("matrix.diff", [&](const PineMatrix& other) { return wide.diff(other); });
    const auto rest = wide.diff(PineMatrix::new_(2, 3, 2.0));
    assert(rest.rows() == 2 && rest.columns() == 3 && rest.get(1, 2) == 3.0);
    std::printf("  PASS test_diff_needs_one_size\n");
}

static void test_sum_needs_one_size() {
    const auto wide = PineMatrix::new_(2, 3, 5.0);
    needs_one_size("matrix.sum", [&](const PineMatrix& other) { return wide.sum(other); });
    const auto sum = wide.sum(PineMatrix::new_(2, 3, 2.0));
    assert(sum.rows() == 2 && sum.columns() == 3 && sum.get(1, 2) == 7.0);
    std::printf("  PASS test_sum_needs_one_size\n");
}

static void test_eigenvalues_missing_element_stops() {
    auto m = PineMatrix::new_(2, 2, 1.0);
    m.set(1, 1, 2.0);
    // Expectation corrected: no values -> stop, because TradingView stops
    // for an infinite cell just as it does for a missing one.
    for (double value : {std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::infinity()}) {
        m.set(0, 0, value);
        assert(matrix_stop([&] { (void)m.eigenvalues(); },
                           R"({"function":"matrix.eigenvalues","reason":"missing_element"})",
                           "eigenvalues: matrix has a missing element"));
    }
    std::printf("  PASS test_eigenvalues_missing_element_stops\n");
}

static void test_rank_more_rows_than_columns_stops() {
    constexpr double cells[] = {1, 2, 2, 4, 3, 7};
    auto tall = PineMatrix::new_(3, 2, 0.0);
    auto wide = PineMatrix::new_(2, 3, 0.0);
    for (int i = 0; i < 6; ++i) {
        tall.set(i / 2, i % 2, cells[i]);
        wide.set(i / 3, i % 3, cells[i]);
    }
    assert(matrix_stop([&] { (void)tall.rank(); },
                       R"({"function":"matrix.rank","reason":"column_index_out_of_range"})"));
    (void)wide.rank();  // More columns than rows runs.
    std::printf("  PASS test_rank_more_rows_than_columns_stops\n");
}

static void test_inv_singular_stops() {
    constexpr double two[] = {1, 2, 1, 2};
    constexpr double three[] = {1, 2, 3, 4, 5, 7, 1, 2, 3};
    for (const auto& m : {square_matrix(2, two), square_matrix(3, three)}) {
        assert(m.det() == 0.0 && "equal rows give a zero determinant");
        assert(singular_matrix_error(m) && "inv must report a singular matrix");
    }
    std::printf("  PASS test_inv_singular_stops\n");
}

// ── Pseudoinverse and rank ────────────────────────────────────────────────────

static void test_pinv_square() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    struct Case {
        double cells[4];
        double inverse[4];
    };
    // TradingView uses the plain inverse when possible. Keep the tiny
    // reciprocals that round to zero for display.
    constexpr Case table[] = {
        {{2, 1, 1, 3},         {0.6, -0.2, -0.2, 0.4}},
        {{1e200, 0, 0, 1},     {1e-200, 0, 0, 1}},
        {{1e200, 0, 0, 1e200}, {1e-200, 0, 0, 1e-200}},
        {{inf, 0, 0, 1},       {0, 0, 0, 1}},
        {{1, inf, 0, 1},       {na, na, na, na}},
        {{1, 0, inf, 1},       {na, na, na, na}},
        {{inf, inf, inf, inf}, {na, na, na, na}},
        {{na, 0, 0, 1},        {na, na, na, na}},
        {{1, na, 0, 1},        {na, na, na, na}},
        {{1, 0, 0, 1},         {1, 0, 0, 1}},
    };
    for (const auto& row : table) {
        const auto result = square_matrix(2, row.cells).pinv();
        assert(result.rows() == 2 && result.columns() == 2);
        for (int i = 0; i < 4; ++i) {
            const double got = result.get(i / 2, i % 2);
            const double want = row.inverse[i];
            assert(std::isnan(want) ? std::isnan(got) : got == want);
        }
    }
}

// Recorded on TradingView for eight shapes: how large the last cell must be for
// the smallest singular value to count. Just below that it is only rounding, and
// the last cell of the pseudoinverse stays small.
static void test_pinv_leaves_rounding_out() {
    struct Shape {
        int n;
        std::vector<double> cells;  // the small part of the last one comes below
        double edge;
    };
    const Shape table[] = {
        {2, {1, 1, 1, 1}, 1.443289932013e-15},
        {2, {1000, 1000, 1000, 1000}, 1.534772309242e-12},
        {2, {0.001, 0.001, 0.001, 0.001}, 1.626303258728e-18},
        {2, {1, 0, 0, 0}, 4.440892098501e-16},
        {2, {1000, 0, 0, 0}, 4.440892098501e-13},
        {2, {0.001, 0, 0, 0}, 4.440892098501e-19},
        {3, {1, 0, 0, 0, 1000, 0, 0, 0, 0}, 6.661338147751e-13},
        {3, {1, 2, 3, 0, 1, 4, 0, 0, 0}, 2.347935426674e-14},
    };
    int wrong = 0;
    for (const auto& shape : table) {
        for (const bool above : {false, true}) {
            const double small = shape.edge * (above ? 1 + 1e-9 : 1 - 1e-9);
            auto cells = shape.cells;
            cells.back() += small;
            const auto inverse = square_matrix(shape.n, cells.data()).pinv();
            const double last = std::abs(inverse.get(shape.n - 1, shape.n - 1));
            const bool counts = last * small >= 0.5;
            if (counts == above) continue;
            std::fprintf(stderr, "FAIL: pinv, small part %.12g: the smallest singular value %s\n",
                         small, counts ? "counts" : "does not count");
            ++wrong;
        }
    }
    assert(wrong == 0 && "pinv leaves out only what is rounding");
}

// Every digit is recorded on TradingView. A matrix m that isn't square goes by the
// inverse of m times its transpose. Where that has none, and for a square one without
// an inverse, the singular values decide.
static void test_pinv_digits() {
    struct Case {
        const char* name;
        int rows, columns;
        std::vector<double> cells, inverse;
    };
    const Case table[] = {
        {"one row", 1, 3, {1, 2, 3},
         {0.07142857142857142, 0.14285714285714285, 0.21428571428571427}},
        {"one column", 3, 1, {1, 2, 3},
         {0.07142857142857141, 0.14285714285714288, 0.2142857142857143}},
        {"two rows", 2, 3, {1, 2, 3, 4, 5, 6},
         {-0.9444444444444444, 0.4444444444444444, -0.11111111111111116,
          0.11111111111111116, 0.7222222222222223, -0.22222222222222232}},
        {"two columns", 3, 2, {1, 4, 2, 5, 3, 6},
         {-0.944444444444444, -0.11111111111111105, 0.7222222222222219,
          0.44444444444444425, 0.11111111111111109, -0.2222222222222221}},
        {"three rows", 3, 4, {0.37, -1.2, 2.05, 0.7, 1.11, 0.4, -0.93, 0.1, -2.6, 3.3, 0.08, 0.9},
         {0.24515827885263874, 0.6757194071140364, -0.029261320891278475,
          0.08456258320328242, 0.40598796956973177, 0.23169205104861065,
          0.3682735509722728, -0.043893050125841736, 0.08297131186903982,
          0.36543679596471884, 0.4673573365849425, 0.16966565808082001}},
        {"three columns", 4, 3, {0.37, -1.2, 2.05, 1.11, 0.4, -0.93, -2.6, 3.3, 0.08, 0.5, 0.5, 1.7},
         {-0.08053212220650209, 0.4498461955483895, -0.13678722593641543,
          0.34964164144602616, -0.1149772235456461, 0.3161727792381684,
          0.17694380208346358, 0.3032873463490553, 0.2363345459887256,
          -0.06936996590443552, 0.05454111210341534, 0.2627275432139495}},
        {"a dependent row", 3, 4, {1, 2, 3, 4, 2, 4, 6, 8, 1, 0, 1, 0},
         {-0.009090909090908754, -0.018181818181818347, 0.5909090909090905,
          0.018181818181818073, 0.03636363636363641, -0.1818181818181818,
          0.009090909090909323, 0.018181818181818066, 0.40909090909090906,
          0.03636363636363615, 0.07272727272727282, -0.3636363636363636}},
        {"a nearly dependent row", 2, 3, {100.1, 200.3, 300.7, 300.3, 600.9, 902.1},
         {0, 0.0001220703125, 0.0009765625, 0, 0.0009765625, 0.00048828125}},
        {"a tiny row", 2, 3, {1, 2, 3, 1e-7, 0, 1e-7},
         {-0.16666666666666669, 8333333.333333334, 0.33333333333333326,
          -6666666.666666665, 0.16666666666666666, 1666666.6666666674}},
        {"large cells in two columns", 3, 2, {50000.1, 1200.7, 48000.3, 1100.9, 51000.9, 1300.2},
         {3.814697265625e-05, 0.0001773834228515625, -0.0001888275146484375,
          -0.0013576745986938477, -0.007325232028961182, 0.008225232362747192}},
        {"square, a dependent row", 3, 3, {-1.5, 2.25, 0.75, 3, -4.5, -1.5, 0.3, 0.7, -0.9},
         {-0.04132635253054103, 0.08265270506108202, 0.28272251308900526,
          0.05235602094240835, -0.10471204188481677, 0.418848167539267,
          0.026945898778359553, -0.05389179755671901, -0.6910994764397904}},
        {"square, a nearly dependent row", 2, 2, {1000.1, 2000.3, 3000.3, 6000.9},
         {1.999640060790179e-05, 5.9989201823705315e-05, 3.999480065592036e-05,
          0.00011998440196776097}},
    };
    int wrong = 0;
    for (const Case& row : table) {
        const int cells = row.rows * row.columns;
        auto m = PineMatrix::new_(row.rows, row.columns, 0.0);
        for (int i = 0; i < cells; ++i) m.set(i / row.columns, i % row.columns, row.cells[i]);
        const auto inverse = m.pinv();
        assert(inverse.rows() == row.columns && inverse.columns() == row.rows);
        for (int i = 0; i < cells; ++i) {
            const double got = inverse.get(i / row.rows, i % row.rows);
            if (got == row.inverse[i]) continue;
            std::fprintf(stderr, "FAIL: pinv, %s, cell %d: %.17g, expected %.17g\n",
                         row.name, i, got, row.inverse[i]);
            ++wrong;
        }
    }
    assert(wrong == 0 && "pinv gives every recorded digit");
}

static void test_pinv_non_finite_shape() {
    // Expectation corrected: empty -> 3 x 2 missing cells, because TradingView
    // keeps the inverse shape for square inputs. Apply that rule to a rectangle.
    auto m = PineMatrix::new_(2, 3, 1.0);
    m.set(1, 2, std::numeric_limits<double>::infinity());
    const auto r = m.pinv();
    assert(r.rows() == 3 && r.columns() == 2);
    for (int i = 0; i < r.rows(); ++i)
        for (int j = 0; j < r.columns(); ++j) assert(std::isnan(r.get(i, j)));
}

// A matrix is worked out with its missing and infinite cells, also by its singular
// values. That rule was recorded on TradingView.
static void test_pinv_with_gaps() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    struct Case {
        int rows, columns;
        std::vector<double> cells, inverse;
    };
    const Case table[] = {
        {1, 3, {inf, 2, 2}, {na, 0, 0}},
        {1, 3, {na, 2, 2}, {na, na, na}},
        {3, 1, {0, 0, na}, {na, na, na}},
        {2, 3, {0, 0, 0, 2, na, 4}, {0, 0, na, na, na, na}},
        {2, 2, {0, 2, 0, inf}, {0, 0, 0, 0}},
        {2, 2, {0, 0, na, 2}, {na, na, na, na}},
    };
    for (const Case& row : table) {
        const int cells = row.rows * row.columns;
        auto m = PineMatrix::new_(row.rows, row.columns, 0.0);
        for (int i = 0; i < cells; ++i) m.set(i / row.columns, i % row.columns, row.cells[i]);
        const auto inverse = m.pinv();
        assert(inverse.rows() == row.columns && inverse.columns() == row.rows);
        for (int i = 0; i < cells; ++i) {
            const double got = inverse.get(i / row.rows, i % row.rows), want = row.inverse[i];
            assert(std::isnan(want) ? std::isnan(got) : got == want);
        }
    }
}

// Every rank is recorded on TradingView. Expectation corrected for a missing
// cell: always 0 -> the rank below, because such a cell counts as not zero.
static void test_rank_counts() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    struct Case {
        int rows, columns;
        std::vector<double> cells;
        int rank;
    };
    const Case table[] = {
        // Only as many columns as there are rows are read.
        {1, 3, {0, 0, 5}, 0},
        {2, 3, {1, 2, 3, 2, 4, 7}, 1},
        {2, 3, {0, 0, 1, 0, 1, 0}, 0},
        {2, 4, {1, 2, 3, 4, 2, 4, 6, 8.5}, 1},
        {3, 4, {1, 2, 0, 3, 2, 4, 0, 1, 3, 6, 1, 5}, 1},
        {3, 5, {0, 0, 1, 2, 3, 0, 1, 0, 4, 5, 0, 0, 0, 6, 7}, 2},
        // A column without a pivot lowers the count; the last row goes with it.
        {3, 3, {0, 0, 0, 0, 0, 0, 0, 0, 1}, 0},
        {3, 3, {0, 0, 0, 0, 0, 1, 0, 2, 0}, 1},
        {3, 3, {0, 0, 3, 0, 0, 6, 7, 8, 9}, 2},
        {3, 3, {1, 2, 3, 4, 5, 6, 7, 8, 9}, 2},
        // Nothing is rounded to zero.
        {2, 2, {1e-20, 0, 0, 1}, 2},
        {2, 2, {1, 1, 1, 1 + 1e-12}, 2},
        {2, 2, {3, 7, 1.2, 2.8}, 1},
        {2, 2, {0.7, 0.1, 2.1, 0.3}, 2},
        {3, 3, {0.2, 0.4, 0.6, 0.1, 0.2, 0.3, 0.7, 0.8, 0.9}, 2},
        {3, 3, {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9}, 3},
        {4, 4, {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8,
                0.9, 1.0, 1.1, 1.2, 1.3, 1.4, 1.5, 1.6}, 4},
        // Missing and infinite cells.
        {1, 1, {na}, 1},
        {2, 2, {0, 0, 0, na}, 0},
        {2, 2, {0, na, 0, 1}, 1},
        {2, 2, {na, 0, 0, 0}, 2},
        {3, 3, {1, 2, 3, 2, 4, 6, 3, 6, na}, 1},
        {2, 2, {inf, 0, 0, 0}, 1},
        {2, 2, {inf, inf, inf, inf}, 2},
    };
    int differences = 0;
    for (const Case& row : table) {
        auto m = PineMatrix::new_(row.rows, row.columns, 0.0);
        for (int i = 0; i < row.rows * row.columns; ++i)
            m.set(i / row.columns, i % row.columns, row.cells[i]);
        const int got = m.rank();
        if (got == row.rank) continue;
        std::fprintf(stderr, "FAIL: row %d of the table: got %d, want %d\n",
                     static_cast<int>(&row - table) + 1, got, row.rank);
        ++differences;
    }
    finish_matrix_table(__func__, differences);
}

// ── eigenvalues / eigenvectors guarded returns (lines 258-310) ────────────────

static void test_eigenvalues_non_square_empty() {
    auto rect = PineMatrix::new_(2, 3, 1.0);
    auto ev = rect.eigenvalues();
    assert(ev.empty() && "eigenvalues of non-square matrix is empty");
    std::printf("  PASS test_eigenvalues_non_square_empty\n");
}

static void test_eigenvectors_non_square_empty() {
    auto rect = PineMatrix::new_(3, 2, 1.0);
    auto v = rect.eigenvectors();
    assert(v.rows() == 0 && v.columns() == 0 &&
           "eigenvectors of non-square matrix is empty");
    std::printf("  PASS test_eigenvectors_non_square_empty\n");
}

static void test_eigenvectors_missing_element_stops() {
    auto m = PineMatrix::new_(2, 2, 1.0);
    // Expectation corrected: empty matrix -> stop, because TradingView stops
    // for an infinite cell. Treat a missing cell as eigenvalues does.
    for (double value : {std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::quiet_NaN()}) {
        m.set(0, 0, value);
        assert(matrix_stop([&] { (void)m.eigenvectors(); },
                           R"({"function":"matrix.eigenvectors","reason":"missing_element"})",
                           "eigenvectors: matrix has a missing element"));
    }
}

// ── eigenvalues: symmetric path, KNOWN eigenvalues, sorted descending ─────────

static void test_eigenvalues_symmetric_diag_sorted_desc() {
    // [[2,0],[0,3]] is symmetric & diagonal → eigenvalues are exactly {2, 3}.
    // The implementation sorts descending, so result must be {3, 2}.
    auto m = PineMatrix::new_(2, 2, 0.0);
    m.set(0, 0, 2);
    m.set(1, 1, 3);
    auto ev = m.eigenvalues();
    assert(ev.size() == 2 && "two eigenvalues");
    assert(ev[0] >= ev[1] && "eigenvalues sorted descending");
    assert_near(ev[0], 3.0, "largest eigenvalue == 3");
    assert_near(ev[1], 2.0, "smallest eigenvalue == 2");
    std::printf("  PASS test_eigenvalues_symmetric_diag_sorted_desc\n");
}

static void test_eigenvalues_symmetric_3x3_sorted_desc() {
    // Symmetric tridiagonal [[2,-1,0],[-1,2,-1],[0,-1,2]].
    // Known eigenvalues: 2 - sqrt(2), 2, 2 + sqrt(2).
    auto m = PineMatrix::new_(3, 3, 0.0);
    m.set(0, 0, 2);  m.set(0, 1, -1);
    m.set(1, 0, -1); m.set(1, 1, 2); m.set(1, 2, -1);
    m.set(2, 1, -1); m.set(2, 2, 2);
    auto ev = m.eigenvalues();
    assert(ev.size() == 3 && "three eigenvalues");
    // Sorted descending.
    assert(ev[0] >= ev[1] && ev[1] >= ev[2] && "eigenvalues sorted descending");
    const double s2 = std::sqrt(2.0);
    assert_near(ev[0], 2.0 + s2, "largest eigenvalue == 2+sqrt2");
    assert_near(ev[1], 2.0,      "middle eigenvalue == 2");
    assert_near(ev[2], 2.0 - s2, "smallest eigenvalue == 2-sqrt2");
    std::printf("  PASS test_eigenvalues_symmetric_3x3_sorted_desc\n");
}

// ── eigenvalues and eigenvectors: order, sign and length ─────────────────────

// Symmetric: the values fall, and the unit vectors stand in the same order.
// Any other matrix keeps the order of the calculation, and its vectors are not
// scaled. A pair of mirrored entries may differ by 10 * n * n * 2^-53 of its size
// and still counts as equal. An entry above 1e-12 below the diagonal of the Schur
// form makes a pair: both values are the mean, and the two columns are the real
// and the imaginary part. The limit doesn't grow with the entries, so a matrix of
// millions gives such a pair although its two eigenvalues are real.
static void test_eigen_order_sign_and_length() {
    struct Input {
        const char* name;
        int n;
        double cells[25];
    };
    static constexpr Input close = {"close roots", 2, {0, .0009, .0009, 0}};
    static constexpr Input far = {"far", 2, {2, 1, 1, 2}};
    static constexpr Input wide = {"wide roots", 2, {10, 4, 4, 10}};
    static constexpr Input block = {"sorted block", 3, {10, 4, 0, 4, 10, 0, 0, 0, 20}};
    static constexpr Input mixed = {"mixed block", 3, {10, 4, 6, 4, 10, 1, 0, 0, 20}};
    static constexpr Input large = {"pair cutoff", 2, {2e6, 0, 0, 4e6}};
    static constexpr Input pairs = {"two blocks", 4, {
        8, 8, 0, 0,  0, 4, 0, 0,  0, 0, 10, -30,  0, 0, 0, 20}};
    static constexpr Input ladder = {"five levels", 5, {
        5, -20, 0, 0, 0,  0, 10, -15, 0, 0,  0, 0, 15, -10, 0,
        0, 0, 0, 20, -5,  0, 0, 0, 0, 25}};
    // Added to the entry in row 1, column 0.
    static constexpr double steps[] = {0, .0007, 1e-14, 1e-12, 5, 2e-12};
    struct Expected {
        const Input& input;
        int d;
        double values[5];
        double vectors[25];  // Row by row.
    };
    const double unit = 1 / std::sqrt(2.0);
    const double ratio = std::sqrt((4 + steps[3]) / 4);
    const double length = std::sqrt(1 + ratio * ratio);
    const double root13 = std::sqrt(13.0);
    const Expected table[] = {
        // Source: derived. Equal diagonal a and equal off-diagonals b give
        // a+b, a-b with columns (1,1), (1,-1), each divided by sqrt(2).
        {close, 0, {.0009, -.0009}, {unit, unit, unit, -unit}},
        // Raising the lower entry to .0016 splits the roots by +/-sqrt(b*c)
        // = +/-.0012. The larger root has direction (3,4), length 5.
        // The other has direction (-3,4); determinant one requires the
        // multiplier 5/(3*4 + 4*3), giving (-5/8, 5/6).
        {close, 1, {.0012, -.0012}, {3.0/5, -5.0/8, 4.0/5, 5.0/6}},
        {far, 0, {3, 1},
         {0.707106781186548, 0.707106781186548,
          0.707106781186548, -0.707106781186548}},
        // Source: derived. The symmetry allowance is 4*40*2^-53, between
        // the two steps. Inside it, the upper 4 gives 10 +/- 4 as above.
        {wide, 2, {14, 6}, {unit, unit, unit, -unit}},
        // Outside, r = sqrt(c/b) gives 10 +/- 4r. Scale (1,r) to length
        // one and (-1,r) by length/(2r) to keep determinant one.
        {wide, 3, {10 + 4*ratio, 10 - 4*ratio},
         {1/length, -length/(2*ratio), ratio/length, length/2}},
        // The isolated 20 sorts ahead of 14 and 6, taking its axis along.
        {block, 0, {20, 14, 6}, {0, unit, unit, 0, unit, -unit, 1, 0, 0}},
        // Source: derived. With lower entry 4+5, the first block gives
        // 10 +/- sqrt(4*9). The reflection of axis two reverses orientation:
        // (2,3)/sqrt(13) and (2,-3)*sqrt(13)/12 have determinant -1.
        // The last root stays last: each row sums to 20, so (1,1,1) fits.
        {mixed, 4, {16, 4, 20},
         {2/root13, root13/6, 1, 3/root13, -root13/4, 1, 0, 0, 1}},
        // Both steps are below the split tolerance 6e6*2^-53. At exactly
        // 1e-12 the diagonal stays in input order, with the two unit axes.
        {large, 3, {2e6, 4e6}, {1, 0, 0, 1}},
        // Above it the pair takes the mean 3e6 twice. The half-gap is 1e6:
        // real and imaginary top entries are -1e6/h and -(4e6-3e6)/h,
        // respectively, with the bottom coordinate fixed at 0 + i.
        {large, 5, {3e6, 3e6}, {-1e6/steps[5], -1e6/steps[5], 0, 1}},
        // Triangular blocks keep diagonal order. With the last component
        // of each pair set to one, x = 8/(4-8) or -30/(20-10).
        {pairs, 0, {8, 4, 10, 20}, {1, -2, 0, 0, 0, 1, 0, 0, 0, 0, 1, -3, 0, 0, 0, 1}},
        // Keep diagonal root 5*(j+1) in column j, with x[j]=1 and zeros below.
        // Each row above gives x[i] = -(4-i)*x[i+1]/(j-i), zero based.
        {ladder, 0, {5, 10, 15, 20, 25},
         {1, -4, 6, -4, 1,  0, 1, -3, 3, -1,  0, 0, 1, -2, 1,
          0, 0, 0, 1, -1,  0, 0, 0, 0, 1}},
    };
    static_assert(std::size(table) == 11);
    const auto same = [](double got, double want) {
        return std::abs(got - want) <= 1e-12 * std::max(1.0, std::abs(want));
    };

    int differences = 0;
    for (const auto& row : table) {
        const auto& input = row.input;
        const int n = input.n;
        auto a = PineMatrix::new_(n, n, 0.0);
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j)
                a.set(i, j, input.cells[i * n + j]);
        a.set(1, 0, a.get(1, 0) + steps[row.d]);

        const auto values = a.eigenvalues();
        const auto vectors = a.eigenvectors();
        if (values.size() != static_cast<std::size_t>(n)) {
            std::fprintf(stderr, "NOT COMPARED: %s d=%d values count: got %zu, want %d\n",
                         input.name, row.d, values.size(), n);
            ++differences;
        } else {
            for (int j = 0; j < n; ++j) {
                if (same(values[j], row.values[j])) continue;
                std::fprintf(stderr, "FAIL: %s d=%d values[%d]: got %.17g, want %.17g\n",
                             input.name, row.d, j, values[j], row.values[j]);
                ++differences;
            }
        }
        if (vectors.rows() != n || vectors.columns() != n) {
            std::fprintf(stderr, "NOT COMPARED: %s d=%d vectors shape: got %dx%d, want %dx%d\n",
                         input.name, row.d, vectors.rows(), vectors.columns(), n, n);
            ++differences;
            continue;
        }
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                const double got = vectors.get(i, j);
                const double want = row.vectors[i * n + j];
                if (same(got, want)) continue;
                std::fprintf(stderr, "FAIL: %s d=%d vectors[%d,%d]: got %.17g, want %.17g\n",
                             input.name, row.d, i, j, got, want);
                ++differences;
            }
        }
    }
    if (differences != 0) {
        std::fprintf(stderr, "FAIL: test_eigen_order_sign_and_length: %d differences\n",
                     differences);
        std::abort();
    }
    std::printf("  PASS test_eigen_order_sign_and_length\n");
}

// ── eigenvalues: nonsymmetric real path ─────────────────────────────────────

static void test_eigenvalues_nonsymmetric_real() {
    // Upper triangular: the values keep the order of the diagonal.
    auto m = PineMatrix::new_(2, 2, 0.0);
    m.set(0, 1, 1);
    for (double first : {1.0, 3.0}) {
        const double second = 4.0 - first;
        m.set(0, 0, first);
        m.set(1, 1, second);
        const auto ev = m.eigenvalues();
        assert(ev.size() == 2);
        assert(std::abs(ev[0] - first) <= 1e-12);
        assert(std::abs(ev[1] - second) <= 1e-12);
    }
    std::printf("  PASS test_eigenvalues_nonsymmetric_real\n");
}

static void test_eigenvalues_complex_pair() {
    auto a = PineMatrix::new_(2, 2, 0.0);
    a.set(0, 1, -1);
    a.set(1, 0, 1);
    const auto rotation = a.eigenvalues();
    assert(rotation.size() == 2);
    for (double value : rotation) assert(std::abs(value) <= 1e-12);

    a.set(0, 0, 1); a.set(0, 1, -2);
    a.set(1, 0, 3); a.set(1, 1, 4);
    const auto pair = a.eigenvalues();
    assert(pair.size() == 2);
    for (double value : pair) assert(std::abs(value - 2.5) <= 1e-12);
    std::printf("  PASS test_eigenvalues_complex_pair\n");
}

static void test_eigen_columns_belong_to_values() {
    const auto check = [](const PineMatrix& a, bool symmetric) {
        const int n = a.rows();
        const auto values = a.eigenvalues();
        const auto v = a.eigenvectors();
        assert(values.size() == static_cast<std::size_t>(n));
        assert(v.rows() == n && v.columns() == n);
        for (int j = 0; j < n; ++j) {
            double norm2 = 0.0;
            for (int i = 0; i < n; ++i) {
                double av = 0.0;
                for (int k = 0; k < n; ++k) av += a.get(i, k) * v.get(k, j);
                assert(std::abs(av - values[j] * v.get(i, j)) <= TOL);
                norm2 += v.get(i, j) * v.get(i, j);
            }
            assert(norm2 > 0.0);
            if (!symmetric) continue;
            if (j > 0) assert(values[j - 1] > values[j]);
            assert(std::abs(std::sqrt(norm2) - 1.0) <= TOL);
            for (int k = 0; k < j; ++k) {
                double dot = 0.0;
                for (int i = 0; i < n; ++i) dot += v.get(i, j) * v.get(i, k);
                assert(std::abs(dot) <= TOL);
            }
        }
    };

    auto symmetric = PineMatrix::new_(5, 5, 1.0);
    for (int i = 0; i < 5; ++i) symmetric.set(i, i, i + 2);
    check(symmetric, true);

    // Scaling each row by a positive number keeps the spectrum real:
    // D * S is similar to sqrt(D) * S * sqrt(D) for symmetric S.
    auto general = PineMatrix::new_(4, 4, 0.0);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) general.set(i, j, (i + 1) * (i == j ? 2.0 : 1.0));
    check(general, false);
    std::printf("  PASS test_eigen_columns_belong_to_values\n");
}

// ── eigenvectors: NON-symmetric real path (lines 300-309) ─────────────────────

static void test_eigenvectors_nonsymmetric_real() {
    // Non-symmetric [[2,1],[0,3]] has eigenvectors:
    //   λ=2 → (1, 0)         (any scalar multiple)
    //   λ=3 → (1, 1)/sqrt2   (any scalar multiple)
    // We assert the result is the right shape and that each returned column,
    // when treated as v, satisfies A v == λ v for one of the eigenvalues.
    auto m = PineMatrix::new_(2, 2, 0.0);
    m.set(0, 0, 2); m.set(0, 1, 1);
    m.set(1, 0, 0); m.set(1, 1, 3);
    assert(!m.is_symmetric() && "matrix is intentionally non-symmetric");

    auto V = m.eigenvectors();
    assert(V.rows() == 2 && V.columns() == 2 && "eigenvectors shape 2x2");

    // For each eigenvector column, A*v should be parallel to v with ratio
    // equal to an eigenvalue (2 or 3).
    for (int c = 0; c < 2; ++c) {
        auto v = V.col(c);
        // A*v
        double av0 = 2.0 * v[0] + 1.0 * v[1];
        double av1 = 0.0 * v[0] + 3.0 * v[1];
        // Determine candidate eigenvalue from the dominant component.
        // Use the component with the larger magnitude to avoid /0.
        double lambda;
        if (std::abs(v[0]) >= std::abs(v[1])) {
            assert(std::abs(v[0]) > 1e-12 && "eigenvector not degenerate");
            lambda = av0 / v[0];
        } else {
            assert(std::abs(v[1]) > 1e-12 && "eigenvector not degenerate");
            lambda = av1 / v[1];
        }
        // lambda must be one of {2, 3}.
        bool is_eig = std::abs(lambda - 2.0) < 1e-9 || std::abs(lambda - 3.0) < 1e-9;
        assert(is_eig && "ratio A*v/v equals a real eigenvalue");
        // And the full A*v == lambda*v relation must hold componentwise.
        assert_near(av0, lambda * v[0], "A*v[0] == lambda*v[0]");
        assert_near(av1, lambda * v[1], "A*v[1] == lambda*v[1]");
    }
    std::printf("  PASS test_eigenvectors_nonsymmetric_real\n");
}

// ── eigenvectors: symmetric path returns orthonormal basis ────────────────────

static void test_eigenvectors_symmetric_diag_shape() {
    // [[2,0],[0,3]] symmetric → eigenvectors form an orthonormal 2x2 basis
    // (columns of unit length, mutually orthogonal). KNOWN eigenvalues 2 and 3.
    auto m = PineMatrix::new_(2, 2, 0.0);
    m.set(0, 0, 2);
    m.set(1, 1, 3);
    auto V = m.eigenvectors();
    assert(V.rows() == 2 && V.columns() == 2 && "symmetric eigenvectors shape");
    auto c0 = V.col(0);
    auto c1 = V.col(1);
    double n0 = c0[0] * c0[0] + c0[1] * c0[1];
    double n1 = c1[0] * c1[0] + c1[1] * c1[1];
    double dot = c0[0] * c1[0] + c0[1] * c1[1];
    assert_near(n0, 1.0, "symmetric eigvec col0 unit length");
    assert_near(n1, 1.0, "symmetric eigvec col1 unit length");
    assert_near(dot, 0.0, "symmetric eigvecs orthogonal");
    std::printf("  PASS test_eigenvectors_symmetric_diag_shape\n");
}

// ── an index outside the matrix, the first row and column of an empty one ─────

// What a call does to the matrix [0 1 2; 10 11 12]: its stop, if there is one,
// and the matrix after it.
template <class Matrix, class Call>
static std::string outcome(Call call, int index) {
    auto m = Matrix::new_(2, 3, 0);
    for (int r = 0; r < 2; ++r)
        for (int c = 0; c < 3; ++c) m.set(r, c, 10 * r + c);
    std::string found = "goes on";
    try {
        call(m, index);
    } catch (const std::exception& error) {
        const auto failure = classify_run_failure(error);
        found = std::string(typeid(error).name()) + ' ' + run_failure_code_name(failure.code) + ' '
            + (failure.args ? *failure.args : "{}") + ' ' + error.what();
    }
    found += " | " + std::to_string(m.rows()) + " x " + std::to_string(m.columns()) + ':';
    for (int r = 0; r < m.rows(); ++r)
        for (int c = 0; c < m.columns(); ++c)
            found += ' ' + std::to_string(static_cast<int>(m.get(r, c)));
    return found;
}

// Below zero, at the end and past it, a float matrix does what a matrix of whole
// numbers does. Only a call that adds a row or takes an end may go on at the end.
template <class Call>
static int index_differences(const char* name, int end, bool end_allowed, Call call) {
    int differences = 0;
    for (const int index : {-1, end, end + 1}) {
        const auto expected = outcome<PineGenericMatrix<int>>(call, index);
        const auto found = outcome<PineMatrix>(call, index);
        const bool goes_on = expected.compare(0, 7, "goes on") == 0;
        if (found == expected && goes_on == (end_allowed && index == end)) continue;
        std::fprintf(stderr, "FAIL: %s at %d: got %s, want %s\n", name, index, found.c_str(),
                     expected.c_str());
        ++differences;
    }
    return differences;
}

static void test_index_outside_stops() {
    constexpr bool inside_only = false, end_allowed = true;
    int differences = 0;
    // Room for the cells in memory, then none: every matrix is in a scratch file.
    for (const int room : {100, 0}) {
        ScriptCachePolicy policy;
        policy.matrix_cells = room;
        const ScriptCacheScope scope(policy);
        assert(PineMatrix::new_(2, 3).resident_cells() == (room ? 6u : 0u));
        const auto same = [&](const char* name, int end, bool allowed, auto call) {
            differences += index_differences(name, end, allowed, call);
        };
        same("get, row", 2, inside_only, [](auto& m, int i) { (void)m.get(i, 0); });
        same("get, column", 3, inside_only, [](auto& m, int i) { (void)m.get(0, i); });
        same("set, row", 2, inside_only, [](auto& m, int i) { m.set(i, 0, 7); });
        same("set, column", 3, inside_only, [](auto& m, int i) { m.set(0, i, 7); });
        same("row", 2, inside_only, [](auto& m, int i) { (void)m.row(i); });
        same("col", 3, inside_only, [](auto& m, int i) { (void)m.col(i); });
        same("add_row", 2, end_allowed, [](auto& m, int i) { m.add_row(i, {7, 8, 9}); });
        same("add_col", 3, end_allowed, [](auto& m, int i) { m.add_col(i, {7, 8}); });
        same("remove_row", 2, inside_only, [](auto& m, int i) { m.remove_row(i); });
        same("remove_col", 3, inside_only, [](auto& m, int i) { m.remove_col(i); });
        same("swap_rows, first", 2, inside_only, [](auto& m, int i) { m.swap_rows(i, 0); });
        same("swap_rows, second", 2, inside_only, [](auto& m, int i) { m.swap_rows(0, i); });
        same("swap_columns, first", 3, inside_only, [](auto& m, int i) { m.swap_columns(i, 0); });
        same("swap_columns, second", 3, inside_only, [](auto& m, int i) { m.swap_columns(0, i); });
        same("submatrix, from_row", 2, end_allowed,
             [](auto& m, int i) { m = m.submatrix(i, 2, 0, 3); });
        same("submatrix, to_row", 2, end_allowed,
             [](auto& m, int i) { m = m.submatrix(0, i, 0, 3); });
        same("submatrix, from_col", 3, end_allowed,
             [](auto& m, int i) { m = m.submatrix(0, 2, i, 3); });
        same("submatrix, to_col", 3, end_allowed,
             [](auto& m, int i) { m = m.submatrix(0, 2, 0, i); });

        // The other matrices don't check the column of a sort: no words to compare with.
        const std::string stop = std::string(typeid(coded<std::out_of_range>).name())
            + R"( pine_matrix_error {"function":"matrix.sort","reason":"column_index_out_of_range"} )"
              "matrix.sort: column index out of range | 2 x 3: 0 1 2 10 11 12";
        for (const int column : {-1, 3, 4}) {
            const auto found =
                outcome<PineMatrix>([](auto& m, int i) { m.sort(i, false); }, column);
            if (found == stop) continue;
            std::fprintf(stderr, "FAIL: sort at %d: got %s, want %s\n", column, found.c_str(),
                         stop.c_str());
            ++differences;
        }
    }
    finish_matrix_table(__func__, differences);
}

// Recorded on TradingView: an empty matrix takes the length of the array. Once it
// has cells, an array of another length stops the script.
static void test_empty_matrix_takes_first_row_and_column() {
    const char* const short_row = R"({"function":"matrix.add_row","reason":"values_size_mismatch"})";
    const char* const short_col = R"({"function":"matrix.add_col","reason":"values_size_mismatch"})";
    for (const int room : {100, 0}) {
        ScriptCachePolicy policy;
        policy.matrix_cells = room;
        const ScriptCacheScope scope(policy);

        auto by_row = PineMatrix::new_(0, 0);
        by_row.add_row(0, {1.5, 2.5});
        assert(by_row.rows() == 1 && by_row.columns() == 2);
        assert(by_row.row(0) == std::vector<double>({1.5, 2.5}));
        assert(matrix_stop([&] { by_row.add_row(1, {3.5}); }, short_row));
        assert(by_row.rows() == 1 && by_row.columns() == 2);

        auto by_col = PineMatrix::new_(0, 0);
        by_col.add_col(0, {1.5, 2.5});
        assert(by_col.rows() == 2 && by_col.columns() == 1);
        assert(by_col.col(0) == std::vector<double>({1.5, 2.5}));
        assert(matrix_stop([&] { by_col.add_col(1, {3.5}); }, short_col));
        assert(by_col.rows() == 2 && by_col.columns() == 1);

        // Three columns without a row are a width too.
        auto wide = PineMatrix::new_(0, 3);
        assert(matrix_stop([&] { wide.add_row(0, {1.5, 2.5}); }, short_row));
    }
    std::printf("  PASS test_empty_matrix_takes_first_row_and_column\n");
}

int main() {
    std::printf("test_matrix_ops_extra:\n");
    test_add_row_size_mismatch_throws();
    test_add_col_size_mismatch_throws();
    test_reshape_count_mismatch_throws();
    test_sort_missing_and_ties();
    test_det_non_square_is_nan();
    test_det_missing_cell_is_nan();
    test_inv_non_square_empty();
    test_inv_with_infinite_element();
    test_det_with_infinite_element();
    test_det_non_finite_pivots();
    test_inv_with_missing_element();
    test_pow_with_missing_element();
    test_pow_product_order();
    test_pow_overflow();
    test_inv_singular_stops();
    test_mult_needs_fitting_sizes();
    test_diff_needs_one_size();
    test_sum_needs_one_size();
    test_eigenvalues_missing_element_stops();
    test_rank_more_rows_than_columns_stops();
    test_pinv_square();
    test_pinv_leaves_rounding_out();
    test_pinv_digits();
    test_pinv_non_finite_shape();
    test_pinv_with_gaps();
    test_rank_counts();
    test_eigenvalues_non_square_empty();
    test_eigenvectors_non_square_empty();
    test_eigenvectors_missing_element_stops();
    test_eigenvalues_symmetric_diag_sorted_desc();
    test_eigenvalues_symmetric_3x3_sorted_desc();
    test_eigen_order_sign_and_length();
    test_eigenvalues_nonsymmetric_real();
    test_eigen_columns_belong_to_values();
    test_eigenvalues_complex_pair();
    test_eigenvectors_nonsymmetric_real();
    test_eigenvectors_symmetric_diag_shape();
    test_index_outside_stops();
    test_empty_matrix_takes_first_row_and_column();
    std::printf("All matrix ops extra tests passed.\n");
    return 0;
}

#include <pineforge/matrix.hpp>
#include <pineforge/run_failure.hpp>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>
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

// ── Determinants, inverses and powers ────────────────────────────────────────

static void test_det_non_square_is_nan() {
    auto rect = PineMatrix::new_(2, 3, 1.0);
    double d = rect.det();
    assert(std::isnan(d) && "det of non-square matrix must be NaN");
    std::printf("  PASS test_det_non_square_is_nan\n");
}

static void test_det_non_finite_is_nan() {
    auto m = PineMatrix::new_(2, 2, 1.0);
    m.set(0, 1, std::numeric_limits<double>::quiet_NaN());
    double d = m.det();
    assert(std::isnan(d) && "det of matrix containing NaN must be NaN");

    auto mi = PineMatrix::new_(2, 2, 1.0);
    mi.set(1, 0, std::numeric_limits<double>::infinity());
    assert(std::isnan(mi.det()) && "det of matrix containing inf must be NaN");
    std::printf("  PASS test_det_non_finite_is_nan\n");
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
static bool matrix_stop(Call call, const char* args) {
    try {
        call();
    } catch (const std::exception& error) {
        const auto failure = classify_run_failure(error);
        return failure.code == RunFailureCode::pine_matrix_error && failure.args
            && *failure.args == args;
    }
    return false;
}

static void test_eigenvalues_missing_element_stops() {
    auto m = PineMatrix::new_(2, 2, 1.0);
    m.set(0, 0, std::numeric_limits<double>::quiet_NaN());
    m.set(1, 1, 2.0);
    assert(matrix_stop([&] { (void)m.eigenvalues(); },
                       R"({"function":"matrix.eigenvalues","reason":"missing_element"})"));
    // An infinite element is not recorded: still no values, and no stop.
    m.set(0, 0, std::numeric_limits<double>::infinity());
    assert(m.eigenvalues().empty());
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

// ── pinv / rank guarded returns on non-finite (lines 242-254) ─────────────────

static void test_pinv_non_finite_empty() {
    auto m = PineMatrix::new_(2, 3, 1.0);
    m.set(1, 2, std::numeric_limits<double>::infinity());
    auto r = m.pinv();
    assert(r.rows() == 0 && r.columns() == 0 &&
           "pinv of non-finite matrix returns empty matrix");
    std::printf("  PASS test_pinv_non_finite_empty\n");
}

static void test_rank_non_finite_zero() {
    auto m = PineMatrix::new_(3, 3, 1.0);
    m.set(2, 2, std::numeric_limits<double>::quiet_NaN());
    assert(m.rank() == 0 && "rank of non-finite matrix is 0");
    std::printf("  PASS test_rank_non_finite_zero\n");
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

static void test_eigenvectors_non_finite_empty() {
    auto m = PineMatrix::new_(2, 2, 1.0);
    m.set(0, 0, std::numeric_limits<double>::quiet_NaN());
    auto v = m.eigenvectors();
    assert(v.rows() == 0 && v.columns() == 0 &&
           "eigenvectors of non-finite matrix is empty");
    std::printf("  PASS test_eigenvectors_non_finite_empty\n");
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
    static constexpr Input near = {"near", 2, {2, 1e-6, 1e-6, 2}};
    static constexpr Input far = {"far", 2, {2, 1, 1, 2}};
    static constexpr Input three = {"three", 3, {2, 1e-6, 0, 1e-6, 2, 0, 0, 0, 5}};
    static constexpr Input mixed = {"mixed", 3, {5, 0.1, 0.1, 0.1, 1, 0.1, 0.1, 0.1, 3}};
    static constexpr Input skew = {"skew", 2, {1, 2, 3, 4}};
    static constexpr Input millions = {"millions", 2, {1e6, 2e6, 3e6, 4e6}};
    static constexpr Input billions = {
        "billions", 2, {1234567890, 2345678901, 3456789012, 4567890123}};
    static constexpr Input four = {
        "four", 4, {0, 0, 0, -24, 1, 0, 0, 50, 0, 1, 0, -35, 0, 0, 1, 10}};
    static constexpr Input five = {
        "five", 5, {10, 1, 0, 1, 0, 2, 20, 1, 0, 1, 0, 1, 30, 2, 1,
                    1, 0, 1, 40, 2, 0, 2, 1, 0, 50}};
    // Added to the entry in row 1, column 0.
    static constexpr double steps[] = {0, 1e-12, 1e-11, 9e-11, 1.1e-10, 1e-9, 1e-7};
    struct Expected {
        const Input& input;
        int d;
        double values[5];
        double vectors[25];  // Row by row.
    };
    static constexpr Expected table[] = {
        {near, 0, {2.000001, 1.999999},
         {0.707106781186548, 0.707106781186548,
          0.707106781186548, -0.707106781186548}},
        {near, 1, {2.0000010000005, 1.9999989999995},
         {0.707106604409919, -0.707106604378576,
          0.707106957963132, 0.707106957994652}},
        {near, 2, {2.000001000005, 1.999998999995},
         {0.707105013426224, -0.70710501343477,
          0.707108548942452, 0.707108548951584}},
        {near, 3, {2.000001000044999, 1.999998999955001},
         {0.70709087182091, -0.70709087253414,
          0.707122690194245, 0.707122690912777}},
        {near, 4, {2.000001000054998, 1.999998999945001},
         {0.707087336552152, -0.707087337618291,
          0.707126225286252, 0.707126226358877}},
        {near, 5, {2.000001000499875, 1.999998999500125},
         {0.706930070754902, -0.706930159003606,
          0.707283447468177, 0.707283535819566}},
        {near, 6, {2.000001048808848, 1.999998951191151},
         {0.690065559342354, -0.690849279689929,
          0.723746864455746, 0.724568837328171}},
        {far, 0, {3, 1},
         {0.707106781186548, 0.707106781186548,
          0.707106781186548, -0.707106781186548}},
        {far, 1, {3.0000000000005, 0.9999999999995},
         {0.707106781186371, -0.707106781186371,
          0.707106781186724, 0.707106781186724}},
        {far, 2, {3.000000000005, 0.999999999995},
         {0.70710678118478, -0.70710678118478,
          0.707106781188315, 0.707106781188315}},
        {far, 3, {3.000000000045, 0.999999999955},
         {0.707106781170638, -0.707106781170638,
          0.707106781202457, 0.707106781202457}},
        {far, 4, {3.000000000055, 0.999999999945},
         {0.707106781167102, -0.707106781167102,
          0.707106781205993, 0.707106781205993}},
        {far, 5, {3.000000000499999, 0.9999999995},
         {0.707106781009771, -0.707106781009771,
          0.707106781363324, 0.707106781363324}},
        {far, 6, {3.000000049999999, 0.999999950000001},
         {0.707106763508879, -0.70710676350888,
          0.707106798864216, 0.707106798864217}},
        {three, 0, {5, 2.000001, 1.999999},
         {0, 0.707106781186548, 0.707106781186548,
          0, 0.707106781186548, -0.707106781186548,
          1, 0, 0}},
        {three, 1, {2.0000010000005, 1.9999989999995, 5},
         {0.707106604409919, 0.707106604378576, 0,
          0.707106957963132, -0.707106957994652, 0,
          0, 0, 1}},
        {three, 2, {2.000001000005, 1.999998999995, 5},
         {0.707105013426224, 0.70710501343477, 0,
          0.707108548942452, -0.707108548951584, 0,
          0, 0, 1}},
        {three, 3, {2.000001000044999, 1.999998999955001, 5},
         {0.70709087182091, 0.70709087253414, 0,
          0.707122690194245, -0.707122690912777, 0,
          0, 0, 1}},
        {three, 4, {2.000001000054998, 1.999998999945001, 5},
         {0.707087336552152, 0.707087337618291, 0,
          0.707126225286252, -0.707126226358877, 0,
          0, 0, 1}},
        {three, 5, {2.000001000499875, 1.999998999500125, 5},
         {0.706930070754902, 0.706930159003606, 0,
          0.707283447468177, -0.707283535819566, 0,
          0, 0, 1}},
        {three, 6, {2.000001048808848, 1.999998951191151, 5},
         {0.690065559342354, 0.690849279689929, 0,
          0.723746864455746, -0.724568837328171, 0,
          0, 0, 1}},
        {mixed, 0, {5.007734082953947, 2.999503722054037, 0.992762194992015},
         {0.998353837445861, 0.052226628727713, -0.023706423367119,
          0.026183957619632, -0.047276178872204, 0.998538613812514,
          0.051029556342347, -0.997515584922351, -0.048565854430064}},
        {mixed, 1, {5.007734082953972, 2.999503722054035, 0.992762194991992},
         {-0.998353837445854, 0.052226628727712, 0.023706423367119,
          -0.026183957619881, -0.047276178872178, -0.998538613812514,
          -0.051029556342359, -0.997515584922353, 0.048565854430064}},
        {mixed, 2, {5.007734082954212, 2.999503722054011, 0.992762194991778},
         {-0.99835383744579, 0.0522266287277, 0.023706423367118,
          -0.026183957622122, -0.047276178871944, -0.998538613812514,
          -0.051029556342461, -0.997515584922364, 0.048565854430059}},
        {mixed, 3, {5.007734082956306, 2.999503722053814, 0.992762194989885},
         {-0.998353837445221, 0.052226628727596, 0.023706423367108,
          -0.026183957642046, -0.04727617886987, -0.998538613812517,
          -0.051029556343372, -0.997515584922468, 0.048565854430014}},
        {mixed, 4, {5.007734082956823, 2.999503722053768, 0.992762194989412},
         {-0.998353837445078, 0.05222662872757, 0.023706423367106,
          -0.026183957647027, -0.047276178869351, -0.998538613812517,
          -0.0510295563436, -0.997515584922494, 0.048565854430002}},
        {mixed, 5, {5.007734082980093, 2.99950372205157, 0.992762194968344},
         {-0.998353837438747, 0.052226628726417, 0.023706423366994,
          -0.026183957868675, -0.047276178846272, -0.998538613812545,
          -0.051029556353733, -0.997515584923649, 0.048565854429499}},
        {mixed, 6, {5.007734085568036, 2.999503721807132, 0.992762192624837},
         {-0.998353836734498, 0.052226628598123, 0.023706423354601,
          -0.026183982523893, -0.047276176279028, -0.998538613815559,
          -0.051029557480891, -0.997515585052037, 0.048565854373564}},
        {skew, 0, {-0.372281323269014, 5.372281323269014},
         {-0.824564840132394, -0.42222915041526,
          0.565767464968992, -0.923052314250193}},
        {millions, 0, {2500000, 2500000},
         {0.1435383145537318, -0.4222291504152605,
          -0.0984874741177996, -0.9230523142501933}},
        {billions, 0, {2901229006.5000005, 2901229006.5000005},
         {0.1381954686067714, -0.4331043174180951,
          -0.0961947761717614, -0.9169362424618117}},
        {four, 0,
         {1.0000000000000078, 1.9999999999999818, 3.0000000000000164, 3.999999999999995},
         {0.6571028138320719, -2.5581035387313924, -10.36835864862898, 66.09841147864435,
          -0.7118613816514134, 4.050330602991346, 18.14462763510069, -121.18042104418099,
          0.246413555187028, -1.7054023591542442, -9.072313817550357, 66.09841147864412,
          -0.0273792839096698, 0.2131752948942799, 1.2960448310786252, -11.01640191310734}},
        {five, 0,
         {9.76823621605945, 20.041550177458564, 40.18422977261762, 50.14367189119584,
          29.86231194266846},
         {-0.980356223941098, 0.0995173916697069, 0.0328743343382929, -0.0059684543503171,
          -0.0004247522448063194,
          0.1937553364014717, 0.9932263805873067, 0.0116639353108483, -0.0357753715643401,
          -0.0951131558120465,
          -0.012423219022841, -0.0946174114044533, 0.1915722327346257, -0.0714104974764689,
          -0.9960966940568075,
          0.0334557316687799, 0.0060825013938539, 0.9806225259780389, -0.2038203015723716,
          0.0866765942273546,
          -0.009323167032757, -0.0631486395650118, -0.0218933510441014, -0.9950536560439793,
          0.0589105860763888}},
    };
    static_assert(std::size(table) == 33);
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

int main() {
    std::printf("test_matrix_ops_extra:\n");
    test_add_row_size_mismatch_throws();
    test_add_col_size_mismatch_throws();
    test_reshape_count_mismatch_throws();
    test_det_non_square_is_nan();
    test_det_non_finite_is_nan();
    test_inv_non_square_empty();
    test_inv_with_infinite_element();
    test_inv_with_missing_element();
    test_pow_with_missing_element();
    test_inv_singular_stops();
    test_eigenvalues_missing_element_stops();
    test_rank_more_rows_than_columns_stops();
    test_pinv_non_finite_empty();
    test_rank_non_finite_zero();
    test_eigenvalues_non_square_empty();
    test_eigenvectors_non_square_empty();
    test_eigenvectors_non_finite_empty();
    test_eigenvalues_symmetric_diag_sorted_desc();
    test_eigenvalues_symmetric_3x3_sorted_desc();
    test_eigen_order_sign_and_length();
    test_eigenvalues_nonsymmetric_real();
    test_eigen_columns_belong_to_values();
    test_eigenvalues_complex_pair();
    test_eigenvectors_nonsymmetric_real();
    test_eigenvectors_symmetric_diag_shape();
    std::printf("All matrix ops extra tests passed.\n");
    return 0;
}

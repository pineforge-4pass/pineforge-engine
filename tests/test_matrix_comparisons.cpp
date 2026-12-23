#include <pineforge/cache_policy.hpp>
#include <pineforge/matrix.hpp>

#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using pineforge::NumericMatrix;

NumericMatrix square(double a, double b, double c, double d) {
    auto m = NumericMatrix::new_(2, 2);
    m.set(0, 0, a);
    m.set(0, 1, b);
    m.set(1, 0, c);
    m.set(1, 1, d);
    return m;
}

void expect(const char* name, bool actual, bool expected, double delta = 0, double scale = 0) {
    if (actual == expected) return;
    std::ostringstream message;
    message.precision(17);
    message << name << ": expected " << expected << ", got " << actual
            << " (delta " << delta << ", scale " << scale << ')';
    throw std::runtime_error(message.str());
}

void boundaries() {
    struct Row { double delta; bool within; };
    const Row rows[] = {
        {0, true}, {1e-12, true}, {1e-10, true}, {1.0000001e-10, false}, {1e-9, false}
    };
    for (const auto [d, within] : rows) {
        const auto id = square(1, d, 0, 1);
        expect("identity", id.is_identity(), within, d);
        expect("binary", id.is_binary(), within, d);
        expect("zero", square(0, d, 0, 0).is_zero(), within, d);
        for (double scale : {0., 1., 1e6}) {
            const auto m = square(scale, d, 0, scale);
            expect("diagonal", m.is_diagonal(), within, d, scale);
            expect("symmetric", m.is_symmetric(), within, d, scale);
            expect("antisymmetric", m.is_antisymmetric(), within, d, scale);
            expect("antidiagonal", square(d, scale, scale, 0).is_antidiagonal(), within, d, scale);
            expect("upper", square(scale, 1, d, scale).is_triangular(), within, d, scale);
            expect("lower", square(scale, d, 1, scale).is_triangular(), within, d, scale);
        }
    }

    // The stored difference from one is slightly greater than 1e-10.
    const double above = 1 + 1e-10;
    const auto shifted = square(above, 0, 0, 1);
    expect("identity at one", shifted.is_identity(), false);
    expect("binary at one", shifted.is_binary(), false);
    expect("row sum at one", shifted.is_stochastic(), false);
    expect("pair at one", square(1e6, 1, above, 1e6).is_symmetric(), false);
    expect("opposites at one", square(0, -1, above, 0).is_antisymmetric(), false);
    expect("pair at a million", square(0, 1e6, 1e6 + 1e-10, 0).is_symmetric(), false);
    auto many = NumericMatrix::new_(3, 3, 1e-10);
    for (int i = 0; i < 3; ++i) many.set(i, i, 1);
    expect("independent errors", many.is_identity(), true);
    expect("free diagonal", square(0.3, -1, 1, 0).is_antisymmetric(), true);
    expect("negative weight", square(-0.3, 1.3, 0.5, 0.5).is_stochastic(), true);
    // Recorded on TradingView: a first weight within 1e-10 of zero is dropped,
    // so 1 - x alone has to be within 1e-10 of one.
    for (const auto [x, expected] : {std::pair{-9e-11, true}, {-1e-10, false}, {-1.1e-10, true}})
        expect("small weight", square(x, 1.0 - x, 0.5, 0.5).is_stochastic(), expected, x);
}

// Every answer is recorded on TradingView. Missing and infinite weights add
// nothing, a running sum within 1e-10 of zero is set to zero, and each row must
// come to within 1e-10 of one. A weight below zero counts like any other.
void weights() {
    constexpr double na = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    struct Case { const char* name; bool expected; std::vector<std::vector<double>> rows; };
    const Case cases[] = {
        {"missing, one", true, {{na, 1}}},
        {"missing, short", false, {{na, 0.7}}},
        {"missing alone", false, {{na}}},
        {"two missing", true, {{na, na, 1}}},
        {"missing, then one in parts", true, {{na, 0.3, 0.7}}},
        {"infinite, one", true, {{inf, 1}}},
        {"infinite, short", false, {{inf, 0.7}}},
        {"infinite alone", false, {{inf}}},
        {"negative infinite", true, {{-inf, 1}}},
        {"both infinite", true, {{inf, -inf, 1}}},
        {"at the limit", true, {{1e-10, 1}}},
        {"three below the limit", true, {{9e-11, 9e-11, 9e-11, 1}}},
        {"three above the limit", false, {{1.1e-10, 1.1e-10, 1.1e-10, 1}}},
        {"three negative below", true, {{-9e-11, -9e-11, -9e-11, 1}}},
        {"dropped before the one", false, {{-1e-10, 1 + 1e-10}}},
        {"ten dropped", false, {{9e-11, 9e-11, 9e-11, 9e-11, 9e-11, 9e-11, 9e-11, 9e-11, 9e-11, 9e-11,
                                 1 - 9e-10}}},
        {"two parts", true, {{0.3, 0.7}}},
        {"two parts, short", false, {{0.3, 0.6}}},
        {"below zero", true, {{2, -1}}},
        {"one", true, {{1}}},
        {"zero, one", true, {{0, 1}}},
        {"missing between", true, {{0.5, na, 0.5}}},
        {"two rows", true, {{0.5, 0.5}, {0.3, 0.7}}},
        {"columns alone", false, {{0.5, 0.3}, {0.5, 0.7}}},
    };
    for (const auto& row : cases) {
        const int columns = static_cast<int>(row.rows.front().size());
        auto m = NumericMatrix::new_(static_cast<int>(row.rows.size()), columns);
        for (int r = 0; r < m.rows(); ++r)
            for (int c = 0; c < columns; ++c) m.set(r, c, row.rows[r][c]);
        expect(row.name, m.is_stochastic(), row.expected);
    }
}

// Boundary cases of the row sum: each row [[p, q], [1, 0]], one digit of is_stochastic.
void boundary_rows() {
    struct Row { const char* name; double p, q; bool expected; };
    const Row rows[] = {
        // s: the sum tolerance alone.
        {"s1", 1 + 7e-11, 0, true},
        {"s2", 1 + 9.5e-11, 0, true},
        {"s3", 1 + 1.05e-10, 0, false},
        {"s4", 1 - 9.5e-11, 0, true},
        {"s5", 1 - 1.05e-10, 0, false},
        // z: after a larger p a small q counts, so each row ends inside 1e-10 of one.
        {"z1", 1 - 1.05e-10, 1e-11, true},
        {"z2", 1 - 1.1e-10, 2e-11, true},
        {"z3", 1 - 1.15e-10, 3e-11, true},
        {"z4", 1 - 1.2e-10, 4e-11, true},
        {"z5", 1 - 1.25e-10, 5e-11, true},
        {"z6", 1 - 1.45e-10, 9e-11, true},
        // k: a q just above one half, then a row just above one.
        {"k1", 0.5, 0.5 + 5e-11, true},
        {"k2", 1 + 6e-11, 6e-11, false},
        // c: halves, a q past the tolerance, a row above one, a negative q.
        {"c1", 0.5, 0.5 + 5e-11, true},
        {"c2", 0.5, 0.5 + 2e-10, false},
        {"c3", 1 + 6e-11, 6e-11, false},
        {"c4", 1.5, -0.5, true},
    };
    for (const auto& row : rows)
        expect(row.name, square(row.p, row.q, 1, 0).is_stochastic(), row.expected, row.q);
}

void distant_pairs() {
    auto m = NumericMatrix::new_(67, 67);
    for (int i = 0; i < 67; ++i) m.set(i, 66 - i, 1);
    expect("distant mirrors", m.is_symmetric(), true);
    expect("permutation rows", m.is_stochastic(), true);
    m.set(66, 0, -1);
    expect("distant mismatch", m.is_symmetric(), false);
    expect("last row", m.is_stochastic(), false);
    for (int i = 34; i < 66; ++i) m.set(i, 66 - i, -1);
    expect("distant opposites", m.is_antisymmetric(), true);
}

void nonfinite() {
    for (double v : {std::numeric_limits<double>::quiet_NaN(),
                     std::numeric_limits<double>::infinity()}) {
        const auto diagonal = square(v, 0, 0, 1);
        expect("identity required", diagonal.is_identity(), false, v);
        expect("binary required", diagonal.is_binary(), false, v);
        expect("zero required", square(0, v, 0, 0).is_zero(), false, v);
        expect("diagonal free", diagonal.is_diagonal(), true, v);
        expect("symmetric free", diagonal.is_symmetric(), true, v);
        expect("antisymmetric free", diagonal.is_antisymmetric(), true, v);
        expect("triangular free", diagonal.is_triangular(), true, v);
        expect("antidiagonal required", square(v, 1, 1, 0).is_antidiagonal(), false, v);
        const auto off = square(0, v, 1, 0);
        expect("antidiagonal free", off.is_antidiagonal(), true, v);
        expect("diagonal required", square(0, v, 0, 0).is_diagonal(), false, v);
        expect("symmetric required", square(0, v, v, 0).is_symmetric(), false, v);
        expect("antisymmetric required", square(0, v, -v, 0).is_antisymmetric(), false, v);
        expect("both triangles occupied", off.is_triangular(), false, v);
        expect("one triangle free", square(0, v, 0, 0).is_triangular(), true, v);
        expect("weight left out", square(v, 1, 0.5, 0.5).is_stochastic(), true, v);
        expect("half a row left", square(v, 0.5, 0.5, 0.5).is_stochastic(), false, v);
    }
}

void shapes() {
    struct Row {
        const char* name;
        bool (NumericMatrix::*check)() const;
        bool rectangular, empty, singleton;
    };
    const Row rows[] = {
        {"identity", &NumericMatrix::is_identity, false, true, false},
        {"diagonal", &NumericMatrix::is_diagonal, true, true, true},
        {"antidiagonal", &NumericMatrix::is_antidiagonal, false, true, true},
        {"symmetric", &NumericMatrix::is_symmetric, false, true, true},
        {"antisymmetric", &NumericMatrix::is_antisymmetric, false, true, true},
        {"triangular", &NumericMatrix::is_triangular, true, true, true},
        {"stochastic", &NumericMatrix::is_stochastic, false, true, false},
        {"binary", &NumericMatrix::is_binary, true, true, true},
        {"zero", &NumericMatrix::is_zero, true, true, true},
    };
    const auto rect = NumericMatrix::new_(2, 3);
    const auto empty = NumericMatrix::new_(0, 0);
    const auto one = NumericMatrix::new_(1, 1);
    for (const auto& row : rows) {
        expect(row.name, (rect.*row.check)(), row.rectangular, 0, 3);
        expect(row.name, (empty.*row.check)(), row.empty, 0, 0);
        expect(row.name, (one.*row.check)(), row.singleton, 0, 1);
    }
}
} // namespace

int main() {
    for (int capacity : {5000, 0}) {
        pineforge::ScriptCachePolicy policy;
        policy.matrix_cells = capacity;
        pineforge::ScriptCacheScope scope(policy);
        boundaries();
        weights();
        boundary_rows();
        distant_pairs();
        nonfinite();
        shapes();
    }
}

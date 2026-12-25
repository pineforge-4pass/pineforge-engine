// SPDX-License-Identifier: Apache-2.0
// Under a script's bound a matrix holds at most 100,000 cells. The call that would
// make it larger stops, takes no memory for that matrix and leaves the old one alone.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/list_limits.hpp>
#include <pineforge/generic_matrix.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>

namespace {
using namespace pineforge;
namespace heap = global_allocation;
using Numbers = NumericMatrix;
using Texts = GenericMatrix<std::string>;

constexpr int kEnd = 100000;
// Room for the stop itself: its text, its code and their arguments.
constexpr std::size_t kStopBytes = 10000;
// Recorded on TradingView, 22 December 2026 (its error RE10089).
const std::string kStop = R"(pine_runtime_limit {"limit":"matrix_elements","max":100000} )"
                          "Matrix is too large. Maximum size of the matrix is 100000 elements.";

int failures = 0;

template<class... Parts>
void check(bool ok, const std::string& name, const Parts&... parts) {
    if (ok) return;
    ++failures;
    std::ostringstream found;
    (found << ... << parts);
    std::cerr << "FAIL " << name << ": " << found.str() << '\n';
}

// The code, the arguments and the text of a stop.
std::string text_of(const std::exception& error) {
    const auto failure = classify_run_failure(error);
    return std::string(run_failure_code_name(failure.code)) + ' '
        + (failure.args ? *failure.args : "{}") + ' ' + error.what();
}

// `make` gives a matrix of exactly 100,000 cells with these two corners.
template<class Make, class Value>
void works(const std::string& name, Make make, const Value& first, const Value& last) {
    try {
        const auto m = make();
        const int rows = m.rows(), columns = m.columns();
        check(rows * columns == kEnd, name, rows, " x ", columns, " cells, expected ", kEnd);
        const auto a = m.get(0, 0), b = m.get(rows - 1, columns - 1);
        check(a == first && b == last, name, "corners ", a, ' ', b, ", expected ", first, ' ', last);
    } catch (const std::exception& error) {
        check(false, name, "100,000 cells were refused: ", error.what());
    }
}

// `make` gives a matrix and `grow` is the call that would pass the end.
template<class Make, class Grow>
void stops(const std::string& name, Make make, Grow grow) {
    ScriptCacheScope scope{ScriptCachePolicy{}};
    heap::live_bytes = heap::peak_bytes = 0;
    heap::recording = true;
    {
        auto m = make();
        const int rows = m.rows(), columns = m.columns();
        const auto first = m.get(0, 0), last = m.get(rows - 1, columns - 1);
        // Number cells are counted by the scope, text cells by both.
        const auto cells_before = scope.peak_charged_bytes();
        const auto heap_before = heap::peak_bytes;
        auto heap_after = heap_before;
        std::string found = "the call went on";
        try {
            grow(m);
        } catch (const std::exception& error) {
            heap_after = heap::peak_bytes;
            found = text_of(error);
        }
        check(found == kStop, name, "expected ", kStop, ", got ", found);
        check(heap_after <= heap_before + kStopBytes, name, "highest heap use rose from ",
              heap_before, " to ", heap_after, " bytes");
        check(scope.peak_charged_bytes() == cells_before, name, "highest use for cells rose from ",
              cells_before, " to ", scope.peak_charged_bytes(), " bytes");
        check(m.rows() == rows && m.columns() == columns && m.get(0, 0) == first
                  && m.get(rows - 1, columns - 1) == last,
              name, "the matrix changed to ", m.rows(), " x ", m.columns());
    }
    heap::recording = false;
}

// TradingView's own stops are recorded for these three calls.
template<class Matrix, class Value>
void recorded(const std::string& type, const Value& a, const Value& b) {
    works("new, " + type, [&] { return Matrix::new_(1, kEnd, a); }, a, a);
    stops("new, " + type, [&] { return Matrix::new_(1, kEnd, a); },
          [&](Matrix&) { (void)Matrix::new_(1, kEnd + 1, a); });

    works("add_row, " + type, [&] {
        auto m = Matrix::new_(kEnd - 1, 1, a);
        m.add_row(kEnd - 1, {b});
        return m;
    }, a, b);
    stops("add_row, " + type, [&] { return Matrix::new_(kEnd, 1, a); },
          [&](Matrix& m) { m.add_row(kEnd, {b}); });

    works("add_col, " + type, [&] {
        auto m = Matrix::new_(1, kEnd - 1, a);
        m.add_col(kEnd - 1, {b});
        return m;
    }, a, b);
    stops("add_col, " + type, [&] { return Matrix::new_(1, kEnd, a); },
          [&](Matrix& m) { m.add_col(kEnd, {b}); });
}

// And for this one: pinv multiplies a matrix that isn't square by its transpose first.
// With 317 rows that product would have 100,489 cells.
void recorded_pinv() {
    const auto inverse = Numbers::new_(316, 2, 7).pinv();
    check(inverse.rows() == 2 && inverse.columns() == 316, "pinv, 316 rows",
          inverse.rows(), " x ", inverse.columns(), ", expected 2 x 316");
    stops("pinv, 317 rows", [] { return Numbers::new_(317, 2, 7); },
          [](Numbers& m) { (void)m.pinv(); });
}

// No recording near the end exists for the calls below. They take the same end.
template<class Matrix, class Value>
void derived(const std::string& type, const Value& a, const Value& b) {
    constexpr int half = kEnd / 2;
    const auto columns = Matrix::new_(1, half + 1, b), rows = Matrix::new_(half + 1, 1, b);
    works("derived: concat of columns, " + type, [&] {
        return Matrix::new_(1, half, a).concat(Matrix::new_(1, half, b), true);
    }, a, b);
    stops("derived: concat of columns, " + type, [&] { return Matrix::new_(1, half, a); },
          [&](Matrix& m) { (void)m.concat(columns, true); });
    works("derived: concat of rows, " + type, [&] {
        return Matrix::new_(half, 1, a).concat(Matrix::new_(half, 1, b), false);
    }, a, b);
    stops("derived: concat of rows, " + type, [&] { return Matrix::new_(half, 1, a); },
          [&](Matrix& m) { (void)m.concat(rows, false); });
    works("derived: copy, " + type, [&] { return Matrix::new_(kEnd, 1, a).copy(); }, a, a);

    // Without cells one side may be longer than the end.
    const auto flat = Matrix::new_(0, 2 * kEnd, a), thin = Matrix::new_(2 * kEnd, 0, a);
    check(flat.rows() == 0 && flat.columns() == 2 * kEnd && thin.rows() == 2 * kEnd
              && thin.columns() == 0,
          "derived: no cells, " + type, "a side was cut");
}

void derived_numbers() {
    const auto tall = Numbers::new_(9091, 1, 2), wide = Numbers::new_(1, 9091, 2);
    works("derived: kron, numbers", [] {
        return Numbers::new_(100, 100, 3).kron(Numbers::new_(10, 1, 2));
    }, 6.0, 6.0);
    // 11 times 9,091 is 100,001.
    stops("derived: kron, numbers", [] { return Numbers::new_(11, 1, 3); },
          [&](Numbers& m) { (void)m.kron(tall); });
    works("derived: mult, numbers", [] {
        return Numbers::new_(10, 1, 3).mult(Numbers::new_(1, 10000, 2));
    }, 6.0, 6.0);
    stops("derived: mult, numbers", [] { return Numbers::new_(11, 1, 3); },
          [&](Numbers& m) { (void)m.mult(wide); });
    // The product of a matrix with two rows and its transpose has four cells.
    const auto inverse = Numbers::new_(2, kEnd / 2, 7).pinv();
    check(inverse.rows() == kEnd / 2 && inverse.columns() == 2, "derived: pinv, two rows",
          inverse.rows(), " x ", inverse.columns(), ", expected ", kEnd / 2, " x 2");
    // Only a C++ host can hold a larger matrix, through the borrowed image.
    stops("derived: copy, numbers", [] {
        auto m = Numbers::new_(1, 1, 7);
        m.data().setConstant(1, kEnd + 1, 7);
        return m;
    }, [](Numbers& m) { (void)m.copy(); });
}

// 316 x 316 is 99,856 cells, the largest square. Every value here comes from
// a formula, and doubles hold each step of it exactly.
void square() {
    constexpr int n = 316;
    auto a = Numbers::new_(n, n), b = Numbers::new_(n, n), low = Numbers::new_(n, n);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            a.set(i, j, i + 2 * j);
            b.set(i, j, 3 * i + j);
            low.set(i, j, std::min(i, j) + 1);
        }
    const auto product = a.mult(b), inverse = low.inv(), turned = a.transpose();
    check(product.rows() == n && product.columns() == n && inverse.rows() == n
              && inverse.columns() == n && turned.rows() == n && turned.columns() == n,
          "316 x 316", "a result has another shape");
    // The sums of k and of k * k for k below n.
    const double sum = n * (n - 1) / 2, squares = n * (n - 1) * (2 * n - 1) / 6;
    for (int i = 0; i < n && !failures; ++i)
        for (int j = 0; j < n && !failures; ++j) {
            const double cell = 3.0 * i * sum + 1.0 * n * i * j + 6 * squares + 2.0 * j * sum;
            check(product.get(i, j) == cell, "product", i, ' ', j, ": ", product.get(i, j),
                  ", expected ", cell);
            // The inverse of min(i, j) + 1 has 2 on the diagonal, 1 at its
            // end, and -1 beside it.
            const double part = i == j ? (i == n - 1 ? 1 : 2) : std::abs(i - j) == 1 ? -1 : 0;
            check(inverse.get(i, j) == part, "inverse", i, ' ', j, ": ", inverse.get(i, j),
                  ", expected ", part);
            check(turned.get(i, j) == j + 2 * i, "transpose", i, ' ', j, ": ", turned.get(i, j),
                  ", expected ", j + 2 * i);
        }
}

// Without a bound a matrix ends where its cells pass the 2^63 - 1 bytes that one file can
// hold, and a side where an int ends. Both stop with the same code as a bound does.
void none() {
    detail::ListLimits limits;
    limits.matrix.chosen = 0;
    const detail::ListLimitsScope in_force(limits);
    const auto ends_at = [](const std::string& name, const std::string& most, auto call) {
        std::string found = "the call went on";
        try {
            call();
        } catch (const std::exception& error) {
            found = text_of(error);
        }
        const auto expected = R"(pine_runtime_limit {"limit":"matrix_elements","max":)" + most
            + "} Matrix is too large. Maximum size of the matrix is " + most + " elements.";
        check(found == expected, name, "expected ", expected, ", got ", found);
    };
    const int widest = std::numeric_limits<int>::max();
    // A number takes 8 bytes: (2^63 - 1) / 8.
    ends_at("no bound: new, numbers", "1152921504606846975",
            [&] { (void)Numbers::new_(widest, widest); });
    // Two sides of 2^31 - 1 rows each, and no cell.
    const auto tall = Texts::new_(widest, 0, "");
    ends_at("no bound: concat of rows, texts", "2147483647",
            [&] { (void)tall.concat(tall, false); });
}
} // namespace

int main(int argc, char** argv) try {
    const std::string part = argc == 2 ? argv[1] : "";
    detail::ListLimits limits;
    limits.matrix.chosen = kEnd;
    const detail::ListLimitsScope in_force(limits);
    if (part == "recorded") {
        recorded<Numbers>("numbers", 7.0, 8.0);
        recorded<Texts>("texts", std::string("seven"), std::string("eight"));
        recorded_pinv();
    } else if (part == "derived") {
        derived<Numbers>("numbers", 7.0, 8.0);
        derived<Texts>("texts", std::string("seven"), std::string("eight"));
        derived_numbers();
    } else if (part == "square") {
        square();
    } else if (part == "none") {
        none();
    } else {
        std::cerr << "NOT COMPARED: name recorded, derived, square or none\n";
        return 2;
    }
    return failures ? 1 : 0;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}

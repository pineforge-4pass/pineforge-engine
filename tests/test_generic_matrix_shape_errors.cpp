#include <pineforge/generic_matrix.hpp>
#include <pineforge/run_failure.hpp>

#include <cstdio>
#include <exception>
#include <vector>

namespace {
using pineforge::GenericMatrix;

template <class Call>
bool matrix_error(Call call, const char* args) {
    try {
        call();
    } catch (const std::exception& error) {
        const auto failure = pineforge::classify_run_failure(error);
        return failure.code == pineforge::RunFailureCode::pine_matrix_error
            && failure.args && *failure.args == args;
    }
    return false;
}

// Recorded on TradingView (matrix reading).
bool reshape_preserves_area(int rows, int cols) {
    auto matrix = GenericMatrix<int>::new_(2, 2, 0);
    const std::vector<int> values{11, 22, 33, 44};
    for (int i = 0; i < 4; ++i) matrix.set(i / 2, i % 2, values[i]);
    matrix.reshape(1, 4);
    if (matrix.rows() != 1 || matrix.columns() != 4 || matrix.row(0) != values)
        return false;
    return matrix_error([&] { matrix.reshape(rows, cols); },
                        R"({"function":"matrix.reshape","reason":"element_count_mismatch"})")
        && matrix.rows() == 1 && matrix.columns() == 4 && matrix.row(0) == values;
}

// Recorded on TradingView (matrix reading).
template <class T>
bool first_row_respects_width(const std::vector<T>& values) {
    auto matrix = GenericMatrix<T>::new_(0, 3);
    const bool rejected = matrix_error([&] { matrix.add_row(0, {values[0], values[1]}); },
        R"({"function":"matrix.add_row","reason":"values_size_mismatch"})");
    if (!rejected || matrix.rows() != 0 || matrix.columns() != 3) return false;
    matrix.add_row(0, values);
    return matrix.rows() == 1 && matrix.columns() == 3 && matrix.row(0) == values;
}
} // namespace

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* operation) {
        if (!ok) {
            std::fprintf(stderr, "FAIL %s\n", operation);
            ++failures;
        }
    };
    check(reshape_preserves_area(1, 3), "reshape to fewer cells");
    check(reshape_preserves_area(2, 3), "reshape to more cells");
    check(first_row_respects_width<int>({11, 22, 33}), "first int row");
    check(first_row_respects_width<bool>({true, false, true}), "first bool row");
    return failures == 0 ? 0 : 1;
}

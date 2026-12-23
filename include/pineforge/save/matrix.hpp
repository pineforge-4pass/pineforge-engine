#pragma once
// For the engine's own use: these names can change with any version.
//
// Matrices. A matrix is saved by its shape and its cells, row by row. Whether the
// cells lie in memory or in a work file is not saved.
#include <pineforge/generic_matrix.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/save/value.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

namespace pineforge::save {

template<class Matrix, class T>
struct MatrixKind {
    using Handle = HandleKind<Matrix>;

    static void write(Writer& out, const Matrix& matrix) {
        if (!Handle::write_name(out, matrix)) return;
        const int rows = matrix.rows(), columns = matrix.columns();
        out.number(rows);
        out.number(columns);
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                const T cell = matrix.get(row, column);
                save::write(out, cell);
            }
        }
    }
    static void read(Reader& in, Matrix& matrix) {
        if (Handle::read_name(in, matrix)) return;
        const int rows = in.number<int>(), columns = in.number<int>();
        if (rows < 0 || columns < 0 ||
            (columns && static_cast<std::size_t>(rows) > in.left() / static_cast<std::size_t>(columns)))
            throw Refused("the saved state names more cells of a matrix than it holds");
        matrix = Matrix::new_(rows, columns, blank<T>());
        Handle::share(in, matrix);
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                T cell = blank<T>();
                save::read(in, cell);
                matrix.set(row, column, cell);
            }
        }
    }
};
template<>
struct Kind<NumericMatrix> : MatrixKind<NumericMatrix, double> {};
template<class T>
struct Kind<GenericMatrix<T>> : MatrixKind<GenericMatrix<T>, T> {};

// A script with a matrix of its own types adds the line for it.
PF_SAVED(NumericMatrix, storage_);
PF_SAVED(GenericMatrix<double>, storage_);
PF_SAVED(GenericMatrix<int>, storage_);
PF_SAVED(GenericMatrix<std::int64_t>, storage_);
PF_SAVED(GenericMatrix<bool>, storage_);
PF_SAVED(GenericMatrix<std::string>, storage_);

PF_NEVER_SAVED(NumericMatrix::Snapshot, "what a calculation goes back to; no save comes in between");
PF_NEVER_SAVED(GenericMatrix<int>::Snapshot, "what a calculation goes back to; no save comes in between");
PF_NEVER_SAVED(detail::MatrixRows<int>, "where a matrix lies; its cells bring it back");
PF_NEVER_SAVED(detail::MatrixRows<int>::PinnedRow, "a row that is lent out, filled again when it is asked for");
PF_NEVER_SAVED(detail::MatrixText, "where the texts of a matrix lie; its cells bring them back");
PF_NEVER_SAVED(detail::MatrixText::Span, "where a text of a matrix lies; its cells bring it back");
using CellsInMemory = detail::MatrixBuffer<int, false>;
using CellsInAStore = detail::MatrixBuffer<int, true>;
PF_NEVER_SAVED(CellsInMemory, "where a matrix lies; its cells bring it back");
PF_NEVER_SAVED(CellsInAStore, "where a matrix lies; its cells bring it back");
PF_NEVER_SAVED(detail::MatrixIterator<int>, "a place in a loop, gone with the loop");
PF_NEVER_SAVED(detail::MatrixIterator<int>::Ref, "a place in a loop, gone with the loop");

} // namespace pineforge::save

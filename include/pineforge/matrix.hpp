#pragma once
#include <Eigen/Dense>
#include <functional>
#include <memory>
#include <vector>
#include <stdexcept>
#include <utility>

namespace pineforge {

class NumericMatrix {
    struct Storage;

    static constexpr const char* kNaIdError =
        "matrix operation on na ID";
    static constexpr const char* kInvalidSnapshotError =
        "matrix restore from invalid snapshot";

    std::shared_ptr<Storage> storage_;

    NumericMatrix(Eigen::MatrixXd data, const Storage& source);
    explicit NumericMatrix(std::shared_ptr<Storage> storage)
        : storage_(std::move(storage)) {}

    [[nodiscard]] Storage& require_storage();
    [[nodiscard]] const Storage& require_storage() const;

public:
    // A NumericMatrix is a reference handle (a source language's matrix ID):
    // ordinary C++ copies and assignments alias one backing store, and
    // copy() is the operation that allocates an independent handle.
    NumericMatrix() noexcept = default;
    NumericMatrix(const NumericMatrix&) noexcept = default;
    NumericMatrix& operator=(const NumericMatrix&) noexcept = default;

    // Treat C++ moves like handle assignment as well. A compiler-generated
    // move must not turn the source handle into na.
    NumericMatrix(NumericMatrix&& other) noexcept : storage_(other.storage_) {}
    NumericMatrix& operator=(NumericMatrix&& other) noexcept {
        if (this != &other) storage_ = other.storage_;
        return *this;
    }

    // Opaque generated-checkpoint hook. The snapshot owns a detached value
    // copy of the matrix contents and retains the original ID. restore()
    // mutates that ID in place before reattaching the receiving handle, so all
    // aliases observe rollback even if the receiver was rebound or set to na.
    class Snapshot {
        std::shared_ptr<Storage> identity_;
        std::shared_ptr<const Storage> state_;

        Snapshot(std::shared_ptr<Storage> identity,
                 std::shared_ptr<const Storage> state)
            : identity_(std::move(identity)), state_(std::move(state)) {}

        friend class NumericMatrix;

    public:
        Snapshot(const Snapshot&) = default;
        Snapshot& operator=(const Snapshot&) = default;
        Snapshot(Snapshot&&) = default;
        Snapshot& operator=(Snapshot&&) = default;
        std::size_t resident_cells() const noexcept;
        bool shares_image(const Snapshot& other) const noexcept { return state_ == other.state_; }
    };

    // Construction
    static NumericMatrix new_(int rows, int cols, double init_val = 0.0);

    // Access
    double get(int row, int col) const;
    void set(int row, int col, double val);
    void fill(double val);
    std::vector<double> row(int idx) const;
    std::vector<double> col(int idx) const;
    std::size_t resident_cells() const;
    template<class Emit>
    void visit_row(int idx, Emit&& emit) const {
        const int count = columns();
        for (int c = 0; c < count; ++c) emit(c, get(idx, c));
    }
    template<class Emit>
    void visit_col(int idx, Emit&& emit) const {
        const int count = rows();
        for (int r = 0; r < count; ++r) emit(r, get(r, idx));
    }

    // Row/Col ops
    int rows() const;
    int columns() const;
    void add_row(int idx, const std::vector<double>& values);
    void add_col(int idx, const std::vector<double>& values);
    void remove_row(int idx);
    void remove_col(int idx);

    // Swap
    void swap_rows(int i, int j);
    void swap_columns(int i, int j);

    // Transform
    NumericMatrix copy() const;
    NumericMatrix submatrix(int from_row, int to_row, int from_col, int to_col) const;
    void reshape(int rows, int cols);
    void reverse();
    NumericMatrix transpose() const;
    void sort(int column, bool ascending = true);
    NumericMatrix concat(const NumericMatrix& other, bool horizontal) const;

    // Aggregation
    double avg() const;
    double min() const;
    double max() const;
    double mode() const;
    double sum() const;

    // Arithmetic
    NumericMatrix sum(const NumericMatrix& other) const;
    NumericMatrix diff(const NumericMatrix& other) const;
    NumericMatrix mult(const NumericMatrix& other) const;
    NumericMatrix pow(int n) const;

    // Linear algebra
    double det() const;
    NumericMatrix inv() const;
    NumericMatrix pinv() const;
    int rank() const;
    double trace() const;
    std::vector<double> eigenvalues() const;
    void visit_eigenvalues(const std::function<void(double)>& emit) const;
    NumericMatrix eigenvectors() const;

    // Kronecker
    NumericMatrix kron(const NumericMatrix& other) const;

    // Count
    int elements_count() const;

    // Handle state. A default-constructed value represents ``na``; new_()
    // returns a valid handle even when its dimensions are 0x0.
    [[nodiscard]] bool is_na() const noexcept { return !storage_; }

    [[nodiscard]] Snapshot snapshot() const;
    void restore(const Snapshot& snapshot);

    // Properties
    bool is_square() const;
    bool is_identity() const;
    bool is_diagonal() const;
    bool is_antidiagonal() const;
    bool is_symmetric() const;
    bool is_antisymmetric() const;
    bool is_triangular() const;
    bool is_stochastic() const;
    bool is_binary() const;
    bool is_zero() const;

    // Legacy contiguous borrow. The MatrixXd object belongs to the matrix
    // identity, including across restore; there is no explicit release.
    // Prefer get/set or visitors for paged values.
    const Eigen::MatrixXd& data() const;
    Eigen::MatrixXd& data();
};

inline bool is_na(const NumericMatrix& matrix) noexcept {
    return matrix.is_na();
}

// Deprecated spelling, kept as an exact alias so generated code and the
// source adapter compile unchanged (the source-runtime extraction, the same treatment
// session_time.hpp / str_utils.hpp received in lane L11). New code names
// NumericMatrix.
using PineMatrix = NumericMatrix;

} // namespace pineforge

#include <pineforge/cache_policy.hpp>
#include <pineforge/drawing.hpp>
#include <pineforge/generic_matrix.hpp>
#include <pineforge/map.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/script_string.hpp>

#include <memory>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string long_field() {
    std::string text(90017, 'a');
    text.replace(12, 5, "\0\xf0\x9f\x8c\xb2", 5);
    text.back() = 'z';
    return text;
}

// 499, 505, 511: the caller owns the reconstructed result. Every borrowed
// piece, including one cut inside a multi-byte character, is checked here.
struct TextSink {
    std::size_t limit;
    std::string bytes;
    void operator()(std::string_view piece) {
        // Memory rule: the transfer window counts encoded bytes.
        require(piece.size() <= limit, "oversized text window");
        bytes.append(piece.data(), piece.size());
    }
};

void string_result() {
    auto holder = detail::map_current_store();
    const ScriptString text(*holder->store, long_field());
    const auto run = [&](std::size_t limit) {
        ScriptCachePolicy policy;
        policy.string_chars = limit;
        ScriptCacheScope scope(policy);
        TextSink output{limit, {}};
        text.visit_bytes(output);
        // 499: charge only the byte window, never the whole result.
        require(scope.peak_bytes() <= limit, "string window charge");
        return output.bytes;
    };
    const auto small = run(13);
    // D4: compare both windows with the existing owning conversion.
    require(small == run(100000) && small == text.to_std_string(), "string bytes");
}

void map_field() {
    auto map = PineMap<int, std::string>::new_();
    map.put(1, long_field());
    const auto run = [&](std::size_t limit) {
        ScriptCachePolicy policy;
        policy.string_chars = limit;
        ScriptCacheScope scope(policy);
        TextSink output{limit, {}};
        // 505: lookup of a present field must visit its complete payload.
        require(map.visit_value(1, output), "missing map field");
        // 505: absent keys do not deliver a value.
        require(!map.visit_value(2, output), "unexpected map field");
        // Memory rule: encoded bytes count against the resident budget.
        require(scope.peak_bytes() <= limit, "map field charge");
        return output.bytes;
    };
    const auto small = run(17);
    // D4: the owning getter is the field oracle.
    require(small == run(100000) && small == map.get(1), "map field bytes");
}

void heap_values_result() {
    auto map = PineMap<int, std::shared_ptr<int>>::new_();
    for (int i = 0; i < 120; ++i) map.put(i, std::make_shared<int>(i));
    map.remove(12);
    map.put(134, std::make_shared<int>(134));
    const auto run = [&](std::size_t bytes) {
        ScriptCachePolicy policy;
        policy.resident_bytes = bytes;
        ScriptCacheScope scope(policy);
        std::vector<int> result;
        map.visit_values([&](std::size_t index, const std::shared_ptr<int>& value) {
            // 509: no second owner, and holes must not disturb insertion order.
            require(value.use_count() == 1 && index == result.size(), "heap value copy");
            result.push_back(*value);
        });
        return result;
    };
    const auto small = run(1);
    // 509: check all handles in order, including the reused slot.
    require(small == run(1 << 20), "heap value order");
    const auto owned = map.values();
    // D4: preserve the owning vector as an independent reference.
    require(owned.size() == small.size(), "heap value count");
    for (std::size_t i = 0; i < owned.size(); ++i) {
        // 509: each value agrees with the owning sequence.
        require(*owned[i] == small[i], "heap value");
    }
}

void sequence_result() {
    auto map = PineMap<int, std::string>::new_();
    for (int i = 0; i < 80; ++i) map.put(i, std::to_string(i));
    map.put(3, long_field());
    map.put(5, "");
    const auto image = map.values();
    map.clear();
    const auto run = [&](std::size_t limit) {
        ScriptCachePolicy policy;
        policy.string_chars = limit;
        ScriptCacheScope scope(policy);
        std::vector<std::string> result;
        image.visit([&](std::size_t index, std::string_view piece) {
            // 511: deliver one bounded piece of one snapshot element at a time.
            require(piece.size() <= limit, "snapshot field window");
            if (index == result.size()) result.emplace_back();
            result.at(index).append(piece.data(), piece.size());
        });
        return result;
    };
    const auto small = run(19);
    // D4: the snapshot, including an empty field, survives clear().
    require(small == run(100000) && small == static_cast<std::vector<std::string>>(image),
            "snapshot values");
}
template<class Work>
void compare_windows(const char* name, Work work) {
    const auto run = [&](std::size_t limit) {
        ScriptCachePolicy policy;
        policy.matrix_cells = limit;
        policy.matrix_rows = limit;
        policy.array_elements = limit;
        policy.string_chars = limit;
        policy.resident_bytes = limit * sizeof(double);
        ScriptCacheScope scope(policy);
        auto result = work(policy);
        // Memory rule: all live images and transfers share the byte allowance.
        require(scope.peak_bytes() <= policy.resident_bytes, name);
        // Memory rule: the final owner releases its reservation.
        require(scope.resident_bytes() == 0, name);
        return result;
    };
    // D6: every observable result must agree, including the shape.
    require(run(7) == run(100000), name);
}

template<class Matrix>
auto image(const Matrix& m, const ScriptCachePolicy& policy) {
    // Memory rule: measure the stored cells, not the size of the host's copy.
    require(m.resident_cells() <= policy.matrix_cells, "resident matrix cells");
    using Row = decltype(m.row(0));
    std::vector<Row> rows;
    for (int i = 0; i < m.rows(); ++i) rows.push_back(m.row(i));
    return std::make_pair(m.columns(), rows);
}

GenericMatrix<int> numbered() {
    auto m = GenericMatrix<int>::new_(8, 5);
    for (int i = 0; i < m.rows(); ++i)
        for (int j = 0; j < m.columns(); ++j) m.set(i, j, i * 5 + j);
    return m;
}

void generic_matrices() {
    compare_windows("empty_rows", [](const auto& policy) {
        auto m = GenericMatrix<int>::new_(500, 0);
        m.add_row(0, {});
        auto joined = m.concat(m, false);
        // 519: even an empty row used to allocate a vector header.
        require(joined.resident_rows() <= policy.matrix_rows, "empty row storage");
        return image(joined, policy);
    });
    compare_windows("text_cells", [](const auto& policy) {
        auto m = GenericMatrix<std::string>::new_(4, 5, long_field());
        const auto saved = m.snapshot();
        m.fill("replaced");
        m.restore(saved);
        m.set(2, 1, "short");
        auto b = GenericMatrix<std::string>::new_(4, 1, "another field");
        b.set(0, 0, long_field());
        auto joined = m.concat(b, true);
        // 520: a cross-store append preserves the full encoded value.
        require(joined.get(0, 5) == long_field(), "matrix text append");
        return image(joined.transpose(), policy);
    });
    compare_windows("insert_column", [](const auto& policy) {
        auto m = GenericMatrix<bool>::new_(8, 2, false);
        m.add_col(1, {false, true, false, true, true, false, true, true});
        return image(m, policy);
    });
    compare_windows("erase_column", [](const auto& policy) {
        auto m = numbered();
        m.remove_col(1);
        return image(m, policy);
    });
    compare_windows("swap_columns", [](const auto& policy) {
        auto m = numbered();
        m.swap_columns(0, 4);
        return image(m, policy);
    });
    compare_windows("generic_slice", [](const auto& policy) {
        return image(numbered().submatrix(1, 7, 1, 4), policy);
    });
    compare_windows("generic_transpose", [](const auto& policy) {
        return image(numbered().transpose(), policy);
    });
    compare_windows("reshape_order", [](const auto& policy) {
        auto m = numbered();
        m.reshape(4, 10);
        // 526: the first row spans the first two original rows in order.
        require(m.get(0, 5) == 5, "generic reshape order");
        return image(m, policy);
    });
    compare_windows("reshape_alias", [](const auto& policy) {
        auto m = GenericMatrix<bool>::new_(4, 8, true);
        auto alias = m;
        m.set(3, 7, false);
        m.reshape(16, 2);
        return image(alias, policy);
    });
    compare_windows("generic_row", [](const auto& policy) {
        auto m = GenericMatrix<std::string>::new_(1, 10, "short");
        m.set(0, 3, long_field());
        std::vector<std::string> row(m.columns());
        m.visit_row(0, [&](std::size_t index, std::string_view part) {
            // 528: a long cell must stay paged during a row read.
            require(part.size() <= policy.string_chars, "matrix row bytes");
            row.at(index).append(part.data(), part.size());
        });
        // D4: the original owning array remains available.
        require(row == m.row(0), "matrix row export");
        return row;
    });
    compare_windows("generic_column", [](const auto&) {
        auto m = GenericMatrix<bool>::new_(100, 1, true);
        m.set(77, 0, false);
        std::vector<bool> column;
        m.visit_col(0, [&](std::size_t i, bool cell) {
            // 529: just one boolean per call, in row order.
            require(i == column.size(), "matrix column index");
            column.push_back(cell);
        });
        // D4: the byte-backed cells must export the same bools.
        require(column == m.col(0), "matrix column export");
        return column;
    });
}
NumericMatrix numeric() {
    auto m = NumericMatrix::new_(12, 5);
    for (int i = 0; i < m.rows(); ++i)
        for (int j = 0; j < m.columns(); ++j) m.set(i, j, j ? i * 5 + j : i % 3);
    return m;
}

void numeric_matrices() {
    compare_windows("numeric_growth", [](const auto& policy) {
        auto m = NumericMatrix::new_(2, 3, 2);
        m.add_row(1, {1, 2, 3});
        m.add_col(2, {4, 5, 6});
        return image(m, policy);
    });
    compare_windows("shared_snapshot", [](const auto& policy) {
        auto m = numeric();
        const auto snap = m.snapshot();
        const auto copy = snap;
        // 531: copies of the same immutable image share its cell storage.
        require(snap.shares_image(copy) && snap.resident_cells() <= policy.matrix_cells,
                "checkpoint copied its plane");
        m.fill(-1);
        m.restore(copy);
        return image(m, policy);
    });
    compare_windows("restore_replacement", [](const auto& policy) {
        auto m = numeric();
        auto alias = m;
        const auto snap = m.snapshot();
        m.remove_row(2);
        m.restore(snap);
        // 532: replacements reach the original ID.
        require(alias.rows() == 12 && alias.get(2, 3) == 13, "restore lost alias");
        return image(alias, policy);
    });
    compare_windows("numeric_row", [](const auto&) {
        auto m = numeric().transpose();
        std::vector<double> row;
        m.visit_row(1, [&](std::size_t i, double value) {
            // 533: one scalar, never an Eigen vector.
            require(i == row.size(), "numeric row order");
            row.push_back(value);
        });
        // D4: compare with the owning result.
        require(row == m.row(1), "numeric row export");
        return row;
    });
    compare_windows("numeric_column", [](const auto&) {
        auto m = numeric();
        std::vector<double> column;
        m.visit_col(2, [&](std::size_t i, double value) {
            // 534: one scalar per callback.
            require(i == column.size(), "numeric column order");
            column.push_back(value);
        });
        // D4: compare with the owning result.
        require(column == m.col(2), "numeric column export");
        return column;
    });
    compare_windows("numeric_copy", [](const auto& policy) {
        auto m = NumericMatrix::new_(2, 3, 19);
        auto copy = m.copy();
        // 535: both fit individually. Their live planes must fit together too.
        require((m.resident_cells() + copy.resident_cells()) * sizeof(double)
                    <= policy.resident_bytes, "shared matrix bytes");
        // Memory rule: a fitting image really occupies the charged window.
        require(m.resident_cells() == 6, "unexpected spill of fitting image");
        m.fill(0);
        // 535: copy() detaches even for a spilled matrix.
        require(copy.get(1, 2) == 19, "numeric copy aliases");
        return image(copy, policy);
    });
    compare_windows("numeric_slice", [](const auto& policy) {
        return image(numeric().submatrix(1, 8, 1, 5), policy);
    });
    compare_windows("numeric_reshape", [](const auto& policy) {
        auto m = numeric();
        m.reshape(6, 10);
        // 537: the input order is row-major even with Eigen's column-major data.
        require(m.get(0, 6) == 6, "numeric reshape order");
        return image(m, policy);
    });
    compare_windows("reverse", [](const auto& policy) {
        auto m = numeric();
        m.reverse();
        // 538: the bottom right value moves to the top left.
        require(m.get(0, 0) == 59, "numeric reverse");
        return image(m, policy);
    });
    compare_windows("numeric_transpose", [](const auto& policy) {
        return image(numeric().transpose(), policy);
    });
    compare_windows("row_permutation", [](const auto& policy) {
        auto m = NumericMatrix::new_(129, 2);
        for (int i = 0; i < m.rows(); ++i) {
            m.set(i, 0, i % 4);
            m.set(i, 1, i);
        }
        m.sort(0);
        return image(m, policy);
    });
    compare_windows("sorted_plane", [](const auto& policy) {
        auto m = numeric();
        m.sort(1, false);
        // 541: compare row identity, not just the sort key.
        require(m.get(0, 4) == 59, "sorted row");
        return image(m, policy);
    });
    compare_windows("numeric_concat", [](const auto& policy) {
        auto a = NumericMatrix::new_(2, 3, 1);
        auto b = NumericMatrix::new_(2, 3, 2);
        return image(a.concat(b, true).concat(b.concat(a, true), false), policy);
    });
    compare_windows("mode", [](const auto&) {
        auto m = numeric();
        m.set(0, 1, -1);
        m.set(0, 2, -2);
        // 543: the first (smallest) of the equally frequent values wins.
        require(m.mode() == 0, "mode tie");
        m.set(0, 1, 2);
        return m.mode();
    });
    compare_windows("difference", [](const auto& policy) {
        return image(numeric().diff(NumericMatrix::new_(12, 5, 0.25)), policy);
    });
    compare_windows("eigenvalue_export", [](const auto& policy) {
        auto m = NumericMatrix::new_(9, 9);
        for (int i = 0; i < 9; ++i) m.set(i, i, i + 1);
        std::vector<double> result;
        for (double off_diagonal : {0.0, 1.0}) {
            m.set(0, 1, off_diagonal);
            const auto begin = result.size();
            m.visit_eigenvalues([&](double value) { result.push_back(value); });
            // 551: each solver must deliver nine real parts.
            require(result.size() - begin == 9, "missing eigenvalues");
            // D4: compare to the owning export for both solvers.
            require(std::vector<double>(result.begin() + begin, result.end()) == m.eigenvalues(),
                    "eigenvalue order");
            // Memory rule: the solver must not pin the input after the call.
            require(m.resident_cells() <= policy.matrix_cells, "solver pinned a plane");
        }
        return result;
    });
    compare_windows("kronecker", [](const auto& policy) {
        auto a = NumericMatrix::new_(2, 3, 2.5);
        auto b = NumericMatrix::new_(3, 2, -0.5);
        b.set(2, 1, 4);
        return image(a.kron(b), policy);
    });
}
void borrowed_images() {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    const auto text = long_field();
    {
        auto m = GenericMatrix<std::string>::new_(4, 2, text);
        const auto& row = m.row_ref(2);
        // G2: the raw vector remains an address-stable owning borrow.
        require(row == m.row(2) && row[0] == text && &row == &m.row_ref(2), "borrowed row");
        // G2: both decoded fields count even above the optional budget.
        require(scope.resident_bytes() >= text.size() * 2, "row pin not charged");
        // G2: the other three rows were not requested.
        require(m.resident_rows() == 1, "unrequested rows were pinned");
        m.set(2, 0, "changed");
        // G2: aliases of a borrowed row see writes.
        require(row[0] == "changed", "row pin went stale");
        m.swap_rows(0, 2);
        // G2: a row permutation updates, but does not invalidate, the vector object.
        require(row[0] == text && &row == &m.row_ref(2), "permuted row lost its owner");
        m.reshape(1, 8);
        // G2: replacement of the row structure ends the borrow.
        require(scope.resident_bytes() == 0, "reshape retained a stale row");
    }
    // G2: the last matrix owner releases its raw borrow.
    require(scope.resident_bytes() == 0, "row pin leaked");
    {
        auto m = numeric();
        auto saved = m.snapshot();
        const auto& read = std::as_const(m).data();
        // G2: a const Eigen borrow pins the decoded plane, once.
        require(read(3, 4) == 19 && scope.resident_bytes() == 60 * sizeof(double), "const pin");
        auto& write = m.data();
        write(3, 4) = -3;
        // G2: both references alias; an over-budget pin denies optional storage.
        require(&read == &write && m.get(3, 4) == -3 &&
                NumericMatrix::new_(1, 1).resident_cells() == 0, "mutable pin");
        m.restore(saved);
        // G2: rollback updates the same reference without leaking the old charge.
        require(write(3, 4) == 19 && scope.resident_bytes() == 60 * sizeof(double), "restore pin");
    }
    // G2: release the dense image when its identity dies.
    require(scope.resident_bytes() == 0, "dense pin leaked");
}

void map_borrows() {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    const auto text = long_field();
    using Map = PineMap<std::string, std::string>;
    auto source = Map::new_();
    auto target = Map::new_();
    source.put(text, text);
    target.put(text, "previous");
    struct Sink {
        std::uint64_t count = 0;
        void u(std::uint64_t n) { count += n; }
    } sink;
    int visits = 0;
    const auto check = [&](Sink&, const std::string& value) {
        // G2: exactly one decoded field stays alive for each callback.
        require(value == text && scope.resident_bytes() == text.size(), "map callback pin");
        ++visits;
    };
    source.hash_into(sink, check, check);
    // G2: key and value were both visited and released.
    require(sink.count == 1 && visits == 2 && scope.resident_bytes() == 0, "map pin leaked");
    target.put_all(source);
    // G2: a transfer simultaneously holds at least the decoded key and value.
    require(scope.peak_charged_bytes() >= 2 * text.size() && target.get(text) == text,
            "map transfer pin");
    // G2: release the transfer on return.
    require(scope.resident_bytes() == 0, "map transfer leaked");
    struct Stop {};
    bool stopped = false;
    try {
        source.hash_into(sink, check, [](Sink&, const std::string&) { throw Stop{}; });
    } catch (const Stop&) {
        stopped = true;
    }
    // G2: unwinding the value callback must also release its pin.
    require(stopped && scope.resident_bytes() == 0, "throwing callback retained a pin");
}

void drawing_history() {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    const auto text = long_field();
    {
        DrawingArena<LabelRec> labels(2);
        const auto first = pf_label_new(labels, 7, -0.0, text, XLoc::bar_time, YLoc::abovebar);
        pf_label_delete(labels, first);
        for (int i = 0; i < 100; ++i) pf_label_new(labels, i, i, "payload");
        // G3: live records and tombstones are on scratch before any direct borrow.
        require(labels.spilled_records() == 101 && scope.resident_bytes() <= policy.resident_bytes,
                "label history stayed resident");
        const auto saved = labels;
        auto held = labels.at(first.id);
        auto& raw = *held;
        // G2: an escaped record owns the decoded text even for a deleted ID.
        require(scope.resident_bytes() >= text.size() && raw.text == text, "label text pin");
        raw.text = "new bytes";
        const auto changed = labels;
        labels = saved;
        auto held_restored = std::as_const(labels).at(first.id);
        const auto& restored = *held_restored;
        const double expected = -0.0;
        // G3: all deleted record fields, including signed zero and embedded NUL, round-trip.
        require(!restored.alive && restored.x == 7 && restored.text == text &&
                restored.xloc == XLoc::bar_time && restored.yloc == YLoc::abovebar &&
                std::memcmp(&restored.y, &expected, sizeof expected) == 0, "deleted label bytes");
        // G3: an edit through an old raw ID is part of that branch's checkpoint.
        require(changed.at(first.id)->text == "new bytes" &&
                pf_label_get_text(labels, first).empty(), "drawing branch isolation");
    }
    // G2: the holders and arenas have all gone out of scope.
    require(scope.resident_bytes() == 0, "drawing pins leaked");
    {
        DrawingArena<LabelRec> slots(drawing_bound(2));
        auto live = pf_label_new(slots, 1, 2, text);
        // G2: builtin text reads only pin until the owning value is returned.
        require(pf_label_get_text(slots, live) == text && scope.resident_bytes() == 0,
                "slot read held text");
        const auto checkpoint = slots;
        pf_label_set_text(slots, live, "edited");
        // G2: a raw slot borrow keeps the original checkpoint bytes pinned.
        require(checkpoint.at(live.id)->text == text && scope.resident_bytes() >= text.size(),
                "slot text pin");
        // G3: a later update cannot overwrite the checkpoint's text.
        require(pf_label_get_text(slots, live) == "edited", "slot text edit");
    }
    // G2: slot pins die with the last shared record.
    require(scope.resident_bytes() == 0, "slot pins leaked");
    DrawingArena<LinefillRec> fills;
    for (int i = 0; i < 300; ++i) pf_linefill_new(fills, Line{i}, Line{i + 1});
    // G3: collection across radix levels retains both line IDs even on a dead record.
    require(!fills.alive(15) && pf_linefill_get_line1(fills, Linefill{15}).id == 15 &&
            pf_linefill_get_line2(fills, Linefill{15}).id == 16, "linefill tombstone");
    // G2: builtin getters are short borrows and leave no escaped records.
    require(scope.resident_bytes() == 0, "linefill getter retained a record");
}

void dense_workspace() {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    auto a = NumericMatrix::new_(4, 3, 2);
    auto b = NumericMatrix::new_(3, 5, 3);
    auto product = a.mult(b);
    // G4: the product is admitted above the budget and the call charges its output.
    require(product.get(0, 0) == 18 && scope.peak_charged_bytes() >= 4 * 5 * sizeof(double),
            "missing product charge");
    // G4: only spilled matrices survive the call.
    require(scope.resident_bytes() == 0, "product workspace leaked");
    // G4: the peak must include more than both decoded inputs and the output.
    require(scope.peak_charged_bytes() > (4 * 3 + 3 * 5 + 4 * 5) * sizeof(double),
            "product packing not charged");

    const auto check = [&](const char* site, auto operation) {
        ScriptCacheScope solver_scope(policy);
        auto m = NumericMatrix::new_(3, 3);
        for (int i = 0; i < 3; ++i) m.set(i, i, i + 1);
        m.set(0, 1, 1);
        operation(m);
        // G4: each call charges more than this one decoded input and releases on return.
        require(solver_scope.peak_charged_bytes() > 9 * sizeof(double) &&
                solver_scope.resident_bytes() == 0, site);
        return solver_scope.peak_charged_bytes();
    };
    const auto power = [&](int n) {
        return check("power charge", [n](const auto& m) { (void)m.pow(n); });
    };
    // A square of the matrix waits on disk, so a high power needs no more room than a low one.
    require(power(1 << 20) == power(2), "the work space of a power grows with the power");
    check("inverse charge", [](const auto& m) { (void)m.inv(); });
    check("pseudoinverse charge", [](const auto& m) { (void)m.pinv(); });
    check("rank charge", [](const auto& m) { (void)m.rank(); });
    const auto values = check("eigenvalue charge", [](const auto& m) { (void)m.eigenvalues(); });
    const auto vectors = check("eigenvector charge", [](const auto& m) { (void)m.eigenvectors(); });
    // G4: the eigenvector call also charges its output plane.
    require(vectors >= values + 9 * sizeof(double), "missing eigenvector result charge");
}
} // namespace

int main() {
    string_result();
    map_field();
    heap_values_result();
    sequence_result();
    generic_matrices();
    numeric_matrices();
    borrowed_images();
    map_borrows();
    drawing_history();
    dense_workspace();
}

#!/usr/bin/env python3
"""The gate on functions that work out a trading day for themselves: green on this tree, red by one line more."""
from __future__ import annotations

from pathlib import Path
import contextlib
import io
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_calendar_sources as gate


SOURCE = """
#include "calendar.hpp"
#define EACH(hours) for (const auto& window : hours.windows()) { \\
    use(window.start_minutes()); }
extern "C" {
int opens(const char* text) { return parse(text).windows().front().start_minutes(); }
}
namespace pineforge {
namespace {
const char* const words[]{"windows()", "it's session_holidays"};  // hours.windows() in a remark
struct Kept {
    int from = 0, to = 0;
    explicit Kept(const Hours& hours) : from_{hours.origin_minutes()}, to_(hours.end_minutes()) {
        to_ = hours.day_mask();
    }
    template <class T, class U = std::vector<T>> bool holds(const T& ms) const noexcept {
        return ms >= floor_div_day(ms) && R"(session_corrections)"[0] == '"';
    }
    bool operator==(const Kept& other) const { return other.from_ == from_; }
private:
    Kept() : from_(floor_div_day(0)), to_(0) {}
    int from_, to_;
    bool day_mask() const;
};
enum class Kind { windows, day_mask };
}  // namespace
template <>
struct Reader<Kept>::Row {};
std::optional<Day> Calendar::day(std::int64_t ms) const {
    /* symbol.session_holidays */
    const auto day = [&](int date) { return resolve_civil_minutes(date, 1'440) + 'x'; };
    if (symbol.session_holidays.empty()) { return dated_session(days_, ms); }
    return day(on_day(ms));
}
std::function<void(int)> Calendar::day(int date) { return [date](int) { stamp_index(date); }; }
void plain(int windows) { if (windows) { windows = 0; } }
bool late(Day day, const std::vector<int>& more = {}, Kept kept = Kept{floor_div_day(1)}) { return on_day(day.date); }
const auto first = floor_div_day(0);
}  // namespace pineforge
"""
FILE = "src/calendar.cpp"
# Two functions of one name count together, and what a macro says counts nowhere.
FOUND = {(FILE, "opens"): 2, (FILE, "Kept::Kept"): 4, (FILE, "Kept::holds"): 1, (FILE, "Calendar::day"): 5,
         (FILE, "late"): 2, (FILE, gate.NO_FUNCTION): 1}


class Tree:
    """A small program and its list in a folder of its own."""

    def __init__(self, folder: str, source: str, rows: dict[gate.Place, int], part: str = "until it is turned") -> None:
        self.root = Path(folder)
        for file, text in ((FILE, source), ("include/README.md", "hours.windows()"),
                           (gate.LIST, f"# a remark\n[{part}]\n" + "".join(
                               f"{file} {name} {looks}\n" for (file, name), looks in rows.items()))):
            path = self.root / file
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")

    def run(self, *arguments: str) -> tuple[int, str, str]:
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = gate.main(["--root", str(self.root), *arguments])
        return code, out.getvalue(), err.getvalue()


class CalendarSources(unittest.TestCase):
    def run_on(self, rows: dict[gate.Place, int], *arguments: str, source: str = SOURCE) -> tuple[int, str, str]:
        with tempfile.TemporaryDirectory() as folder:
            return Tree(folder, source, rows).run(*arguments)

    def test_this_tree_has_the_looks_of_its_list(self) -> None:
        errors = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(errors):
            code = gate.main([])
        self.assertEqual(code, 0, errors.getvalue())

    def test_finds_the_function_of_each_look(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            self.assertEqual(dict(gate.looks_in(Tree(folder, SOURCE, {}).root)), FOUND)

    def test_is_green_with_its_own_numbers(self) -> None:
        code, out, err = self.run_on(FOUND)
        self.assertEqual((code, err), (0, ""))
        self.assertIn("6 functions with 15 looks are still to be turned", out)

    def test_refuses_a_new_function(self) -> None:
        source = SOURCE + "bool ends_late(const Hours& hours) { return hours.end_minutes() > 960; }\n"
        code, _, err = self.run_on(FOUND, source=source)
        self.assertEqual(code, 1)
        self.assertIn(f"{FILE}: ends_late looks 1 times for itself and isn't in", err)

    def test_refuses_one_look_more(self) -> None:
        source = SOURCE.replace("return day(on_day(ms));", "return day(on_day(ms) + floor_div_day(ms));")
        code, _, err = self.run_on(FOUND, source=source)
        self.assertEqual(code, 1)
        self.assertIn(f"{FILE}: Calendar::day looks 6 times for itself", err)

    def test_asks_for_the_smaller_number(self) -> None:
        code, _, err = self.run_on({**FOUND, (FILE, "opens"): 3})
        self.assertEqual(code, 1)
        self.assertIn(f"{FILE}: opens looks only 2 times: write 2 for 3", err)

    def test_asks_to_take_out_what_is_gone(self) -> None:
        code, _, err = self.run_on({**FOUND, (FILE, "closes"): 1})
        self.assertEqual(code, 1)
        self.assertIn(f"{FILE}: closes is gone or doesn't look any more", err)

    def test_leaves_out_the_file_with_the_one_answer(self) -> None:
        kept = gate.THE_ANSWER
        gate.THE_ANSWER = (FILE,)
        try:
            self.assertEqual(self.run_on({})[0], 0)
        finally:
            gate.THE_ANSWER = kept

    def test_prints_a_list_that_it_takes(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            tree = Tree(folder, SOURCE, {(FILE, "opens"): 9}, "for good")
            code, printed, _ = tree.run("--print")
            self.assertEqual(code, 0)
            parts = gate.read_list(printed)
            self.assertEqual(parts["for good"], {(FILE, "opens"): 2})
            self.assertEqual(parts["until it is turned"],
                             {place: looks for place, looks in FOUND.items() if place != (FILE, "opens")})
            (tree.root / gate.LIST).write_text(printed, encoding="utf-8")
            self.assertEqual(tree.run()[0], 0)


if __name__ == "__main__":
    unittest.main()
